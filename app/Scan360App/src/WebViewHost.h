#pragma once

#include <windows.h>

#include <wil/com.h>
#include <WebView2.h>

#include "MediaServer.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace scan360::app {

// 창 하나에 WebView2 컨트롤 하나를 붙이고, 수명(생성 → 종료 → 브라우저 프로세스 종료 대기)을 관리한다.
class WebViewHost {
public:
    struct Options {
        std::filesystem::path userDataFolder;  // WebViewDataDir::Prepare() 결과
        std::filesystem::path uiFolder;        // https://app.scan360/ 에 매핑할 폴더
    };

    using MessageHandler = std::function<void(const std::wstring& json)>;
    using ReadyHandler = std::function<void()>;

    WebViewHost(HWND parent, Options options);
    ~WebViewHost();

    WebViewHost(const WebViewHost&) = delete;
    WebViewHost& operator=(const WebViewHost&) = delete;

    // WebView2 환경과 컨트롤러를 비동기로 만든다. 준비되면 onReady가 불린다.
    HRESULT Create(MessageHandler onMessage, ReadyHandler onReady);

    void Resize();
    // 화면 배율: 1 키우기, -1 줄이기, 0 창 크기에 맞춘 배율로 되돌리기 (Ctrl + / - / 0)
    void StepZoom(int step);
    void PostJson(const std::wstring& json);

    // 열린 프로젝트의 사진과 메시를 화면에 내보낸다
    MediaServer& Media() { return media_; }

    // 화면을 그리는 프로세스가 꺼지면 parent에 이 메시지를 보낸다 (wParam = 꺼진 것의 종류). 받은 쪽이 Revive를 부른다
    static constexpr UINT kRevive = WM_APP + 2;
    // 화면을 다시 띄운다. 계산은 그대로 돌고, 열려 있던 프로젝트와 진행 상황은 app.js가 되살린다.
    // 2분 안에 세 번 넘게 꺼지면 그만두고 false를 돌려준다
    bool Revive(int kind);

    // 종료를 시작한다. WebView를 닫고, WebView2 브라우저 프로세스가 완전히 끝난 뒤
    // (= 사용자 데이터 폴더를 놓은 뒤) onExited를 UI 스레드에서 한 번 부른다.
    void Shutdown(std::function<void()> onExited);

    bool IsReady() const { return webview_ != nullptr; }
    const std::wstring& RuntimeVersion() const { return runtimeVersion_; }

    static constexpr const wchar_t* kAppHost = L"app.scan360";

private:
    void OnControllerCreated(ICoreWebView2Controller* controller);
    void KeepZoom();  // 사용자가 직접 바꾼 배율을 기억한다
    void FitZoom();

    HWND parent_;
    Options options_;
    MessageHandler onMessage_;
    ReadyHandler onReady_;

    wil::com_ptr<ICoreWebView2Environment> env_;
    wil::com_ptr<ICoreWebView2Controller> controller_;
    wil::com_ptr<ICoreWebView2> webview_;
    EventRegistrationToken browserExitedToken_{};
    bool shuttingDown_ = false;
    std::vector<std::chrono::steady_clock::time_point> revived_;
    bool manualZoom_ = false;  // 사용자가 Ctrl+휠로 정한 배율을 쓰는 중
    double autoZoom_ = 1;      // 창 크기에 맞춰 정한 배율
    std::wstring runtimeVersion_;
    MediaServer media_;
};

}  // namespace scan360::app
