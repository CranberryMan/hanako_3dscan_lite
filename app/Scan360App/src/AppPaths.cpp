#include "AppPaths.h"

#include "Names.h"

#include <windows.h>

#include <shlobj.h>

#include <string>

namespace scan360::app::AppPaths {

namespace fs = std::filesystem;

namespace {
fs::path g_userDataFolder;
}

fs::path ExeDir() {
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n < buf.size()) {
            buf.resize(n);
            break;
        }
        buf.resize(buf.size() * 2);
    }
    return fs::path(buf).parent_path();
}

fs::path UiDir() { return ExeDir() / L"ui"; }
fs::path LogDir() { return DataDir() / L"logs"; }
fs::path LogFile() { return LogDir() / (std::wstring(names::kPackage) + L".log"); }

fs::path DataDir() {
    static const fs::path dir = [] {
        fs::path exe = ExeDir();
        const fs::path probe = exe / (L"write_" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
        const HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            return exe;
        }
        PWSTR local = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) exe = fs::path(local) / names::kPackage;
        CoTaskMemFree(local);
        std::error_code ec;
        fs::create_directories(exe, ec);
        return exe;
    }();
    return dir;
}

void SetWebViewUserDataFolder(const fs::path& p) { g_userDataFolder = p; }
const fs::path& WebViewUserDataFolder() { return g_userDataFolder; }

}  // namespace scan360::app::AppPaths
