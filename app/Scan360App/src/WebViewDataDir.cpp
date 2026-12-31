#include "WebViewDataDir.h"

#include "Names.h"

#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <windows.h>

#include <format>
#include <string>
#include <thread>

namespace scan360::app::WebViewDataDir {

namespace fs = std::filesystem;

namespace {

constexpr std::wstring_view kPrefix = L"wv2-";

fs::path RootDir() {
    wchar_t buf[MAX_PATH + 1]{};
    const DWORD n = GetTempPathW(MAX_PATH + 1, buf);
    fs::path temp = (n > 0) ? fs::path(std::wstring(buf, n)) : fs::temp_directory_path();
    return temp / names::kPackage;
}

// PID가 살아 있고, 그 실행 파일 이름이 현재 실행 파일과 같으면 true
bool IsOurProcessAlive(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD exitCode = 0;
    bool alive = GetExitCodeProcess(h, &exitCode) && exitCode == STILL_ACTIVE;
    if (alive) {
        wchar_t other[MAX_PATH]{};
        DWORD len = MAX_PATH;
        wchar_t self[MAX_PATH]{};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        if (QueryFullProcessImageNameW(h, 0, other, &len)) {
            alive = _wcsicmp(fs::path(other).filename().c_str(), fs::path(self).filename().c_str()) == 0;
        }
    }
    CloseHandle(h);
    return alive;
}

void RemoveRootIfEmpty() {
    std::error_code ec;
    const fs::path root = RootDir();
    if (fs::exists(root, ec) && fs::is_empty(root, ec)) fs::remove(root, ec);
}

}  // namespace

fs::path Prepare() {
    const fs::path dir = RootDir() / std::format(L"{}{}", kPrefix, GetCurrentProcessId());
    std::error_code ec;
    fs::remove_all(dir, ec);  // 같은 PID가 재사용된 경우를 대비
    fs::create_directories(dir, ec);
    return dir;
}

int CleanupStale() {
    int removed = 0;
    std::error_code ec;
    const fs::path root = RootDir();
    if (!fs::exists(root, ec)) return 0;

    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (!entry.is_directory()) continue;
        const std::wstring name = entry.path().filename().wstring();
        if (!name.starts_with(kPrefix)) continue;

        DWORD pid = 0;
        try {
            pid = static_cast<DWORD>(std::stoul(name.substr(kPrefix.size())));
        } catch (...) {
            continue;
        }
        if (pid == GetCurrentProcessId() || IsOurProcessAlive(pid)) continue;

        std::error_code rmEc;
        fs::remove_all(entry.path(), rmEc);
        if (!rmEc) {
            ++removed;
            Log::Info("이전 실행이 남긴 WebView2 폴더 삭제: " + WideToUtf8(entry.path().wstring()));
        } else {
            Log::Warn("이전 WebView2 폴더 삭제 실패: " + WideToUtf8(entry.path().wstring()) + " (" + rmEc.message() + ")");
        }
    }
    return removed;
}

bool DeleteWithRetry(const fs::path& dir, std::chrono::milliseconds timeout) {
    using clock = std::chrono::steady_clock;
    const auto deadline = clock::now() + timeout;
    std::error_code ec;
    int attempt = 0;
    while (true) {
        ++attempt;
        ec.clear();
        fs::remove_all(dir, ec);
        if (!ec && !fs::exists(dir)) {
            Log::Info(std::format("WebView2 데이터 폴더 삭제 완료 (시도 {}회)", attempt));
            RemoveRootIfEmpty();
            return true;
        }
        if (clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Log::Warn("WebView2 데이터 폴더 삭제 실패, 다음 실행 때 다시 시도함: " + WideToUtf8(dir.wstring()) + " (" + ec.message() + ")");
    return false;
}

}  // namespace scan360::app::WebViewDataDir
