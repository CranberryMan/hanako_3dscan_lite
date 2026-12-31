#pragma once
// Spirula Studio 돌리기와 메시 쓰기 (Splat.cpp). 물체의 메시를 만들 때(ObjectMesh.cpp, ObjectRefine.cpp) 쓴다. Scan360Core 내부 전용 헤더.

#include "scan360/Progress.h"
#include "scan360/Splat.h"

#include <colmap/util/ply.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

namespace scan360::spirula {

// spirula train <args>. 늘 붙이는 설정은 안에서 붙인다. 진행률은 "train"으로 알린다. 실패하면 던진다
void Train(const std::filesystem::path& exe, const std::wstring& args, const std::filesystem::path& work, Progress& progress);
// spirula geometry: 데이터셋의 사진마다 MoGe-2 법선을 normals/에 쓴다. 진행률은 "normals"
void Normals(const std::filesystem::path& exe, const std::filesystem::path& dataset, const std::filesystem::path& model, size_t images, Progress& progress);
// spirula mesh: run/mesh.ply와 mesh_view.bin
void Mesh(const std::filesystem::path& exe, const std::filesystem::path& run, const std::filesystem::path& work, Progress& progress);
// 다듬은 기록(sculpt.json의 ops)을 메시에 차례로 다시 한다
void Edit(colmap::PlyMesh& mesh, const nlohmann::json& record, Progress& progress);
void WriteMesh(const std::filesystem::path& ply, const colmap::PlyMesh& mesh);  // 정점 색이 있는 PLY
void WriteView(const std::filesystem::path& bin, const colmap::PlyMesh& mesh);  // 3D 화면용 mesh_view.bin
// splat.json과 runs/<run>/scan360.json에 요약을 적는다. 파일 이름은 본 프로그램과 같다
void Record(const std::filesystem::path& work, const std::string& run, const nlohmann::json& summary);

}  // namespace scan360::spirula
