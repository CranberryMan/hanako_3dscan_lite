#include "WebViewHost.h"

#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <shellapi.h>
#include <wrl.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>

#include "AppPaths.h"
#include "Language.h"

using Microsoft::WRL::Callback;

namespace scan360::app {

namespace {

std::string HrText(HRESULT hr) { return std::format("0x{:08X}", static_cast<unsigned>(hr)); }

// 사용자가 직접 정한 화면 배율
std::filesystem::path ZoomFile() { return AppPaths::DataDir() / L"ui_zoom.txt"; }

// 앱에 들어 있는 문서(ui\\*.html)에 적어 둔 주소인가. 그 밖의 주소는 브라우저로 열지 않는다
bool IsOurLink(std::wstring_view url) {
    if (!url.starts_with(L"https://")) return false;
    const std::string link = "href=\"" + WideToUtf8(url) + "\"";
    std::error_code ec;
    for (const auto& file : std::filesystem::directory_iterator(AppPaths::UiDir(), ec)) {
        if (file.path().extension() != L".html") continue;
        std::ifstream in(file.path(), std::ios::binary);
        const std::string page{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        if (page.find(link) != std::string::npos) return true;
    }
    return false;
}

}  // namespace

WebViewHost::WebViewHost(HWND parent, Options options) : parent_(parent), options_(std::move(options)) {}

WebViewHost::~WebViewHost() {
    if (controller_) controller_->Close();
}

HRESULT WebViewHost::Create(MessageHandler onMessage, ReadyHandler onReady) {
    onMessage_ = std::move(onMessage);
    onReady_ = std::move(onReady);

    wil::unique_cotaskmem_string version;
    if (SUCCEEDED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) && version) {
        runtimeVersion_ = version.get();
    }

    return CreateCoreWebView2EnvironmentWithOptions(
        nullptr, options_.userDataFolder.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(hr) || !env) {
                    Log::Error("WebView2 환경 생성 실패: " + HrText(hr));
                    return S_OK;
                }
                env_ = env;
                if (shuttingDown_) return S_OK;
                return env_->CreateCoreWebView2Controller(
                    parent_, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                                 [this](HRESULT hr2, ICoreWebView2Controller* controller) -> HRESULT {
                                     if (FAILED(hr2) || !controller) {
                                         Log::Error("WebView2 컨트롤러 생성 실패: " + HrText(hr2));
                                         return S_OK;
                                     }
                                     if (shuttingDown_) {
                                         controller->Close();
                                         return S_OK;
                                     }
                                     OnControllerCreated(controller);
                                     return S_OK;
                                 })
                                 .Get());
            })
            .Get());
}

void WebViewHost::OnControllerCreated(ICoreWebView2Controller* controller) {
    controller_ = controller;
    controller_->get_CoreWebView2(&webview_);

    // 흰 화면 깜빡임 방지: UI 배경색과 같은 어두운 색
    if (auto c2 = controller_.try_query<ICoreWebView2Controller2>()) {
        c2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, 0x1b, 0x1d, 0x23});
    }

    wil::com_ptr<ICoreWebView2Settings> settings;
    webview_->get_Settings(&settings);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_AreDevToolsEnabled(FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    // 화면 배율은 창 크기에 맞춘다 (FitZoom). Ctrl+휠이나 Ctrl + / -로 직접 바꾸면 그 값을 ui_zoom.txt에 두고 다음에도 쓴다.
    // Ctrl+0을 누르면 다시 창에 맞춘다. 브라우저 단축키를 껐으므로 글쇠는 화면(app.js)이 받아 StepZoom을 부른다.
    settings->put_IsZoomControlEnabled(TRUE);
    {
        std::ifstream in(ZoomFile());
        double z = 0;
        if (in >> z && z >= 0.25 && z <= 5.0) {
            manualZoom_ = true;
            controller_->put_ZoomFactor(z);
        }
    }
    {
        EventRegistrationToken zoomToken{};
        controller_->add_ZoomFactorChanged(
            Callback<ICoreWebView2ZoomFactorChangedEventHandler>([this](ICoreWebView2Controller*, IUnknown*) -> HRESULT {
                KeepZoom();  // 프로그램이 put_ZoomFactor로 바꿀 때는 이 이벤트가 오지 않는다
                return S_OK;
            }).Get(),
            &zoomToken);
    }
    if (auto s3 = settings.try_query<ICoreWebView2Settings3>()) {
        s3->put_AreBrowserAcceleratorKeysEnabled(FALSE);  // F5 새로고침, Ctrl+F 등
    }

    // UI 폴더를 가상 호스트로 매핑: https://app.scan360/index.html
    if (auto wv3 = webview_.try_query<ICoreWebView2_3>()) {
        const HRESULT hr = wv3->SetVirtualHostNameToFolderMapping(kAppHost, options_.uiFolder.c_str(),
                                                                   COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
        if (FAILED(hr)) Log::Error("UI 폴더 매핑 실패: " + HrText(hr));
    }

    // 열린 프로젝트의 파일: https://media.scan360/project/
    if (const HRESULT hr = media_.Attach(webview_.get(), env_.get(), std::wstring(L"https://") + kAppHost); FAILED(hr)) {
        Log::Error("프로젝트 파일 내보내기 준비 실패: " + HrText(hr));
    }

    // 외부 사이트로의 이동과 새 창 열기를 막는다 (UI는 로컬 파일만 쓴다). 사용법에 적은 페이지만 눌렀을 때 사용자의 브라우저로 연다
    EventRegistrationToken token{};
    webview_->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                wil::unique_cotaskmem_string uri;
                args->get_Uri(&uri);
                const std::wstring_view u = uri.get();
                const std::wstring allowed = std::wstring(L"https://") + kAppHost + L"/";
                if (!u.starts_with(allowed)) {
                    Log::Warn("허용되지 않은 이동 차단: " + WideToUtf8(u));
                    args->put_Cancel(TRUE);
                }
                return S_OK;
            })
            .Get(),
        &token);
    webview_->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                args->put_Handled(TRUE);
                wil::unique_cotaskmem_string uri;
                BOOL clicked = FALSE;
                if (SUCCEEDED(args->get_Uri(&uri)) && SUCCEEDED(args->get_IsUserInitiated(&clicked)) && clicked && IsOurLink(uri.get()))
                    ShellExecuteW(nullptr, L"open", uri.get(), nullptr, nullptr, SW_SHOWNORMAL);
                return S_OK;
            })
            .Get(),
        &token);

    webview_->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                // 우리 UI에서 온 메시지만 받는다
                wil::unique_cotaskmem_string source;
                args->get_Source(&source);
                const std::wstring allowed = std::wstring(L"https://") + kAppHost + L"/";
                if (!source || !std::wstring_view(source.get()).starts_with(allowed)) return S_OK;

                wil::unique_cotaskmem_string json;
                if (SUCCEEDED(args->get_WebMessageAsJson(&json)) && json && onMessage_) onMessage_(json.get());
                return S_OK;
            })
            .Get(),
        &token);

    webview_->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                args->get_ProcessFailedKind(&kind);
                Log::Error(std::format("WebView2 프로세스 오류 (kind={})", static_cast<int>(kind)));
                // 이 둘은 빈 화면이 남는다. 나머지(그래픽, 소리 등)는 WebView2가 스스로 다시 띄운다.
                // 이벤트를 받는 도중에는 화면을 다시 만들 수 없으므로 창에 맡긴다
                if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED || kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED)
                    PostMessageW(parent_, kRevive, static_cast<WPARAM>(kind), 0);
                return S_OK;
            })
            .Get(),
        &token);

    Resize();
    webview_->Navigate((std::wstring(L"https://") + kAppHost + L"/index.html?lang=" + Utf8ToWide(Language::Current())).c_str());
    Log::Info("WebView2 준비 완료 (런타임 " + WideToUtf8(runtimeVersion_) + ")");
    if (onReady_) onReady_();
}

void WebViewHost::Resize() {
    if (!controller_) return;
    RECT rc{};
    GetClientRect(parent_, &rc);
    controller_->put_Bounds(rc);
    FitZoom();
}

// 창이 1920×1000보다 크면 그만큼 화면을 키운다. 4K 화면에서도 글자와 단추가 1920×1080에서와 같은 비율로 보인다.
void WebViewHost::FitZoom() {
    RECT rc{};
    if (!controller_ || manualZoom_ || !GetClientRect(parent_, &rc) || !rc.right || !rc.bottom) return;  // 최소화하면 크기가 0이다
    const double dots = GetDpiForWindow(parent_) / 96.0;  // Windows의 화면 배율은 WebView2가 이미 곱한다
    const double fit = std::min(rc.right / (1920 * dots), rc.bottom / (1000 * dots));
    const double zoom = std::clamp(std::round(fit * 20) / 20, 1.0, 3.0);
    if (zoom == autoZoom_) return;
    autoZoom_ = zoom;
    controller_->put_ZoomFactor(zoom);
}

void WebViewHost::StepZoom(int step) {
    double z = 1;
    if (!controller_ || FAILED(controller_->get_ZoomFactor(&z))) return;
    if (step) {
        controller_->put_ZoomFactor(std::clamp(std::round(z * (step > 0 ? 1.1 : 1 / 1.1) * 20) / 20, 0.5, 3.0));
        KeepZoom();
        return;
    }
    std::error_code ec;
    std::filesystem::remove(ZoomFile(), ec);
    manualZoom_ = false;
    autoZoom_ = 0;
    FitZoom();
}

void WebViewHost::KeepZoom() {
    double z = 1;
    if (shuttingDown_ || !controller_ || FAILED(controller_->get_ZoomFactor(&z))) return;
    manualZoom_ = true;
    std::ofstream(ZoomFile()) << z;
}

void WebViewHost::PostJson(const std::wstring& json) {
    if (webview_ && !shuttingDown_) webview_->PostWebMessageAsJson(json.c_str());
}

bool WebViewHost::Revive(int kind) {
    if (shuttingDown_) return true;
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(revived_, [&](const auto& t) { return now - t > std::chrono::minutes(2); });
    if (revived_.size() >= 3) return false;
    revived_.push_back(now);
    Log::Warn("화면을 다시 띄움");
    if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED && webview_) return SUCCEEDED(webview_->Reload());
    webview_.reset();
    if (controller_) controller_->Close();
    controller_.reset();
    env_.reset();
    return SUCCEEDED(Create(MessageHandler(onMessage_), ReadyHandler(onReady_)));
}

void WebViewHost::Shutdown(std::function<void()> onExited) {
    if (shuttingDown_) return;
    shuttingDown_ = true;

    // BrowserProcessExited: 브라우저 프로세스 그룹이 끝나고 UDF를 포함한 자원을 놓은 뒤에 발생한다.
    auto env5 = env_ ? env_.try_query<ICoreWebView2Environment5>() : nullptr;
    if (env5) {
        env5->add_BrowserProcessExited(
            Callback<ICoreWebView2BrowserProcessExitedEventHandler>(
                [this, onExited](ICoreWebView2Environment*, ICoreWebView2BrowserProcessExitedEventArgs*) -> HRESULT {
                    Log::Info("WebView2 브라우저 프로세스 종료 확인");
                    if (auto e5 = env_.try_query<ICoreWebView2Environment5>()) {
                        e5->remove_BrowserProcessExited(browserExitedToken_);
                    }
                    if (onExited) onExited();
                    return S_OK;
                })
                .Get(),
            &browserExitedToken_);
    }

    webview_.reset();
    if (controller_) {
        controller_->Close();
        controller_.reset();
    }

    // 환경이 아직 없거나(생성 실패/생성 전) 이벤트를 지원하지 않으면 바로 진행
    if (!env5 && onExited) onExited();
}

}  // namespace scan360::app
