// 진입점: COM 초기화 → 이전 WebView2 찌꺼기 정리 → 창 생성 → 메시지 루프 → 이번 실행의 WebView2 폴더 삭제

#include <windows.h>
#include <objbase.h>

#include "AppPaths.h"
#include "CudaRuntime.h"
#include "MainWindow.h"
#include "Names.h"
#include "Trouble.h"
#include "WebViewDataDir.h"

#include "scan360/Log.h"
#include "scan360/StringUtil.h"
#include "scan360/Version.h"

#include <chrono>
#include <format>

using namespace scan360;
using namespace scan360::app;

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int showCommand) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;

    Log::SetFile(AppPaths::LogFile());
    Trouble::CatchCrash(AppPaths::LogFile());
    Trouble::BeginRun(AppPaths::LogDir());
    Log::Info(std::format("===== {} {} 시작 =====", WideToUtf8(names::kPackage), kAppVersion));

    // 0) CUDA DLL 폴더를 PATH에 추가 (ceres DLL은 찍은 자리를 셈할 때 지연 로드된다)
    CudaRuntime::Prepare();

    // 1) 비정상 종료 등으로 남은 이전 WebView2 폴더 정리
    WebViewDataDir::CleanupStale();

    // 2) 이번 실행용 WebView2 사용자 데이터 폴더
    const auto userDataFolder = WebViewDataDir::Prepare();
    AppPaths::SetWebViewUserDataFolder(userDataFolder);
    Log::Info("WebView2 데이터 폴더: " + WideToUtf8(userDataFolder.wstring()));

    int exitCode = 0;
    {
        MainWindow window;
        if (!window.Create(instance, showCommand)) {
            Log::Error("창 생성 실패");
            exitCode = 1;
        } else {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            exitCode = static_cast<int>(msg.wParam);
        }
        // 3) WebView2 COM 객체를 모두 놓아야 폴더 잠금이 풀린다
        window.ReleaseWebView();
    }

    // 4) 이번 실행의 WebView2 폴더 삭제
    WebViewDataDir::DeleteWithRetry(userDataFolder, std::chrono::seconds(10));

    Log::Info("===== 종료 =====");
    Trouble::EndRun();
    CoUninitialize();
    return exitCode;
}
