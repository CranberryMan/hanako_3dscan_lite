#include "Bridge.h"

#include "AppPaths.h"
#include "CudaRuntime.h"
#include "FileDialogs.h"
#include "Language.h"
#include "Names.h"
#include "ObjectRequests.h"
#include "Trouble.h"
#include "WebViewHost.h"

#include "scan360/Log.h"
#include "scan360/Objects.h"
#include "scan360/Version.h"

#include <shellapi.h>
#include <winioctl.h>

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <stdexcept>
#include <utility>

#pragma comment(lib, "shell32.lib")

namespace scan360::app {

namespace fs = std::filesystem;

namespace {

// 최근에 연 프로젝트 폴더 (첫 화면에 보인다). recent.json에 새것부터 적는다
fs::path RecentFile() { return AppPaths::DataDir() / L"recent.json"; }

nlohmann::json RecentProjects() {
    auto out = nlohmann::json::array();
    std::ifstream in(RecentFile());
    const auto list = nlohmann::json::parse(in, nullptr, false);
    if (!list.is_array()) return out;
    for (const auto& dir : list) {
        if (dir.is_string() && !Project::FileIn(PathFromUtf8(dir.get<std::string>())).empty()) out.push_back(dir);
    }
    return out;
}

// 최근에 연 프로젝트 옆. 프로젝트 파일을 고르는 창을 여기서 열고, 새 프로젝트도 여기에 둔다
fs::path ProjectsFolder() {
    const auto recent = RecentProjects();
    return recent.empty() ? fs::path() : PathFromUtf8(recent[0].get<std::string>()).parent_path();
}

void RememberProject(const std::string& dir) {
    auto list = nlohmann::json::array({dir});
    for (const auto& other : RecentProjects())
        if (other != dir && list.size() < 6) list.push_back(other);
    std::ofstream(RecentFile()) << list.dump(1);
}

// 결과를 둘 만한 드라이브인지: 0 안 됨, 1 하드디스크, 2 SSD. 사진과 결과를 많이 읽고 써서 하드디스크에서는 느리다.
// Google 드라이브처럼 디스크인 척하는 인터넷 저장소와, 4GB가 넘는 파일을 담지 못하는 FAT32는 뺀다
int DriveRank(const std::wstring& root) {
    wchar_t format[16]{};
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED || !GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, format, 16) ||
        std::wstring_view(format).starts_with(L"FAT"))
        return 0;
    const HANDLE disk = CreateFileW((L"\\\\.\\" + root.substr(0, 2)).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (disk == INVALID_HANDLE_VALUE) return 0;
    DWORD size = 0;
    VOLUME_DISK_EXTENTS extents{};
    const bool real = DeviceIoControl(disk, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &extents, sizeof(extents), &size, nullptr) ||
                      GetLastError() == ERROR_MORE_DATA;
    STORAGE_PROPERTY_QUERY query{StorageDeviceSeekPenaltyProperty, PropertyStandardQuery};
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
    const bool slow = DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &seek, sizeof(seek), &size, nullptr) &&
                      seek.IncursSeekPenalty;
    CloseHandle(disk);
    return !real ? 0 : slow ? 1 : 2;
}

constexpr uintmax_t kGb = 1ull << 30;
uintmax_t FreeBytes(const fs::path& p) {
    std::error_code ec;
    const auto space = fs::space(p, ec);
    return ec ? 0 : space.available;
}

// 여유가 가장 많은 드라이브. 20GB 넘게 남은 SSD가 있으면 하드디스크보다 먼저 고른다
fs::path RoomiestDrive() {
    fs::path best = L"C:\\";
    std::pair<bool, uintmax_t> most;
    for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
        const std::wstring root{letter, L':', L'\\'};
        const int rank = DriveRank(root);
        const uintmax_t left = rank ? FreeBytes(root) : 0;
        if (const std::pair now{rank == 2 && left > 20 * kGb, left}; now > most) most = now, best = root;
    }
    return best;
}

// 나눠 준 프로그램의 폴더(켜는 프로그램이 든 곳) 안인지. 여기에 두면 프로그램을 지울 때 결과도 지워진다
bool InsideProgram(const fs::path& dir) {
    std::error_code ec;
    const fs::path top = AppPaths::ExeDir().parent_path();
    if (!fs::exists(top / (std::wstring(names::kPackage) + L".exe"), ec)) return false;  // 개발용 빌드
    const fs::path way = fs::weakly_canonical(dir, ec).lexically_relative(fs::weakly_canonical(top, ec));
    return !way.empty() && *way.begin() != L"..";
}

// 물체의 이름을 폴더 이름으로. 비었으면 오늘 날짜로 짓는다
std::string FolderName(const std::string& name) {
    std::wstring s = Utf8ToWide(name).substr(0, 60);
    for (wchar_t& c : s)
        if (c < 32 || std::wstring_view(L"\\/:*?\"<>|").find(c) != std::wstring_view::npos) c = L'_';
    const auto from = s.find_first_not_of(L" ."), to = s.find_last_not_of(L" .");
    if (from != std::wstring::npos) return WideToUtf8(s.substr(from, to - from + 1));
    SYSTEMTIME now;
    GetLocalTime(&now);
    return std::format("object_{:04}{:02}{:02}", now.wYear, now.wMonth, now.wDay);
}

// 새 프로젝트를 둘 폴더. 고른 폴더에 무엇이든 들어 있으면 그 안에 물체의 이름으로 새 폴더를 정한다(바탕 화면에 결과가 흩어지지 않게).
// 고르지 않았으면 앞서 쓴 곳 옆에, 처음이거나 거기에 자리가 없으면 여유가 많은 드라이브에 둔다
fs::path PlaceFor(const std::string& title, fs::path dir) {
    std::error_code ec;
    if (dir.empty()) {
        dir = ProjectsFolder();
        if (dir.empty() || FreeBytes(dir) < 5 * kGb) dir = RoomiestDrive() / L"hanako_photogra_projects";  // 프로그램 폴더와 다른 이름으로
    } else if (!Project::FileIn(dir).empty()) {
        dir = dir.parent_path();
    } else if (!fs::exists(dir, ec) || fs::is_empty(dir, ec)) {
        return dir;
    }
    const std::wstring name = Utf8ToWide(title);
    fs::path to = dir / name;
    for (int n = 2; fs::exists(to, ec) && !fs::is_empty(to, ec); ++n) to = dir / std::format(L"{}_{}", name, n);
    return to;
}

// 프로젝트의 기록을 고치는 요청. 다른 창이 같은 프로젝트를 고치는 중이면 막는다
bool Writes(const std::string& type) {
    return type == "object.use" || type == "object.remove" || type == "object.pick" || type == "object.edits.save";
}

}  // namespace

Bridge::Bridge(HWND window, WebViewHost& host) : window_(window), host_(host) {}

Bridge::~Bridge() { StopJob(); }

static std::shared_ptr<void> LockWrites(const fs::path& dir) {
    HANDLE h = CreateFileW((dir / L".scan360-job.lock").c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const auto code = GetLastError();
        if (code == ERROR_SHARING_VIOLATION)
            throw std::runtime_error("다른 창에서 이 프로젝트를 변경하고 있습니다.");
        throw std::runtime_error(std::format("프로젝트 쓰기 잠금 실패 (오류 {}). 저장 권한을 확인하세요.", code));
    }
    return std::shared_ptr<void>(h, CloseHandle);
}

std::wstring Bridge::RunningJob() const {
    if (!jobRunning_) return {};
    if (jobName_ == "object") return L"물체 만들기";
    if (jobName_ == "objectexport") return L"내보내기";
    return Utf8ToWide(jobName_);
}

void Bridge::StopJob() {
    jobCancel_ = true;
    if (job_.joinable()) job_.join();
}

// 오래 걸리는 단계를 작업 스레드에서 돌린다. 진행률·결과는 이벤트로 보낸다:
//   job.progress {job, stage, fraction, message} / job.done {job, result} / job.cancelled {job} / job.failed {job, error}
// stage: 이 작업이 단계 하나를 통째로 하는 것이면 그 이름. 시작하고 끝낸 때를 프로젝트 파일에 적는다 (Project::NoteStart)
void Bridge::StartJob(const std::string& name, std::function<Json(Progress&)> work, const std::string& stage) {
    if (jobRunning_) throw std::runtime_error("다른 작업을 하는 중입니다. 끝나거나 취소한 뒤 다시 누르세요.");
    if (job_.joinable()) job_.join();

    auto lock = project_ ? LockWrites(project_->Dir()) : std::shared_ptr<void>();
    jobCancel_ = false;
    {
        std::lock_guard guard(jobProgressMutex_);
        lastProgress_ = nullptr;
    }
    jobRunning_ = true;
    jobName_ = name;
    job_ = std::thread([this, name, stage, project = project_, work = std::move(work), lock = std::move(lock)]() mutable {
        Progress progress(
            [this, name](const std::string& stage, double fraction, const std::string& message) {
                Json data{{"job", name}, {"stage", stage}, {"fraction", fraction}, {"message", message}};
                {
                    std::lock_guard guard(jobProgressMutex_);
                    lastProgress_ = data;
                }
                PostEvent("job.progress", std::move(data));
            },
            &jobCancel_);
        // 도는 동안 PC가 절전에 들어가지 않게 한다 (화면은 꺼져도 된다). 이 스레드가 끝나면 풀린다
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
        const auto started = std::chrono::steady_clock::now();
        try {
            if (!stage.empty()) project->NoteStart(stage);
            Json result = work(progress);
            if (!stage.empty()) project->NoteDone(stage);
            PostEvent("job.done", {{"job", name}, {"result", std::move(result)}});
        } catch (const CancelledError&) {
            if (project) project->NoteStopped("cancelled");
            Log::Info("작업 취소됨: " + name);
            PostEvent("job.cancelled", {{"job", name}});
        } catch (const std::exception& e) {
            if (project) project->NoteStopped(e.what());
            Log::Error("작업 실패 (" + name + "): " + e.what());
            PostEvent("job.failed", {{"job", name}, {"error", e.what()}});
        }
        SetThreadExecutionState(ES_CONTINUOUS);
        lock.reset();
        jobRunning_ = false;
        // 오래 걸린 작업이 끝났는데 다른 창을 보고 있으면 작업 표시줄에서 알린다
        if (!jobCancel_ && std::chrono::steady_clock::now() - started > std::chrono::minutes(1)) {
            FLASHWINFO flash{sizeof(flash), window_, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
            FlashWindowEx(&flash);
        }
    });
}

void Bridge::OnMessage(const std::wstring& jsonText) {
    Json msg;
    try {
        msg = Json::parse(WideToUtf8(jsonText));
    } catch (const std::exception& e) {
        Log::Warn(std::string("UI 메시지 해석 실패: ") + e.what());
        return;
    }

    const Json id = msg.value("id", Json());
    const std::string type = msg.value("type", std::string{});
    const Json payload = msg.value("payload", Json::object());

    try {
        std::shared_ptr<void> writeLock;
        // 도는 작업이 있으면 잠금은 이미 이 창이 쥐고 있다
        if (project_ && !jobRunning_ && Writes(type)) writeLock = LockWrites(project_->Dir());
        if (type == "app.getInfo") {
            Reply(id, HandleGetInfo());
        } else if (type == "app.health") {
            fileCheck_ = std::async(std::launch::async, [this, id] {
                broken_ = Trouble::BrokenFiles(AppPaths::ExeDir());
                std::string names;
                for (size_t i = 0; i < std::min<size_t>(broken_.size(), 3); ++i) names += (i ? ", " : "") + broken_[i];
                if (!broken_.empty()) Log::Error(std::format("프로그램 파일 {}개가 없거나 망가짐: {}", broken_.size(), names));
                Reply(id, Json{{"broken", broken_.size()}, {"names", names}});
            });
        } else if (type == "app.report") {
            if (fileCheck_.valid()) fileCheck_.wait();
            std::vector<fs::path> projects;
            if (project_) projects.push_back(project_->Dir());
            for (const auto& dir : RecentProjects())
                if (const fs::path p = PathFromUtf8(dir.get<std::string>()); !project_ || p != project_->Dir()) projects.push_back(p);
            const fs::path file = Trouble::WriteReport(AppPaths::LogDir(), broken_, Trouble::PrivateWords(projects));
            const std::wstring args = L"/select,\"" + file.wstring() + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            Reply(id, PathToUtf8(file.filename()));
        } else if (type == "app.zoom") {
            host_.StepZoom(payload.value("step", 0));
            Reply(id, true);
        } else if (type == "app.setLanguage") {
            Language::Set(payload.value("language", std::string{}));
            SetWindowTextW(window_, Language::ProgramName().c_str());
            Reply(id, true);
        } else if (type == "app.recent") {
            Json list = Json::array();
            for (const auto& dir : RecentProjects()) list.push_back({{"dir", dir}});
            Reply(id, list);
        } else if (type == "app.remember") {
            RememberProject(payload.value("dir", std::string{}));
            Reply(id, true);
        } else if (type == "dialog.pickPhotos") {
            Json files = Json::array();
            for (const auto& p : PickPhotos(window_)) files.push_back(PathToUtf8(p));
            Reply(id, files);
        } else if (type == "dialog.pickFolder") {
            const std::wstring title = payload.contains("title") && payload["title"].is_string()
                                           ? Utf8ToWide(payload["title"].get<std::string>())
                                           : L"프로젝트 폴더 선택";
            auto p = PickFolder(window_, title.c_str());
            Reply(id, p ? Json(PathToUtf8(*p)) : Json());
        } else if (type == "dialog.pickProject") {
            auto p = PickProject(window_, ProjectsFolder());
            Reply(id, p ? Json(PathToUtf8(*p)) : Json());
        } else if (type == "project.place") {
            Reply(id, PathToUtf8(PlaceFor(FolderName(payload.value("name", std::string{})), PathFromUtf8(payload.value("dir", std::string{})))));
        } else if (type == "project.create") {
            Reply(id, HandleCreateProject(payload));
        } else if (type == "project.open") {
            Reply(id, HandleOpenProject(payload));
        } else if (type.starts_with("object.")) {
            HandleObject(id, type, payload);
        } else if (type == "texture.export.result") {
            Reply(id, HandleStageResult("07_texture/export.json"));
        } else if (type == "texture.export.reveal") {
            // 마지막으로 내보낸 것을 탐색기에서 연다 (경로는 페이지가 아니라 C++이 쓴 07_texture/export.json에서)
            if (!project_) throw std::runtime_error("프로젝트를 먼저 만들거나 열어야 함");
            std::ifstream f(project_->Dir() / "07_texture" / "export.json");
            if (!f) throw std::runtime_error("아직 내보내지 않음");
            const Json j = Json::parse(f);
            const std::string file = j.contains("files") ? j["files"].at(0).get<std::string>() : j.at("name").get<std::string>() + ".unitypackage";  // 고른 형식에 따라 다르다
            const fs::path target = fs::path(Utf8ToWide(j.at("dest").get<std::string>())) / Utf8ToWide(file);
            if (!fs::exists(target)) throw std::runtime_error("파일이 없음: " + WideToUtf8(target.wstring()));
            const std::wstring args = L"/select,\"" + target.wstring() + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            Reply(id, true);
        } else if (type == "project.reveal") {
            // 프로젝트 안의 파일(또는 폴더)을 탐색기에서 선택해 연다. 프로젝트 밖 경로는 거부한다.
            if (!project_) throw std::runtime_error("프로젝트를 먼저 만들거나 열어야 함");
            const fs::path root = fs::weakly_canonical(project_->Dir());
            const fs::path target = fs::weakly_canonical(root / Utf8ToWide(payload.value("path", std::string())));
            const auto rel = target.lexically_relative(root);
            if (rel.empty() || *rel.begin() == L"..") throw std::runtime_error("프로젝트 폴더 밖은 열 수 없음");
            if (!fs::exists(target)) throw std::runtime_error("파일이 없음: " + WideToUtf8(target.wstring()));
            const std::wstring args = L"/select,\"" + target.wstring() + L"\"";
            ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            Reply(id, true);
        } else if (type == "job.cancel") {
            jobCancel_ = true;
            Reply(id, jobRunning_.load());
        } else if (type == "job.status") {
            std::lock_guard guard(jobProgressMutex_);
            Reply(id, Json{{"running", jobRunning_.load()}, {"job", jobRunning_ ? jobName_ : std::string{}},
                           {"progress", lastProgress_}});
        } else {
            ReplyError(id, type, "알 수 없는 요청: " + type);
        }
    } catch (const std::exception& e) {
        ReplyError(id, type, e.what());
    }
}

Bridge::Json Bridge::HandleGetInfo() {
    return Json{
        {"version", kAppVersion},
        {"zip", WideToUtf8(names::kPackage) + ".zip"},
        {"webviewRuntime", WideToUtf8(host_.RuntimeVersion())},
        {"project", project_ ? Json::parse(project_->ToJson()) : Json()},
        {"openProblem", std::exchange(openProblem_, {})},
        {"crashed", Trouble::CrashedBefore()},
    };
}

// 단계 결과 요약 JSON (프로젝트 폴더 기준 상대 경로). 없으면 null. UI가 결과 파일을 받을 주소(baseUrl)를 붙인다.
Bridge::Json Bridge::HandleStageResult(const char* relativePath) {
    if (!project_) return nullptr;
    const fs::path p = project_->Dir() / fs::path(relativePath);
    std::ifstream f(p);
    if (!f) return nullptr;
    try {
        Json j = Json::parse(f);
        j["baseUrl"] = "https://" + WideToUtf8(MediaServer::kHost) + "/project/";
        return j;
    } catch (const std::exception&) {
        return nullptr;
    }
}

void Bridge::SetProject(std::optional<Project> p) {
    if (jobRunning_) throw std::runtime_error("작업하는 동안에는 프로젝트를 바꿀 수 없습니다.");
    project_ = std::move(p);
    host_.Media().SetProjectFolder(project_ ? project_->Dir() : fs::path{});
}

Bridge::Json Bridge::HandleCreateProject(const Json& payload) {
    std::string error;
    const fs::path dir = PathFromUtf8(payload.value("dir", std::string{}));
    if (dir.empty()) throw std::runtime_error("결과를 저장할 폴더를 고르세요.");
    if (InsideProgram(dir)) throw std::runtime_error("프로그램이 들어 있는 폴더입니다. 프로그램을 지우면 결과도 함께 지워지니 다른 폴더를 고르세요.");

    auto p = Project::Create(dir, &error);
    if (!p) throw std::runtime_error(error);
    SetProject(std::move(p));
    Log::Info("프로젝트 생성: " + PathToUtf8(project_->Dir()));
    return Json::parse(project_->ToJson());
}

void Bridge::OpenFromCommandLine() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const fs::path file = argv && argc == 2 ? argv[1] : L"";
    LocalFree(argv);
    if (file.empty()) return;
    try {
        HandleOpenProject({{"file", PathToUtf8(file)}});
    } catch (const std::exception& e) {
        openProblem_ = e.what();
    }
}

// file: 고른 프로젝트 파일, dir: 최근에 연 프로젝트의 폴더
Bridge::Json Bridge::HandleOpenProject(const Json& payload) {
    std::string error;
    auto p = Project::Open(PathFromUtf8(payload.contains("file") ? payload["file"].get<std::string>() : payload.value("dir", std::string{})), &error);
    if (!p) throw std::runtime_error(error);
    SetProject(std::move(p));
    Log::Info("프로젝트 열기: " + PathToUtf8(project_->Dir()));
    return Json::parse(project_->ToJson());
}

// 물체 만들기 화면 (ui/object.js). 사진 더하기와 만들기는 같은 작업 이름으로 돈다
void Bridge::HandleObject(const Json& id, const std::string& type, const Json& payload) {
    if (!project_) throw std::runtime_error("프로젝트를 먼저 만들거나 열어야 함");
    const Project project = *project_;
    if (type == "object.add") {
        std::vector<fs::path> files;
        if (payload.contains("files") && payload["files"].is_array())
            for (const auto& f : payload["files"]) files.push_back(PathFromUtf8(f.get<std::string>()));
        else
            files = PickPhotos(window_);
        if (files.empty()) return Reply(id, false);
        StartJob("object", [project, files](Progress& progress) { return Json::parse(AddObjectPhotos(project, files, progress)); });
        Reply(id, true);
    } else if (type == "object.run") {
        if (const auto problem = CudaRuntime::CheckAvailable(); !problem.empty()) throw std::runtime_error(problem);
        const ObjectOptions o = request::Object(payload);
        StartJob("object", [project, o](Progress& progress) { return Json::parse(RunObject(project, o, progress)); }, o.pickOnly ? "" : "object");
        Reply(id, true);
    } else if (type == "object.export") {
        const ObjectExportOptions o = request::ObjectExport(payload);
        StartJob("objectexport", [project, o](Progress& progress) { return Json::parse(ExportObject(project, o, progress)); }, "export");
        Reply(id, true);
    } else if (type == "object.edits") {
        Reply(id, Json::parse(ReadObjectEdits(project)));
    } else {
        if (type != "object.list" && jobRunning_) throw std::runtime_error("다른 작업이 실행 중");
        Json r = Json::parse(type == "object.use"      ? UseObjectPhoto(project, payload.at("id"), payload.at("use"))
                             : type == "object.remove" ? RemoveObjectPhoto(project, payload.at("id"))
                             : type == "object.pick"   ? PickObject(project, payload.dump())
                             : type == "object.edits.save" ? SaveObjectEdits(project, payload.dump())
                                                       : ListObject(project));
        r["baseUrl"] = "https://" + WideToUtf8(MediaServer::kHost) + "/project/";
        r["missing"] = tools::FindObjectTools().Missing();
        Reply(id, r);
    }
}

void Bridge::Reply(const Json& id, const Json& result) {
    PostFromAnyThread(Json{{"type", "reply"}, {"id", id}, {"ok", true}, {"result", result}});
}

void Bridge::ReplyError(const Json& id, const std::string& type, const std::string& error) {
    Log::Warn(std::format("요청 실패 ({}): {}", type, error));
    PostFromAnyThread(Json{{"type", "reply"}, {"id", id}, {"ok", false}, {"error", error}});
}

void Bridge::PostEvent(const std::string& name, Json data) {
    PostFromAnyThread(Json{{"type", "event"}, {"name", name}, {"data", std::move(data)}});
}

void Bridge::PostFromAnyThread(const Json& message) {
    // 잘못된 UTF-8이 있어도 예외 없이 대체 문자로 직렬화
    auto* text = new std::wstring(Utf8ToWide(message.dump(-1, ' ', false, Json::error_handler_t::replace)));
    if (!PostMessageW(window_, kPostMessage, 0, reinterpret_cast<LPARAM>(text))) delete text;
}

void Bridge::DeliverQueued(LPARAM lParam) {
    std::unique_ptr<std::wstring> text(reinterpret_cast<std::wstring*>(lParam));
    host_.PostJson(*text);
}

}  // namespace scan360::app
