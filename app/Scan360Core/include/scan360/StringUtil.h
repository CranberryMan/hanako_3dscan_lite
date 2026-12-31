#pragma once

#include <string>
#include <string_view>

namespace scan360 {

// UTF-8 <-> UTF-16 변환 (Win32 API는 UTF-16, UI/JSON은 UTF-8)
std::wstring Utf8ToWide(std::string_view utf8);
std::string WideToUtf8(std::wstring_view wide);

}  // namespace scan360
