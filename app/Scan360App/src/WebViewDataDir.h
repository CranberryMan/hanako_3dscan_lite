#pragma once

#include <chrono>
#include <filesystem>

// WebView2 사용자 데이터 폴더(UDF) 관리.
//
// WebView2는 실행 중에 캐시, 쿠키, GPU 캐시, 크래시 덤프 등을 UDF에 쓴다.
// 이 프로그램은 UDF를 %TEMP%\hanako_photogra_lite\wv2-<PID> 로 두고, 프로그램이 끝날 때 통째로 지운다.
// 비정상 종료로 남은 폴더는 다음 실행 때 CleanupStale()이 지운다.
namespace scan360::app::WebViewDataDir {

// 이번 실행용 UDF 경로를 만들고 반환한다. 예: C:\Users\...\AppData\Local\Temp\hanako_photogra_lite\wv2-12345
std::filesystem::path Prepare();

// 이전 실행이 남긴 wv2-<PID> 폴더 중, 해당 PID가 더 이상 HanakoLite로 살아 있지 않은 것을 지운다.
// 지운 폴더 수를 반환한다.
int CleanupStale();

// 폴더를 재귀 삭제한다. 브라우저 프로세스가 파일을 늦게 놓는 경우를 대비해 timeout까지 재시도한다.
// 성공하면 true. 위의 hanako_photogra_lite 폴더가 비면 그것도 지운다.
bool DeleteWithRetry(const std::filesystem::path& dir, std::chrono::milliseconds timeout);

}  // namespace scan360::app::WebViewDataDir
