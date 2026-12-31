#pragma once

#include <windows.h>

#include <memory>

namespace scan360::app {

class WebViewHost;
class Bridge;

// 최상위 Win32 창. WebView2를 클라이언트 영역 전체에 띄운다.
//
// 종료 순서 (WebView2 찌꺼기 정리를 위해 중요):
//   WM_CLOSE → WebViewHost::Shutdown() → 브라우저 프로세스 종료 이벤트 → DestroyWindow
//   → 메시지 루프 종료 → main()에서 사용자 데이터 폴더 삭제
//   이벤트가 오지 않을 때를 대비해 5초 타이머로 강제 진행한다.
class MainWindow {
public:
    MainWindow();
    ~MainWindow();

    bool Create(HINSTANCE instance, int showCommand);
    HWND Handle() const { return hwnd_; }

    // 메시지 루프가 끝난 뒤 WebView2 객체를 모두 놓는다 (폴더 삭제 전에 호출)
    void ReleaseWebView();

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void OnCreate();
    void RequestClose();  // 계산이 도는 중이면 먼저 묻는다
    void BeginClose();

    HWND hwnd_ = nullptr;
    std::unique_ptr<WebViewHost> host_;
    std::unique_ptr<Bridge> bridge_;
    bool closing_ = false;
    bool asking_ = false;    // "멈추고 닫을까요?"를 띄워 둔 동안
    bool stopping_ = false;  // 계산이 멈추기를 기다리는 동안
    bool lost_ = false;      // 화면을 되살리지 못했다고 이미 알렸다

    static constexpr UINT_PTR kShutdownTimer = 1;
    static constexpr UINT kShutdownTimeoutMs = 5000;
    static constexpr UINT_PTR kStopTimer = 2;
};

}  // namespace scan360::app
