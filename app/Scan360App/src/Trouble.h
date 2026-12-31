#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// 문제를 알아차리고 남에게 알리는 것들: 묶음에서 빠진 파일, 갑자기 꺼진 자리, 개인 정보를 가린 기록
namespace scan360::app::Trouble {

// 묶음을 만들 때 적어 둔 목록(app\files.txt, tools/make_package.py)과 견주어 없거나 크기가 다른 파일.
// 목록이 없으면(직접 빌드한 앱) 빈 목록
std::vector<std::string> BrokenFiles(const std::filesystem::path& appDir);

// 이제부터 갑자기 꺼지면 까닭과 부르던 함수의 자리를 기록 파일에 남긴다
void CatchCrash(const std::filesystem::path& log);

// 켜져 있다는 표시를 남기고, 끝낼 때 지운다
void BeginRun(const std::filesystem::path& logDir);
void EndRun();
// 지난번에 켠 것이 제대로 끝나지 않았는지 (표시가 남아 있었는지). 한 번만 참이다
bool CrashedBefore();

// 가릴 글과 대신 적을 글
using Words = std::vector<std::pair<std::string, std::string>>;

// 이 PC와 프로젝트들에서 가릴 글: 사용자와 PC의 이름, 프로젝트의 폴더와 이름, 사진의 이름
Words PrivateWords(const std::vector<std::filesystem::path>& projects);

// 가릴 글을 바꾸고, 남은 경로와 사진의 파일 이름도 가린다
std::string Hide(std::string text, Words words);

// 보낼 기록 파일 하나를 만든다: 판 번호와 PC의 사양, 묶음에서 빠진 파일, 작업 기록. 앞에 만든 것은 지운다
std::filesystem::path WriteReport(const std::filesystem::path& logDir, const std::vector<std::string>& broken, Words words);

}  // namespace scan360::app::Trouble
