// Copyright (c), ETH Zurich and UNC Chapel Hill.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
//     * Redistributions of source code must retain the above copyright
//       notice, this list of conditions and the following disclaimer.
//
//     * Redistributions in binary form must reproduce the above copyright
//       notice, this list of conditions and the following disclaimer in the
//       documentation and/or other materials provided with the distribution.
//
//     * Neither the name of ETH Zurich and UNC Chapel Hill nor the names of
//       its contributors may be used to endorse or promote products derived
//       from this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.

// Adapted from COLMAP 4.2.1 mesh_simplification.cc. This program uses weighted
// surface quadrics, pinned rims, a link test and a compact candidate heap.
#include "AdaptiveMesh.h"
#include <algorithm>
#include <map>
#include <colmap/scene/reconstruction.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <queue>
#include <stdexcept>
#include <vector>
#include <Eigen/Dense>

namespace scan360 {
using colmap::PlyMesh;
namespace {

// Estimate how much of each surface is visible along the capture path.
// A coarse, six-sided point depth buffer is only a priority hint; an unseen
// surface still receives a positive error weight and cannot be deleted outright.
std::vector<float> Coverage(const PlyMesh& mesh, const colmap::Reconstruction& rec) {
  std::map<uint32_t, Eigen::Vector3d> frames;
  for (const auto& [id, image] : rec.Images()) {
    if (!image.HasPose()) continue;
    const auto center = image.ProjectionCenter();
    if (center.allFinite()) frames.try_emplace(image.FrameId(), center);
  }
  const size_t n = mesh.vertices.size();
  if (frames.empty()) return std::vector<float>(n, 1.f);
  std::vector<Eigen::Vector3f> centers;
  size_t index = 0;
  for (const auto& [frame, center] : frames)
    if (index++ * 16 / frames.size() >= centers.size() && centers.size() < 16)
      centers.push_back(center.cast<float>());

  constexpr int side = 192;
  std::vector<float> depth(6*side*side);
  std::vector<uint32_t> pixel(n);
  std::vector<float> range(n), score(n);
  for (const auto& c : centers) {
    std::fill(depth.begin(), depth.end(), std::numeric_limits<float>::infinity());
    for (size_t i=0; i<n; ++i) {
      const auto& v = mesh.vertices[i];
      const float p[] = {v.x-c.x(), v.y-c.y(), v.z-c.z()};
      int k = std::abs(p[0]) > std::abs(p[1]) ? 0 : 1;
      if (std::abs(p[2]) > std::abs(p[k])) k=2;
      const float major = std::max(1e-10f, std::abs(p[k]));
      auto coord = [&](float x) {
        return std::clamp(int((1.f+x/major)*(side/2)), 0, side-1);
      };
      pixel[i] = ((2*k+(p[k]<0))*side+coord(p[(k+1)%3]))*side+coord(p[(k+2)%3]);
      range[i] = p[0]*p[0]+p[1]*p[1]+p[2]*p[2];
      depth[pixel[i]] = std::min(depth[pixel[i]], range[i]);
    }
    for (size_t i=0; i<n; ++i)
      if (range[i] <= depth[pixel[i]]*1.08f)
        score[i] += 1.f / std::max(range[i], 1e-12f);
  }
  std::vector<float> sample;
  for (size_t i=0; i<n; i+=1+n/8192)
    if (score[i]>0) sample.push_back(score[i]);
  if (sample.empty()) return std::vector<float>(n, 1.f);
  std::sort(sample.begin(), sample.end());
  const float median = sample[sample.size()/2];
  for (auto& value : score) value = std::clamp(value/median, .08f, 12.f);
  return score;
}

constexpr double kEpsilon = 1e-12;

struct VertexData {
  Eigen::Matrix4d quadric = Eigen::Matrix4d::Zero();
  Eigen::Vector3d position = Eigen::Vector3d::Zero();
  Eigen::Vector3f color = Eigen::Vector3f::Constant(200.0f);
  uint32_t timestamp = 0;
  std::vector<size_t> adjacent_faces;
  std::vector<size_t> adjacent_vertices;
  bool removed = false;
  bool pinned = false;
};

struct CollapseCandidate {
  double cost = 0.0;
  uint32_t v1 = 0, v2 = 0, timestamp_v1 = 0, timestamp_v2 = 0;
};

struct CompareCandidateCost {
  bool operator()(const CollapseCandidate& a,
                  const CollapseCandidate& b) const {
    return a.cost > b.cost;
  }
};

// Sorted vector helpers for small adjacency lists (~6 elements typical).
// Linear scan beats hash table for these sizes.
void SortedInsert(std::vector<size_t>& vec, const size_t val) {
  const auto it = std::lower_bound(vec.begin(), vec.end(), val);
  if (it == vec.end() || *it != val) {
    vec.insert(it, val);
  }
}

void SortedErase(std::vector<size_t>& vec, const size_t val) {
  const auto it = std::lower_bound(vec.begin(), vec.end(), val);
  if (it != vec.end() && *it == val) {
    vec.erase(it);
  }
}

double ComputeQuadricError(const Eigen::Matrix4d& Q,
                           const Eigen::Vector3d& pos) {
  const Eigen::Vector4d v(pos.x(), pos.y(), pos.z(), 1.0);
  return v.transpose() * Q * v;
}

// Keep only costs and versions in the heap. Solve for the position again
// only when both endpoints still have the same quadrics and positions.
double Solve(const std::vector<VertexData>& vertices, size_t v1, size_t v2,
             Eigen::Vector3d& pos) {
  const auto& a = vertices[v1];
  const auto& b = vertices[v2];
  const Eigen::Matrix4d Q_bar = vertices[v1].quadric + vertices[v2].quadric;

  const Eigen::Vector3d mid = (a.position + b.position) * 0.5;
  const double length2 = (a.position - b.position).squaredNorm();
  if (a.pinned || b.pinned) {
    pos = a.pinned ? a.position : b.position;
  } else {
    const Eigen::Matrix3d A = Q_bar.topLeftCorner<3,3>();
    const double det = A.determinant();
    if (det > 1e-12 * std::pow(A.trace(), 3)) {
      pos = A.inverse() * (-Q_bar.topRightCorner<3,1>());
    } else {
      pos = mid;
    }
    // Avoid extrapolating a noisy intersection beyond a thin wall.
    if (det <= 1e-12 * std::pow(A.trace(), 3) || (pos-mid).squaredNorm() > length2) {
      pos = mid;
      for (const auto* p : {&a.position, &b.position})
        if (ComputeQuadricError(Q_bar, *p) < ComputeQuadricError(Q_bar, pos)) pos = *p;
    }
  }
  // Test the position at the precision of the eventual PLY.
  pos = pos.cast<float>().cast<double>();
  return std::max(0.0, ComputeQuadricError(Q_bar, pos)) + 1e-5 * length2;
}

CollapseCandidate Candidate(const std::vector<VertexData>& vertices, size_t a, size_t b) {
  Eigen::Vector3d pos;
  return {Solve(vertices, a, b, pos), uint32_t(a), uint32_t(b),
          vertices[a].timestamp, vertices[b].timestamp};
}

// An interior collapse must have exactly the two opposite vertices in
// the intersection of the links, and no shared edge (a tetrahedron).
bool LinkOK(const std::vector<VertexData>& vertices,
            const std::vector<std::array<size_t,3>>& faces, size_t a, size_t b) {
  const auto& u = vertices[a];
  const auto& v = vertices[b];
  if (u.pinned && v.pinned) return false;
  size_t shared = 0;
  for (auto w : u.adjacent_vertices)
    if (std::binary_search(v.adjacent_vertices.begin(), v.adjacent_vertices.end(), w)
        && ++shared > 2) return false;
  if (shared != 2) return false;
  size_t opposite[2], count = 0;
  for (auto fi : u.adjacent_faces) {
    const auto& f = faces[fi];
    if (std::find(f.begin(), f.end(), b) == f.end()) continue;
    if (count == 2) return false;
    for (auto w : f) if (w != a && w != b) opposite[count++] = w;
  }
  if (count != 2 || opposite[0] == opposite[1]) return false;
  auto hasEdge = [&](const VertexData& x) {
    for (auto fi : x.adjacent_faces) {
      const auto& f = faces[fi];
      if (std::find(f.begin(), f.end(), opposite[0]) != f.end() &&
          std::find(f.begin(), f.end(), opposite[1]) != f.end()) return true;
    }
    return false;
  };
  return !hasEdge(u) || !hasEdge(v);
}

bool WouldCauseFlip(const std::vector<VertexData>& vertices,
                    const std::vector<std::array<size_t, 3>>& face_indices,
                    const std::vector<bool>& face_removed,
                    const size_t v1,
                    const size_t v2,
                    const Eigen::Vector3d& new_pos) {
  // Check whether moving v_check to new_pos would flip any of its
  // adjacent faces (excluding faces shared with v_other).
  const auto would_flip_vertex = [&](const size_t v_check,
                                     const size_t v_other) -> bool {
    for (const size_t fi : vertices[v_check].adjacent_faces) {
      if (face_removed[fi]) continue;
      const auto& f = face_indices[fi];
      if (f[0] == v_other || f[1] == v_other || f[2] == v_other) continue;

      const Eigen::Vector3d& p0 = vertices[f[0]].position;
      const Eigen::Vector3d& p1 = vertices[f[1]].position;
      const Eigen::Vector3d& p2 = vertices[f[2]].position;
      const Eigen::Vector3d old_normal = (p1 - p0).cross(p2 - p0);

      Eigen::Vector3d np0 = p0, np1 = p1, np2 = p2;
      if (f[0] == v_check) {
        np0 = new_pos;
      } else if (f[1] == v_check) {
        np1 = new_pos;
      } else if (f[2] == v_check) {
        np2 = new_pos;
      }
      const Eigen::Vector3d new_normal = (np1 - np0).cross(np2 - np0);

      if (old_normal.dot(new_normal) <= 0.005 * old_normal.squaredNorm()) return true;
    }
    return false;
  };

  return would_flip_vertex(v1, v2) || would_flip_vertex(v2, v1);
}

}  // namespace

PlyMesh SimplifyAdaptive(const PlyMesh& mesh, size_t target_faces,
                          const colmap::Reconstruction& cameras) {
  const size_t num_faces = mesh.faces.size();
  if (mesh.vertices.size() > UINT32_MAX || !target_faces)
    throw std::invalid_argument("Invalid mesh size or target");
  if (target_faces >= num_faces) {
    return mesh;
  }

  const size_t num_vertices = mesh.vertices.size();
  std::vector<VertexData> vertex_data(num_vertices);
  for (size_t i = 0; i < num_vertices; ++i) {
    vertex_data[i].position = Eigen::Vector3d(
        mesh.vertices[i].x, mesh.vertices[i].y, mesh.vertices[i].z);
    if (!vertex_data[i].position.allFinite()) throw std::invalid_argument("Invalid mesh position");
    vertex_data[i].color = Eigen::Vector3f(
        mesh.vertices[i].r, mesh.vertices[i].g, mesh.vertices[i].b);
  }

  // Build mutable face index array.
  std::vector<std::array<size_t, 3>> face_indices(num_faces);
  std::vector<bool> face_removed(num_faces, false);

  // Build topology.

  for (size_t fi = 0; fi < num_faces; ++fi) {
    face_indices[fi] = {mesh.faces[fi].vertex_idx1,
                        mesh.faces[fi].vertex_idx2,
                        mesh.faces[fi].vertex_idx3};
    const auto& f = face_indices[fi];

    for (auto v : f)
      if (v >= num_vertices) throw std::invalid_argument("Invalid mesh vertex");
    // Skip degenerate faces.
    if (f[0] == f[1] || f[0] == f[2] || f[1] == f[2]) {
      face_removed[fi] = true;
      continue;
    }

    for (int j = 0; j < 3; ++j) {
      const size_t va = f[j];
      const size_t vb = f[(j + 1) % 3];
      SortedInsert(vertex_data[va].adjacent_faces, fi);
      SortedInsert(vertex_data[va].adjacent_vertices, vb);
      SortedInsert(vertex_data[vb].adjacent_vertices, va);
    }
  }

  size_t current_faces = 0;
  double totalArea = 0;
  auto normal = [&](const std::array<size_t,3>& f) -> Eigen::Vector3d {
    const auto& p = vertex_data[f[0]].position;
    return (vertex_data[f[1]].position-p).cross(vertex_data[f[2]].position-p);
  };
  for (size_t i=0; i<num_faces; ++i) {
    if (face_removed[i]) continue;
    totalArea += normal(face_indices[i]).norm();
    ++current_faces;
  }
  if (!current_faces || !(totalArea > 0)) throw std::invalid_argument("Empty mesh");
  const auto score = Coverage(mesh, cameras);
  const double meanArea = totalArea/current_faces;
  // Weight by sampled surface, not just triangle count. A lower bound keeps
  // small details meaningful; the upper bound limits long scan artifacts.
  for (size_t i=0; i<num_faces; ++i) {
    if (face_removed[i]) continue;
    const auto& f = face_indices[i];
    Eigen::Vector3d n = normal(f);
    const double area = n.norm();
    if (area < kEpsilon) continue;
    n /= area;
    Eigen::Vector4d plane;
    plane << n, -n.dot(vertex_data[f[0]].position);
    const double coverage = (score[f[0]] + score[f[1]] + score[f[2]]) / 3.;
    const double weight = coverage * std::clamp(std::sqrt(area/meanArea), 0.15, 8.0);
    const Eigen::Matrix4d q = weight * plane * plane.transpose();
    for (auto v : f) vertex_data[v].quadric += q;
  }

  // Pin unmatched and non-manifold edges. Count using the incident face
  // lists instead of allocating a separate hash table for millions of edges.
  for (size_t i=0; i<num_vertices; ++i) {
    auto& a = vertex_data[i];
    for (auto j : a.adjacent_vertices) {
      if (j <= i) continue;
      int incident = 0;
      for (auto fi : a.adjacent_faces) {
        const auto& f = face_indices[fi];
        incident += f[0]==j || f[1]==j || f[2]==j;
      }
      if (incident != 2) a.pinned = vertex_data[j].pinned = true;
    }
  }
  std::vector<CollapseCandidate> initial;
  initial.reserve(num_faces*2);
  for (size_t a=0; a<num_vertices; ++a)
    for (auto b : vertex_data[a].adjacent_vertices)
      if (a < b && !(vertex_data[a].pinned && vertex_data[b].pinned))
        initial.push_back(Candidate(vertex_data, a, b));
  std::priority_queue<CollapseCandidate, std::vector<CollapseCandidate>, CompareCandidateCost>
      pq(CompareCandidateCost{}, std::move(initial));

  // Step 5: Iterative collapse loop.
  while (current_faces > target_faces && !pq.empty()) {
    const CollapseCandidate candidate = pq.top();
    pq.pop();

    // Skip stale candidates (lazy deletion).
    if (vertex_data[candidate.v1].removed ||
        vertex_data[candidate.v2].removed) {
      continue;
    }
    if (vertex_data[candidate.v1].timestamp != candidate.timestamp_v1 ||
        vertex_data[candidate.v2].timestamp != candidate.timestamp_v2) {
      continue;
    }

    if (!LinkOK(vertex_data, face_indices, candidate.v1, candidate.v2)) continue;
    Eigen::Vector3d position;
    Solve(vertex_data, candidate.v1, candidate.v2, position);
    // Check for face flips.
    if (WouldCauseFlip(vertex_data,
                       face_indices,
                       face_removed,
                       candidate.v1,
                       candidate.v2,
                       position)) {
      continue;
    }

    // Execute collapse: merge v2 into v1.
    const size_t v1 = candidate.v1;
    const size_t v2 = candidate.v2;

    auto& a = vertex_data[v1];
    auto& b = vertex_data[v2];
    const Eigen::Vector3d edge = b.position-a.position;
    const float t = edge.squaredNorm() > 0 ?
        float(std::clamp((position-a.position).dot(edge)/edge.squaredNorm(),0.,1.)) : 0.5f;
    a.color = (1-t)*a.color + t*b.color;
    a.position = position;
    a.pinned = a.pinned || b.pinned;
    vertex_data[v1].quadric += vertex_data[v2].quadric;

    // Process faces adjacent to v2.
    for (const size_t fi : vertex_data[v2].adjacent_faces) {
      if (face_removed[fi]) continue;
      auto& f = face_indices[fi];

      // Check if this is a shared face (contains both v1 and v2).
      const bool has_v1 = (f[0] == v1 || f[1] == v1 || f[2] == v1);
      if (has_v1) {
        // Shared face: remove it.
        face_removed[fi] = true;
        --current_faces;
        for (int j = 0; j < 3; ++j) {
          if (f[j] != v1 && f[j] != v2) {
            SortedErase(vertex_data[f[j]].adjacent_faces, fi);
          }
        }
        SortedErase(vertex_data[v1].adjacent_faces, fi);
      } else {
        // Remap v2 -> v1 in this face.
        for (int j = 0; j < 3; ++j) {
          if (f[j] == v2) {
            f[j] = v1;
            break;
          }
        }
        // Check for degenerate face after remapping.
        if (f[0] == f[1] || f[0] == f[2] || f[1] == f[2]) {
          face_removed[fi] = true;
          --current_faces;
          for (int j = 0; j < 3; ++j) {
            SortedErase(vertex_data[f[j]].adjacent_faces, fi);
          }
        } else {
          SortedInsert(vertex_data[v1].adjacent_faces, fi);
        }
      }
    }

    // Update vertex adjacency.
    for (const size_t u : vertex_data[v2].adjacent_vertices) {
      if (u == v1) continue;
      SortedErase(vertex_data[u].adjacent_vertices, v2);
      SortedInsert(vertex_data[u].adjacent_vertices, v1);
      SortedInsert(vertex_data[v1].adjacent_vertices, u);
    }
    SortedErase(vertex_data[v1].adjacent_vertices, v2);

    // Mark v2 as removed.
    vertex_data[v2].removed = true;
    vertex_data[v2].adjacent_faces.clear();
    vertex_data[v2].adjacent_vertices.clear();

    // Increment v1's timestamp for lazy PQ deletion.
    ++vertex_data[v1].timestamp;

    // Recompute candidates for all edges incident to v1.
    for (const size_t u : vertex_data[v1].adjacent_vertices) {
      if (vertex_data[u].removed) continue;
      if (!(a.pinned && vertex_data[u].pinned))
        pq.push(Candidate(vertex_data, v1, u));
    }
  }

  // Compaction — build output mesh with only surviving geometry.
  PlyMesh result;
  constexpr size_t kUnmapped = std::numeric_limits<size_t>::max();
  std::vector<size_t> old_to_new(num_vertices, kUnmapped);

  for (size_t fi = 0; fi < num_faces; ++fi) {
    if (face_removed[fi]) continue;
    const auto& f = face_indices[fi];
    for (int j = 0; j < 3; ++j) {
      if (old_to_new[f[j]] == kUnmapped) {
        old_to_new[f[j]] = result.vertices.size();
        const auto& vd = vertex_data[f[j]];
        const Eigen::Vector3f clamped_color =
            vd.color.array().round().max(0.0f).min(255.0f);
        result.vertices.emplace_back(static_cast<float>(vd.position.x()),
                                     static_cast<float>(vd.position.y()),
                                     static_cast<float>(vd.position.z()),
                                     static_cast<uint8_t>(clamped_color.x()),
                                     static_cast<uint8_t>(clamped_color.y()),
                                     static_cast<uint8_t>(clamped_color.z()));
      }
    }
    result.faces.emplace_back(
        old_to_new[f[0]], old_to_new[f[1]], old_to_new[f[2]]);
  }

  return result;
}

}  // namespace scan360
