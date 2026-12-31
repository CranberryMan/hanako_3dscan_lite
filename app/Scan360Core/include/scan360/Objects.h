#pragma once
// 물체 만들기: 폰이나 카메라로 물체 하나를 빙 둘러 찍은 사진 → 그 물체만 남긴 3D 모델.
//
// <프로젝트>/
//   01_photos/                        photos.json, originals(가져온 파일 그대로), small(긴 변 1600), picked(고른 물체만 밝게 한 작은 그림)
//   02_views/photo/0001.jpg           렌즈 왜곡을 편 사진 (긴 변 4096까지)
//   03_masks/photo/0001.jpg.png       255 = 물체, 0 = 나머지
//   03_masks_full/photo/0001.jpg.png  255 = 물체, 64 = 물체가 없는 곳, 0 = 다른 것이 앞을 가려 모르는 곳
//   04_sfm/sparse/0                   찍은 자리 (PINHOLE). 원점 = 카메라들이 바라본 점, Z가 위, 물체까지의 거리(가운데 값)가 1,
//                                     첫 사진은 -Y 쪽에 있다. 물체를 다시 골라도 바뀌지 않는다
//   05_depth/                         사진 전체의 AI 깊이 (DA3). 찍은 자리를 넣고 여러 장을 함께 계산해서 사진끼리 맞는다
//   06_splat/dataset, runs/object     물체만 잘라 키운 사진·깊이·법선, 학습 결과와 mesh.ply
//   06_splat/runs/object/cameras.json, photos  메시를 다듬으며 더 정밀하게 맞춘 자리와 서로 밝기를 맞춘 사진. 텍스처가 쓴다 (다듬지 못했으면 없다)
//   06_splat/sculpt.json              사용자가 다듬은 기록 (Splat.h). runs/object는 만든 그대로 두고,
//   06_splat/runs/object_edit         기록을 다시 한 메시로 텍스처를 입힌다
//   07_texture                        텍스처를 입힌 메시 (Texture.h)와 마지막으로 내보낸 기록(export.json)
//   08_export                         따로 고르지 않으면 내보낸 것을 여기에 둔다
//   object.json                       단계마다 무엇으로 만들었는지와 화면에 보여 줄 요약

#include "scan360/Progress.h"
#include "scan360/Project.h"
#include "scan360/Splat.h"

#include <filesystem>
#include <string>
#include <vector>

namespace scan360 {

struct ObjectTools {
    std::filesystem::path aliked, lightglue;              // models/colmap_onnx (사진 잇기, LearnedMatch.h)
    std::filesystem::path maskScript, sam2Dir, sam2Model;  // tools/object_mask.py (물체 고르기). Python은 ai.python
    AiHintTools ai;                                       // DA3 깊이, MoGe-2 법선
    std::filesystem::path spirulaExe;
    std::filesystem::path refineScript;                   // tools/object_refine.py (학습한 메시를 사진에 맞춰 다듬기)
    std::string Missing() const;  // 없는 것 (모두 있으면 빈 문자열)
};

// 사진 목록과 단계마다의 결과 (화면용 JSON): {"photos", "auto", "points", "align", "mask", "mesh", "texture",
// "edited": 다듬은 기록이 있는지, "editsOnly": 텍스처만 다시 입히면 되는지 (다듬은 것을 아직 반영하지 않았다),
// "older": 예전 방법으로 만든 메시인지 (그대로 써도 되고, renew로 새로 만들 수 있다)}
std::string ListObject(const Project& project);
std::string AddObjectPhotos(const Project& project, const std::vector<std::filesystem::path>& files, Progress& progress);
std::string UseObjectPhoto(const Project& project, const std::string& id, bool use);
std::string RemoveObjectPhoto(const Project& project, const std::string& id);
// 물체를 직접 고르기: {"auto": 자동으로 찾은 점도 쓸지, "points": [{"photo": "0001", "x": 0~1, "y": 0~1, "add": 물체이면 true}]}
std::string PickObject(const Project& project, const std::string& json);

// 다듬은 기록 {"ops": 한 일 (ui/sculpt.js), "steps": 되돌리기가 멈출 자리}. 찍은 자리를 다시 계산해 좌표가 달라졌으면 ops가 비고 "old"가 그 수다
std::string ReadObjectEdits(const Project& project);
std::string SaveObjectEdits(const Project& project, const std::string& json);  // 반환: ListObject와 같다
// 다듬은 것만 아직 반영하지 않았으면 텍스처를 다시 입힌다 (10초쯤). 반환: 한 일이 있는지
bool ApplyObjectEdits(const Project& project, Progress& progress);

struct ObjectOptions {
    ObjectTools tools;
    bool pickOnly = false;  // 물체를 골라 보여 주는 데까지만
    bool renew = false;     // 예전 방법으로 만든 메시이면 새로 만든다
    int faces = 100'000;
};
// 바뀐 단계부터 다시 한다. 반환: ListObject와 같다
std::string RunObject(const Project& project, const ObjectOptions& options, Progress& progress);

struct ObjectExportOptions {
    double heightCm = 0;  // 물체의 실제 높이
    std::string name;     // 비면 프로젝트 폴더 이름
    std::filesystem::path dest;  // 비면 08_export
    std::vector<std::string> formats{"unity", "obj"};  // unity, obj, glb, fbx, stl, 3mf
};
// 고른 형식의 파일들을 새 폴더에 쓴다 (Unity 없이 만든다). 첫 사진을 찍은 쪽이 앞이 된다
// 반환: {"dest", "name", "files", "size": [폭, 높이, 깊이] (m), "faces", "holes"(stl이나 3mf를 골랐을 때 막히지 않은 곳의 수), …}
std::string ExportObject(const Project& project, const ObjectExportOptions& options, Progress& progress);

}  // namespace scan360
