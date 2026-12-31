#pragma once

#include <filesystem>
#include <functional>
#include <string>

#include "scan360/Progress.h"

namespace scan360 {

// 자식 프로세스를 돌리며 표준 출력·오류를 줄 단위로 넘긴다 (Splat.cpp). 취소되면 프로세스 트리를 끝내고 CancelledError.
// 앱이 죽어도 자식이 남지 않게 job object에 넣는다. 반환: 종료 코드
unsigned long RunChildProcess(const std::filesystem::path& exe, const std::wstring& args, const std::filesystem::path& workDir,
                              const std::function<void(const std::string&)>& onLine, Progress& progress);

}  // namespace scan360
