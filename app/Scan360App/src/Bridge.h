#pragma once

#include <windows.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <mutex>
#include <string>
#include <thread>

#include "scan360/Progress.h"
#include "scan360/Project.h"
#include "scan360/StringUtil.h"

namespace scan360::app {

class WebViewHost;

inline std::string PathToUtf8(const std::filesystem::path& p) { return WideToUtf8(p.wstring()); }
inline std::filesystem::path PathFromUtf8(const std::string& s) { return Utf8ToWide(s); }

// UI(JavaScript) ↔ C++ 메시지 처리.
//
// UI → C++ : { "id": 1, "type": "app.getInfo", "payload": {...} }
// C++ → UI : { "type": "reply", "id": 1, "ok": true, "result": {...} }   (요청에 대한 응답)
//            { "type": "reply", "id": 1, "ok": false, "error": "..." }
//            { "type": "event", "name": "log", "data": {...} }          (C++이 먼저 보내는 알림)
//
// PostEvent()는 어느 스레드에서 불러도 된다. 실제 전송은 UI 스레드에서 한다.
class Bridge {
public:
    static constexpr UINT kPostMessage = WM_APP + 1;  // lParam = std::wstring* (UI 스레드가 해제)

    Bridge(HWND window, WebViewHost& host);
    ~Bridge();

    // 탐색기에서 프로젝트 파일을 이 프로그램으로 열었으면(명령줄에 그 경로가 있다) 그 프로젝트를 연다
    void OpenFromCommandLine();

    // 실행 중인 작업을 취소하고 끝날 때까지 기다린다 (종료할 때)
    void StopJob();

    // 창을 닫을 때 쓴다. 도는 작업의 이름 (없으면 빈 문자열), 멈추라고만 하고 기다리지 않기
    std::wstring RunningJob() const;
    void CancelJob() { jobCancel_ = true; }

    // UI 스레드에서 불린다 (WebMessageReceived)
    void OnMessage(const std::wstring& json);

    // 어느 스레드에서든 이벤트 전송
    void PostEvent(const std::string& name, nlohmann::json data);

    // 창 프로시저가 kPostMessage를 받으면 부른다
    void DeliverQueued(LPARAM lParam);

private:
    using Json = nlohmann::json;
    void Reply(const Json& id, const Json& result);
    void ReplyError(const Json& id, const std::string& type, const std::string& error);
    void PostFromAnyThread(const Json& message);

    Json HandleGetInfo();
    Json HandleCreateProject(const Json& payload);
    Json HandleOpenProject(const Json& payload);
    Json HandleStageResult(const char* relativePath);
    void HandleObject(const Json& id, const std::string& type, const Json& payload);
    void SetProject(std::optional<scan360::Project> p);
    void StartJob(const std::string& name, std::function<Json(Progress&)> work, const std::string& stage = {});

    HWND window_;
    WebViewHost& host_;
    std::optional<scan360::Project> project_;
    std::string openProblem_;  // OpenFromCommandLine이 열지 못한 까닭. 화면이 준비되면 알린다

    std::thread job_;
    std::atomic<bool> jobCancel_{false};
    std::atomic<bool> jobRunning_{false};
    std::string jobName_;
    std::mutex jobProgressMutex_;
    Json lastProgress_;
    std::vector<std::string> broken_;  // 묶음에서 빠지거나 망가진 파일. fileCheck_가 끝난 뒤에 읽는다
    std::future<void> fileCheck_;      // 묶음의 파일 훑기 (수만 개라 따로 돈다). 끝날 때 먼저 기다리도록 맨 뒤에 둔다
};

}  // namespace scan360::app
