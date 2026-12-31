#pragma once

#include <filesystem>
#include <string>

#include "scan360/Project.h"

namespace scan360 {

// 물체의 모양은 Spirula Studio(GPL-3.0, 별도 실행 파일)로 가우시안 스플랫을 학습해서 뽑는다 (SpirulaRun.h, ObjectMesh.cpp).
// 학습을 도울 깊이와 면의 방향은 AI로 어림한다:
//   깊이         DA3. tools/da3_depth.py를 묶음의 Python으로 돌린다. 찍은 자리를 넣고 여러 장을 함께 계산해 사진끼리 맞는다
//   면의 방향    MoGe-2. spirula geometry --model <model.pt>로 구한다
struct AiHintTools {
    std::filesystem::path python;     // python\python.exe
    std::filesystem::path da3Script;  // tools\da3_depth.py
    std::filesystem::path da3Model;   // DA3NESTED-GIANT-LARGE-1.1 스냅샷 폴더 (config.json, model.safetensors)
    std::filesystem::path mogeModel;  // moge-2-vitl-normal model.pt
};

// 다듬은 기록 06_splat/sculpt.json {"version":1,"base":"object","ops":[...],"steps":[...]} 읽기(없으면 빈 기록) / 쓰기(형식 검사 후 통째로 바꿈).
// 찍은 자리를 다시 계산하면 좌표의 원점, 방향, 크기가 모두 바뀌어 예전 기록은 맞지 않는다. 그런 기록이면 ops가 비고 "old"가 그 수다
std::string ReadSplatSculpt(const Project& project);
void SaveSplatSculpt(const Project& project, const std::string& json);

}  // namespace scan360
