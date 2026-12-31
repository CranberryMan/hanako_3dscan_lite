#include "FileDialogs.h"

#include "Language.h"

#include <shobjidl_core.h>
#include <wil/com.h>
#include <wil/resource.h>

namespace scan360::app {

namespace {

std::optional<std::filesystem::path> ShowDialog(IFileOpenDialog* dialog, HWND owner) {
    if (FAILED(dialog->Show(owner))) return std::nullopt;  // 취소 포함
    wil::com_ptr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item))) return std::nullopt;
    wil::unique_cotaskmem_string path;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return std::nullopt;
    return std::filesystem::path(path.get());
}

}  // namespace

std::vector<std::filesystem::path> PickPhotos(HWND owner) {
    std::vector<std::filesystem::path> out;
    auto dialog = wil::CoCreateInstanceNoThrow<IFileOpenDialog>(CLSID_FileOpenDialog);
    if (!dialog) return out;
    const std::wstring photos = Language::Text(L"사진 (*.jpg;*.png;*.heic;*.tif;*.webp;*.bmp)"), all = Language::Text(L"모든 파일 (*.*)");
    const COMDLG_FILTERSPEC filters[] = {
        {photos.c_str(), L"*.jpg;*.jpeg;*.png;*.heic;*.heif;*.tif;*.tiff;*.webp;*.bmp"},
        {all.c_str(), L"*.*"},
    };
    dialog->SetFileTypes(ARRAYSIZE(filters), filters);
    dialog->SetTitle(Language::Text(L"물체를 찍은 사진 고르기 (Ctrl+A로 모두 고를 수 있습니다)").c_str());
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT);
    wil::com_ptr<IShellItemArray> items;
    DWORD count = 0;
    if (FAILED(dialog->Show(owner)) || FAILED(dialog->GetResults(&items)) || FAILED(items->GetCount(&count))) return out;
    for (DWORD i = 0; i < count; ++i) {
        wil::com_ptr<IShellItem> item;
        wil::unique_cotaskmem_string path;
        if (SUCCEEDED(items->GetItemAt(i, &item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) out.emplace_back(path.get());
    }
    return out;
}

std::optional<std::filesystem::path> PickProject(HWND owner, const std::filesystem::path& start) {
    auto dialog = wil::CoCreateInstanceNoThrow<IFileOpenDialog>(CLSID_FileOpenDialog);
    if (!dialog) return std::nullopt;
    const std::wstring projects = Language::Text(L"프로젝트 (*.3dhanako)");
    const COMDLG_FILTERSPEC filter{projects.c_str(), L"*.3dhanako;project.json"};
    dialog->SetFileTypes(1, &filter);
    dialog->SetTitle(Language::Text(L"물체 프로젝트 파일 선택 (.3dhanako)").c_str());
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    wil::com_ptr<IShellItem> folder;
    if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&folder)))) dialog->SetFolder(folder.get());
    return ShowDialog(dialog.get(), owner);
}

std::optional<std::filesystem::path> PickFolder(HWND owner, const wchar_t* title) {
    auto dialog = wil::CoCreateInstanceNoThrow<IFileOpenDialog>(CLSID_FileOpenDialog);
    if (!dialog) return std::nullopt;
    dialog->SetTitle(Language::Text(title).c_str());
    DWORD flags = 0;
    dialog->GetOptions(&flags);
    dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    return ShowDialog(dialog.get(), owner);
}

}  // namespace scan360::app
