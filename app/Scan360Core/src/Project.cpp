#include "scan360/Project.h"
#include "StageHistory.h"

#include "scan360/Log.h"
#include "scan360/StringUtil.h"
#include "scan360/Version.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <format>
#include <fstream>
#include <functional>

namespace scan360 {

namespace fs = std::filesystem;
using json = nlohmann::ordered_json;  // 사람이 열어 보기도 하는 파일이라 적은 차례대로 둔다

namespace {

constexpr const wchar_t* kExtension = L".3dhanako";
constexpr const char* kOldFile = "project.json";  // 본 프로그램 0.9.3까지의 프로젝트 파일
constexpr int kProjectFormat = 3;                 // 본 프로그램과 같은 번호

// 단계마다 결과를 두는 폴더와, 끝까지 했는지 알 수 있는 것 (예전 프로젝트가 단계를 끝낸 때는 이 파일의 시각으로 적는다).
// 번호는 본 프로그램의 단계 번호다
struct Stage { const char* id; int number; const char *name, *folder, *result; };
constexpr Stage kStages[] = {
    {"object", 0, "물체 만들기", ".", "07_texture/texture.json"},
    {"export", 8, "내보내기", "08_export", "07_texture/export.json"},
};

void SetError(std::string* error, std::string msg) {
    if (error) *error = std::move(msg);
}

std::string Utf8(const fs::path& p) { return WideToUtf8(p.wstring()); }

// 이 PC의 시각: 2026-12-28T15:04:05+09:00
std::string When(std::chrono::system_clock::time_point t) {
    const std::time_t at = std::chrono::system_clock::to_time_t(t);
    std::tm local{};
    localtime_s(&local, &at);
    char text[32]{};
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%S%z", &local);
    return std::string(text).insert(22, ":");
}
std::string Now() { return When(std::chrono::system_clock::now()); }
std::string Written(const fs::path& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    return ec ? std::string() : When(std::chrono::clock_cast<std::chrono::system_clock>(t));
}

json Settings() { return {{"format", kProjectFormat}, {"appVersion", kAppVersion}, {"kind", "object"}}; }

// 프로젝트의 결과가 든 폴더인지. 프로젝트 파일 하나만 다른 곳으로 옮겨졌는지 볼 때 쓴다 (logs는 만들 때 생긴다)
bool HasWork(const fs::path& dir) {
    std::error_code ec;
    return std::ranges::any_of(std::initializer_list<const char*>{"logs", "01_photos", "02_views", "04_sfm"},
                               [&](const char* name) { return fs::is_directory(dir / name, ec); });
}

fs::path NewFile(const fs::path& dir) {
    fs::path name = dir.has_filename() ? dir.filename() : dir.parent_path().filename();
    if (name.empty()) name = L"project";  // 드라이브의 맨 위
    return dir / (name.wstring() + kExtension);
}

json Read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    json j = json::parse(in, nullptr, false);
    return j.is_object() ? j : json();
}

const Stage& InfoOf(std::string_view id) {
    for (const Stage& s : kStages)
        if (id == s.id) return s;
    throw std::runtime_error(std::format("모르는 단계: {}", id));
}

json Entry(const Stage& s, const json& started, const std::string& finished) {
    return {{"id", s.id}, {"number", s.number}, {"name", s.name}, {"folder", s.folder}, {"started", started}, {"finished", finished}};
}

// 프로젝트 파일의 첫 내용. 이미 만든 결과가 있으면(예전 프로젝트) 단계마다 언제 끝났는지 결과 파일의 시각으로 적는다
json Fresh(const fs::path& dir) {
    json j = Settings();
    j["folder"] = Utf8(dir);
    const std::string made = Written(dir / kOldFile);
    j["created"] = made.empty() ? Now() : made;
    j["reached"] = "";
    j["stages"] = json::array();
    for (const Stage& s : kStages) {
        const std::string finished = Written(dir / s.result);
        if (finished.empty()) continue;
        j["stages"].push_back(Entry(s, nullptr, finished));
        j["reached"] = s.id;
    }
    return j;
}

// 프로젝트 파일을 읽어 고치고 다시 쓴다. 계산하는 스레드에서도 부른다. 적지 못해도 계산은 계속해야 하므로 던지지 않는다
void Rewrite(const fs::path& file, const fs::path& dir, const std::function<void(json&)>& change) {
    try {
        json j = Read(file);
        if (!j.is_object()) j = Fresh(dir);
        j["appVersion"] = kAppVersion;
        j["folder"] = Utf8(dir);
        change(j);
        history::Save(file, j.dump(2, ' ', false, json::error_handler_t::replace));
    } catch (const std::exception& e) {
        Log::Warn(std::string("프로젝트 파일에 적지 못함: ") + e.what());
    }
}

}  // namespace

fs::path Project::FileIn(const fs::path& dir) {
    std::error_code ec;
    fs::path best;
    fs::file_time_type newest{};
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code bad;
        if (it->path().extension() != kExtension || !it->is_regular_file(bad)) continue;
        const auto t = it->last_write_time(bad);
        if (best.empty() || t > newest) best = it->path(), newest = t;  // 베껴 둔 것이 있으면 나중에 쓴 것
    }
    if (best.empty() && fs::is_regular_file(dir / kOldFile, ec)) best = dir / kOldFile;
    return best;
}

std::optional<Project> Project::Create(const fs::path& dir, std::string* error) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        SetError(error, std::format("이 폴더에 저장할 수 없습니다. 다른 폴더를 고르세요. ({})", ec.message()));
        return std::nullopt;
    }
    if (!FileIn(dir).empty()) {
        SetError(error, "이 폴더에는 이미 프로젝트가 있습니다. 빈 폴더를 고르거나 [기존 프로젝트 열기]를 누르세요.");
        return std::nullopt;
    }
    Project p;
    p.dir_ = dir;
    p.file_ = NewFile(dir);
    fs::create_directories(dir / "logs", ec);
    try {
        history::Save(p.file_, Fresh(dir).dump(2));
    } catch (const std::exception& e) {
        SetError(error, std::format("이 폴더에 저장할 수 없습니다. 다른 폴더를 고르세요. ({})", e.what()));
        return std::nullopt;
    }
    return p;
}

std::optional<Project> Project::Open(const fs::path& at, std::string* error) {
    std::error_code ec;
    Project p;
    const bool folder = fs::is_directory(at, ec);
    p.file_ = folder ? FileIn(at) : fs::absolute(at, ec);
    if (p.file_.empty() || !fs::is_regular_file(p.file_, ec)) {
        SetError(error, "이 폴더에는 프로젝트가 없습니다. 프로젝트 폴더 안의 .3dhanako 파일을 여세요.");
        return std::nullopt;
    }
    const json j = Read(p.file_);
    if (!j.is_object() || !j.contains("format")) {
        SetError(error, std::format("프로젝트 파일이 아니거나 내용이 깨졌습니다: {}", Utf8(p.file_)));
        return std::nullopt;
    }
    if (const auto kind = j.find("kind"); kind == j.end() || *kind != "object") {  // 아래에서 파일을 고쳐 쓰기 전에 돌려보낸다
        SetError(error, "360 영상으로 만든 프로젝트입니다. 하나코의 포토그라메트리에서 여세요.");
        return std::nullopt;
    }
    p.dir_ = p.file_.parent_path();
    const auto written = j.find("folder");
    const fs::path home = written != j.end() && written->is_string() ? fs::path(Utf8ToWide(written->get<std::string>())) : fs::path();
    if (!folder && !home.empty() && home != p.dir_ && !HasWork(p.dir_)) {
        if (!HasWork(home)) {
            SetError(error, std::format("프로젝트 파일만 있고 결과가 든 폴더가 없습니다: {}. 폴더를 옮겼으면 옮긴 폴더 안의 .3dhanako 파일을 여세요.", Utf8(home)));
            return std::nullopt;
        }
        if (const fs::path there = FileIn(home); !there.empty()) return Open(there, error);  // 결과와 함께 있는 것이 더 새것이다
        p.dir_ = home;
        p.file_ = NewFile(home);
    }
    if (p.file_.filename() == kOldFile) p.file_ = NewFile(p.dir_);
    if (!fs::exists(p.file_, ec) || home != p.dir_) Rewrite(p.file_, p.dir_, [](json&) {});  // 예전 프로젝트이거나 폴더를 옮겼다
    return p;
}

void Project::NoteStart(const std::string& stage) const {
    Rewrite(file_, dir_, [&](json& j) {
        j["running"] = {{"id", stage}, {"name", InfoOf(stage).name}, {"started", Now()}};  // 도중에 앱이 꺼지면 이대로 남는다
    });
}

void Project::NoteDone(const std::string& stage) const {
    Rewrite(file_, dir_, [&](json& j) {
        const Stage& info = InfoOf(stage);
        const json running = j.value("running", json::object());
        json entry = Entry(info, running.value("id", "") == stage ? running.value("started", json()) : json(), Now());
        if (stage == "export")  // 내보낼 폴더는 사용자가 고른다
            if (const json made = Read(dir_ / info.result); made.is_object() && made.contains("dest")) entry["folder"] = made["dest"];
        json list = json::array();
        for (const Stage& s : kStages) {  // 단계 차례대로 둔다
            if (s.id == stage) list.push_back(entry);
            else for (const json& old : j.value("stages", json::array()))
                if (old.value("id", "") == s.id) list.push_back(old);
        }
        j["stages"] = list;
        j["reached"] = stage;  // 앞 단계를 다시 했으면 거기까지다. 뒤의 것은 다시 해야 한다
        j.erase("running");
        if (j.value("stopped", json::object()).value("id", "") == stage) j.erase("stopped");
    });
}

void Project::NoteStopped(const std::string& why) const {
    Rewrite(file_, dir_, [&](json& j) {
        if (!j.contains("running")) return;
        json stopped = j["running"];
        stopped["stopped"] = Now();
        stopped["why"] = why;
        j.erase("running");
        j["stopped"] = stopped;
    });
}

std::string Project::ToJson() const {
    json j = Settings();
    j["dir"] = Utf8(dir_);
    return j.dump();
}

}  // namespace scan360
