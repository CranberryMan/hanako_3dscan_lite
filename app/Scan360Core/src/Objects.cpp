// 물체 모드: 사진 목록과 단계 잇기 (설명은 Objects.h)

#include "ObjectParts.h"
#include "PhotoFile.h"
#include "SpirulaRun.h"
#include "StageHistory.h"
#include "scan360/Log.h"
#include "scan360/StringUtil.h"
#include "scan360/Texture.h"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <set>
#include <stdexcept>

namespace scan360 {

namespace objects {

std::string Mark(std::string_view bytes) {
    uint64_t h = 14695981039346656037u;
    for (const unsigned char c : bytes) h = (h ^ c) * 1099511628211u;
    return std::format("{:016x}", h);
}

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

Json ReadJson(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    const auto json = in ? Json::parse(in, nullptr, false) : Json();
    return json.is_discarded() ? Json() : json;
}

cv::Mat ReadPicture(const fs::path& file, int flags) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<uchar> data{std::istreambuf_iterator<char>(in), {}};
    const cv::Mat image = data.empty() ? cv::Mat() : cv::imdecode(data, flags);
    if (image.empty()) throw std::runtime_error("그림을 읽을 수 없음: " + WideToUtf8(file.wstring()));
    return image;
}

void WritePicture(const fs::path& file, const cv::Mat& image, const std::vector<int>& params) {
    std::vector<uchar> data;
    if (!cv::imencode(WideToUtf8(file.extension().wstring()), image, data, params)) throw std::runtime_error("그림을 만들 수 없음");
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    out.close();
    if (!out) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요: " + WideToUtf8(file.wstring()));
}

void Replace(const fs::path& made, const fs::path& live) {
    fs::path old;
    if (fs::exists(live)) fs::rename(live, old = history::Unique(live.wstring() + L"_old"));
    fs::rename(made, live);
    if (!old.empty()) history::Discard(old);
}

}  // namespace objects

using namespace objects;

namespace {

fs::path Root(const Project& project) { return project.Dir() / "01_photos"; }

Json ReadPhotos(const Project& project) {
    auto list = ReadJson(Root(project) / "photos.json");
    return list.is_object() && list.contains("photos") ? list : Json{{"version", 1}, {"photos", Json::array()}};
}
void SavePhotos(const Project& project, const Json& list) {
    fs::create_directories(Root(project));
    history::Save(Root(project) / "photos.json", list.dump(2));
}
Json& Find(Json& list, const std::string& id) {
    for (auto& p : list["photos"])
        if (p.at("id") == id) return p;
    throw std::runtime_error("목록에 없는 사진: " + id);
}

Json ReadState(const Project& project) {
    auto state = ReadJson(project.Dir() / "object.json");
    if (!state.is_object()) state = Json::object();
    if (const Json ops = Json::parse(ReadSplatSculpt(project))["ops"]; !ops.empty()) state["edits"] = Mark(ops.dump());  // 다듬은 것
    return state;
}
void SaveState(const Project& project, Json state) {
    state.erase("edits");  // sculpt.json에 있다
    history::Save(project.Dir() / "object.json", state.dump(1));
}

// 단계마다 무엇으로 만들었는지. 앞 단계를 다시 하면 뒤의 것도 다시 한다
constexpr const char* kSteps[] = {"align", "mask", "mesh", "texture"};
constexpr int kMeshMethod = 2;  // 메시를 만드는 방법. 2 = 학습한 뒤 사진에 맞춰 다듬는다 (2026-12-30)
Json KeyOf(const std::string& step, const Json& photos, const Json& state) {
    const auto made = [&](const char* name) { return state.contains(name) ? state[name].value("made", int64_t{}) : int64_t{}; };
    if (step == "align") {
        Json used = Json::array();
        for (const auto& p : photos.at("photos"))
            if (p.value("use", true)) used.push_back({p.at("id"), p.at("bytes")});
        return used;
    }
    if (step == "mask") return {made("align"), state.value("auto", true), state.value("points", Json::array())};
    if (step == "mesh") return {made("mask"), kMeshMethod};
    Json key{made("mesh"), state.value("faces", 0)};
    if (state.contains("edits")) key.push_back(state["edits"]);
    return key;
}
// 재료는 그대로인데 만드는 방법만 예전 것인지 (다듬지 못한 것도). 저절로 새로 만들지는 않는다
bool Older(const Json& photos, const Json& state) {
    if (!state.contains("mesh")) return false;
    const Json old = state["mesh"].value("key", Json()), now = KeyOf("mesh", photos, state);
    return old.is_array() && !old.empty() && old != now && old[0] == now[0];
}
bool Ready(const std::string& step, const Json& photos, const Json& state) {
    if (step == "mesh" && Older(photos, state)) return true;
    return state.contains(step) && state[step].value("key", Json()) == KeyOf(step, photos, state);
}
// 텍스처만 다시 입히면 되는지: 모양은 그대로이고 다듬은 것이 달라졌다
bool EditsOnly(const Json& photos, const Json& state) {
    for (const char* step : {"align", "mask", "mesh"})
        if (!Ready(step, photos, state)) return false;
    return state.contains("texture") && !Ready("texture", photos, state) && state["texture"]["key"][0] == state["mesh"]["made"];
}

void Run(const Project& project, const std::string& step, const Json& photos, Json& state, const std::function<Json()>& make) {
    if (Ready(step, photos, state)) return;
    Json key = KeyOf(step, photos, state);
    const Json summary = make();
    if (step == "mesh" && summary["refined"].is_null()) key.erase(1);  // 다듬지 못했다: 다시 해 볼 수 있게 예전 방법으로 적는다
    state[step] = {{"key", key}, {"made", NowMs()}, {"summary", summary}};
    SaveState(project, state);
}

// 텍스처. 다듬은 것이 있으면 만든 메시에 같은 일을 다시 해서 입힌다
Json Paint(const Project& project, const Json& state, Progress& progress) {
    const fs::path runs = project.Dir() / "06_splat/runs", edited = runs / "object_edit";
    TextureOptions texture;
    texture.source = "object";
    texture.targetFaces = state.value("faces", 0);
    if (const auto shots = runs / "object/cameras.json"; fs::exists(shots)) texture.shots = shots;
    for (const auto& [id, look] : state["mask"]["summary"]["photos"].items())
        texture.weights["photo/" + id + ".jpg"] = static_cast<float>(std::clamp(look.value("sharp", 1.0), 0.1, 1.0));
    if (fs::exists(edited)) history::Discard(edited);
    if (state.contains("edits")) {
        progress.Report("texture", 0, "다듬은 것을 적용하는 중", true);
        auto mesh = colmap::ReadPlyMesh(runs / "object/mesh.ply").mesh;
        const size_t before = mesh.faces.size();
        spirula::Edit(mesh, Json::parse(ReadSplatSculpt(project)), progress);
        if (mesh.faces.size() < 100) throw std::runtime_error("남은 모양이 거의 없습니다. [다듬기]에서 되돌리기를 눌러 주세요.");
        fs::create_directories(edited);
        spirula::WriteMesh(edited / "mesh.ply", mesh);
        const auto sfm = fs::last_write_time(project.Dir() / "04_sfm/sparse/0/images.bin").time_since_epoch().count();
        history::Save(edited / "scan360.json", Json{{"mode", "object_edit"}, {"sfm", sfm}, {"faces", mesh.faces.size()}}.dump(1));
        Log::Info(std::format("[물체] 다듬은 메시: {}면 → {}면", before, mesh.faces.size()));
        texture.source = "object_edit";
        texture.closeGaps = false;  // 일부러 지운 작은 구멍을 다시 막지 않는다
    }
    Progress part = progress.Wrap([&](const std::string& stage, double f, const std::string& message) {
        const double from = stage == "mesh" ? 0 : stage == "load" ? 0.2 : stage == "texture" ? 0.3 : 0.9, span = stage == "texture" ? 0.6 : 0.1;
        progress.Report("texture", from + span * f, message);
    });
    const Json made = Json::parse(RunTextureStage(project, texture, part));
    return {{"faces", made.value("faces", size_t{})}, {"atlas", made.value("atlas", Json())}};
}

}  // namespace

std::string ObjectTools::Missing() const {
    std::string out;
    for (const auto& file : {aliked, lightglue, maskScript, sam2Dir, sam2Model, ai.python, ai.da3Script, ai.da3Model, ai.mogeModel, spirulaExe, refineScript})
        if (std::error_code ec; file.empty() || !fs::exists(file, ec)) out += (out.empty() ? "" : ", ") + (file.empty() ? std::string("?") : WideToUtf8(file.filename().wstring()));
    return out;
}

std::string ListObject(const Project& project) {
    const Json photos = ReadPhotos(project), state = ReadState(project);
    Json out{{"photos", photos["photos"]}, {"auto", state.value("auto", true)}, {"points", state.value("points", Json::array())}, {"faces", state.value("faces", 0)}};
    bool ready = true;
    for (const std::string step : kSteps) {
        ready = ready && Ready(step, photos, state);
        out[step] = state.contains(step) ? state[step].value("summary", Json::object()) : Json();
        if (!out[step].is_null()) out[step]["ready"] = ready, out[step]["made"] = state[step].value("made", int64_t{});
    }
    out["edited"] = state.contains("edits");
    out["editsOnly"] = EditsOnly(photos, state);
    out["older"] = Older(photos, state);
    return out.dump();
}

std::string AddObjectPhotos(const Project& project, const std::vector<fs::path>& files, Progress& progress) {
    auto list = ReadPhotos(project);
    const fs::path root = Root(project);
    for (const char* sub : {"originals", "small", "thumbs"}) fs::create_directories(root / sub);
    int next = list.value("next", 1);
    Json skipped = Json::array();
    for (size_t k = 0; k < files.size(); ++k) {
        if (progress.Cancelled()) SavePhotos(project, list);  // 여기까지 넣은 사진은 남긴다
        progress.ThrowIfCancelled();
        progress.Report("add", static_cast<double>(k) / files.size(), std::format("사진 넣는 중 {}/{}", k + 1, files.size()), true);
        const auto name = WideToUtf8(files[k].filename().wstring());
        try {
            const auto bytes = fs::file_size(files[k]);
            if (std::ranges::any_of(list["photos"], [&](const Json& p) { return p.at("name") == name && p.at("bytes") == bytes; })) {
                skipped.push_back({{"name", name}, {"reason", "이미 있는 사진"}});
                continue;
            }
            const auto photo = LoadPhoto(files[k]);
            const auto id = std::format("{:04}", next);
            const auto file = id + WideToUtf8(files[k].extension().wstring());
            fs::copy_file(files[k], root / "originals" / Utf8ToWide(file), fs::copy_options::overwrite_existing);
            const auto shrink = [&](const char* sub, int side, int quality) {
                cv::Mat small;
                const double s = std::min(1.0, static_cast<double>(side) / std::max(photo.bgr.cols, photo.bgr.rows));
                cv::resize(photo.bgr, small, cv::Size(), s, s, cv::INTER_AREA);
                WritePicture(root / sub / (id + ".jpg"), small, {cv::IMWRITE_JPEG_QUALITY, quality});
            };
            shrink("small", 1600, 96);
            shrink("thumbs", 480, 86);
            list["photos"].push_back({{"id", id}, {"name", name}, {"file", file}, {"bytes", bytes}, {"width", photo.bgr.cols}, {"height", photo.bgr.rows},
                                      {"focal35", photo.focal35}, {"camera", photo.camera}, {"use", true}});
            list["next"] = ++next;
        } catch (const std::exception& e) {
            skipped.push_back({{"name", name}, {"reason", e.what()}});
        }
    }
    SavePhotos(project, list);
    auto out = Json::parse(ListObject(project));
    out["skipped"] = skipped;
    return out.dump();
}

std::string UseObjectPhoto(const Project& project, const std::string& id, bool use) {
    auto list = ReadPhotos(project);
    Find(list, id)["use"] = use;
    SavePhotos(project, list);
    return ListObject(project);
}

std::string RemoveObjectPhoto(const Project& project, const std::string& id) {
    auto list = ReadPhotos(project);
    const auto file = Find(list, id).at("file").get<std::string>();
    std::erase_if(list["photos"].get_ref<Json::array_t&>(), [&](const Json& p) { return p.at("id") == id; });
    SavePhotos(project, list);
    std::error_code ec;  // 프로젝트 안의 복사본만 지운다
    for (const auto& path : {fs::path("originals") / Utf8ToWide(file), fs::path("small") / (id + ".jpg"), fs::path("thumbs") / (id + ".jpg")}) fs::remove(Root(project) / path, ec);
    return ListObject(project);
}

std::string PickObject(const Project& project, const std::string& json) {
    const auto want = Json::parse(json);
    Json points = Json::array();
    for (const auto& p : want.at("points")) {
        const double x = p.at("x"), y = p.at("y");
        if (!(x >= 0 && x <= 1 && y >= 0 && y <= 1)) throw std::runtime_error("누른 점의 자리가 올바르지 않음");
        points.push_back({{"photo", p.at("photo").get<std::string>()}, {"x", x}, {"y", y}, {"add", p.at("add").get<bool>()}});
    }
    auto state = ReadState(project);
    state["auto"] = want.value("auto", true);
    state["points"] = points;
    SaveState(project, state);
    return ListObject(project);
}

std::string ReadObjectEdits(const Project& project) { return ReadSplatSculpt(project); }

std::string SaveObjectEdits(const Project& project, const std::string& json) {
    const Json edits = Json::parse(json);
    SaveSplatSculpt(project, Json{{"version", 1}, {"base", "object"}, {"ops", edits.at("ops")}, {"steps", edits.value("steps", Json::array())}}.dump());
    return ListObject(project);
}

bool ApplyObjectEdits(const Project& project, Progress& progress) {
    const Json photos = ReadPhotos(project);
    auto state = ReadState(project);
    if (!EditsOnly(photos, state)) return false;
    Run(project, "texture", photos, state, [&] { return Paint(project, state, progress); });
    return true;
}

std::string RunObject(const Project& project, const ObjectOptions& options, Progress& progress) {
    if (const auto missing = options.tools.Missing(); !missing.empty()) throw std::runtime_error("필요한 파일이 없습니다. 프로그램 묶음을 통째로 새로 받아 주세요. 없는 파일: " + missing);
    const Json photos = ReadPhotos(project);
    std::vector<Shot> shots;
    for (const auto& p : photos["photos"]) {
        if (!p.value("use", true)) continue;
        const auto id = p.at("id").get<std::string>();
        shots.push_back({id, Root(project) / "originals" / Utf8ToWide(p.at("file").get<std::string>()), Root(project) / "small" / (id + ".jpg"), p.value("focal35", 0.0), p.value("camera", "")});
    }
    if (shots.size() < 3) throw std::runtime_error("사진이 모자랍니다. 물체 둘레를 돌며 찍은 사진을 20장 넘게 넣어 주세요.");

    auto state = ReadState(project);
    state["faces"] = options.faces;
    const auto step = [&](const std::string& name, const std::function<Json()>& make) { Run(project, name, photos, state, make); };
    step("align", [&] { return Align(project, shots, options.tools, progress); });
    step("mask", [&] { return Pick(project, state["align"]["summary"], {{"auto", state.value("auto", true)}, {"points", state.value("points", Json::array())}}, options.tools, progress); });
    if (options.pickOnly) return ListObject(project);
    if (options.renew && Older(photos, state)) state.erase("mesh");  // 파일에는 적지 않는다. 도중에 멈추면 앞의 메시를 그대로 쓴다
    step("mesh", [&] { return Sculpt(project, options.tools, progress); });
    if (state.contains("edits") && Json::parse(ReadSplatSculpt(project))["ops"].empty()) state.erase("edits");  // 찍은 자리를 새로 계산해서 좌표가 달라졌다
    step("texture", [&] { return Paint(project, state, progress); });
    return ListObject(project);
}

}  // namespace scan360
