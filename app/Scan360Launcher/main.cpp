// 나눠 주는 폴더 맨 위에 두는 작은 실행 파일 (hanako_photogra_lite.exe). app 폴더의 앱 본체를 켜고 끝난다.
// 탐색기에서 프로젝트 파일(.3dhanako)을 이 파일로 열면 그 경로를 그대로 넘긴다
#include <windows.h>

#include <filesystem>
#include <string>

#include "../Scan360App/src/Names.h"

namespace names = scan360::app::names;

int APIENTRY wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ LPWSTR arguments, _In_ int) {
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    const auto app = std::filesystem::path(self).parent_path() / L"app" / names::kApp;
    std::wstring command = L"\"" + app.wstring() + L"\" " + arguments;
    STARTUPINFOW start{sizeof(start)};
    PROCESS_INFORMATION child{};
    if (CreateProcessW(app.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, app.parent_path().c_str(), &start, &child)) {
        AllowSetForegroundWindow(child.dwProcessId);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        return 0;
    }
    // ZIP 안에서 바로 누르면 이 파일만 임시 폴더에 풀려 app 폴더가 없다
    const bool japanese = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE;
    const std::wstring me = names::kPackage;
    const std::wstring text = japanese ? L"appフォルダーのプログラムを起動できませんでした。\nZIPファイルをすべて展開してから、展開したフォルダーの " + me + L" を起動してください。"
                                       : L"app 폴더의 프로그램을 켜지 못했습니다.\nZIP 파일을 모두 푼 뒤, 푼 폴더의 " + me + L"를 실행해 주세요.";
    MessageBoxW(nullptr, text.c_str(), japanese ? names::kJapanese : names::kKorean, MB_OK | MB_ICONERROR);
    return 1;
}
