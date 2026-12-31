#pragma once
// 이 프로그램의 이름들. 본 프로그램(하나코의 포토그라메트리)과 함께 켜도 서로의 파일을 건드리지 않게 모두 다르다.
// 프로젝트 파일(.3dhanako), 잠금 파일, Unity 패키지 안의 이름은 일부러 같게 둔다: 여기서 만든 물체를 본 프로그램의 방에 넣을 수 있고,
// 같은 프로젝트를 두 프로그램에서 함께 고치지 못한다

namespace scan360::app::names {

inline constexpr wchar_t kKorean[] = L"하나코의 포토그라메트리 lite";
inline constexpr wchar_t kJapanese[] = L"はなこのフォトグラメトリ lite";
// 켜는 프로그램(.exe), 나눠 주는 폴더와 ZIP, 작업 기록과 보낼 기록 파일, %TEMP%와 %LOCALAPPDATA% 안의 폴더
inline constexpr wchar_t kPackage[] = L"hanako_photogra_lite";
inline constexpr wchar_t kApp[] = L"HanakoLite.exe";  // 켜는 프로그램이 부르는 앱 본체

}  // namespace scan360::app::names
