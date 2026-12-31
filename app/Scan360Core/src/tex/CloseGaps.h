#pragma once
#include "scan360/Progress.h"
#include <colmap/util/ply.h>
#include <Eigen/Geometry>
#include <algorithm>
#include <array>
#include <set>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <vector>

namespace scan360::tex {

struct RepairStats {
    size_t edges = 0, closedEdges = 0, loops = 0, faces = 0;
};

// 메시의 모든 변: (작은 번호, 큰 번호, 방향)으로 모아 정렬한 것
struct MeshEdges {
    std::vector<uint64_t> list;

    static uint64_t Key(uint32_t a, uint32_t b) { return (uint64_t(std::min(a,b)) << 32) | std::max(a,b); }

    explicit MeshEdges(const colmap::PlyMesh& mesh) {
        if (mesh.vertices.size() > (uint64_t{1} << 31)) throw std::runtime_error("구멍 보수 가능한 정점 수를 초과했습니다.");
        list.reserve(mesh.faces.size() * 3);
        auto edge = [&](uint32_t a, uint32_t b) {
            if (a != b) list.push_back((Key(a,b) << 1) | (a > b));
        };
        for (const auto& f : mesh.faces) {
            if (std::max({f.vertex_idx1, f.vertex_idx2, f.vertex_idx3}) >= mesh.vertices.size())
                throw std::runtime_error("메시 정점 인덱스 오류");
            const uint32_t a = uint32_t(f.vertex_idx1), b = uint32_t(f.vertex_idx2), c = uint32_t(f.vertex_idx3);
            edge(a,b); edge(b,c); edge(c,a);
        }
        std::sort(list.begin(), list.end());
    }

    bool Has(uint32_t a, uint32_t b) const {
        const auto k = Key(a,b) << 1;
        const auto it = std::lower_bound(list.begin(), list.end(), k);
        return it != list.end() && (*it >> 1) == (k >> 1);
    }

    // Coincident edges can occur after simplification. Cancel opposing pairs
    // even on edges shared by three triangles. open(from, to, unmatched count)
    template <class Open>
    void EachOpen(Open&& open) const {
        for (size_t i = 0; i < list.size();) {
            const uint64_t k = list[i] >> 1;
            int balance = 0;
            do { balance += (list[i++] & 1) ? -1 : 1; }
            while (i < list.size() && (list[i] >> 1) == k);
            if (!balance) continue;
            uint32_t a = uint32_t(k >> 32), b = uint32_t(k);
            if (balance < 0) std::swap(a,b);
            open(a, b, std::abs(balance));
        }
    }
};

// Minimum area triangulation of a closed rim in 3D with a small penalty for
// long diagonals. blocked(i,j) rejects a diagonal, add(i,k,j) gets every
// triangle. Returns false if there is no valid triangulation.
template <class Blocked, class Add>
bool TriangulateLoop(const std::vector<Eigen::Vector3d>& p, Blocked&& blocked, Add&& add) {
    const size_t n = p.size();
    const auto inf = std::numeric_limits<double>::infinity();
    std::vector<double> cost(n*n, inf);
    std::vector<size_t> split(n*n);
    for (size_t i = 0; i+1 < n; ++i) cost[i*n+i+1] = 0;
    for (size_t span = 2; span < n; ++span) {
        for (size_t i = 0; i+span < n; ++i) {
            const size_t j = i+span;
            if (span+1 < n && blocked(i,j)) continue;
            const double penalty = 0.02 * (p[j]-p[i]).squaredNorm();
            for (size_t k = i+1; k < j; ++k) {
                const double area = (p[k]-p[i]).cross(p[j]-p[i]).norm();
                if (!(area > 0)) continue;
                const double score = cost[i*n+k] + cost[k*n+j] + area + penalty;
                if (score < cost[i*n+j]) cost[i*n+j] = score, split[i*n+j] = k;
            }
        }
    }
    if (!std::isfinite(cost[n-1])) return false;
    auto append = [&](auto&& self, size_t i, size_t j) -> void {
        if (j <= i+1) return;
        size_t k = split[i*n+j];
        add(i, k, j);
        self(self,i,k);
        self(self,k,j);
    };
    append(append,0,n-1);
    return true;
}

// Close simple boundary cycles before projecting photographs. Preserve every
// source vertex. The transform to meters isn't available until the export step.
inline RepairStats CloseGaps(colmap::PlyMesh& mesh, Progress& progress) {
    RepairStats result;
    if (mesh.faces.empty()) return result;
    using Id = uint32_t;
    auto point = [&](Id i) {
        const auto& v = mesh.vertices.at(i);
        return Eigen::Vector3d(v.x, v.y, v.z);
    };
    const MeshEdges edges(mesh);
    Eigen::Vector3d low = point(0), high = low;
    std::vector<double> lengths;
    const size_t stride = mesh.faces.size() / 8192 + 1;
    size_t index = 0;
    for (const auto& f : mesh.faces)
        if (index++ % stride == 0) lengths.push_back((point(Id(f.vertex_idx1)) - point(Id(f.vertex_idx2))).norm());
    for (const auto& v : mesh.vertices) {
        Eigen::Vector3d p(v.x, v.y, v.z);
        low = low.cwiseMin(p);
        high = high.cwiseMax(p);
    }
    std::nth_element(lengths.begin(), lengths.begin() + lengths.size()/2, lengths.end());
    const double limit = std::min(6.0 * lengths[lengths.size()/2], 0.025 * (high-low).norm());
    progress.ThrowIfCancelled();
    std::map<Id, Id> next;
    std::vector<uint8_t> invalid(mesh.vertices.size()), incoming(mesh.vertices.size()), visited(mesh.vertices.size());
    // Skip ambiguous branches.
    edges.EachOpen([&](Id a, Id b, int count) {
        ++result.edges;
        if (count != 1) invalid[a] = invalid[b] = 1;
        if (!next.emplace(a,b).second) invalid[a] = 1;
        if (incoming[b]) invalid[b] = 1;
        incoming[b] = 1;
    });
    // An isolated triangle is itself a three-edge cycle. Adding its
    // reversed copy would create a coincident face instead of a repair.
    std::set<std::array<Id,3>> existing;
    for (const auto& f : mesh.faces) {
        std::array<Id,3> t{Id(f.vertex_idx1),Id(f.vertex_idx2),Id(f.vertex_idx3)};
        if (!incoming[t[0]] || !incoming[t[1]] || !incoming[t[2]]) continue;
        std::sort(t.begin(),t.end());
        existing.insert(t);
    }
    size_t budget = 80000000; // Bound cubic work for pathological scans.
    for (const auto& entry : next) {
        Id first = entry.first, x = first;
        if (visited[x]) continue;
        progress.ThrowIfCancelled();
        std::vector<Id> loop;
        Eigen::Vector3d lo = point(first), hi = lo;
        while (!visited[x] && !invalid[x] && next.contains(x)) {
            visited[x] = 1;
            loop.push_back(x);
            lo = lo.cwiseMin(point(x));
            hi = hi.cwiseMax(point(x));
            x = next.at(x);
        }
        const size_t n = loop.size();
        if (x != first || n < 3 || n > 12 || (hi-lo).norm() > limit) continue;
        if (n==3) {
            std::array<Id,3> t{loop[0],loop[1],loop[2]};
            std::sort(t.begin(),t.end());
            if (existing.contains(t)) continue;
        }
        if (n*n*n/6 > budget) continue;
        budget -= n*n*n/6;
        // Opposite orientation to the rim. Avoid existing diagonals.
        std::reverse(loop.begin(), loop.end());
        std::vector<Eigen::Vector3d> p;
        for (auto id : loop) p.push_back(point(id));
        if (!TriangulateLoop(p, [&](size_t i, size_t j) { return edges.Has(loop[i],loop[j]); },
                             [&](size_t i, size_t k, size_t j) { mesh.faces.emplace_back(loop[i], loop[k], loop[j]); })) continue;
        result.closedEdges += n;
        ++result.loops;
        result.faces += n - 2;
    }
    return result;
}
} // namespace scan360::tex
