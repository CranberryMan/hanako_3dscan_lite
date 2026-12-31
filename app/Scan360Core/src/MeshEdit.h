#pragma once
// 메시에서 고른 면을 뺀다. Scan360Core 내부 전용 헤더.

#include <colmap/util/ply.h>

#include <cmath>
#include <cstdint>
#include <vector>

namespace scan360 {

// drop이 참인 면과, 그래서 쓰지 않게 된 정점을 뺀다. 남은 것의 순서는 그대로다. 뺀 면의 수를 돌려준다
inline size_t DropFaces(colmap::PlyMesh& mesh, const std::vector<uint8_t>& drop) {
    const size_t count = mesh.faces.size();
    size_t kept = 0;
    std::vector<uint8_t> used(mesh.vertices.size(), 0);
    for (size_t f = 0; f < count; ++f) {
        if (drop[f]) continue;
        const auto face = mesh.faces[f];
        used[face.vertex_idx1] = used[face.vertex_idx2] = used[face.vertex_idx3] = 1;
        mesh.faces[kept++] = face;
    }
    if (kept == count) return 0;
    mesh.faces.resize(kept);
    std::vector<size_t> to(mesh.vertices.size(), 0);
    size_t n = 0;
    for (size_t i = 0; i < used.size(); ++i)
        if (used[i]) {
            mesh.vertices[n] = mesh.vertices[i];
            to[i] = n++;
        }
    mesh.vertices.resize(n);
    for (auto& face : mesh.faces) {
        face.vertex_idx1 = to[face.vertex_idx1];
        face.vertex_idx2 = to[face.vertex_idx2];
        face.vertex_idx3 = to[face.vertex_idx3];
    }
    return count - kept;
}

// 두 점이 같은 자리(0.01mm 안)에 있는 면을 뺀다. Unity는 메시를 가져오면서 이런 면을 저절로 빼서 면의 수가 어긋난다
inline size_t DropFlat(colmap::PlyMesh& mesh) {
    std::vector<uint8_t> drop(mesh.faces.size(), 0);
    const auto same = [&](size_t a, size_t b) {
        const auto &p = mesh.vertices[a], &q = mesh.vertices[b];
        return std::abs(p.x - q.x) < 1e-5f && std::abs(p.y - q.y) < 1e-5f && std::abs(p.z - q.z) < 1e-5f;
    };
    for (size_t f = 0; f < mesh.faces.size(); ++f) {
        const auto& face = mesh.faces[f];
        drop[f] = same(face.vertex_idx1, face.vertex_idx2) || same(face.vertex_idx2, face.vertex_idx3) || same(face.vertex_idx3, face.vertex_idx1);
    }
    return DropFaces(mesh, drop);
}

}  // namespace scan360
