// 물체 모드: 물체 고르기와 메시 만들기 (설명은 Objects.h)

#include "ColmapUtil.h"
#include "MeshEdit.h"
#include "ObjectParts.h"
#include "SpirulaRun.h"
#include "StageHistory.h"
#include "scan360/ChildProcess.h"
#include "scan360/Log.h"
#include "scan360/Progress.h"
#include "scan360/StringUtil.h"

#include <colmap/scene/reconstruction.h>
#include <colmap/util/ply.h>

#include <Eigen/Dense>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <windows.h>
#undef near
#undef far

#include <algorithm>
#include <array>
#include <cmath>
#include <execution>
#include <format>
#include <fstream>
#include <limits>
#include <numeric>
#include <regex>
#include <set>
#include <stdexcept>

namespace scan360::objects {

using namespace colmap_util;
using Eigen::Vector3d;
using Eigen::Vector3f;

namespace {

constexpr double kCore = 0.13;       // 물체 가운데에서 이 거리 안의 3D 점을 물체로 보고 따라가기를 시작한다 (찍은 거리 = 1)
constexpr int kSmallSide = 1024;     // 겉껍질을 셈할 때 마스크와 깊이의 긴 변
constexpr int kCropSide = 1600;      // 학습할 사진(물체만 자른 것)의 긴 변
constexpr int kSeeds = 150'000;      // 학습을 시작할 점의 수 (AI 깊이에서)
constexpr int kSplats = 300'000;     // 스플랫 수의 한계. 100만 개로 배운 것과 눈으로 차이가 없었다
constexpr int kSteps = 10'000;       // 물체만 자르고 점을 촘촘히 주면 30,000단계와 차이가 없었다
constexpr uchar kNoObject = 64;      // 03_masks_full에서 물체가 없는 곳 (0은 다른 것이 앞을 가려 모르는 곳)
constexpr uchar kEmptyLearn = 200;   // Spirula의 segment_and_ignore: 128~250은 비어 있어야 하는 곳

using Clock = std::chrono::steady_clock;
double Since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

std::wstring Quote(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }

struct Eye {
    std::string id, name;  // "0001", "photo/0001.jpg"
    Eigen::Matrix3d turn;  // 월드 → 카메라
    Vector3d shift, center;
    double fx = 0, fy = 0, cx = 0, cy = 0;
    int width = 0, height = 0;
    // 줄인 그림들 (긴 변 kSmallSide). 픽셀 = 원본 픽셀 × scale
    double scale = 1;
    cv::Mat mask, depth;  // 255 = 물체 / 카메라에서 그 픽셀까지의 깊이 (CV_32F, 0 = 모름)
    cv::Mat empty;        // 255 = 물체가 없는 것이 확실한 곳 (가장자리에서 조금 떨어진 곳만)
};

std::vector<Eye> ReadEyes(const fs::path& dir) {
    colmap::Reconstruction rec;
    rec.Read(dir / "04_sfm/sparse/0");
    std::vector<Eye> eyes;
    for (const auto& [id, image] : rec.Images()) {
        if (!image.HasPose()) continue;
        const auto& camera = rec.Camera(image.CameraId());
        Eye e;
        e.name = image.Name();
        e.id = WideToUtf8(fs::path(Utf8ToWide(e.name)).stem().wstring());
        e.turn = image.CamFromWorld().rotation().toRotationMatrix();
        e.shift = image.CamFromWorld().translation();
        e.center = image.ProjectionCenter();
        e.fx = camera.params.at(0), e.fy = camera.params.at(1), e.cx = camera.params.at(2), e.cy = camera.params.at(3);
        e.width = static_cast<int>(camera.width), e.height = static_cast<int>(camera.height);
        e.scale = std::min(1.0, static_cast<double>(kSmallSide) / std::max(e.width, e.height));
        eyes.push_back(std::move(e));
    }
    std::sort(eyes.begin(), eyes.end(), [](const Eye& a, const Eye& b) { return a.name < b.name; });
    if (eyes.empty()) throw std::runtime_error("자리를 찾은 사진이 없습니다.");
    return eyes;
}

// 가까운 자리끼리 이어서 도는 순서 (SAM 2는 옆 장과 비슷할수록 잘 따라간다)
std::vector<size_t> Tour(const std::vector<Eye>& eyes) {
    const size_t n = eyes.size();
    const auto apart = [&](size_t a, size_t b) { return std::acos(std::clamp(eyes[a].center.normalized().dot(eyes[b].center.normalized()), -1.0, 1.0)); };
    std::vector<size_t> best;
    double least = std::numeric_limits<double>::max();
    for (size_t start = 0; start < n; ++start) {
        std::vector<size_t> path{start};
        std::vector<char> used(n, 0);
        used[start] = 1;
        double length = 0;
        while (path.size() < n) {
            size_t near = n;
            for (size_t k = 0; k < n; ++k)
                if (!used[k] && (near == n || apart(path.back(), k) < apart(path.back(), near))) near = k;
            length += apart(path.back(), near);
            used[near] = 1;
            path.push_back(near);
        }
        if (length < least) least = length, best = path;
    }
    return best;
}

// 물체 위에 있을 점들: 모든 카메라가 바라본 곳(원점) 둘레의 3D 점이 가장 많이 보이는 사진 한 장에서, 서로 먼 점 여덟 개
Json StartPoints(const fs::path& dir, const Json& align) {
    colmap::Reconstruction rec;
    rec.Read(dir / "04_sfm/sparse/0");
    const Json table = align.value("table", Json());
    const double floor = table.is_number() ? table.get<double>() + 0.02 : -std::numeric_limits<double>::max();  // 책상의 무늬를 물체로 보지 않게
    const colmap::Image* best = nullptr;
    std::vector<Eigen::Vector2d> at;
    for (const double reach : {kCore, 0.2, 0.3}) {
        for (const auto& [id, image] : rec.Images()) {
            if (!image.HasPose()) continue;
            std::vector<Eigen::Vector2d> seen;
            for (const auto& p : image.Points2D())
                if (p.HasPoint3D())
                    if (const Vector3d& x = rec.Point3D(p.point3D_id).xyz; x.norm() < reach && x.z() > floor) seen.push_back(p.xy);
            if (seen.size() > at.size()) at = std::move(seen), best = &image;
        }
        if (at.size() >= 6) break;
    }
    Json out = Json::array();
    if (!best) {  // 무늬가 없는 물체: 바라본 점 그대로
        for (const auto& [id, image] : rec.Images()) {
            if (!image.HasPose()) continue;
            const Vector3d c = image.CamFromWorld() * Vector3d::Zero();
            const auto& camera = rec.Camera(image.CameraId());
            const double x = (c.x() / c.z() * camera.params[0] + camera.params[2]) / camera.width, y = (c.y() / c.z() * camera.params[1] + camera.params[3]) / camera.height;
            if (c.z() > 0 && x > 0 && x < 1 && y > 0 && y < 1) return Json::array({{{"photo", WideToUtf8(fs::path(Utf8ToWide(image.Name())).stem().wstring())}, {"x", x}, {"y", y}}});
        }
        return out;
    }
    std::vector<double> xs, ys;
    for (const auto& p : at) xs.push_back(p.x()), ys.push_back(p.y());
    std::nth_element(xs.begin(), xs.begin() + xs.size() / 2, xs.end());
    std::nth_element(ys.begin(), ys.begin() + ys.size() / 2, ys.end());
    const Eigen::Vector2d middle(xs[xs.size() / 2], ys[ys.size() / 2]);
    std::vector<Eigen::Vector2d> pick{*std::ranges::min_element(at, {}, [&](const auto& p) { return (p - middle).norm(); })};
    const auto far = [&](const Eigen::Vector2d& p) {
        double d = std::numeric_limits<double>::max();
        for (const auto& q : pick) d = std::min(d, (p - q).norm());
        return d;
    };
    while (pick.size() < std::min<size_t>(8, at.size())) pick.push_back(*std::ranges::max_element(at, {}, far));
    const auto& camera = rec.Camera(best->CameraId());
    const auto id = WideToUtf8(fs::path(Utf8ToWide(best->Name())).stem().wstring());
    for (const auto& p : pick) out.push_back({{"photo", id}, {"x", p.x() / camera.width}, {"y", p.y() / camera.height}});
    return out;
}

// 화면에 보여 줄 작은 그림: 고른 물체만 밝게
void WritePicked(const fs::path& file, const cv::Mat& photo, const cv::Mat& mask) {
    const double s = 720.0 / std::max(photo.cols, photo.rows);
    cv::Mat small, m, dark, soft;
    cv::resize(photo, small, {}, s, s, cv::INTER_AREA);
    cv::resize(mask, m, small.size(), 0, 0, cv::INTER_AREA);
    cv::cvtColor(small, dark, cv::COLOR_BGR2GRAY);
    cv::cvtColor(dark, dark, cv::COLOR_GRAY2BGR);
    dark *= 0.28;
    cv::cvtColor(m, m, cv::COLOR_GRAY2BGR);
    m.convertTo(soft, CV_32FC3, 1 / 255.0);
    cv::Mat a, b, out;
    small.convertTo(a, CV_32FC3);
    dark.convertTo(b, CV_32FC3);
    out = a.mul(soft) + b.mul(cv::Scalar::all(1) - soft);
    out.convertTo(out, CV_8UC3);
    WritePicture(file, out, {cv::IMWRITE_JPEG_QUALITY, 88});
}

// 물체 부분이 얼마나 또렷한가: 물체의 키를 600픽셀로 맞춘 그림의 평균 기울기
double Sharpness(const cv::Mat& photo, const cv::Mat& mask, const cv::Rect& box) {
    cv::Mat gray, inside, dx, dy, size;
    const double s = 600.0 / std::max(box.width, box.height);
    cv::cvtColor(photo(box), gray, cv::COLOR_BGR2GRAY);
    cv::resize(gray, gray, {}, s, s, s < 1 ? cv::INTER_AREA : cv::INTER_LINEAR);
    cv::resize(mask(box), inside, gray.size(), 0, 0, cv::INTER_NEAREST);
    cv::erode(inside, inside, cv::getStructuringElement(cv::MORPH_RECT, {9, 9}));
    cv::Sobel(gray, dx, CV_32F, 1, 0);
    cv::Sobel(gray, dy, CV_32F, 0, 1);
    cv::magnitude(dx, dy, size);
    const double light = cv::mean(gray, inside)[0];  // 어두운 사진은 기울기도 작다
    return cv::countNonZero(inside) < 500 || light < 1 ? 0 : cv::mean(size, inside)[0] / light;
}

// ---------- 겉껍질: 모든 사진의 마스크에 들어가는 부피 ----------
struct Votes {
    int in = 0, out = 0;
};
Votes Ask(const std::vector<Eye>& eyes, const Vector3f& p) {
    Votes v;
    for (const Eye& e : eyes) {
        const Vector3d c = e.turn * p.cast<double>() + e.shift;
        if (c.z() <= 0) continue;
        const int x = static_cast<int>((c.x() / c.z() * e.fx + e.cx) * e.scale), y = static_cast<int>((c.y() / c.z() * e.fy + e.cy) * e.scale);
        if (x < 0 || y < 0 || x >= e.mask.cols || y >= e.mask.rows) continue;
        if (e.mask.at<uchar>(y, x)) ++v.in;
        else if (const float d = e.depth.at<float>(y, x); d > 0 && c.z() < d * 0.985f) ++v.out;  // 그 뒤에 있는 것이 보이니 여기는 비어 있다
    }
    return v;
}
struct Shell {
    std::vector<Vector3f> points;
    Eigen::AlignedBox3f box;
};
Shell FindShell(const std::vector<Eye>& eyes, const Eigen::AlignedBox3f& where, int cells) {
    const float step = where.sizes().maxCoeff() / cells;
    const Eigen::Vector3i n = (where.sizes() / step).array().ceil().cast<int>().max(1);
    std::vector<std::vector<Vector3f>> rows(n.z());
    std::vector<int> ids(n.z());
    std::iota(ids.begin(), ids.end(), 0);
    const int least = std::max(2, static_cast<int>(0.3 * eyes.size()));
    std::for_each(std::execution::par, ids.begin(), ids.end(), [&](int z) {
        for (int y = 0; y < n.y(); ++y)
            for (int x = 0; x < n.x(); ++x) {
                const Vector3f p = where.min() + step * Vector3f(x + 0.5f, y + 0.5f, z + 0.5f);
                const Votes v = Ask(eyes, p);
                if (v.in >= least && v.in >= 9 * v.out) rows[z].push_back(p);
            }
    });
    Shell shell;
    for (const auto& row : rows)
        for (const auto& p : row) shell.points.push_back(p), shell.box.extend(p);
    if (!shell.points.empty()) shell.box.extend(shell.box.min() - Vector3f::Constant(step)), shell.box.extend(shell.box.max() + Vector3f::Constant(step));
    return shell;
}

// ---------- 메시 다듬기 ----------
// 그 자리에 물체가 보이는 사진(in)과, 비어 있는 것이 확실한 사진(out)의 수
Votes See(const std::vector<Eye>& eyes, const Vector3d& p) {
    Votes v;
    for (const Eye& e : eyes) {
        const Vector3d c = e.turn * p + e.shift;
        if (c.z() <= 0) continue;
        const int x = static_cast<int>((c.x() / c.z() * e.fx + e.cx) * e.scale), y = static_cast<int>((c.y() / c.z() * e.fy + e.cy) * e.scale);
        if (x < 0 || y < 0 || x >= e.mask.cols || y >= e.mask.rows) continue;
        if (e.mask.at<uchar>(y, x)) ++v.in;
        else if (e.empty.at<uchar>(y, x)) ++v.out;
    }
    return v;
}
bool Floating(const Votes& v) { return v.out > 1 && 2 * v.out > v.in; }

// 고른 면을 떼고, 남은 것에서 큰 덩어리만 둔다. 떼어 낸 면의 수를 돌려준다
size_t KeepBig(colmap::PlyMesh& mesh, std::vector<uint8_t> drop) {
    const size_t before = mesh.faces.size();
    const auto at = [&](size_t i) { return Vector3f(mesh.vertices[i].x, mesh.vertices[i].y, mesh.vertices[i].z); };
    // 이어진 덩어리
    std::vector<uint32_t> root(mesh.vertices.size());
    std::iota(root.begin(), root.end(), 0u);
    const auto find = [&](uint32_t a) {
        while (root[a] != a) a = root[a] = root[root[a]];
        return a;
    };
    for (size_t f = 0; f < before; ++f) {
        if (drop[f]) continue;
        const uint32_t a = find(static_cast<uint32_t>(mesh.faces[f].vertex_idx1));
        for (const auto v : {mesh.faces[f].vertex_idx2, mesh.faces[f].vertex_idx3}) root[find(static_cast<uint32_t>(v))] = a;
    }
    std::vector<double> area(mesh.vertices.size(), 0);
    std::vector<size_t> count(mesh.vertices.size(), 0);
    double widest = 0;
    size_t most = 0;
    for (size_t f = 0; f < before; ++f) {
        if (drop[f]) continue;
        const auto& face = mesh.faces[f];
        const Vector3f a = at(face.vertex_idx1);
        const uint32_t part = find(static_cast<uint32_t>(face.vertex_idx1));
        widest = std::max(widest, area[part] += (at(face.vertex_idx2) - a).cross(at(face.vertex_idx3) - a).norm());
        most = std::max(most, ++count[part]);
    }
    // 먼 빈 곳에는 아주 큰 면이 몇 개 생긴다. 넓이만 보면 남으므로 면의 수도 본다
    for (size_t f = 0; f < before; ++f) {
        const uint32_t part = find(static_cast<uint32_t>(mesh.faces[f].vertex_idx1));
        if (area[part] < 0.005 * widest || count[part] < 0.005 * most) drop[f] = 1;
    }
    return DropFaces(mesh, drop);
}

// 사진에서 빈 곳에 떠 있는 면과 작은 조각을 뗀다
size_t CleanMesh(colmap::PlyMesh& mesh, const std::vector<Eye>& eyes, Progress& progress) {
    std::vector<uint8_t> drop(mesh.faces.size(), 0);
    std::vector<size_t> ids(drop.size());
    std::iota(ids.begin(), ids.end(), size_t{0});
    const auto at = [&](size_t i) { return Vector3f(mesh.vertices[i].x, mesh.vertices[i].y, mesh.vertices[i].z); };
    std::for_each(std::execution::par, ids.begin(), ids.end(), [&](size_t f) {
        const auto& face = mesh.faces[f];
        const Votes v = See(eyes, ((at(face.vertex_idx1) + at(face.vertex_idx2) + at(face.vertex_idx3)) / 3).cast<double>());
        drop[f] = v.in < 2 || Floating(v);
    });
    progress.ThrowIfCancelled();
    return KeepBig(mesh, std::move(drop));
}

}  // namespace

// ---------- 물체 고르기 ----------
Json Pick(const Project& project, const Json& align, const Json& picks, const ObjectTools& tools, Progress& progress) {
    const auto t0 = Clock::now();
    const fs::path dir = project.Dir(), made = dir / "03_masks_build", masks = dir / "03_masks_new", shown = dir / "01_photos/picked_new";
    for (const auto& old : {made, masks, shown})
        if (fs::exists(old) && !history::Discard(old)) throw std::runtime_error("폴더를 지울 수 없음: " + WideToUtf8(old.wstring()));
    const auto eyes = ReadEyes(dir);
    Json names = Json::array();
    for (const size_t i : Tour(eyes)) names.push_back(eyes[i].id);
    const auto path = [](const fs::path& p) { return WideToUtf8(p.wstring()); };
    const Json request{{"photos", path(dir / "02_views/photo")}, {"names", names}, {"out", path(made)}, {"sam2", path(tools.sam2Dir)}, {"checkpoint", path(tools.sam2Model)},
                       {"start", picks.value("auto", true) ? StartPoints(dir, align) : Json::array()}, {"points", picks.value("points", Json::array())}};
    fs::create_directories(made);
    history::Save(made / "request.json", request.dump());
    progress.Report("pick", 0, "물체를 찾는 중 (모델 불러오는 중)", true);
    const std::regex step(R"(^(\d+)/(\d+))");
    std::string last;
    const auto code = RunChildProcess(tools.ai.python, L"-I -X utf8 " + Quote(tools.maskScript) + L" " + Quote(made / "request.json"), dir, [&](const std::string& line) {
        std::smatch m;
        if (std::regex_search(line, m, step)) progress.Report("pick", 0.05 + 0.85 * std::stod(m[1].str()) / std::max(1.0, std::stod(m[2].str())), "물체만 골라내는 중");
        else if (!line.empty() && line.find("Warning") == std::string::npos) last = line, Log::Debug("[물체] " + line);
    }, progress);
    if (code != 0) throw std::runtime_error("물체를 골라내지 못했습니다" + (last.empty() ? std::string() : ": " + last));

    fs::create_directories(masks / "photo");
    fs::create_directories(shown);
    struct Look {
        double area = 0, sharp = 0;
        bool cut = false;  // 물체가 사진 밖으로 나갔다
    };
    std::vector<Look> looks(eyes.size());
    std::vector<size_t> ids(eyes.size());
    std::iota(ids.begin(), ids.end(), size_t{0});
    progress.Report("pick", 0.92, "고른 것을 살펴보는 중", true);
    std::for_each(std::execution::par, ids.begin(), ids.end(), [&](size_t i) {
        const Eye& e = eyes[i];
        const cv::Mat photo = ReadPicture(dir / "02_views" / Utf8ToWide(e.name), cv::IMREAD_COLOR);
        const cv::Mat mask = ReadPicture(made / (e.id + ".png"), cv::IMREAD_GRAYSCALE);
        if (mask.size() != photo.size()) throw std::runtime_error("마스크의 크기가 사진과 다름: " + e.id);
        WritePicture(masks / (Utf8ToWide(e.name) + L".png"), mask);
        WritePicked(shown / (e.id + ".jpg"), photo, mask);
        const cv::Rect box = cv::boundingRect(mask);
        looks[i].area = static_cast<double>(cv::countNonZero(mask)) / mask.total();
        if (box.area() < 100) return;
        looks[i].sharp = Sharpness(photo, mask, box);
        const int edge = cv::countNonZero(mask.row(0)) + cv::countNonZero(mask.row(mask.rows - 1)) + cv::countNonZero(mask.col(0)) + cv::countNonZero(mask.col(mask.cols - 1));
        looks[i].cut = edge > 0.01 * (box.width + box.height);
    });
    progress.ThrowIfCancelled();
    if (std::ranges::count_if(looks, [](const Look& l) { return l.area > 0.0005; }) < 3)
        throw std::runtime_error("물체를 골라내지 못했습니다. 사진에서 물체를 직접 눌러 주세요.");

    // 흐린 사진: 가까운 자리의 네 장보다 훨씬 덜 또렷한 것. 쪽마다 무늬가 달라서 이웃하고만 견준다
    Json photos = Json::object();
    int blurred = 0;
    for (size_t i = 0; i < eyes.size(); ++i) {
        std::vector<std::pair<double, double>> near;
        for (size_t k = 0; k < eyes.size(); ++k)
            if (k != i && looks[k].sharp > 0) near.emplace_back((eyes[k].center.normalized() - eyes[i].center.normalized()).norm(), looks[k].sharp);
        std::sort(near.begin(), near.end());
        near.resize(std::min<size_t>(4, near.size()));
        std::vector<double> others;
        for (const auto& [d, s] : near) others.push_back(s);
        std::sort(others.begin(), others.end());
        const double usual = others.empty() ? looks[i].sharp : 0.5 * (others[(others.size() - 1) / 2] + others[others.size() / 2]);
        const double sharp = usual > 0 ? looks[i].sharp / usual : 0;
        blurred += sharp < 0.6 && looks[i].area > 0.0005;
        photos[eyes[i].id] = {{"area", looks[i].area}, {"cut", looks[i].cut}, {"sharp", sharp}};
    }
    Replace(masks, dir / "03_masks");
    Replace(shown, dir / "01_photos/picked");
    history::Discard(made);
    Log::Info(std::format("[물체] 사진 {}장에서 물체를 골라냄 (흐린 사진 {}장), {}", eyes.size(), blurred, FormatSeconds(Since(t0))));
    return {{"photos", photos}, {"seconds", Since(t0)}};
}

// ---------- 메시 ----------
Json Sculpt(const Project& project, const ObjectTools& tools, Progress& progress) {
    const auto t0 = Clock::now();
    const fs::path dir = project.Dir(), views = dir / "02_views", work = dir / "06_splat", ds = work / "dataset";
    const auto sfm = fs::last_write_time(dir / "04_sfm/sparse/0/images.bin").time_since_epoch().count();
    auto eyes = ReadEyes(dir);
    InitGlogOnce();

    // ---------- 1. 사진 전체의 AI 깊이 (찍은 자리가 같으면 다시 쓴다) ----------
    const fs::path deep = dir / "05_depth";
    if (const Json old = ReadJson(deep / "made.json"); !old.is_object() || old.value("sfm", int64_t{}) != sfm) {
        progress.Report("depth", 0, "깊이 어림할 준비 (모델 불러오는 중)", true);
        if (fs::exists(deep) && !history::Discard(deep)) throw std::runtime_error("폴더를 지울 수 없음: " + WideToUtf8(deep.wstring()));
        fs::create_directories(deep / "images/photo");
        fs::create_directories(deep / "sparse");
        for (const Eye& e : eyes) {
            std::error_code ec;
            const auto from = views / Utf8ToWide(e.name), to = deep / "images" / Utf8ToWide(e.name);
            fs::create_hard_link(from, to, ec);
            if (ec) fs::copy_file(from, to);
        }
        fs::copy(dir / "04_sfm/sparse/0", deep / "sparse/0", fs::copy_options::recursive);
        SetEnvironmentVariableW(L"HF_HUB_OFFLINE", L"1");
        const std::regex step(R"(^(\d+)/(\d+) )");
        std::string last;
        const auto code = RunChildProcess(tools.ai.python, L"-I -X utf8 " + Quote(tools.ai.da3Script) + L" " + Quote(deep) + L" " + Quote(deep / "depths") +
                                          L" --around --model " + Quote(tools.ai.da3Model), deep, [&](const std::string& line) {
            std::smatch m;
            if (std::regex_search(line, m, step)) progress.Report("depth", std::stod(m[1].str()) / std::max(1.0, std::stod(m[2].str())), "사진마다 깊이를 어림하는 중");
            else {
                if (line.find("Error") != std::string::npos || line.find("없습니다") != std::string::npos) last = line;
                Log::Debug("[물체] " + line);
            }
        }, progress);
        if (code != 0) throw std::runtime_error("AI 깊이를 만들지 못했습니다" + (last.empty() ? std::string() : ": " + last));
        history::Save(deep / "made.json", Json{{"sfm", sfm}}.dump());
    }
    const Json stats = ReadJson(deep / "depths/da3_stats.json");
    const double unit = stats.at("depthUnit").get<double>();
    const auto t1 = Clock::now();

    // ---------- 2. 겉껍질과 세 값 마스크 ----------
    progress.Report("prepare", 0, "물체의 겉껍질 셈하는 중", true);
    std::vector<size_t> ids(eyes.size());
    std::iota(ids.begin(), ids.end(), size_t{0});
    std::for_each(std::execution::par, ids.begin(), ids.end(), [&](size_t i) {
        Eye& e = eyes[i];
        const cv::Mat mask = ReadPicture(dir / "03_masks" / (Utf8ToWide(e.name) + L".png"), cv::IMREAD_GRAYSCALE);
        cv::resize(mask, e.mask, {}, e.scale, e.scale, cv::INTER_NEAREST);
        cv::Mat depth = ReadPicture(deep / "depths/photo" / (e.id + ".png"), cv::IMREAD_UNCHANGED);
        depth.convertTo(depth, CV_32F, unit);
        cv::resize(depth, e.depth, e.mask.size(), 0, 0, cv::INTER_LINEAR);
    });
    // 원점에서 마스크 가장자리까지를 물체의 크기로 보고 상자를 잡는다
    std::vector<double> sizes;
    for (const Eye& e : eyes) {
        std::vector<cv::Point> on;
        cv::findNonZero(e.mask, on);
        if (on.empty() || e.shift.z() <= 0) continue;
        const double ox = (e.shift.x() / e.shift.z() * e.fx + e.cx) * e.scale, oy = (e.shift.y() / e.shift.z() * e.fy + e.cy) * e.scale;
        double far = 0;
        for (const auto& p : on) far = std::max(far, std::hypot(p.x - ox, p.y - oy));
        sizes.push_back(far / (e.fx * e.scale) * e.shift.z());
    }
    if (sizes.size() < 3) throw std::runtime_error("물체를 고른 사진이 모자랍니다. 사진에서 물체를 직접 눌러 주세요.");
    std::nth_element(sizes.begin(), sizes.begin() + sizes.size() * 8 / 10, sizes.end());
    const float reach = static_cast<float>(sizes[sizes.size() * 8 / 10] * 1.2);
    Shell shell = FindShell(eyes, {Vector3f::Constant(-reach), Vector3f::Constant(reach)}, 96);
    if (!shell.points.empty()) shell = FindShell(eyes, shell.box, 256);
    progress.ThrowIfCancelled();
    if (shell.points.size() < 500) throw std::runtime_error("사진마다 고른 물체가 서로 맞지 않습니다. 사진에서 물체를 직접 눌러 고쳐 주세요.");

    const fs::path whole = dir / "03_masks_full_build";
    if (fs::exists(whole)) history::Discard(whole);
    fs::create_directories(whole / "photo");
    std::for_each(std::execution::par, ids.begin(), ids.end(), [&](size_t i) {
        Eye& e = eyes[i];
        // 겉껍질의 뒤쪽 깊이. 칸 사이가 비지 않게 반으로 줄인 그림에 찍고 조금 넓힌다
        cv::Mat back = cv::Mat::zeros((e.mask.rows + 1) / 2, (e.mask.cols + 1) / 2, CV_32F);
        for (const auto& p : shell.points) {
            const Vector3d c = e.turn * p.cast<double>() + e.shift;
            const int x = static_cast<int>((c.x() / c.z() * e.fx + e.cx) * e.scale / 2), y = static_cast<int>((c.y() / c.z() * e.fy + e.cy) * e.scale / 2);
            if (c.z() > 0 && x >= 0 && y >= 0 && x < back.cols && y < back.rows) back.at<float>(y, x) = std::max(back.at<float>(y, x), static_cast<float>(c.z()));
        }
        cv::dilate(back, back, cv::getStructuringElement(cv::MORPH_RECT, {5, 5}));
        cv::resize(back, back, e.mask.size(), 0, 0, cv::INTER_NEAREST);
        const cv::Mat hidden = (e.mask == 0) & (back > 0) & (e.depth < 0.99 * back);  // 물체보다 앞에 다른 것이 있다
        cv::Mat wide;
        cv::dilate(e.mask, wide, cv::getStructuringElement(cv::MORPH_ELLIPSE, {7, 7}));
        e.empty = (wide == 0) & (hidden == 0);
        const cv::Mat mask = ReadPicture(dir / "03_masks" / (Utf8ToWide(e.name) + L".png"), cv::IMREAD_GRAYSCALE);
        cv::Mat big, all(mask.size(), CV_8U, cv::Scalar(kNoObject));
        cv::resize(hidden, big, mask.size(), 0, 0, cv::INTER_NEAREST);
        all.setTo(0, big);
        all.setTo(255, mask > 127);
        WritePicture(whole / (Utf8ToWide(e.name) + L".png"), all);
    });
    progress.ThrowIfCancelled();
    Replace(whole, dir / "03_masks_full");

    // ---------- 3. 물체만 잘라 키운 학습 자료 ----------
    progress.Report("prepare", 0.4, "물체만 잘라 내는 중", true);
    if (fs::exists(ds) && !history::Discard(ds)) throw std::runtime_error("폴더를 지울 수 없음: " + WideToUtf8(ds.wstring()));
    for (const char* sub : {"images", "masks", "depths_da3"}) fs::create_directories(ds / sub / "photo");
    fs::create_directories(ds / "sparse/0");
    size_t total = 0;
    for (const Eye& e : eyes) total += static_cast<size_t>(cv::countNonZero(e.mask) / (e.scale * e.scale));
    const int stride = std::max(1, static_cast<int>(std::sqrt(static_cast<double>(total) / kSeeds)));
    struct Seed {
        Vector3f at;
        std::array<uint8_t, 3> rgb;
    };
    struct Crop {
        cv::Rect box;
        cv::Size size;
        std::vector<Seed> seeds;
    };
    std::vector<Crop> crops(eyes.size());
    std::for_each(std::execution::par, ids.begin(), ids.end(), [&](size_t i) {
        const Eye& e = eyes[i];
        Crop& crop = crops[i];
        const cv::Mat photo = ReadPicture(views / Utf8ToWide(e.name), cv::IMREAD_COLOR);
        const cv::Mat all = ReadPicture(dir / "03_masks_full" / (Utf8ToWide(e.name) + L".png"), cv::IMREAD_GRAYSCALE);
        const cv::Mat inside = all == 255;
        cv::Rect box = cv::boundingRect(inside);
        if (box.area() < 400) return;
        const int pad = static_cast<int>(0.08 * std::max(box.width, box.height)) + 16;
        box = (box + cv::Point(-pad, -pad) + cv::Size(2 * pad, 2 * pad)) & cv::Rect(0, 0, photo.cols, photo.rows);
        const double s = std::min(1.0, static_cast<double>(kCropSide) / std::max(box.width, box.height));
        const cv::Size size(static_cast<int>(std::lround(box.width * s)), static_cast<int>(std::lround(box.height * s)));
        crop.box = box, crop.size = size;
        cv::Mat image, mask, depth;
        cv::resize(photo(box), image, size, 0, 0, cv::INTER_AREA);
        cv::resize(all(box), mask, size, 0, 0, cv::INTER_NEAREST);
        const cv::Mat solid = mask == 255;
        mask.setTo(kEmptyLearn, mask == kNoObject);
        cv::Mat deepAll;
        cv::resize(e.depth, deepAll, photo.size(), 0, 0, cv::INTER_LINEAR);
        cv::resize(deepAll(box), depth, size, 0, 0, cv::INTER_LINEAR);
        cv::Mat core;
        cv::erode(solid, core, cv::getStructuringElement(cv::MORPH_RECT, {5, 5}));  // 깊이는 가장자리에서 배경과 섞인다
        depth.setTo(0, core == 0);
        cv::Mat raw;
        depth.convertTo(raw, CV_16U, 1 / unit);
        WritePicture(ds / "images" / Utf8ToWide(e.name), image, {cv::IMWRITE_JPEG_QUALITY, 97});
        WritePicture(ds / "masks" / (Utf8ToWide(e.name) + L".png"), mask);
        WritePicture(ds / "depths_da3/photo" / (e.id + ".png"), raw);
        cv::erode(inside, core, cv::getStructuringElement(cv::MORPH_RECT, {9, 9}));
        for (int y = stride / 2; y < photo.rows; y += stride)
            for (int x = stride / 2; x < photo.cols; x += stride) {
                const float d = deepAll.at<float>(y, x);
                if (!core.at<uchar>(y, x) || !(d > 0)) continue;
                const Vector3d c((x + 0.5 - e.cx) / e.fx * d, (y + 0.5 - e.cy) / e.fy * d, d);
                const Vector3f p = (e.turn.transpose() * (c - e.shift)).cast<float>();
                if (const Votes v = Ask(eyes, p); v.in < 2 || v.out * 4 > v.in) continue;
                const auto& bgr = photo.at<cv::Vec3b>(y, x);
                crop.seeds.push_back({p, {bgr[2], bgr[1], bgr[0]}});
            }
    });
    progress.ThrowIfCancelled();
    size_t used = 0;
    std::vector<Seed> seeds;
    {
        colmap::Reconstruction rec;
        for (size_t i = 0; i < eyes.size(); ++i) {
            const Eye& e = eyes[i];
            const Crop& c = crops[i];
            if (c.size.empty()) continue;
            const double sx = static_cast<double>(c.size.width) / c.box.width, sy = static_cast<double>(c.size.height) / c.box.height;
            colmap::Camera camera;
            camera.camera_id = static_cast<colmap::camera_t>(++used);
            camera.model_id = colmap::CameraModelId::kPinhole;
            camera.width = c.size.width, camera.height = c.size.height;
            camera.params = {e.fx * sx, e.fy * sy, (e.cx - c.box.x) * sx, (e.cy - c.box.y) * sy};
            rec.AddCameraWithTrivialRig(camera);
            colmap::Image image;
            image.SetImageId(static_cast<colmap::image_t>(used));
            image.SetCameraId(camera.camera_id);
            image.SetName(e.name);
            rec.AddImageWithTrivialFrame(image, colmap::Rigid3d(Eigen::Quaterniond(e.turn), e.shift));
            seeds.insert(seeds.end(), c.seeds.begin(), c.seeds.end());
        }
        if (used < 3 || seeds.size() < 1000) throw std::runtime_error("물체가 나온 사진이 모자랍니다. 물체를 더 크게, 여러 쪽에서 찍어 주세요.");
        for (size_t k = 0; k < seeds.size(); k += std::max<size_t>(1, seeds.size() / 4000))
            rec.AddPoint3D(seeds[k].at.cast<double>(), colmap::Track(), Eigen::Vector3ub(seeds[k].rgb[0], seeds[k].rgb[1], seeds[k].rgb[2]));
        rec.Write(ds / "sparse/0");
        const auto head = std::format("ply\nformat binary_little_endian 1.0\nelement vertex {}\nproperty float x\nproperty float y\nproperty float z\n"
                                      "property uchar red\nproperty uchar green\nproperty uchar blue\nend_header\n", seeds.size());
        std::ofstream out(ds / "seed.ply", std::ios::binary);
        out << head;
        for (const Seed& s : seeds) out.write(reinterpret_cast<const char*>(s.at.data()), 12).write(reinterpret_cast<const char*>(s.rgb.data()), 3);
        out.close();
        if (!out) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요.");
    }
    const auto t2 = Clock::now();
    spirula::Normals(tools.spirulaExe, ds, tools.ai.mogeModel, used, progress);
    const auto t3 = Clock::now();

    // ---------- 4. 학습과 메시 ----------
    // 다 되면 앞의 것(runs/object)과 바꾼다. 도중에 멈추면 앞의 것이 그대로 남는다
    const struct Sweep {
        fs::path dir;
        ~Sweep() { history::Discard(dir); }
    } making{work / "runs_new"};
    if (fs::exists(making.dir) && !history::Discard(making.dir)) throw std::runtime_error("폴더를 지울 수 없음: " + WideToUtf8(making.dir.wstring()));
    fs::create_directories(making.dir);
    const fs::path run = making.dir / "object";
    const std::wstring args = L"meshing --lang en --data " + Quote(ds) + L" --scene-center none --cache-images cpu --output-dir-prefix " + Quote(making.dir) +
        L" --output-dir-name object --mask-mode segment_and_ignore --depth-dir depths_da3 --normal-supervision-weight 0.05 --depth-supervision-weight 0.3 --seed-pointcloud " +
        Quote(ds / "seed.ply") + std::format(L" --depth-unit-scale-factor {} --cap-max {} --num-iterations {}", unit, kSplats, kSteps);
    spirula::Train(tools.spirulaExe, args, work, progress);
    const auto t4 = Clock::now();
    spirula::Mesh(tools.spirulaExe, run, work, progress);
    progress.Report("clean", 0, "떠 있는 조각 떼는 중", true);
    auto mesh = colmap::ReadPlyMesh(run / "mesh.ply").mesh;
    const size_t dropped = CleanMesh(mesh, eyes, progress);
    progress.Report("clean", 0.5, "못 본 안쪽 메우는 중", true);
    const FillStats filled = FillHoles(mesh, [&](const std::vector<Vector3f>& at) {
        const auto floating = std::ranges::count_if(at, [&](const Vector3f& p) { return Floating(See(eyes, p.cast<double>())); });
        return 10 * floating < static_cast<std::ptrdiff_t>(at.size());
    });
    if (mesh.faces.size() < 100) throw std::runtime_error("물체의 메시를 만들지 못했습니다. 사진을 더 찍어 넣어 주세요.");
    const auto t5 = Clock::now();

    // ---------- 5. 사진에 맞춰 다듬기 ----------
    Json refined;
    try {
        refined = Refine(project, tools, run, mesh, progress);
        KeepBig(mesh, std::vector<uint8_t>(mesh.faces.size(), 0));
    } catch (const CancelledError&) {
        throw;
    } catch (const std::exception& e) {
        Log::Warn(std::string("[물체] 사진에 맞춰 다듬지 못해 학습한 모양을 그대로 씀: ") + e.what());
        history::Discard(run / "photos");
    }
    spirula::WriteMesh(run / "mesh.ply", mesh);
    spirula::WriteView(run / "mesh_view.bin", mesh);
    const Json summary{{"mode", "object"}, {"sfm", sfm}, {"faces", mesh.faces.size()}, {"vertices", mesh.vertices.size()}, {"dropped", dropped},
                       {"filled", filled.holes}, {"open", filled.open}, {"refined", refined},
                       {"photos", used}, {"seeds", seeds.size()}, {"updated", NowMs()},
                       {"seconds", {{"depth", std::chrono::duration<double>(t1 - t0).count()}, {"prepare", std::chrono::duration<double>(t2 - t1).count()},
                                    {"normals", std::chrono::duration<double>(t3 - t2).count()}, {"train", std::chrono::duration<double>(t4 - t3).count()}, {"refine", Since(t5)}, {"all", Since(t0)}}}};
    fs::create_directories(work / "runs");
    Replace(run, work / "runs/object");
    spirula::Record(work, "object", summary);
    Log::Info(std::format("[물체] 메시 {}면 (떼어 낸 면 {}, 메운 구멍 {}곳, 둔 구멍 {}곳), 배운 사진 {}장, 시작 점 {}개, {}", mesh.faces.size(), dropped, filled.holes, filled.open, used, seeds.size(), FormatSeconds(Since(t0))));
    return summary;
}

}  // namespace scan360::objects
