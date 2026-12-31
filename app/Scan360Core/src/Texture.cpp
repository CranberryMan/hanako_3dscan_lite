// 텍스처: 메시 줄이기 → 사진·마스크 읽기 → 입히기(tex/texture_fork) → PLY·OBJ·PNG 저장 (설명은 Texture.h)

#include "scan360/Texture.h"

#include "AdaptiveMesh.h"
#include "ColmapUtil.h"
#include "MeshEdit.h"
#include "ObjectParts.h"
#include "StageHistory.h"
#include "scan360/Log.h"
#include "scan360/StringUtil.h"
#include "tex/CloseGaps.h"
#include "tex/MaskViews.h"
#include "tex/texture_fork.h"

#include <colmap/scene/reconstruction.h>
#include <colmap/util/ply.h>
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace scan360 {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using namespace colmap_util;

namespace {

using Clock = std::chrono::steady_clock;
double Secs(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

void WriteBytes(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    f.close();
    if (!f) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요: " + WideToUtf8(p.wstring()));
}

// OBJ: 면 모서리마다 vt 하나 (UV가 면마다 따로라서)
void WriteObj(const fs::path& dir, const colmap::PlyMesh& mesh, const std::vector<float>& uvs) {
    std::ofstream m(dir / "mesh.mtl");
    m << "newmtl scan\nKa 1 1 1\nKd 1 1 1\nKs 0 0 0\nillum 1\nmap_Kd texture.png\n\n";
    m.close();
    if (!m) throw std::runtime_error("mesh.mtl 저장 실패");
    std::string s;
    s.reserve(mesh.vertices.size() * 40 + mesh.faces.size() * 120);
    s += "mtllib mesh.mtl\n";
    for (const auto& v : mesh.vertices) s += std::format("v {:.6f} {:.6f} {:.6f}\n", v.x, v.y, v.z);
    for (size_t i = 0; i < uvs.size(); i += 2) s += std::format("vt {:.9f} {:.9f}\n", uvs[i], uvs[i + 1]);
    s += "usemtl scan\n";
    for (size_t f = 0; f < mesh.faces.size(); ++f) {
        const auto& F = mesh.faces[f];
        s += std::format("f {}/{} {}/{} {}/{}\n", F.vertex_idx1 + 1, f * 3 + 1, F.vertex_idx2 + 1, f * 3 + 2, F.vertex_idx3 + 1, f * 3 + 3);
    }
    std::ofstream o(dir / "mesh.obj", std::ios::binary);
    o.write(s.data(), static_cast<std::streamsize>(s.size()));
    o.close();
    if (!o) throw std::runtime_error("mesh.obj를 쓸 수 없음");
}

// 앱의 3D 화면: uint32 면 수, 면 모서리마다 float x,y,z,u,v + uint32 표시(1 뒤집음, 2 이웃 따라, 4 정점 색)
void WriteView(const fs::path& file, const colmap::PlyMesh& mesh, const tex::TexResult& r) {
    const uint32_t nf = static_cast<uint32_t>(mesh.faces.size());
    std::vector<uint8_t> b(4 + static_cast<size_t>(nf) * 3 * 24);
    std::memcpy(b.data(), &nf, 4);
    uint8_t* p = b.data() + 4;
    for (size_t f = 0; f < nf; ++f) {
        const auto& F = mesh.faces[f];
        const uint32_t flag = (r.faceFlip[f] ? 1u : 0u) | (r.faceFilled[f] ? 2u : 0u) | (r.faceView[f] < 0 ? 4u : 0u);
        const size_t vi[3] = {F.vertex_idx1, F.vertex_idx2, F.vertex_idx3};
        for (int k = 0; k < 3; ++k) {
            const auto& v = mesh.vertices[vi[k]];
            const float c[5] = {v.x, v.y, v.z, r.faceUvs[f * 6 + k * 2], r.faceUvs[f * 6 + k * 2 + 1]};
            std::memcpy(p, c, 20);
            std::memcpy(p + 20, &flag, 4);
            p += 24;
        }
    }
    WriteBytes(file, b);
}

// 카메라 모델의 사진마다 자리와 파일 이름. 그림은 LoadPictures가 채운다
std::vector<tex::TexView> MakeViews(const colmap::Reconstruction& rec, const fs::path& pictures, const TextureOptions& opt) {
    std::vector<tex::TexView> views;
    for (const auto& [id, image] : rec.Images()) {
        if (!image.HasPose()) continue;
        const auto& cam = rec.Camera(image.CameraId());
        if (cam.model_id != colmap::CameraModelId::kPinhole && cam.model_id != colmap::CameraModelId::kSimplePinhole)
            throw std::runtime_error("텍스처는 핀홀 카메라만 지원함 (" + image.Name() + ")");
        const auto& fi = cam.FocalLengthIdxs();
        const auto& pi = cam.PrincipalPointIdxs();
        Eigen::Matrix3f K = Eigen::Matrix3f::Identity();
        K(0, 0) = static_cast<float>(cam.params[fi[0]]);
        K(1, 1) = static_cast<float>(cam.params[fi.size() > 1 ? fi[1] : fi[0]]);
        K(0, 2) = static_cast<float>(cam.params[pi[0]]);
        K(1, 2) = static_cast<float>(cam.params[pi[1]]);
        const colmap::Rigid3d cfw = image.CamFromWorld();
        Eigen::Matrix<float, 3, 4> Rt;
        Rt.leftCols<3>() = cfw.rotation().toRotationMatrix().cast<float>();
        Rt.col(3) = cfw.translation().cast<float>();
        tex::TexView v;
        v.name = image.Name();
        v.P = K * Rt;
        v.center = image.ProjectionCenter().cast<float>();
        v.width = static_cast<int>(cam.width);
        v.height = static_cast<int>(cam.height);
        v.imagePath = pictures / Utf8ToWide(image.Name());
        if (const auto it = opt.weights.find(v.name); it != opt.weights.end()) v.weight = it->second;
        views.push_back(std::move(v));
    }
    std::sort(views.begin(), views.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    if (views.empty()) throw std::runtime_error("등록된 이미지가 없음");
    return views;
}

// 메시를 다듬으며 다시 맞춘 자리와 서로 밝기를 맞춘 사진을 쓴다
void UseShots(std::vector<tex::TexView>& views, const fs::path& file) {
    std::ifstream in(file);
    for (const Json& shot : Json::parse(in)) {
        const auto view = std::ranges::find(views, shot.at("name").get<std::string>(), &tex::TexView::name);
        if (view == views.end()) continue;
        const auto turn = shot.at("R").get<std::array<double, 9>>();
        const auto shift = shot.at("t").get<std::array<double, 3>>();
        const auto middle = shot.at("c").get<std::array<double, 2>>();
        Eigen::Matrix3d K = Eigen::Matrix3d::Identity();
        K(0, 0) = K(1, 1) = shot.at("f").get<double>();
        K(0, 2) = middle[0], K(1, 2) = middle[1];
        Eigen::Matrix<double, 3, 4> Rt;
        Rt << Eigen::Map<const Eigen::Matrix<double, 3, 3, Eigen::RowMajor>>(turn.data()), Eigen::Map<const Eigen::Vector3d>(shift.data());
        view->P = (K * Rt).cast<float>();
        view->center = (-Rt.leftCols<3>().transpose() * Rt.col(3)).cast<float>();
        view->weight *= shot.at("weight").get<float>();
        view->imagePath = file.parent_path() / "photos" / Utf8ToWide(view->name);
    }
}

// 색을 견줄 줄인 사진과 마스크. 물체만 남긴 마스크(03_masks)를 앞세우고, 넉넉히 넓힌 마스크(03_masks_full) 안에서만 색을 가져온다
void LoadPictures(std::vector<tex::TexView>& views, const fs::path& dir, Progress& progress) {
    std::atomic<int> next{0}, done{0}, masks{0};
    std::mutex mu;
    std::string err;
    const auto load = [&] {
        for (int i; (i = next++) < static_cast<int>(views.size());) {
            if (progress.Cancelled()) return;
            auto& v = views[i];
            const cv::Mat img = tex::ReadImage(v.imagePath, cv::IMREAD_COLOR);
            if (img.empty()) throw std::runtime_error("사진을 읽을 수 없음: " + v.name);
            cv::resize(img, v.small, cv::Size(), 0.25, 0.25, cv::INTER_AREA);
            v.smallScale = static_cast<float>(v.small.cols) / img.cols;
            const fs::path mask = Utf8ToWide(v.name) + L".png";
            if (const cv::Mat m = tex::ReadImage(dir / "03_masks" / mask, cv::IMREAD_GRAYSCALE); !m.empty()) {
                cv::resize(m, v.prefer, cv::Size(), 0.25, 0.25, cv::INTER_NEAREST);
                v.preferScale = static_cast<float>(v.prefer.cols) / m.cols;
            }
            if (const cv::Mat m = tex::ReadImage(dir / "03_masks_full" / mask, cv::IMREAD_GRAYSCALE); !m.empty()) {
                cv::Mat half;
                cv::resize(m, half, cv::Size(), 0.5, 0.5, cv::INTER_NEAREST);
                cv::threshold(half, half, 127, 255, cv::THRESH_BINARY);
                // 경계에 걸친 배경의 색이 묻지 않게 깎는다. 머리카락처럼 가는 곳이 사라지지 않게 1px만
                cv::erode(half, v.mask, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 3)));
                v.maskScale = static_cast<float>(half.cols) / m.cols;
                ++masks;
            }
            const int d = ++done;
            std::lock_guard lk(mu);
            progress.Report("load", static_cast<double>(d) / views.size(), std::format("사진·마스크 읽기 {}/{}", d, views.size()));
        }
    };
    std::vector<std::thread> workers;
    for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t)
        workers.emplace_back([&] {
            try {
                load();
            } catch (const std::exception& ex) {
                std::lock_guard lk(mu);
                if (err.empty()) err = ex.what();
            }
        });
    for (auto& t : workers) t.join();
    progress.ThrowIfCancelled();
    if (!err.empty()) throw std::runtime_error(err);
    if (masks < static_cast<int>(views.size())) Log::Warn(std::format("[텍스처] 마스크가 없는 사진 {}장: 배경이 묻을 수 있음", views.size() - masks));
}

}  // namespace

std::string RunTextureStage(const Project& project, const TextureOptions& opt, Progress& progress) {
    const auto t0 = Clock::now();
    const fs::path dir = project.Dir(), model = dir / "04_sfm/sparse/0", src = dir / "06_splat/runs" / Utf8ToWide(opt.source) / "mesh.ply";
    const fs::path live = dir / "07_texture", out = history::Unique(dir / "07_texture_build");
    if (!fs::exists(model / "images.bin")) throw std::runtime_error("찍은 자리를 계산한 결과가 없음");
    if (!fs::exists(src)) throw std::runtime_error("메시가 없음: 06_splat/runs/" + opt.source + "/mesh.ply");

    // ---------- 1. 메시 읽고 줄이기 ----------
    progress.Report("mesh", 0, "메시 읽는 중", true);
    InitGlogOnce();
    colmap::PlyMesh mesh = colmap::ReadPlyMesh(src).mesh;
    const size_t inFaces = mesh.faces.size();
    if (inFaces == 0) throw std::runtime_error("메시에 면이 없음");
    colmap::Reconstruction rec;
    rec.Read(model);
    if (opt.targetFaces > 0 && inFaces > static_cast<size_t>(opt.targetFaces)) {
        const std::string message = std::format("모양을 지키며 줄이는 중 ({} → 목표 {}면)", inFaces, opt.targetFaces);
        progress.Report("mesh", 0.3, message, true);
        RunBlocking([&] { mesh = SimplifyAdaptive(mesh, opt.targetFaces, rec); }, progress, "mesh", message);
        if (mesh.faces.size() > static_cast<size_t>(opt.targetFaces))
            Log::Warn(std::format("[텍스처] 경계와 모양을 지키느라 목표 {}면보다 많은 {}면을 남겼습니다.", opt.targetFaces, mesh.faces.size()));
    }
    progress.Report("mesh", 0.93, "열린 경계 확인 중", true);
    tex::RepairStats repair, hidden;
    if (opt.closeGaps) {
        const auto masks = tex::LoadMaskViews(rec, dir / "03_masks_full", progress);
        repair = tex::CloseGaps(mesh, progress);
        hidden = tex::CloseHiddenGaps(mesh, masks, [&] { progress.ThrowIfCancelled(); });
    }
    DropFlat(mesh);
    Log::Info(std::format("[텍스처] 메시 {} ({}면 → {}면), 구멍 {}개에 {}면 · 가려서 빈 자리 {}개에 {}면을 더함", opt.source, inFaces, mesh.faces.size(), repair.loops,
                          repair.faces, hidden.loops, hidden.faces));
    const auto t1 = Clock::now();
    progress.ThrowIfCancelled();

    // ---------- 2. 사진과 마스크 ----------
    auto views = MakeViews(rec, dir / "02_views", opt);
    if (!opt.shots.empty()) UseShots(views, opt.shots);
    LoadPictures(views, dir, progress);
    const auto t2 = Clock::now();

    // ---------- 3. 입히기 ----------
    tex::TexOptions to;
    to.maxAtlasSize = opt.maxTexture;
    const tex::TexResult r = tex::TextureMesh(
        mesh, views, to,
        [&](const std::string& stage, double f, const std::string& m) {
            const double all = stage == "select" ? .8 * f : stage == "color" ? .9 + .09 * f : stage == "finish" ? 1.0 : .8 + .1 * f;
            progress.Report("texture", std::clamp(all, 0.0, 1.0), m);
        },
        [&] { progress.ThrowIfCancelled(); });
    const auto t3 = Clock::now();

    // ---------- 4. 저장 ----------
    progress.Report("save", 0, "저장 중", true);
    fs::create_directories(out);
    struct Unfinished {
        fs::path dir;
        ~Unfinished() {
            if (!dir.empty()) history::Discard(dir);
        }
    } unfinished{out};
    std::vector<uint8_t> png;
    if (!cv::imencode(".png", r.atlas, png, {cv::IMWRITE_PNG_COMPRESSION, 1})) throw std::runtime_error("텍스처 PNG 인코딩 실패");
    WriteBytes(out / "texture.png", png);
    progress.Report("save", 0.4, "메시 쓰는 중", true);
    WriteObj(out, mesh, r.faceUvs);
    colmap::WriteBinaryPlyMesh(out / "textured.ply", colmap::PlyTexturedMesh{mesh, r.faceUvs, "texture.png"});
    WriteView(out / "mesh_view.bin", mesh, r);
    const auto t4 = Clock::now();

    const auto& st = r.stats;
    const Json summary = {
        {"version", 1},
        {"sfm", fs::last_write_time(model / "images.bin").time_since_epoch().count()},
        {"source", opt.source},
        {"inputFaces", inFaces},
        {"faces", mesh.faces.size()},
        {"vertices", mesh.vertices.size()},
        {"images", views.size()},
        {"atlas", {st.atlasWidth, st.atlasHeight}},
        {"scale", st.scale},
        {"repair", {{"loops", repair.loops + hidden.loops}, {"faces", repair.faces + hidden.faces}, {"edges", repair.edges},
                    {"remaining", repair.edges - repair.closedEdges - hidden.closedEdges}}},
        {"assignedFaces", st.assigned},
        {"fallbackFaces", st.fallback},
        {"unseenFaces", st.unseen},
        {"flippedFaces", st.flipped},
        {"neighborFilledFaces", st.neighborFilled},
        {"regions", st.regions},
        {"seams", {st.seamsBefore, st.seamsAfter}},
        {"candidatesPerFace", st.candidatesPerFace},
        {"rejectedByConsistency", st.rejectedByConsistency},
        {"gpuFaces", st.gpuFaces},
        {"seconds", {{"mesh", Secs(t0, t1)}, {"load", Secs(t1, t2)}, {"texture", Secs(t2, t3)}, {"save", Secs(t3, t4)},
                     {"select", st.selectSec}, {"bake", st.atlasSec}, {"color", st.colorSec}}},
        {"updated", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()},
    };
    history::Save(out / "texture.json", summary.dump(2));
    for (const auto* file : {"texture.png", "mesh.obj", "mesh.mtl", "mesh_view.bin", "textured.ply"})
        if (!fs::file_size(out / file)) throw std::runtime_error("텍스처 결과 파일이 비어 있습니다.");
    progress.ThrowIfCancelled();
    objects::Replace(out, live);
    unfinished.dir.clear();
    Log::Info(std::format("[텍스처] 완료: 면 {} (사진 {} · 정점 색 {} · 뒤집음 {} · 이웃 따라 {}), 구역 {}, {}×{} (배율 {:.2f}), 후보 평균 {:.1f}장, 색 불일치로 {:.0f}% 뺌, {}",
                          mesh.faces.size(), st.assigned, st.fallback, st.flipped, st.neighborFilled, st.regions, st.atlasWidth, st.atlasHeight, st.scale, st.candidatesPerFace,
                          st.rejectedByConsistency * 100, FormatSeconds(Secs(t0, t4))));
    return summary.dump();
}

}  // namespace scan360
