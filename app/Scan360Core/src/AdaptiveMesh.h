#pragma once
#include <colmap/util/ply.h>
namespace colmap { class Reconstruction; }

namespace scan360 {
// Preserves open rims and rejects topology changes. The requested budget is soft.
colmap::PlyMesh SimplifyAdaptive(const colmap::PlyMesh& mesh, size_t targetFaces,
                                  const colmap::Reconstruction& cameras);
}