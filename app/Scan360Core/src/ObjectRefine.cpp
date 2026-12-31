// 물체 모드: 학습한 메시를 사진에 맞춰 다듬기 (셈은 tools/object_refine.py)

#include "ColmapUtil.h"
#include "ObjectParts.h"
#include "SpirulaRun.h"
#include "StageHistory.h"
#include "scan360/ChildProcess.h"
#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <colmap/mvs/poisson_meshing.h>

#include <chrono>
#include <format>
#include <regex>
#include <stdexcept>

namespace scan360::objects {

using namespace colmap_util;

namespace {

constexpr int kPoissonDepth = 9;  // 물체를 512칸으로 나눈다. 1024칸은 면만 네 배이고 결과는 같았다

std::wstring Quote(const fs::path& p) { return L"\"" + p.wstring() + L"\""; }

}  // namespace

// 1. fit: 찍은 자리와 모양을 번갈아 고치고 사진으로 확인된 표면만 점으로 남긴다  2. 그 점들을 이어 닫힌 메시로 만든다
// 3. skin: 아무 사진도 못 본 곳을 펴고, 결과 색을 입힌다. 고친 자리(<run>/cameras.json)와 서로 밝기를 맞춘 사진(<run>/photos)은 남아 텍스처가 쓴다
Json Refine(const Project& project, const ObjectTools& tools, const fs::path& out, colmap::PlyMesh& mesh, Progress& progress) {
    const auto t0 = std::chrono::steady_clock::now();
    const fs::path dir = project.Dir(), splat = dir / "06_splat", ds = splat / "dataset", work = splat / "refine";
    if (fs::exists(work) && !history::Discard(work)) throw std::runtime_error("폴더를 지울 수 없음: " + WideToUtf8(work.wstring()));
    fs::create_directories(work);
    const struct Sweep {
        fs::path dir;
        ~Sweep() { history::Discard(dir); }
    } sweep{work};
    spirula::WriteMesh(work / "learned.ply", mesh);
    const auto text = [](const fs::path& p) { return WideToUtf8(p.generic_wstring()); };
    Json request{{"views", text(dir / "02_views")}, {"masks", text(dir / "03_masks_full")}, {"sparse", text(dir / "04_sfm/sparse/0")},
                 {"normals", text(ds / "normals")}, {"cropMasks", text(ds / "masks")}, {"cropSparse", text(ds / "sparse/0")},
                 {"points", text(work / "points.ply")}, {"cameras", text(work / "cameras.json")}, {"photos", text(out / "photos")}};
    const auto run = [&](const std::string& step, const char* from, const char* to, double start, double span) {
        request["step"] = step, request["mesh"] = text(work / from), request["out"] = text(work / to);
        history::Save(work / (step + ".json"), request.dump());
        const std::regex count(R"(^(\d+)/(\d+) (.*) \([\d.]+초\)$)");
        std::string error;
        Json result;
        const auto code = RunChildProcess(tools.ai.python, L"-I -X utf8 " + Quote(tools.refineScript) + L" " + Quote(work / (step + ".json")), work, [&](const std::string& line) {
            std::smatch m;
            if (std::regex_match(line, m, count)) progress.Report("refine", start + span * (std::stod(m[1].str()) - 1) / std::stod(m[2].str()), m[3].str(), true);
            else if (line.starts_with("{")) result = Json::parse(line, nullptr, false);
            else if (!line.empty()) error = line, Log::Debug("[물체] " + line);
        }, progress);
        if (code != 0 || !result.is_object()) throw std::runtime_error(error.empty() ? std::format("종료 코드 {}", code) : error);
        Log::Info(std::format("[물체] 다듬기 {}: {}", step, result.dump()));
        return result;
    };
    const Json fit = run("fit", "learned.ply", "fit.ply", 0, 0.6);
    progress.Report("refine", 0.6, "표면을 이어 닫는 중", true);
    colmap::mvs::PoissonMeshingOptions close;
    close.depth = kPoissonDepth;
    close.point_weight = 4;
    close.trim = 0;  // 못 본 곳까지 이어서 닫는다
    bool ok = false;
    RunBlocking([&] { ok = colmap::mvs::PoissonMeshing(close, work / "points.ply", work / "closed.ply"); }, progress, "refine", "표면을 이어 닫는 중", [] { return Status{0.65, "표면을 이어 닫는 중"}; });
    if (!ok) throw std::runtime_error("표면을 잇지 못함");
    const Json skin = run("skin", "closed.ply", "skin.ply", 0.75, 0.25);
    colmap::PlyMesh better = colmap::ReadPlyMesh(work / "skin.ply").mesh;
    if (better.faces.size() < 100) throw std::runtime_error("남은 표면이 거의 없음");
    fs::rename(work / "cameras.json", out / "cameras.json");
    mesh = std::move(better);
    return {{"off", fit["off"]}, {"points", fit["points"]}, {"film", skin["film"]}, {"seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()}};
}

}  // namespace scan360::objects
