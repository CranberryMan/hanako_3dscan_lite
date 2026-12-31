#pragma once
// 텍스처: 06_splat/runs의 메시를 줄이고, 찍은 사진을 입힌다 (src/tex/texture_fork.*). 결과 <프로젝트>/07_texture/:
//   textured.ply, texture.png   내보내기(ObjectExport.cpp)가 읽는 것. 본 프로그램의 "물체 바꿔 넣기"도 이 둘을 읽는다
//   mesh.obj, mesh.mtl          다른 3D 프로그램에서 바로 열어 볼 때
//   mesh_view.bin               앱의 3D 화면
//   texture.json                요약

#include "scan360/Progress.h"
#include "scan360/Project.h"

#include <filesystem>
#include <map>
#include <string>

namespace scan360 {

struct TextureOptions {
    std::string source = "object";         // 06_splat/runs 아래의 폴더 이름
    int targetFaces = 100'000;             // 이보다 많으면 줄인다 (0 = 줄이지 않음)
    int maxTexture = 4096;                 // 텍스처의 가로·세로 상한
    bool closeGaps = true;                 // 작은 구멍을 막는다
    std::map<std::string, float> weights;  // 사진 이름 → 점수에 곱할 값 (흐린 사진을 덜 쓴다)
    std::filesystem::path shots;           // 메시와 함께 다시 맞춘 자리 (06_splat/runs/object/cameras.json. 옆의 photos에 밝기를 맞춘 사진이 있다)
};

std::string RunTextureStage(const Project& project, const TextureOptions& options, Progress& progress);

}  // namespace scan360
