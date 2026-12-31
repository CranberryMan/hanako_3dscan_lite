#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace scan360 {

// 프로젝트 폴더 하나 = 물체 하나. 폴더 안에 무엇이 있는지는 Objects.h에 적었다.
//   <project>/<폴더 이름>.3dhanako   프로젝트 파일 (JSON). 다시 열 때 이것을 고른다. 이름은 바꿔도 된다
// 프로젝트 파일에는 만들기와 내보내기를 언제 시작해 언제 끝냈고 어느 폴더에 두었는지("stages"), 하다 만 일("running", "stopped")을
// 적는다. 결과를 다시 만들어야 하는지는 여기가 아니라 object.json으로 판단한다 (Objects.cpp).
//
// 파일의 모양은 본 프로그램(하나코의 포토그라메트리)의 물체 프로젝트와 똑같다. 어느 쪽에서 만들어도 다른 쪽에서 열 수 있고, 여기서 만든
// 물체를 본 프로그램에서 방에 넣을 수 있다. 고칠 때 이것을 깨지 말 것.
// 본 프로그램 0.9.3까지는 project.json이었다. 그런 폴더를 열면 같은 내용으로 .3dhanako를 만들고, project.json은 그대로 둔다
class Project {
public:
    // 새 프로젝트 폴더와 프로젝트 파일을 만든다.
    static std::optional<Project> Create(const std::filesystem::path& dir, std::string* error = nullptr);
    // 기존 프로젝트를 연다. at = 프로젝트 파일이나 그것이 든 폴더.
    // 고른 프로젝트 파일이 혼자 다른 곳(바탕 화면 등)에 있으면 그 안에 적힌 폴더를 연다.
    static std::optional<Project> Open(const std::filesystem::path& at, std::string* error = nullptr);
    // 폴더 안의 프로젝트 파일. 예전에 만든 폴더면 project.json, 프로젝트가 없으면 빈 경로
    static std::filesystem::path FileIn(const std::filesystem::path& dir);

    // 단계를 시작하고 끝낸 때를 프로젝트 파일에 적는다. 적지 못해도 계산은 그대로 한다. stage: object(만들기) | export
    void NoteStart(const std::string& stage) const;
    void NoteDone(const std::string& stage) const;
    void NoteStopped(const std::string& why) const;  // 하던 단계가 있으면 끝내지 못한 까닭 (취소는 "cancelled")

    const std::filesystem::path& Dir() const { return dir_; }
    // UTF-8 JSON 문자열로 (UI 전달용)
    std::string ToJson() const;

private:
    std::filesystem::path dir_, file_;
};

}  // namespace scan360
