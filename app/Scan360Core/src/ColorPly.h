#pragma once
#include "scan360/StringUtil.h"

#include <colmap/util/ply.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace scan360 {

// 색이 있는 이진 PLY 메시 (COLMAP의 WriteBinaryPlyMesh는 정점 색을 쓰지 않는다)
inline void WriteColorPlyMesh(const std::filesystem::path& path, const colmap::PlyMesh& m) {
    std::ofstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("메시를 쓸 수 없음: " + WideToUtf8(path.wstring()));
    f << "ply\nformat binary_little_endian 1.0\ncomment hanako_photogra_lite\nelement vertex " << m.vertices.size()
      << "\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nelement face "
      << m.faces.size() << "\nproperty list uchar int vertex_indices\nend_header\n";
    std::vector<char> buf;
    buf.reserve(m.vertices.size() * 15);
    for (const auto& v : m.vertices) {
        const float p[3] = {v.x, v.y, v.z};
        buf.insert(buf.end(), reinterpret_cast<const char*>(p), reinterpret_cast<const char*>(p) + 12);
        buf.push_back(static_cast<char>(v.r)), buf.push_back(static_cast<char>(v.g)), buf.push_back(static_cast<char>(v.b));
    }
    f.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    buf.clear();
    buf.reserve(m.faces.size() * 13);
    for (const auto& fc : m.faces) {
        const int32_t ids[3] = {static_cast<int32_t>(fc.vertex_idx1), static_cast<int32_t>(fc.vertex_idx2), static_cast<int32_t>(fc.vertex_idx3)};
        buf.push_back(3);
        buf.insert(buf.end(), reinterpret_cast<const char*>(ids), reinterpret_cast<const char*>(ids) + 12);
    }
    f.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    if (!f) throw std::runtime_error("메시 쓰기 실패: " + WideToUtf8(path.wstring()));
}

}  // namespace scan360
