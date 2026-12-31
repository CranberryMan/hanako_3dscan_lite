#pragma once
// 화면 언어 (한국어, 일본어). 소스에는 한국어만 적고, 일본어는 화면과 같은 사전(ui\ja.js)에서 찾는다.
// 화면 속 글은 ui\lang.js가 바꾼다. 여기서는 Windows가 그리는 글(창 제목, 묻는 창, 파일 고르는 창)만 바꾼다.
// 모두 UI 스레드에서 부른다.

#include <string>
#include <string_view>

namespace scan360::app::Language {

// "ko" 또는 "ja". 처음에는 Windows의 표시 언어를 따르고, 한 번 고르면 ui_lang.txt에 적어 다음에도 쓴다
const std::string& Current();
void Set(const std::string& code);

// 지금 언어로 적은 이 프로그램의 이름 (창 제목)
std::wstring ProgramName();

// 지금 언어의 글. 여러 줄이면 줄마다 찾고, 사전에 없는 줄은 그대로 둔다
std::wstring Text(std::wstring_view ko);

}  // namespace scan360::app::Language
