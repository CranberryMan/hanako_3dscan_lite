// 물체 모드: 찍은 자리 찾기 (설명은 Objects.h)
//   ALIKED + LightGlue로 사진을 잇고(LearnedMatch.h) COLMAP의 증분 매퍼로 자리를 구한 뒤, 물체 가운데와 위쪽을 찾아 좌표를 맞춘다.

#include "ColmapUtil.h"
#include "LearnedMatch.h"
#include "ObjectParts.h"
#include "PhotoFile.h"
#include "StageHistory.h"
#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <colmap/controllers/incremental_pipeline.h>
#include <colmap/estimators/two_view_geometry.h>
#include <colmap/geometry/sim3.h>
#include <colmap/scene/database.h>
#include <colmap/scene/database_cache.h>
#include <colmap/scene/reconstruction.h>
#include <colmap/scene/reconstruction_manager.h>

#include <Eigen/Dense>
#include <Eigen/Eigenvalues>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <execution>
#include <format>
#include <mutex>
#include <numbers>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <thread>

namespace scan360::objects {

using namespace colmap_util;
using Eigen::Matrix3d;
using Eigen::Vector3d;

namespace {

constexpr int kViewSide = 4096;      // 텍스처에 쓸 사진의 긴 변
constexpr int kAllPairs = 40;        // 사진이 이보다 많으면 가볍게 먼저 견줘 보고 이어질 만한 짝만 자세히 잇는다
constexpr int kPartners = 14;        // 그때 사진마다 자세히 이을 짝의 수
constexpr double kDegree = std::numbers::pi / 180;

using Clock = std::chrono::steady_clock;
double Since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

struct Link {
    int a = 0, b = 0;
    colmap::FeatureMatches matches;
    colmap::TwoViewGeometry geometry;
};

std::vector<std::pair<int, int>> ChoosePairs(LearnedMatcher& matcher, const std::vector<LearnedFeatures>& all, Progress& progress) {
    const int n = static_cast<int>(all.size());
    std::set<std::pair<int, int>> pairs;
    if (n <= kAllPairs) {
        for (int a = 0; a < n; ++a)
            for (int b = a + 1; b < n; ++b) pairs.emplace(a, b);
        return {pairs.begin(), pairs.end()};
    }
    std::vector<LearnedFeatures> few;
    for (const auto& f : all) few.push_back(f.Strongest(512));
    std::vector<std::vector<std::pair<size_t, int>>> friends(n);
    const int total = n * (n - 1) / 2;
    int done = 0;
    for (int a = 0; a < n; ++a)
        for (int b = a + 1; b < n; ++b) {
            progress.ThrowIfCancelled();
            const size_t found = matcher.Match(few[a], few[b]).size();
            friends[a].emplace_back(found, b);
            friends[b].emplace_back(found, a);
            progress.Report("match", 0.4 * ++done / total, std::format("이어질 만한 사진 찾는 중 {}/{}", done, total));
        }
    for (int a = 0; a < n; ++a) {
        std::sort(friends[a].rbegin(), friends[a].rend());
        for (size_t k = 0; k < std::min<size_t>(kPartners, friends[a].size()); ++k)
            pairs.insert(std::minmax(a, friends[a][k].second));
        for (int step = 1; step <= 3; ++step)  // 잇달아 찍은 사진
            if (a + step < n) pairs.emplace(a, a + step);
    }
    return {pairs.begin(), pairs.end()};
}

// 사진의 가로축은 땅과 나란하다(폰을 옆으로 기울이지 않는 한). 모든 가로축과 직각인 방향이 위쪽이다.
// 위에서 내려다본 사진이 많거나 한쪽에서만 찍었어도 치우치지 않는다
Vector3d FindUp(const std::vector<Matrix3d>& turns) {
    std::vector<double> weight(turns.size(), 1);
    Vector3d mean = Vector3d::Zero(), up;
    for (const auto& R : turns) mean -= R.row(1).transpose();
    for (int round = 0; round < 20; ++round) {
        Matrix3d A = Matrix3d::Zero();
        for (size_t i = 0; i < turns.size(); ++i) A += weight[i] * turns[i].row(0).transpose() * turns[i].row(0);
        const Eigen::SelfAdjointEigenSolver<Matrix3d> solver(A);
        up = solver.eigenvectors().col(0);
        if (solver.eigenvalues()[1] < 0.02 * solver.eigenvalues()[2]) {  // 모두 같은 쪽에서 찍어 가로축이 한 방향뿐이다
            const Vector3d side = solver.eigenvectors().col(2);
            up = (mean - mean.dot(side) * side).normalized();
            break;
        }
        for (size_t i = 0; i < turns.size(); ++i) weight[i] = 1 / std::max(0.02, std::abs(turns[i].row(0).dot(up)));  // 기울여 찍은 사진은 덜 믿는다
    }
    return up.dot(mean) < 0 ? Vector3d(-up) : up;
}

struct Plane {
    Vector3d normal;
    double height = 0;  // 가운데에서 이 평면까지 (normal 방향, 보통 음수)
    size_t points = 0;
};
// 물체를 올려 둔 면(책상, 바닥). 위쪽과 12도 안쪽인 평면 가운데 점이 가장 많이 놓인 것. 뚜렷하지 않으면 없음
std::optional<Plane> FindTable(const std::vector<Vector3d>& points, const Vector3d& middle, const Vector3d& up, double distance) {
    std::vector<Vector3d> near;
    for (const auto& p : points) {
        const Vector3d d = p - middle;
        const double h = d.dot(up);
        if (h < 0.05 * distance && h > -0.8 * distance && (d - h * up).norm() < 0.8 * distance) near.push_back(p);
    }
    if (near.size() < 60) return {};
    std::mt19937 random(1);
    std::uniform_int_distribution<size_t> any(0, near.size() - 1);
    const double thick = 0.008 * distance;
    Plane best;
    for (int round = 0; round < 3000; ++round) {
        const Vector3d &a = near[any(random)], &b = near[any(random)], &c = near[any(random)];
        Vector3d n = (b - a).cross(c - a);
        if (n.norm() < 1e-9) continue;
        n.normalize();
        if (n.dot(up) < 0) n = -n;
        if (n.dot(up) < std::cos(12 * kDegree)) continue;
        const size_t on = std::ranges::count_if(near, [&](const Vector3d& p) { return std::abs((p - a).dot(n)) < thick; });
        if (on > best.points) best = {n, (a - middle).dot(n), on};
    }
    if (best.points < std::max<size_t>(60, near.size() / 10)) return {};
    Vector3d mean = Vector3d::Zero();
    std::vector<Vector3d> on;
    for (const auto& p : near)
        if (std::abs((p - middle).dot(best.normal) - best.height) < thick) on.push_back(p), mean += p;
    mean /= static_cast<double>(on.size());
    Matrix3d spread = Matrix3d::Zero();
    for (const auto& p : on) spread += (p - mean) * (p - mean).transpose();
    Vector3d n = Eigen::SelfAdjointEigenSolver<Matrix3d>(spread).eigenvectors().col(0);
    if (n.dot(up) < 0) n = -n;
    if (n.dot(up) < std::cos(8 * kDegree)) return {};  // 기울어진 것(펼친 책, 상자 뚜껑)
    return Plane{n, (mean - middle).dot(n), on.size()};
}

}  // namespace

Json Align(const Project& project, const std::vector<Shot>& shots, const ObjectTools& tools, Progress& progress) {
    const auto t0 = Clock::now();
    const fs::path dir = project.Dir(), build = dir / "04_sfm_build", views = dir / "02_views_build";
    for (const auto& old : {build, views})
        if (fs::exists(old) && !history::Discard(old)) throw std::runtime_error("폴더를 지울 수 없음: " + WideToUtf8(old.wstring()));
    fs::create_directories(build / "sparse/0");
    fs::create_directories(views / "photo");
    InitGlogOnce();

    // ---------- 1. 특징점 ----------
    const int n = static_cast<int>(shots.size());
    progress.Report("features", 0, "사진 살펴볼 준비", true);
    LearnedMatcher matcher({tools.aliked, tools.lightglue});
    std::vector<LearnedFeatures> features(n);
    for (int i = 0; i < n; ++i) {
        progress.ThrowIfCancelled();
        progress.Report("features", static_cast<double>(i) / n, std::format("사진 살펴보는 중 {}/{}", i + 1, n), true);
        features[i] = matcher.Extract(ReadPicture(shots[i].small, cv::IMREAD_COLOR));
    }

    // ---------- 2. 짝짓기 ----------
    const auto pairs = ChoosePairs(matcher, features, progress);
    std::vector<Link> links(pairs.size());
    const double from = n <= kAllPairs ? 0 : 0.4;
    for (size_t k = 0; k < pairs.size(); ++k) {
        progress.ThrowIfCancelled();
        progress.Report("match", from + (0.95 - from) * k / pairs.size(), std::format("사진 잇는 중 {}/{}", k + 1, pairs.size()));
        links[k].a = pairs[k].first, links[k].b = pairs[k].second;
        for (const auto& [i, j] : matcher.Match(features[links[k].a], features[links[k].b]))
            links[k].matches.emplace_back(static_cast<colmap::point2D_t>(i), static_cast<colmap::point2D_t>(j));
    }

    // 같은 카메라로 같은 배율, 같은 크기로 찍은 사진은 렌즈 값을 함께 구한다
    std::map<std::string, colmap::Camera> cameras;
    std::vector<colmap::Camera*> lens(n);
    std::vector<std::vector<Eigen::Vector2d>> xy(n);
    for (int i = 0; i < n; ++i) {
        const int w = features[i].width, h = features[i].height;
        auto& camera = cameras[std::format("{}|{}x{}|{:.1f}", shots[i].camera, w, h, shots[i].focal35)];
        if (camera.params.empty()) {
            const double focal = shots[i].focal35 > 0 ? shots[i].focal35 / 43.27 * std::hypot(w, h) : 1.2 * std::max(w, h);
            camera = colmap::Camera::CreateFromModelId(colmap::kInvalidCameraId, colmap::CameraModelId::kSimpleRadial, focal, w, h);
            camera.has_prior_focal_length = shots[i].focal35 > 0;
        }
        lens[i] = &camera;
        for (const auto& p : features[i].xy) xy[i].emplace_back(p.x, p.y);
    }
    progress.Report("match", 0.95, "이은 것 검산하는 중", true);
    std::for_each(std::execution::par, links.begin(), links.end(), [&](Link& link) {
        if (link.matches.size() < 15 || progress.Cancelled()) return;
        link.geometry = colmap::EstimateTwoViewGeometry(*lens[link.a], xy[link.a], *lens[link.b], xy[link.b], link.matches, colmap::TwoViewGeometryOptions());
    });
    progress.ThrowIfCancelled();

    // ---------- 3. 데이터베이스와 매퍼 ----------
    const fs::path dbPath = build / "database.db";
    std::vector<colmap::image_t> ids(n);
    {
        const auto db = colmap::Database::Open(dbPath);
        std::map<colmap::camera_t, colmap::rig_t> rigs;
        for (auto& [key, camera] : cameras) {
            camera.camera_id = db->WriteCamera(camera);
            colmap::Rig rig;
            rig.AddRefSensor(camera.SensorId());
            rigs[camera.camera_id] = db->WriteRig(rig);
        }
        for (int i = 0; i < n; ++i) {
            colmap::Image image;
            image.SetName(shots[i].Name());
            image.SetCameraId(lens[i]->camera_id);
            image.SetImageId(ids[i] = db->WriteImage(image));
            colmap::Frame frame;
            frame.SetRigId(rigs.at(lens[i]->camera_id));
            frame.AddDataId(image.DataId());
            db->WriteFrame(frame);
            colmap::FeatureKeypoints points;
            for (const auto& p : features[i].xy) points.emplace_back(p.x, p.y);
            db->WriteKeypoints(ids[i], points);
        }
        for (const Link& link : links) {
            if (link.geometry.inlier_matches.empty()) continue;
            db->WriteMatches(ids[link.a], ids[link.b], link.matches);
            db->WriteTwoViewGeometry(ids[link.a], ids[link.b], link.geometry);
        }
    }
    const double matched = Since(t0);

    auto options = std::make_shared<colmap::IncrementalPipelineOptions>();
    options->min_model_size = 3;
    options->extract_colors = false;
    options->random_seed = 1;
    colmap::DatabaseCache::Options cacheOptions;
    cacheOptions.min_num_matches = options->min_num_matches;
    auto manager = std::make_shared<colmap::ReconstructionManager>();
    {
        ColmapLogSink sink;
        SinkScope scope(sink);
        colmap::IncrementalPipeline mapper(options, colmap::DatabaseCache::Create(*colmap::Database::Open(dbPath), cacheOptions), manager);
        int placed = 0;
        const auto onPhoto = [&] {
            ++placed;
            progress.Report("map", std::min(1.0, static_cast<double>(placed) / n), std::format("찍은 자리 계산 중 {}/{}", std::min(placed, n), n));
        };
        progress.Report("map", 0, "찍은 자리 계산 중", true);
        mapper.SetCheckIfStoppedFunc([&] { return progress.Cancelled(); });
        mapper.AddCallback(colmap::IncrementalPipeline::INITIAL_IMAGE_PAIR_REG_CALLBACK, onPhoto);
        mapper.AddCallback(colmap::IncrementalPipeline::NEXT_IMAGE_REG_CALLBACK, onPhoto);
        mapper.Run();
    }
    progress.ThrowIfCancelled();
    std::shared_ptr<colmap::Reconstruction> rec;
    Json groups = Json::array();
    for (size_t i = 0; i < manager->Size(); ++i) {
        const auto model = manager->Get(i);
        groups.push_back(model->NumRegImages());
        if (!rec || model->NumRegImages() > rec->NumRegImages()) rec = model;
    }
    if (!rec || rec->NumRegImages() < 3)
        throw std::runtime_error("사진을 서로 잇지 못했습니다. 물체 둘레를 조금씩 돌면서, 옆 사진과 절반 넘게 겹치도록 20장 넘게 찍어 주세요.");

    // ---------- 4. 좌표 맞추기 ----------
    std::vector<Matrix3d> turns;
    std::vector<Vector3d> centers;
    std::vector<std::string> names;
    for (const auto& [id, image] : rec->Images()) {
        if (!image.HasPose()) continue;
        turns.push_back(image.CamFromWorld().rotation().toRotationMatrix());
        centers.push_back(image.ProjectionCenter());
        names.push_back(image.Name());
    }
    // 모든 카메라의 시선이 모이는 점 = 물체의 가운데
    Matrix3d A = Matrix3d::Zero();
    Vector3d b = Vector3d::Zero();
    for (size_t i = 0; i < turns.size(); ++i) {
        const Vector3d d = turns[i].row(2).transpose();
        const Matrix3d M = Matrix3d::Identity() - d * d.transpose();
        A += M, b += M * centers[i];
    }
    const Vector3d middle = A.ldlt().solve(b);
    std::vector<double> reach;
    for (const auto& c : centers) reach.push_back((c - middle).norm());
    std::nth_element(reach.begin(), reach.begin() + reach.size() / 2, reach.end());
    const double distance = reach[reach.size() / 2];
    if (!middle.allFinite() || !(distance > 0)) throw std::runtime_error("물체의 가운데를 찾지 못했습니다. 물체를 사진 가운데에 두고 둘레를 돌며 찍어 주세요.");

    Vector3d up = FindUp(turns);
    std::vector<Vector3d> points;
    for (const auto& [id, point] : rec->Points3D()) points.push_back(point.xyz);
    const auto table = FindTable(points, middle, up, distance);
    if (table) up = table->normal;
    Vector3d front = Vector3d::Zero();  // 첫 사진을 찍은 쪽
    const size_t first = std::ranges::min_element(names) - names.begin();
    for (const size_t i : {first, size_t{0}}) {
        front = centers[i] - middle;
        front -= front.dot(up) * up;
        if (front.norm() > 0.05 * distance) break;
    }
    if (front.norm() < 1e-6) front = up.unitOrthogonal();
    front.normalize();
    Matrix3d turn;  // 새 좌표의 X, Y, Z축: 앞이 -Y, 위가 +Z
    turn.row(1) = -front.transpose();
    turn.row(2) = up.transpose();
    turn.row(0) = turn.row(1).cross(turn.row(2));
    rec->Transform(colmap::Sim3d(1 / distance, Eigen::Quaterniond(turn), -(turn * middle) / distance));

    // ---------- 5. 왜곡을 편 사진 ----------
    std::map<std::string, const Shot*> byName;
    for (const auto& shot : shots) byName[shot.Name()] = &shot;
    struct Lens {
        cv::Size size;
        double fx = 0, fy = 0, cx = 0, cy = 0;
        cv::Mat mapX, mapY;
    };
    std::map<colmap::camera_t, Lens> flat;
    std::mutex mutex;
    std::vector<colmap::image_t> order;
    for (const auto& [id, image] : rec->Images())
        if (image.HasPose()) order.push_back(id);
    std::sort(order.begin(), order.end(), [&](auto x, auto y) { return rec->Image(x).Name() < rec->Image(y).Name(); });
    std::atomic<size_t> next{0}, done{0};
    std::string error;
    const auto work = [&] {
        try {
            for (size_t k; (k = next++) < order.size();) {
                if (progress.Cancelled()) return;
                const auto& image = rec->Image(order[k]);
                const auto& camera = rec->Camera(image.CameraId());
                const auto photo = LoadPhoto(byName.at(image.Name())->original);
                const double s = std::min(1.0, static_cast<double>(kViewSide) / std::max(photo.bgr.cols, photo.bgr.rows));
                const cv::Size size(static_cast<int>(std::lround(photo.bgr.cols * s)), static_cast<int>(std::lround(photo.bgr.rows * s)));
                Lens* use;
                {
                    std::lock_guard lock(mutex);
                    use = &flat[image.CameraId()];
                    if (use->mapX.empty()) {
                        // 카메라 값은 줄인 그림의 것이다. OpenCV는 첫 픽셀의 한가운데가 0, COLMAP은 0.5
                        const double sx = static_cast<double>(size.width) / camera.width, sy = static_cast<double>(size.height) / camera.height;
                        *use = {size, camera.params[0] * sx, camera.params[0] * sy, camera.params[1] * sx, camera.params[2] * sy};
                        use->mapX.create(size, CV_32F), use->mapY.create(size, CV_32F);
                        for (int v = 0; v < size.height; ++v)
                            for (int u = 0; u < size.width; ++u) {
                                const double x = (u + 0.5 - use->cx) / use->fx, y = (v + 0.5 - use->cy) / use->fy, bend = 1 + camera.params[3] * (x * x + y * y);
                                use->mapX.at<float>(v, u) = static_cast<float>(x * bend * use->fx + use->cx - 0.5);
                                use->mapY.at<float>(v, u) = static_cast<float>(y * bend * use->fy + use->cy - 0.5);
                            }
                    }
                }
                if (use->size != size) throw std::runtime_error("사진의 크기가 다름: " + image.Name());
                cv::Mat sized = photo.bgr, out;
                if (s < 1) cv::resize(photo.bgr, sized, size, 0, 0, cv::INTER_AREA);
                cv::remap(sized, out, use->mapX, use->mapY, cv::INTER_CUBIC, cv::BORDER_REPLICATE);
                WritePicture(views / Utf8ToWide(image.Name()), out, {cv::IMWRITE_JPEG_QUALITY, 96});
                const size_t d = ++done;
                std::lock_guard lock(mutex);
                progress.Report("views", static_cast<double>(d) / order.size(), std::format("사진의 휜 곳 펴는 중 {}/{}", d, order.size()));
            }
        } catch (const std::exception& e) {
            std::lock_guard lock(mutex);
            if (error.empty()) error = e.what();
            next = order.size();
        }
    };
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) threads.emplace_back(work);
        for (auto& t : threads) t.join();
    }
    progress.ThrowIfCancelled();
    if (!error.empty()) throw std::runtime_error(error);

    // 카메라 모델도 편 사진의 것으로
    std::vector<double> errors;
    for (const auto& [id, point] : rec->Points3D()) errors.push_back(point.error);
    for (const auto id : order) {
        auto& image = rec->Image(id);
        const auto& camera = rec->Camera(image.CameraId());
        const Lens& to = flat.at(image.CameraId());
        for (colmap::point2D_t k = 0; k < image.NumPoints2D(); ++k) {
            auto& at = image.Point2D(k).xy;
            if (const auto ray = camera.CamFromImg(at)) at = {ray->x() * to.fx + to.cx, ray->y() * to.fy + to.cy};
        }
    }
    double focal = 0;
    for (auto& [id, to] : flat) {
        auto& camera = rec->Camera(id);
        focal = camera.params[0] / std::hypot(camera.width, camera.height) * 43.27;
        camera.model_id = colmap::CameraModelId::kPinhole;
        camera.width = to.size.width, camera.height = to.size.height;
        camera.params = {to.fx, to.fy, to.cx, to.cy};
    }
    rec->ExtractColorsForAllImages(views);
    rec->Write(build / "sparse/0");

    // ---------- 6. 요약 ----------
    Json summary{{"photos", Json::array()}, {"missing", Json::array()}, {"groups", groups}, {"points", rec->NumPoints3D()}, {"focal35", focal}};
    summary["error"] = rec->ComputeMeanReprojectionError();
    summary["table"] = table ? Json((table->height) / distance) : Json();
    std::set<std::string> used;
    std::vector<double> around;
    for (const auto id : order) {
        const auto& image = rec->Image(id);
        const Vector3d c = image.ProjectionCenter();
        const auto& shot = *byName.at(image.Name());
        used.insert(shot.id);
        around.push_back(std::atan2(c.x(), -c.y()) / kDegree);  // 0 = 앞(첫 사진 쪽), 위에서 보아 반시계
        summary["photos"].push_back({{"id", shot.id}, {"around", around.back()}, {"above", std::asin(std::clamp(c.z() / c.norm(), -1.0, 1.0)) / kDegree},
                                     {"distance", c.norm()}, {"points", image.NumPoints3D()}});
    }
    for (const auto& shot : shots)
        if (!used.contains(shot.id)) summary["missing"].push_back(shot.id);
    // 둘레에서 사진이 가장 오래 비는 곳
    std::sort(around.begin(), around.end());
    double gap = 0, at = 0;
    for (size_t i = 0; i < around.size(); ++i) {
        const double to = i + 1 < around.size() ? around[i + 1] : around[0] + 360;
        if (to - around[i] > gap) gap = to - around[i], at = around[i];
    }
    summary["gap"] = {{"from", at}, {"size", gap}};
    summary["seconds"] = {{"match", matched}, {"all", Since(t0)}};
    Replace(views, dir / "02_views");
    Replace(build, dir / "04_sfm");
    Log::Info(std::format("[물체] 사진 {}장 가운데 {}장의 자리를 찾음 (점 {}개, 오차 {:.2f}px, 초점 {:.0f}mm, 가장 넓게 빈 곳 {:.0f}도, 놓인 면 {}), {}", n, order.size(),
                          rec->NumPoints3D(), summary["error"].get<double>(), focal, gap, table ? "찾음" : "못 찾음", FormatSeconds(Since(t0))));
    return summary;
}

}  // namespace scan360::objects
