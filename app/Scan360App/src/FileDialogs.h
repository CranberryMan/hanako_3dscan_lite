#pragma once

#include <windows.h>

#include <filesystem>
#include <optional>
#include <vector>

namespace scan360::app {

// 물체를 찍은 사진 선택 대화상자 (여러 장)
std::vector<std::filesystem::path> PickPhotos(HWND owner);

// 프로젝트 파일 선택 대화상자 (.3dhanako, 본 프로그램 0.9.3까지가 만든 것은 project.json). start: 처음 보여 줄 폴더 (비어 있으면 마지막에 본 곳)
std::optional<std::filesystem::path> PickProject(HWND owner, const std::filesystem::path& start);

// 폴더 선택 대화상자
std::optional<std::filesystem::path> PickFolder(HWND owner, const wchar_t* title);

}  // namespace scan360::app
