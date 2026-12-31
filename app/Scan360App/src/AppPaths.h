#pragma once

#include <filesystem>

namespace scan360::app::AppPaths {

// 실행 파일이 있는 폴더 (예: app\bin\Release)
std::filesystem::path ExeDir();

// UI 파일 폴더 (실행 파일 옆의 ui\)
std::filesystem::path UiDir();

// 앱이 기억할 것(최근 프로젝트, 화면 크기, 언어)과 로그를 두는 폴더. 실행 파일 폴더에 쓸 수 없으면 %LOCALAPPDATA%\hanako_photogra_lite
std::filesystem::path DataDir();

// 앱 로그 폴더 (DataDir의 logs\). WebView2 찌꺼기와 달리 종료 후에도 남긴다.
std::filesystem::path LogDir();
std::filesystem::path LogFile();

// 이번 실행의 WebView2 사용자 데이터 폴더 (main에서 한 번 설정)
void SetWebViewUserDataFolder(const std::filesystem::path& p);
const std::filesystem::path& WebViewUserDataFolder();

}  // namespace scan360::app::AppPaths
