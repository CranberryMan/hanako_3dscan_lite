#include "MainWindow.h"

#include "AppPaths.h"
#include "Bridge.h"
#include "Language.h"
#include "Trouble.h"
#include "WebViewHost.h"

#include "scan360/Log.h"

#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>

namespace scan360::app {

namespace {
constexpr const wchar_t* kClassName = L"HanakoLiteMainWindow";
constexpr COLORREF kBackground = RGB(0x1b, 0x1d, 0x23);

// 처음 여는 창의 자리와 크기: 마우스가 있는 모니터의 가운데에 16:9로, 작업 영역의 90%
RECT FirstWindow() {
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const RECT& area = monitor.rcWork;
    const int width = area.right - area.left, height = area.bottom - area.top;
    const int h = (std::min)(height * 9 / 10, width * 81 / 160), w = h * 16 / 9;
    const int x = area.left + (width - w) / 2, y = area.top + (height - h) / 2;
    return {x, y, x + w, y + h};
}

// 1920×1080이나 그보다 작은 화면. 창틀과 작업 표시줄을 빼면 남는 자리가 빠듯하므로 처음부터 화면에 꽉 채운다
bool SmallScreen(HWND hwnd) {
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    return (monitor.rcWork.bottom - monitor.rcWork.top) * 96 < 1100 * static_cast<LONG>(GetDpiForWindow(hwnd));
}
}  // namespace

MainWindow::MainWindow() = default;
MainWindow::~MainWindow() = default;

bool MainWindow::Create(HINSTANCE instance, int showCommand) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &MainWindow::WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(kBackground);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));  // Scan360App.rc
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    const RECT first = FirstWindow();
    hwnd_ = CreateWindowExW(0, kClassName, Language::ProgramName().c_str(), WS_OVERLAPPEDWINDOW, first.left, first.top, first.right - first.left,
                            first.bottom - first.top, nullptr, nullptr, instance, this);
    if (!hwnd_) return false;

    // 어두운 제목 표시줄 (Windows 11)
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    ShowWindow(hwnd_, showCommand == SW_SHOWNORMAL || showCommand == SW_SHOWDEFAULT ? (SmallScreen(hwnd_) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL) : showCommand);
    UpdateWindow(hwnd_);
    return true;
}

void MainWindow::ReleaseWebView() {
    bridge_.reset();
    host_.reset();
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void MainWindow::OnCreate() {
    WebViewHost::Options opts;
    opts.userDataFolder = AppPaths::WebViewUserDataFolder();
    opts.uiFolder = AppPaths::UiDir();
    host_ = std::make_unique<WebViewHost>(hwnd_, opts);
    bridge_ = std::make_unique<Bridge>(hwnd_, *host_);
    bridge_->OpenFromCommandLine();

    // 로그를 UI로도 흘려보낸다 (어느 스레드에서 와도 Bridge가 UI 스레드로 넘김)
    Bridge* bridge = bridge_.get();
    Log::SetSink([bridge](LogLevel level, const std::string& line) {
        bridge->PostEvent("log", {{"level", ToString(level)}, {"line", line}});
    });

    const HRESULT hr = host_->Create([bridge](const std::wstring& json) { bridge->OnMessage(json); }, nullptr);
    if (FAILED(hr)) {
        Log::Error("WebView2를 시작할 수 없음. WebView2 런타임이 설치되어 있는지 확인 필요.");
        const std::wstring text = Language::Text(L"화면을 그리는 Microsoft Edge WebView2 런타임이 없어 시작할 수 없습니다.\n"
                                                 L"[확인]을 누르면 Microsoft의 내려받기 화면을 엽니다. 설치한 뒤 다시 켜 주세요.");
        if (MessageBoxW(hwnd_, text.c_str(), Language::ProgramName().c_str(), MB_OKCANCEL | MB_ICONERROR) == IDOK)
            ShellExecuteW(hwnd_, L"open", L"https://developer.microsoft.com/microsoft-edge/webview2/", nullptr, nullptr, SW_SHOWNORMAL);
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
}

// 도는 계산을 실수로 닫아 버리지 않게 묻는다. 계산이 멈추기까지 몇 초 걸릴 수 있으므로 창이 굳지 않게 타이머로 기다린다
void MainWindow::RequestClose() {
    if (closing_ || asking_ || stopping_) return;
    const std::wstring job = bridge_ ? bridge_->RunningJob() : std::wstring();
    if (job.empty()) {
        BeginClose();
        return;
    }
    asking_ = true;
    const std::wstring text =
        Language::Text(L"아직 계산하고 있습니다:") + L" " + Language::Text(job) +
        Language::Text(L"\n\n지금 닫으면 계산이 멈춥니다. 끝난 단계는 그대로 남고, 하던 단계만 다시 하게 됩니다.\n\n멈추고 닫을까요?");
    const int answer = MessageBoxW(hwnd_, text.c_str(), Language::ProgramName().c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
    asking_ = false;
    if (answer != IDYES || !IsWindow(hwnd_)) return;
    stopping_ = true;
    SetWindowTextW(hwnd_, Language::Text(L"계산을 멈추는 중입니다. 곧 닫힙니다").c_str());
    bridge_->CancelJob();
    SetTimer(hwnd_, kStopTimer, 100, nullptr);
}

void MainWindow::BeginClose() {
    if (closing_) return;
    closing_ = true;
    if (bridge_) bridge_->StopJob();  // 실행 중인 처리 작업을 취소하고 끝나길 기다린다
    Log::SetSink(nullptr);  // 종료 중에는 UI로 로그를 보내지 않음
    Log::Info("종료 시작: WebView2 닫는 중");
    SetTimer(hwnd_, kShutdownTimer, kShutdownTimeoutMs, nullptr);
    if (host_) {
        HWND hwnd = hwnd_;
        host_->Shutdown([hwnd] { DestroyWindow(hwnd); });
    } else {
        DestroyWindow(hwnd_);
    }
}

LRESULT MainWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            OnCreate();
            return 0;
        case WM_SIZE:
            if (host_) host_->Resize();
            return 0;
        case WM_DPICHANGED: {
            const auto* r = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            const auto scaled = [&](LONG v) { return MulDiv(v, static_cast<int>(GetDpiForWindow(hwnd_)), 96); };
            mmi->ptMinTrackSize = {scaled(960), scaled(600)};
            return 0;
        }
        case Bridge::kPostMessage:
            if (bridge_) {
                bridge_->DeliverQueued(lParam);
            } else {
                delete reinterpret_cast<std::wstring*>(lParam);
            }
            return 0;
        case WebViewHost::kRevive:
            if (host_ && !host_->Revive(static_cast<int>(wParam)) && !lost_) {
                lost_ = true;
                Log::Error("화면이 거듭 꺼져 다시 띄우지 않음");
                const std::wstring text = Language::Text(L"화면을 그리는 부분이 거듭 꺼져 다시 띄우지 못했습니다.\n"
                                                         L"계산하던 것이 있으면 이 창을 그대로 두세요. 끝까지 계산합니다.\n"
                                                         L"그다음 컴퓨터를 다시 켜거나 그래픽 드라이버를 새로 깐 뒤 프로그램을 켜 주세요.");
                MessageBoxW(hwnd_, text.c_str(), Language::ProgramName().c_str(), MB_OK | MB_ICONERROR);
            }
            return 0;
        case WM_CLOSE:
            RequestClose();
            return 0;
        case WM_QUERYENDSESSION:
            // Windows를 끄거나 다시 시작할 때도 계산 중이라고 알린다. 사용자가 그래도 끄면 막지 않는다
            if (bridge_ && !bridge_->RunningJob().empty()) {
                ShutdownBlockReasonCreate(hwnd_, Language::Text(L"3D 계산이 돌고 있습니다. 지금 끄면 하던 계산이 멈춥니다.").c_str());
                return FALSE;
            }
            ShutdownBlockReasonDestroy(hwnd_);
            return TRUE;
        case WM_ENDSESSION:  // Windows가 꺼진다. 이 뒤로는 아무 때나 멈추므로 갑자기 꺼진 것으로 보이지 않게 여기서 지운다
            if (wParam) Trouble::EndRun();
            return 0;
        case WM_TIMER:
            if (wParam == kStopTimer) {
                if (bridge_ && !bridge_->RunningJob().empty()) return 0;
                KillTimer(hwnd_, kStopTimer);
                BeginClose();
                return 0;
            }
            if (wParam == kShutdownTimer) {
                Log::Warn("WebView2 종료 대기 시간 초과, 강제로 진행");
                DestroyWindow(hwnd_);
            }
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kShutdownTimer);
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }
}

}  // namespace scan360::app
