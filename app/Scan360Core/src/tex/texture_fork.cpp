// COLMAP 4.2.1 texture_mapping.cc (BSD-3, Copyright (c), ETH Zurich and UNC Chapel Hill)를 복사해 고친 것.
// 바꾼 점은 texture_fork.h 맨 위 설명.

#include "../ReadBuffer.h"
#include "texture_fork.h"
#include "CloseGaps.h"
#include "PhotoCuts.h"
#include <map>
#include "visibility.h"
#include <chrono>
#include <future>

#include <CGAL/AABB_tree.h>
#include <CGAL/Simple_cartesian.h>
#include <CGAL/version.h>
#if CGAL_VERSION_MAJOR >= 6
#include <CGAL/AABB_traits_3.h>
#include <CGAL/AABB_triangle_primitive_3.h>
#else
#include <CGAL/AABB_traits.h>
#include <CGAL/AABB_triangle_primitive.h>
#endif

#include <Eigen/Dense>
#include <Eigen/SparseCholesky>
#include <Eigen/SparseCore>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <exception>
#include <format>
#include <fstream>
#include <mutex>
#include <numeric>
#include <optional>
#include <queue>
#include <thread>
#include <unordered_map>
#include <variant>

namespace scan360::tex {

namespace {

using FaceAdjacency = std::vector<std::vector<uint32_t>>;

// 여러 스레드로 [0, n)을 나눠 돈다. 한 스레드에서 예외가 나면 나머지를 멈추고 다시 던진다.
template <class F>
void ParallelFor(int64_t n, F&& f, int64_t chunk = 64) {
    const int T = std::max(1u, std::thread::hardware_concurrency());
    std::atomic<int64_t> next{0};
    std::atomic<bool> stop{false};
    std::exception_ptr err;
    std::mutex errMu;
    std::vector<std::thread> ts;
    for (int t = 0; t < T; ++t)
        ts.emplace_back([&] {
            try {
                for (;;) {
                    if (stop) return;
                    const int64_t i0 = next.fetch_add(chunk);
                    if (i0 >= n) return;
                    const int64_t i1 = std::min(n, i0 + chunk);
                    for (int64_t i = i0; i < i1; ++i) f(i);
                }
            } catch (...) {
                std::lock_guard lk(errMu);
                if (!err) err = std::current_exception();
                stop = true;
            }
        });
    for (auto& t : ts) t.join();
    if (err) std::rethrow_exception(err);
}

inline Eigen::Vector3f Vert(const colmap::PlyMesh& m, size_t i) {
    const auto& v = m.vertices[i];
    return {v.x, v.y, v.z};
}
inline std::array<size_t, 3> FaceIdx(const colmap::PlyMeshFace& f) { return {f.vertex_idx1, f.vertex_idx2, f.vertex_idx3}; }
inline Eigen::Vector2f Project(const Eigen::Matrix<float, 3, 4>& P, const Eigen::Vector3f& x) {
    const Eigen::Vector3f p = P.leftCols<3>() * x + P.col(3);
    return {p.x() / p.z(), p.y() / p.z()};
}
inline float ProjDepth(const Eigen::Matrix<float, 3, 4>& P, const Eigen::Vector3f& x) {
    return P.row(2).head<3>().dot(x) + P(2, 3);
}

// 쌍선형 표본 (BGR 8비트). 밖이면 false
inline bool Sample(const cv::Mat& im, float x, float y, Eigen::Vector3f& out) {
    // 원본 좌표계: 픽셀 모서리가 0 → 픽셀 중심 기준으로 0.5 뺀다
    x -= 0.5f, y -= 0.5f;
    const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    if (x0 < 0 || y0 < 0 || x0 + 1 >= im.cols || y0 + 1 >= im.rows) return false;
    const float fx = x - x0, fy = y - y0;
    const auto* r0 = im.ptr<uint8_t>(y0) + 3 * x0;
    const auto* r1 = im.ptr<uint8_t>(y0 + 1) + 3 * x0;
    for (int c = 0; c < 3; ++c)
        out[c] = (1 - fy) * ((1 - fx) * r0[c] + fx * r0[3 + c]) + fy * ((1 - fx) * r1[c] + fx * r1[3 + c]);
    return true;
}

std::vector<Eigen::Vector3f> FaceNormals(const colmap::PlyMesh& mesh) {
    std::vector<Eigen::Vector3f> n(mesh.faces.size());
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
        const auto id = FaceIdx(mesh.faces[i]);
        const Eigen::Vector3f c = (Vert(mesh, id[1]) - Vert(mesh, id[0])).cross(Vert(mesh, id[2]) - Vert(mesh, id[0]));
        const float l = c.norm();
        n[i] = l > 1e-20f ? Eigen::Vector3f(c / l) : Eigen::Vector3f::Zero();
    }
    return n;
}

inline uint64_t EdgeKey(size_t a, size_t b) {
    if (a > b) std::swap(a, b);
    return (static_cast<uint64_t>(a) << 32) | static_cast<uint64_t>(b);
}

// 변을 공유하는 면끼리 이웃
FaceAdjacency BuildAdjacency(const colmap::PlyMesh& mesh) {
    std::unordered_map<uint64_t, std::vector<uint32_t>> edges;
    edges.reserve(mesh.faces.size() * 2);
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
        const auto id = FaceIdx(mesh.faces[i]);
        for (int e = 0; e < 3; ++e) edges[EdgeKey(id[e], id[(e + 1) % 3])].push_back(static_cast<uint32_t>(i));
    }
    FaceAdjacency adj(mesh.faces.size());
    for (const auto& [k, fs] : edges)
        for (size_t a = 0; a < fs.size(); ++a)
            for (size_t b = 0; b < fs.size(); ++b)
                if (a != b) adj[fs[a]].push_back(fs[b]);
    return adj;
}

// ---------- 가림 검사 (COLMAP 그대로) ----------
using K = CGAL::Simple_cartesian<float>;
using CPoint = K::Point_3;
using CTri = K::Triangle_3;
using CSeg = K::Segment_3;
#if CGAL_VERSION_MAJOR >= 6
using Prim = CGAL::AABB_triangle_primitive_3<K, std::vector<CTri>::const_iterator>;
using Traits = CGAL::AABB_traits_3<K, Prim>;
#else
using Prim = CGAL::AABB_triangle_primitive<K, std::vector<CTri>::const_iterator>;
using Traits = CGAL::AABB_traits<K, Prim>;
#endif
using Tree = CGAL::AABB_tree<Traits>;

struct Occlusion {
    std::vector<CTri> tris;
    std::vector<size_t> triFace;
    Tree tree;
    void Build(const colmap::PlyMesh& mesh) {
        tris.reserve(mesh.faces.size());
        triFace.reserve(mesh.faces.size());
        for (size_t i = 0; i < mesh.faces.size(); ++i) {
            const auto id = FaceIdx(mesh.faces[i]);
            const Eigen::Vector3f a = Vert(mesh, id[0]), b = Vert(mesh, id[1]), c = Vert(mesh, id[2]);
            if ((b - a).cross(c - a).squaredNorm() < 1e-20f) continue;
            tris.emplace_back(CPoint(a.x(), a.y(), a.z()), CPoint(b.x(), b.y(), b.z()), CPoint(c.x(), c.y(), c.z()));
            triFace.push_back(i);
        }
        tree.rebuild(tris.begin(), tris.end());
        // Segment queries need only the AABB tree, not the closest-point search index.
    }
    bool Occluded(const Eigen::Vector3f& cam, const Eigen::Vector3f& p, size_t face) const {
        constexpr float kEps = 1e-4f;
        const Eigen::Vector3f d = p - cam;
        const float dist = d.norm();
        if (dist < kEps) return false;
        const Eigen::Vector3f tgt = p - (kEps / dist) * d;
        const auto hit = tree.any_intersection(CSeg(CPoint(cam.x(), cam.y(), cam.z()), CPoint(tgt.x(), tgt.y(), tgt.z())));
        if (!hit) return false;
        const size_t hf = triFace[static_cast<size_t>(hit->second - tris.begin())];
        if (hf == face) return false;
#if CGAL_VERSION_MAJOR >= 6
        const auto* hp = std::get_if<CPoint>(&(hit->first));
#else
        const auto* hp = boost::get<CPoint>(&(hit->first));
#endif
        if (hp) {
            const float hd = (Eigen::Vector3f(hp->x(), hp->y(), hp->z()) - cam).norm();
            if (hd < dist * (1.0f - 0.003f) - kEps) return true;  // 아주 얇은 겹침(같은 면의 이중 층)은 가림으로 안 침
        }
        return false;
    }
};

struct Cand {
    int view;
    float score;
    Eigen::Vector3f color;
    bool back;  // 면의 뒷면에서 보는 뷰
    Eigen::Vector3f dir;  // 면 → 카메라 방향
};

inline bool MaskOk(const TexView& v, const Eigen::Vector2f& p) {
    if (v.mask.empty()) return true;
    const int x = static_cast<int>(p.x() * v.maskScale), y = static_cast<int>(p.y() * v.maskScale);
    if (x < 0 || y < 0 || x >= v.mask.cols || y >= v.mask.rows) return false;
    return v.mask.at<uint8_t>(y, x) != 0;
}

struct FaceRegion {
    int view = -1;
    std::vector<uint32_t> faces;
};
struct RegionProj {
    std::vector<std::array<Eigen::Vector2f, 3>> proj;  // 원본 해상도 픽셀
    float minX = 0, minY = 0, maxX = 0, maxY = 0;
};
struct Placement {
    int x = 0, y = 0, w = 0, h = 0;  // 아틀라스 픽셀
};

Eigen::Vector3f Barycentric(const Eigen::Vector2f& P, const Eigen::Vector2f& A, const Eigen::Vector2f& B,
                            const Eigen::Vector2f& C) {
    const Eigen::Vector2f v0 = B - A, v1 = C - A, v2 = P - A;
    const float d00 = v0.dot(v0), d01 = v0.dot(v1), d11 = v1.dot(v1), d20 = v2.dot(v0), d21 = v2.dot(v1);
    const float den = d00 * d11 - d01 * d01;
    if (std::abs(den) < 1e-10f) return {-1, -1, -1};
    const float v = (d11 * d20 - d01 * d21) / den, w = (d00 * d21 - d01 * d20) / den;
    return {1 - v - w, v, w};
}

#include "MatchBorders.h"

}  // namespace

RepairStats CloseHiddenGaps(colmap::PlyMesh& mesh, const std::vector<MaskView>& views, const std::function<void()>& throwIfCancelled) {
    RepairStats result;
    if (mesh.faces.empty() || views.empty()) return result;
    const MeshEdges edges(mesh);
    std::map<uint32_t, std::vector<uint32_t>> next;
    std::unordered_map<uint64_t, uint32_t> rim;  // 열린 변(방향 있음) → 붙어 있는 면
    auto directed = [](size_t a, size_t b) { return (static_cast<uint64_t>(a) << 32) | b; };
    edges.EachOpen([&](uint32_t a, uint32_t b, int count) {
        ++result.edges;
        if (count == 1) next[a].push_back(b), rim[directed(a, b)] = 0;
    });
    for (size_t f = 0; f < mesh.faces.size(); ++f) {
        const auto id = FaceIdx(mesh.faces[f]);
        for (int k = 0; k < 3; ++k)
            if (const auto it = rim.find(directed(id[k], id[(k + 1) % 3])); it != rim.end()) it->second = static_cast<uint32_t>(f);
    }
    // 열린 변을 고리로 나눈다. 두 고리가 한 점에서 맞닿아도 따라간다: 지나온 꼭짓점을 다시 만나면 그 사이를 고리 하나로 떼어 낸다
    constexpr size_t kMaxRim = 600;
    std::vector<std::vector<uint32_t>> loops;
    for (auto& [start, out] : next)
        while (!out.empty()) {
            std::vector<uint32_t> path{start};
            std::unordered_map<uint32_t, size_t> at{{start, 0}};
            for (;;) {
                const auto it = next.find(path.back());
                if (it == next.end() || it->second.empty()) break;  // 면이 여럿 겹친 변에서 끊긴 사슬
                const uint32_t x = it->second.back();
                it->second.pop_back();
                const auto [seen, fresh] = at.emplace(x, path.size());
                if (fresh) {
                    path.push_back(x);
                    continue;
                }
                const size_t from = seen->second;
                if (const size_t n = path.size() - from; n >= 3 && n <= kMaxRim) loops.emplace_back(path.begin() + from, path.end());
                for (size_t i = from + 1; i < path.size(); ++i) at.erase(path[i]);
                path.resize(from + 1);
                if (!from) break;
            }
        }
    if (loops.empty()) return result;

    Occlusion tree;
    tree.Build(mesh);
    const auto normals = FaceNormals(mesh);
    // 사진이 많으면 고르게 1,000장까지. 순서는 섞는다 (앞쪽에 한 렌즈만 몰리지 않게)
    std::vector<size_t> order;
    const size_t use = std::min<size_t>(views.size(), 1000);
    size_t step = use * 5 / 8 + 1;
    while (std::gcd(step, use) != 1) ++step;
    for (size_t i = 0; i < use; ++i) order.push_back(i * step % use * views.size() / use);

    std::vector<std::vector<std::array<uint32_t, 3>>> patches(loops.size());
    ParallelFor(static_cast<int64_t>(loops.size()), [&](int64_t li) {
        if (throwIfCancelled) throwIfCancelled();
        auto& loop = loops[li];
        const size_t n = loop.size();
        std::reverse(loop.begin(), loop.end());  // 새 면은 둘레의 면과 같은 쪽을 본다
        std::vector<Eigen::Vector3d> p;
        for (const auto id : loop) p.push_back(Vert(mesh, id).cast<double>());
        std::vector<std::array<uint32_t, 3>> faces;
        double area = 0, agree = 0, length = 0;
        if (!TriangulateLoop(p, [&](size_t i, size_t j) { return edges.Has(loop[i], loop[j]); }, [&](size_t i, size_t k, size_t j) {
                faces.push_back({loop[i], loop[k], loop[j]});
                const Eigen::Vector3d cross = (p[k] - p[i]).cross(p[j] - p[i]);
                area += cross.norm();
                for (const auto [a, b] : {std::pair{i, k}, std::pair{k, j}, std::pair{j, i}}) {
                    if ((a + 1) % n != b) continue;
                    if (const auto it = rim.find(directed(loop[b], loop[a])); it != rim.end()) {
                        const double l = (p[a] - p[b]).norm();
                        length += l;
                        agree += l * normals[it->second].cast<double>().dot(cross.normalized());
                    }
                }
            })) return;
        // 바깥 둘레(떨어진 조각의 테두리)를 메우면 뒤집힌 면이 겹친다
        if (!(area > 0) || agree < -0.25 * length) return;
        // 메울 면 위의 점마다: 다른 것에 가린 사진이 둘 이상이고, 물체나 빈 곳이 찍힌 사진은 거의 없어야 한다
        double good = 0, bad = 0;
        const size_t m = faces.size();
        size_t hop = m * 5 / 8 + 1;
        while (std::gcd(hop, m) != 1) ++hop;
        for (size_t t = 0; t < m && good < 0.5 && bad <= 0.5; ++t) {
            const auto& f = faces[t * hop % m];
            const Eigen::Vector3f a = Vert(mesh, f[0]), b = Vert(mesh, f[1]), c = Vert(mesh, f[2]);
            const double share = (b - a).cross(c - a).norm() / area;
            const int cells = std::clamp(static_cast<int>(std::ceil(std::sqrt(60 * share))), 1, 6);
            for (int i = 0; i < cells; ++i)
                for (int j = 0; i + j < cells; ++j) {
                    const Eigen::Vector3f x = a + (b - a) * ((i + 1 / 3.f) / cells) + (c - a) * ((j + 1 / 3.f) / cells);
                    int blocked = 0, seen = 0;
                    for (const size_t v : order) {
                        const int value = views[v].At(x);
                        if (value < 0 || tree.Occluded(views[v].center, x, SIZE_MAX)) continue;
                        ++(value ? seen : blocked);
                        if (seen > 1 && seen * 10 > blocked + 10) break;
                    }
                    (blocked > 1 && seen <= 1 + blocked / 50 ? good : bad) += share / (cells * (cells + 1) / 2);
                }
        }
        if (good >= 0.5) patches[li] = std::move(faces);
    }, 1);
    for (size_t i = 0; i < loops.size(); ++i) {
        if (patches[i].empty()) continue;
        ++result.loops;
        result.closedEdges += loops[i].size();
        result.faces += patches[i].size();
        for (const auto& f : patches[i]) mesh.faces.emplace_back(f[0], f[1], f[2]);
    }
    return result;
}

cv::Mat ReadImage(const std::filesystem::path& p, int flags) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    auto buf = scan360::ReadBuffer(f);
    if (buf.empty()) return {};
    return cv::imdecode(buf, flags);
}

TexResult TextureMesh(colmap::PlyMesh& mesh, const std::vector<TexView>& views, const TexOptions& opt,
                      const TexProgress& progressIn, const std::function<void()>& throwIfCancelled) {
    std::mutex progMu;
    auto progress = [&](const std::string& s, double f, const std::string& m) {
        std::lock_guard lk(progMu);
        if (progressIn) progressIn(s, f, m);
    };
    auto check = [&] {
        if (throwIfCancelled) throwIfCancelled();
    };
    TexResult res;
    const size_t F = mesh.faces.size(), N = views.size();
    res.stats.faces = F;
    if (F == 0 || N == 0) throw std::runtime_error("메시 면이나 사진이 없음");

    using Timer = std::chrono::steady_clock;
    auto tick = Timer::now();
    auto lap = [&] {
        auto now = Timer::now();
        double dt = std::chrono::duration<double>(now - tick).count();
        tick = now;
        return dt;
    };
    const auto adj = BuildAdjacency(mesh);
    const auto normals = FaceNormals(mesh);
    progress("select", 0, "가림 검사 준비");
    auto occ = std::make_unique<Occlusion>();
    occ->Build(mesh);
    check();

    // ---------- 1. 면마다 후보 뷰 (각도·화면 안·마스크·가림) + 색 표본 ----------
    std::unique_ptr<gpu::Visibility> device;
    {
        try {
            auto point = [](const Eigen::Vector3f& p) { return gpu::Point{p.x(), p.y(), p.z()}; };
            std::vector<gpu::Triangle> triangles(F);
            for (size_t i = 0; i < F; ++i) {
                const auto v = FaceIdx(mesh.faces[i]);
                triangles[i] = {point(Vert(mesh, v[0])), point(Vert(mesh, v[1])), point(Vert(mesh, v[2]))};
            }
            std::vector<gpu::View> cameras(N);
            for (size_t i = 0; i < N; ++i) {
                auto& dst = cameras[i];
                const auto& src = views[i];
                dst.origin = point(src.center);
                dst.width = src.width;
                dst.height = src.height;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        dst.row[r][c] = src.P(r, c);
            }
            device = gpu::create(triangles, cameras);
        } catch (const std::bad_alloc&) {
            device.reset();
        }
    }
    check();
    res.stats.prepareSec = lap();
    struct Score {
        int view;
        float score;
    };
    std::vector<std::vector<Score>> cands(F);
    std::vector<int> label(F, -1);
    res.faceFlip.assign(F, 0);
    std::atomic<int64_t> totalCands{0}, rejected{0};
    const float T = opt.consistencyThreshold / 20.0f;  // √밝기 공간에서의 거리
    const float T2 = T * T;
    auto evaluate = [&](size_t fi, const unsigned char* flags) {
        thread_local std::vector<Cand> out;
        out.clear();
        const Eigen::Vector3f& n = normals[fi];
        if (n.squaredNorm() < 1e-10f) return;
        const auto id = FaceIdx(mesh.faces[fi]);
        const std::array<Eigen::Vector3f, 3> v = {Vert(mesh, id[0]), Vert(mesh, id[1]), Vert(mesh, id[2])};
        const Eigen::Vector3f c = (v[0] + v[1] + v[2]) / 3.0f;

        for (size_t ii = 0; ii < N; ++ii) {
            if (flags && !flags[ii]) continue;
            const TexView& V = views[ii];
            const float cs = n.dot((V.center - c).normalized());
            if (std::abs(cs) < static_cast<float>(opt.minCosNormalAngle)) continue;
            std::array<Eigen::Vector2f, 3> p;
            bool ok = true;
            for (int k = 0; k < 3 && ok; ++k) {
                if (ProjDepth(V.P, v[k]) <= 0) {
                    ok = false;
                    break;
                }
                p[k] = Project(V.P, v[k]);
                ok = p[k].x() >= 1 && p[k].y() >= 1 && p[k].x() < V.width - 1 && p[k].y() < V.height - 1;
            }
            if (!ok) continue;
            const Eigen::Vector2f pc = (p[0] + p[1] + p[2]) / 3.0f;
            // 마스크: 꼭짓점·중심·변 중점
            if (!MaskOk(V, pc)) continue;
            for (int k = 0; k < 3 && ok; ++k)
                ok = MaskOk(V, p[k]) && MaskOk(V, 0.5f * (p[k] + p[(k + 1) % 3]));
            if (!ok) continue;
            // 가림: 중심 + 꼭짓점을 중심 쪽으로 15% 들인 점 3개 중 3곳 이상 보여야 한다
            if (!flags || flags[ii]==2) {
                int seen = occ->Occluded(V.center, c, fi) ? 0 : 1;
                // Stop only when remaining votes cannot change the 3-of-4 decision.
                for (int k = 0; k < 3 && seen < 3 && seen >= k; ++k)
                    if (!occ->Occluded(V.center, v[k] + 0.15f * (c - v[k]), fi)) ++seen;
                if (seen < 3) continue;
            }
            const Eigen::Vector2f e1 = p[1] - p[0], e2 = p[2] - p[0];
            float res = std::abs(e1.x() * e2.y() - e1.y() * e2.x());
            float area = 1;  // 아래부터는 품질 배수
            if (!V.prefer.empty()) {
                const int x = static_cast<int>(pc.x() * V.preferScale), y = static_cast<int>(pc.y() * V.preferScale);
                if (x >= 0 && y >= 0 && x < V.prefer.cols && y < V.prefer.rows && V.prefer.at<uint8_t>(y, x)) area *= V.preferBonus;
            }
            Eigen::Vector3f col = Eigen::Vector3f::Zero();
            int ns = 0;
            const std::array<Eigen::Vector2f, 4> qs = {pc, Eigen::Vector2f(0.5f * (pc + p[0])), Eigen::Vector2f(0.5f * (pc + p[1])),
                                                       Eigen::Vector2f(0.5f * (pc + p[2]))};
            for (const Eigen::Vector2f& q : qs) {
                Eigen::Vector3f s;
                if (Sample(V.small, q.x() * V.smallScale, q.y() * V.smallScale, s)) col += s, ++ns;
            }
            if (ns == 0) continue;
            out.push_back({static_cast<int>(ii), res * area * V.weight, col / static_cast<float>(ns), cs < 0, (V.center - c).normalized()});
        }
        if (out.empty()) return;
        auto& cs = out;
        totalCands.fetch_add(cs.size(), std::memory_order_relaxed);
        for (auto& one : cs) one.color = one.color.cwiseMax(0.0f).cwiseSqrt();  // 색 일치용 색은 √ 공간으로 (어두운 색 차이를 더 크게)
        if (cs.size() >= 3) {
            thread_local std::vector<float> w;
            w.assign(cs.size(), 1.f);
            const float cosT = static_cast<float>(std::cos(opt.voteAngleDeg * 3.14159265358979 / 180.0));
            for (size_t a = 0; a < cs.size(); ++a) {
                int dens = 0;
                for (const auto& b : cs)
                    dens += cs[a].dir.dot(b.dir) > cosT ? 1 : 0;
                w[a] /= static_cast<float>(std::max(1, dens));
            }
            size_t best = 0;
            float bestCount = -1;
            float bestScore = -1;
            for (size_t a = 0; a < cs.size(); ++a) {
                float cnt = 0;
                float sc = 0;
                for (size_t bi = 0; bi < cs.size(); ++bi)
                    if ((cs[bi].color - cs[a].color).squaredNorm() < T2) cnt += w[bi], sc += cs[bi].score;
                if (cnt > bestCount + 1e-4f || (std::abs(cnt - bestCount) <= 1e-4f && sc > bestScore))
                    best = a, bestCount = cnt, bestScore = sc;
            }
            Eigen::Vector3f center = cs[best].color;
            for (int it = 0; it < 3; ++it) {
                Eigen::Vector3f sum = Eigen::Vector3f::Zero();
                int cnt = 0;
                for (const auto& b : cs)
                    if ((b.color - center).squaredNorm() < T2) sum += b.color, ++cnt;
                if (cnt == 0) break;
                center = sum / static_cast<float>(cnt);
            }
            const size_t before = cs.size();
            std::erase_if(cs, [&](const Cand& b) { return (b.color - center).squaredNorm() >= T2; });
            if (cs.empty()) return; // 일어나지 않아야 함
            rejected += static_cast<int64_t>(before - cs.size());
        }
        float front = 0, back = 0;
        for (const auto& c : cs)
            (c.back ? back : front) += c.score;
        res.faceFlip[fi] = back > front;
        auto& scores = cands[fi];
        scores.reserve(cs.size());
        float best = -1;
        for (const auto& c : cs)
            if (c.back == (back > front)) {
                scores.push_back({c.view, c.score});
                if (c.score > best) {
                    best = c.score;
                    label[fi] = c.view;
                }
            }
    };
    // Double buffer. Only the producer calls CUDA. Failed batches are fully replayed on CPU.
    std::vector<unsigned char> buffers[2];
    size_t batch = device ? device->capacity() : 16384;
    if (device) {
        try {
            for (auto& buf : buffers)
                buf.resize(batch * N);
        } catch (const std::bad_alloc&) {
            device.reset();
        }
    }
    if (device) res.stats.gpuBytes = device->bytes();
    std::future<bool> ready;
    auto submit = [&](size_t first, int slot) {
        ready = std::async(std::launch::async, [&, first, slot] {
            auto start = Timer::now();
            bool ok = device->query(int(first), int(std::min(batch, F - first)), buffers[slot].data());
            res.stats.gpuSec += std::chrono::duration<double>(Timer::now() - start).count();
            return ok;
        });
    };
    if (device) submit(0, 0);
    for (size_t first = 0, slot = 0; first < F; first += batch, slot ^= 1) {
        check();
        if (device && !ready.get()) device.reset();
        const size_t len = std::min(batch, F - first);
        if (device) {
            res.stats.gpuFaces += len;
            if (first + len < F) submit(first + len, int(slot ^ 1));
        }
        progress("select", double(first) / F,
                 std::format("{} 사진 고르기 {}/{} 면", device ? "CUDA + CPU" : "CPU (CUDA 대체)", first, F));
        const auto* flags = device ? buffers[slot].data() : nullptr;
        ParallelFor(
            int64_t(len),
            [&](int64_t k) {
                if ((k & 1023) == 0) check();
                evaluate(first + k, flags ? flags + k * N : nullptr);
            },
            16);
    }
    device.reset();
    for (auto& buf : buffers)
        std::vector<unsigned char>{}.swap(buf);
    res.stats.selectSec = lap();
    res.stats.candidatesPerFace = double(totalCands.load()) / F;
    res.stats.rejectedByConsistency = totalCands ? double(rejected.load()) / totalCands.load() : 0;
    check();
    auto scoreOf = [&](size_t fi, int view) -> float {
        for (const auto& c : cands[fi])
            if (c.view == view) return c.score;
        return -1;
    };
    for (int it = 0; it < opt.smoothingIterations; ++it) {
        std::vector<int> nl = label;
        ParallelFor(static_cast<int64_t>(F), [&](int64_t fi) {
            if (label[fi] < 0) return;
            std::array<std::pair<int, int>, 12> cnt{};
            int nc = 0;
            for (const uint32_t ni : adj[fi]) {
                const int l = label[ni];
                if (l < 0) continue;
                int k = 0;
                while (k < nc && cnt[k].first != l) ++k;
                if (k == nc) {
                    if (nc == static_cast<int>(cnt.size())) continue;
                    cnt[nc++] = {l, 0};
                }
                ++cnt[k].second;
            }
            int bestL = label[fi], bestC = 0;
            for (int k = 0; k < nc; ++k)
                if (cnt[k].first == bestL) bestC = cnt[k].second;
            for (int k = 0; k < nc; ++k)
                if (cnt[k].second > bestC && scoreOf(static_cast<size_t>(fi), cnt[k].first) > 0)
                    bestC = cnt[k].second, bestL = cnt[k].first;
            nl[fi] = bestL;
        }, 1024);
        label.swap(nl);
    }
    // 이어진 면은 되도록 같은 사진으로 (PhotoCuts.h)
    const auto cuts = [&] {
        size_t seams = 0;
        for (size_t fi = 0; fi < F; ++fi)
            if (label[fi] >= 0)
                for (const uint32_t ni : adj[fi]) seams += ni > fi && label[ni] >= 0 && label[ni] != label[fi];
        return seams;
    };
    res.stats.seamsBefore = cuts();
    JoinPhotos(cands, adj, normals, label, check);
    res.stats.seamsAfter = cuts();
    cands.clear();
    cands.shrink_to_fit();
    check();

    // ---------- 3b. 이웃 따라 채우기 ----------
    auto relaxedOk = [&](size_t fi, int view, bool& back) {
        const TexView& V = views[view];
        const auto id = FaceIdx(mesh.faces[fi]);
        const Eigen::Vector3f a = Vert(mesh, id[0]), b = Vert(mesh, id[1]), cc = Vert(mesh, id[2]);
        const Eigen::Vector3f c = (a + b + cc) / 3.0f;
        const float cs = normals[fi].dot((V.center - c).normalized());
        if (normals[fi].squaredNorm() < 1e-10f || std::abs(cs) < static_cast<float>(opt.neighborMinCos)) return false;
        for (const Eigen::Vector3f& x : {a, b, cc}) {
            if (ProjDepth(V.P, x) <= 0) return false;
            const Eigen::Vector2f p = Project(V.P, x);
            if (p.x() < 1 || p.y() < 1 || p.x() >= V.width - 1 || p.y() >= V.height - 1) return false;
        }
        if (!MaskOk(V, Project(V.P, c))) return false;
        if (occ->Occluded(V.center, c, fi)) return false;
        back = cs < 0;
        return true;
    };
    res.faceFilled.assign(F, 0);
    for (int round = 0; round < opt.neighborFillRounds; ++round) {
        std::vector<int> nl = label;
        std::vector<uint8_t> nflip = res.faceFlip;
        std::atomic<int64_t> filled{0};
        ParallelFor(static_cast<int64_t>(F), [&](int64_t fi) {
            if (label[fi] >= 0) return;
            std::array<std::pair<int, int>, 12> cnt{};
            int nc = 0;
            for (const uint32_t ni : adj[fi]) {
                const int l = label[ni];
                if (l < 0) continue;
                int k = 0;
                while (k < nc && cnt[k].first != l) ++k;
                if (k == nc) {
                    if (nc == static_cast<int>(cnt.size())) continue;
                    cnt[nc++] = {l, 0};
                }
                ++cnt[k].second;
            }
            std::sort(cnt.begin(), cnt.begin() + nc, [](const auto& x, const auto& y) { return x.second > y.second; });
            for (int k = 0; k < nc; ++k) {
                bool back = false;
                if (relaxedOk(static_cast<size_t>(fi), cnt[k].first, back)) {
                    nl[fi] = cnt[k].first;
                    nflip[fi] = back ? 1 : 0;
                    res.faceFilled[fi] = 1;
                    ++filled;
                    return;
                }
            }
        }, 256);
        label.swap(nl);
        res.faceFlip.swap(nflip);
        res.stats.neighborFilled += static_cast<size_t>(filled.load());
        if (filled.load() == 0) break;
    }
    res.stats.flipped = static_cast<size_t>(std::count(res.faceFlip.begin(), res.faceFlip.end(), 1));
    check();

    // ---------- 3c. 온전히 찍힌 적이 없는 면 ----------
    // 놓인 바닥, 깊이 파인 안쪽, 다른 것에 늘 가린 곳. 이런 곳의 정점 색은 학습이 지어낸 것이라 둘레의 사진 색으로 칠한다 (5b)
    // 가운데만 찍힌 면(가린 곳의 경계)은 그 가운데의 사진 색(glimpse)을 쓴다
    std::vector<uint8_t> unseen(F, 0);
    std::vector<Eigen::Vector4f> glimpse(opt.growUnseen ? F : 0, Eigen::Vector4f::Zero());  // 합과 개수
    if (opt.growUnseen) {
        std::vector<uint32_t> rest;
        for (size_t fi = 0; fi < F; ++fi)
            if (label[fi] < 0) rest.push_back(static_cast<uint32_t>(fi));
        // 가운데가 찍힌 사진들의 색의 합과 장수. partly면 온전히 찍힌 사진이 있을 때 그만둔다
        const auto look = [&](size_t fi, bool partly) -> std::optional<Eigen::Vector4f> {
            const auto id = FaceIdx(mesh.faces[fi]);
            const Eigen::Vector3f a = Vert(mesh, id[0]), b = Vert(mesh, id[1]), d = Vert(mesh, id[2]), c = (a + b + d) / 3.0f;
            Eigen::Vector4f seen = Eigen::Vector4f::Zero();
            for (const TexView& V : views) {
                auto clear = [&](const Eigen::Vector3f& x) {
                    if (ProjDepth(V.P, x) <= 0) return false;
                    const Eigen::Vector2f p = Project(V.P, x);
                    return p.x() >= 1 && p.y() >= 1 && p.x() < V.width - 1 && p.y() < V.height - 1 && MaskOk(V, p);
                };
                if (!clear(c) || occ->Occluded(V.center, c, fi)) continue;
                if (partly && clear(a) && clear(b) && clear(d)) return std::nullopt;
                const Eigen::Vector2f p = Project(V.P, c) * V.smallScale;
                if (Eigen::Vector3f color; Sample(V.small, p.x(), p.y(), color)) seen += Eigen::Vector4f(color.x(), color.y(), color.z(), 1);
            }
            return seen;
        };
        ParallelFor(static_cast<int64_t>(rest.size()), [&](int64_t j) {
            if (const auto seen = look(rest[j], true)) unseen[rest[j]] = 1, glimpse[rest[j]] = *seen;
        }, 64);
        // 곁의 사진 면도 같은 방법으로 재어 둔다. 고른 사진의 색과 얼마나 다른지 알아야 이어 칠할 수 있다 (5b)
        std::vector<uint32_t> beside;
        for (size_t fi = 0; fi < F; ++fi)
            if (label[fi] >= 0 && std::ranges::any_of(adj[fi], [&](uint32_t ni) { return unseen[ni] != 0; })) beside.push_back(static_cast<uint32_t>(fi));
        ParallelFor(static_cast<int64_t>(beside.size()), [&](int64_t j) { glimpse[beside[j]] = *look(beside[j], false); }, 64);
        res.stats.unseen = static_cast<size_t>(std::count(unseen.begin(), unseen.end(), 1));
        check();
    }

    occ.reset();  // release the CGAL tree before allocating the atlas and sparse system
    // ---------- 4. 구역 (같은 뷰로 이어진 면들) ----------
    std::vector<FaceRegion> regions;
    std::vector<int> faceRegion(F, -1);
    {
        std::vector<uint8_t> seen(F, 0);
        for (size_t fi = 0; fi < F; ++fi) {
            if (seen[fi] || label[fi] < 0) continue;
            FaceRegion r;
            r.view = label[fi];
            std::queue<uint32_t> q;
            q.push(static_cast<uint32_t>(fi));
            seen[fi] = 1;
            while (!q.empty()) {
                const uint32_t cur = q.front();
                q.pop();
                faceRegion[cur] = static_cast<int>(regions.size());
                r.faces.push_back(cur);
                for (const uint32_t ni : adj[cur])
                    if (!seen[ni] && label[ni] == r.view) seen[ni] = 1, q.push(ni);
            }
            regions.push_back(std::move(r));
        }
    }
    std::vector<uint32_t> fallback;  // 정점 색으로 채울 면
    for (size_t fi = 0; fi < F; ++fi)
        if (label[fi] < 0) fallback.push_back(static_cast<uint32_t>(fi));
    res.stats.regions = regions.size();
    res.stats.fallback = fallback.size();
    res.stats.assigned = F - fallback.size();

    std::vector<RegionProj> rp(regions.size());
    for (size_t ri = 0; ri < regions.size(); ++ri) {
        const TexView& V = views[regions[ri].view];
        auto& R = rp[ri];
        R.proj.resize(regions[ri].faces.size());
        R.minX = R.minY = std::numeric_limits<float>::max();
        R.maxX = R.maxY = std::numeric_limits<float>::lowest();
        for (size_t i = 0; i < regions[ri].faces.size(); ++i) {
            const auto id = FaceIdx(mesh.faces[regions[ri].faces[i]]);
            for (int k = 0; k < 3; ++k) {
                const Eigen::Vector2f p = Project(V.P, Vert(mesh, id[k]));
                R.proj[i][k] = p;
                R.minX = std::min(R.minX, p.x()), R.minY = std::min(R.minY, p.y());
                R.maxX = std::max(R.maxX, p.x()), R.maxY = std::max(R.maxY, p.y());
            }
        }
    }

    // ---------- 5. 아틀라스 배치 (선반 쌓기, 상한 안에 들 때까지 배율을 줄인다) ----------
    constexpr int pad = 3;  // 구역 둘레에 사진을 더 담아 두는 띠 (6)
    const int cell = opt.fallbackCell;
    std::vector<Placement> place(regions.size());
    int aw = 0, ah = 0, fbY0 = 0, fbCols = 1;
    double scale = 1, area = 0;  // 원본 해상도보다 크게 굽지 않는다
    for (const auto& R : rp) area += static_cast<double>(R.maxX - R.minX + 1) * (R.maxY - R.minY + 1);
    if (const double budget = 0.8 * static_cast<double>(opt.maxAtlasSize) * opt.maxAtlasSize; area > budget) scale = std::sqrt(budget / area);
    std::vector<size_t> order(regions.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    for (int attempt = 0;; ++attempt) {
        auto bw = [&](size_t i) { return static_cast<int>(std::ceil((rp[i].maxX - rp[i].minX) * scale)) + 1 + 2 * pad; };
        auto bh = [&](size_t i) { return static_cast<int>(std::ceil((rp[i].maxY - rp[i].minY) * scale)) + 1 + 2 * pad; };
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return bh(a) > bh(b); });
        int64_t total = 0;
        int maxW = cell;
        for (size_t i : order) total += static_cast<int64_t>(bw(i)) * bh(i), maxW = std::max(maxW, bw(i));
        total += static_cast<int64_t>(fallback.size()) * cell * cell;
        int side = std::max(static_cast<int>(std::ceil(std::sqrt(total * 1.15))), maxW);
        aw = 1;
        while (aw < side) aw *= 2;
        aw = std::min(aw, opt.maxAtlasSize);
        int x = 0, y = 0, shelf = 0;
        bool fits = maxW <= aw;
        for (size_t k = 0; k < order.size() && fits; ++k) {
            const size_t i = order[k];
            if (x + bw(i) > aw) y += shelf, x = 0, shelf = 0;
            place[i] = {x + pad, y + pad, bw(i) - 2 * pad, bh(i) - 2 * pad};
            x += bw(i);
            shelf = std::max(shelf, bh(i));
        }
        y += shelf;
        fbY0 = y;
        fbCols = std::max(1, aw / cell);
        ah = y + static_cast<int>((fallback.size() + fbCols - 1) / fbCols) * cell;
        if (fits && ah <= opt.maxAtlasSize) break;
        if (attempt > 200) throw std::runtime_error("텍스처 아틀라스 배치 실패");
        scale *= 0.98;
    }
    ah = std::max(ah, 1);
    res.stats.scale = scale;
    res.stats.atlasWidth = aw;
    res.stats.atlasHeight = ah;
    progress("bake", 0, std::format("{}×{} 텍스처 굽기", aw, ah));

    // 면의 아틀라스 좌표 (픽셀, 위가 0)
    auto atlasVerts = [&](size_t ri, size_t i) {
        std::array<Eigen::Vector2f, 3> a;
        for (int k = 0; k < 3; ++k)
            a[k] = Eigen::Vector2f((rp[ri].proj[i][k].x() - rp[ri].minX) * scale + place[ri].x,
                                   (rp[ri].proj[i][k].y() - rp[ri].minY) * scale + place[ri].y);
        return a;
    };
    auto fbVerts = [&](size_t j) {
        const int cx = static_cast<int>(j % fbCols) * cell, cy = fbY0 + static_cast<int>(j / fbCols) * cell;
        const float in = 0.5f, s = static_cast<float>(cell) - 1.5f;  // in = 칸의 가장자리에 둘 여백
        return std::array<Eigen::Vector2f, 3>{Eigen::Vector2f(cx + in, cy + in), Eigen::Vector2f(cx + in + s, cy + in),
                                              Eigen::Vector2f(cx + in, cy + in + s)};
    };

    res.faceUvs.assign(F * 6, 0.0f);
    res.faceView.assign(F, -1);
    const float iw = 1.0f / aw, ih = 1.0f / ah;
    for (size_t ri = 0; ri < regions.size(); ++ri)
        for (size_t i = 0; i < regions[ri].faces.size(); ++i) {
            const auto a = atlasVerts(ri, i);
            const uint32_t fi = regions[ri].faces[i];
            res.faceView[fi] = regions[ri].view;
            for (int k = 0; k < 3; ++k) res.faceUvs[fi * 6 + k * 2] = a[k].x() * iw, res.faceUvs[fi * 6 + k * 2 + 1] = 1 - a[k].y() * ih;
        }
    for (size_t j = 0; j < fallback.size(); ++j) {
        const auto a = fbVerts(j);
        const uint32_t fi = fallback[j];
        for (int k = 0; k < 3; ++k) res.faceUvs[fi * 6 + k * 2] = a[k].x() * iw, res.faceUvs[fi * 6 + k * 2 + 1] = 1 - a[k].y() * ih;
    }

    res.stats.smoothSec=lap();
    // ---------- 6. 굽기: 뷰마다 사진을 한 번만 읽는다 ----------
    cv::Mat& atlas = res.atlas;
    atlas = cv::Mat::zeros(ah, aw, CV_8UC3);
    std::vector<uint8_t> baked(size_t(aw) * ah);  // 1 = 사진이나 색을 담은 픽셀
    auto rasterize = [&](const std::array<Eigen::Vector2f, 3>& a, auto&& colorAt) {
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({a[0].x(), a[1].x(), a[2].x()}))) - 1);
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({a[0].y(), a[1].y(), a[2].y()}))) - 1);
        const int x1 = std::min(aw - 1, static_cast<int>(std::ceil(std::max({a[0].x(), a[1].x(), a[2].x()}))) + 1);
        const int y1 = std::min(ah - 1, static_cast<int>(std::ceil(std::max({a[0].y(), a[1].y(), a[2].y()}))) + 1);
        for (int py = y0; py <= y1; ++py)
            for (int px = x0; px <= x1; ++px) {
                const Eigen::Vector3f b = Barycentric(Eigen::Vector2f(px + 0.5f, py + 0.5f), a[0], a[1], a[2]);
                if (std::min({b.x(), b.y(), b.z()}) < -1e-4f) continue;
                Eigen::Vector3f col;
                if (!colorAt(b, col)) continue;
                auto* d = atlas.ptr<uint8_t>(py) + 3 * px;
                for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>(std::clamp(col[c] + 0.5f, 0.0f, 255.0f));
                baked[static_cast<size_t>(py) * aw + px] = 1;
            }
    };
    std::vector<std::vector<size_t>> byView(N);
    for (size_t ri = 0; ri < regions.size(); ++ri) byView[regions[ri].view].push_back(ri);
    std::vector<int> usedViews;
    for (size_t v = 0; v < N; ++v)
        if (!byView[v].empty()) usedViews.push_back(static_cast<int>(v));
    std::atomic<int> bakedViews{0};
    auto bake = [&](int v, const cv::Mat& img) {
        check();
        if (img.empty()) throw std::runtime_error("사진을 읽을 수 없음: " + views[v].name);
        // 0.6배보다 작게 줄여 담을 때 원본을 점으로 읽으면 가장자리에 톱니가 생긴다. 절반으로 줄인 것에서 읽는다
        cv::Mat half;
        if (scale < .6) cv::resize(img, half, cv::Size(), .5, .5, cv::INTER_AREA);
        for (const size_t ri : byView[v])
            for (size_t i = 0; i < regions[ri].faces.size(); ++i) {
                const auto& p = rp[ri].proj[i];
                rasterize(atlasVerts(ri, i), [&](const Eigen::Vector3f& b, Eigen::Vector3f& col) {
                    const Eigen::Vector2f q = b.x() * p[0] + b.y() * p[1] + b.z() * p[2];
                    return (!half.empty() && Sample(half, q.x() * .5f, q.y() * .5f, col)) || Sample(img, q.x(), q.y(), col);
                });
            }
        // Small triangles can contain no sample centre at a lower scale.
        // Give each projected patch a continuous photo border, rather than
        // propagating unrelated colours from the nearest baked triangle.
        for (size_t ri:byView[v]) {
            const auto& b=place[ri];
            // Only sample a narrow band near the projected silhouette. Empty
            // corners of a bounding rectangle should not store unrelated photos.
            for (size_t i=0;i<regions[ri].faces.size();++i) {
                const auto& near=adj[regions[ri].faces[i]];
                if (near.size()==3 && std::all_of(near.begin(),near.end(),[&](auto f){return faceRegion[f]==int(ri);})) continue;
                const auto a=atlasVerts(ri,i);
                for (int k=0;k<3;++k) {
                    const auto& p=a[k];
                    const auto& q=a[(k+1)%3];
                    const int steps=std::max(1,int(std::ceil((q-p).norm())));
                    for (int j=0;j<=steps;++j) {
                        const Eigen::Vector2f mid=p+(q-p)*(float(j)/steps);
                        const int x=int(mid.x()), y=int(mid.y());
                        for (int yy=std::max(y-1,b.y);yy<=std::min(y+1,b.y+b.h-1);++yy)
                            for (int xx=std::max(x-1,b.x);xx<=std::min(x+1,b.x+b.w-1);++xx)
                                if (!baked[yy*aw+xx]) baked[yy*aw+xx]=2;
                    }
                }
            }
            for (int y=0;y<b.h;++y) for (int x=0;x<b.w;++x) {
                const size_t idx=size_t(b.y+y)*aw+b.x+x;
                if (baked[idx]!=2) continue;
                baked[idx]=0;
                const float u=float(rp[ri].minX+(x+.5)/scale);
                const float t=float(rp[ri].minY+(y+.5)/scale);
                if (u<1 || t<1 || u>=img.cols-1 || t>=img.rows-1 || !MaskOk(views[v],{u,t})) continue;
                Eigen::Vector3f col;
                if ((half.empty() || !Sample(half,u*.5f,t*.5f,col)) && !Sample(img,u,t,col)) continue;
                auto* px=atlas.ptr<uint8_t>(b.y+y)+3*(b.x+x);
                for (int k=0;k<3;++k) px[k]=cv::saturate_cast<uchar>(col[k]);
                baked[idx]=1;
            }
        }
        const int d = ++bakedViews;
        progress("bake", static_cast<double>(d) / usedViews.size(), std::format("굽기 {}/{} 사진", d, usedViews.size()));
    };
    ParallelFor(static_cast<int64_t>(usedViews.size()), [&](int64_t k) {
        const int v = usedViews[k];
        bake(v, ReadImage(views[v].imagePath, cv::IMREAD_COLOR));
    }, 1);
    res.stats.atlasSec=lap();
    // Normalize over covered texels only. Zero-valued real pixels remain valid.
    auto covered = [&](float x, float y, Eigen::Vector3f& col) {
        x -= 0.5f; y -= 0.5f;
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        col.setZero();
        float weight = 0;
        for (int j = y0; j <= y0 + 1; ++j)
            for (int i = x0; i <= x0 + 1; ++i) {
                if (i < 0 || j < 0 || i >= aw || j >= fbY0 || !baked[size_t(j)*aw+i]) continue;
                const float w = (1 - std::abs(x-i)) * (1 - std::abs(y-j));
                const auto* p = atlas.ptr<uint8_t>(j) + 3*i;
                for (int c = 0; c < 3; ++c) col[c] += w * p[c];
                weight += w;
            }
        if (weight < 0.25f) return false;
        col /= weight;
        return true;
    };
    check();

    // ---------- 7. 전역 색 맞춤: 구역 꼭짓점마다 보정값, 이음매에서 양쪽이 같아지고 구역 안에서는 매끄럽게 ----------
    if (!regions.empty()) {
        progress("color", 0, "이음매 색 맞추기");
        // 변수: (구역, 정점)
        std::vector<std::unordered_map<size_t, int>> var(regions.size());
        int nv = 0;
        for (size_t ri = 0; ri < regions.size(); ++ri)
            for (const uint32_t fi : regions[ri].faces)
                for (const size_t vi : FaceIdx(mesh.faces[fi]))
                    if (var[ri].emplace(vi, nv).second) ++nv;
        std::vector<std::pair<uint32_t, uint32_t>> faceLocal(F, {UINT32_MAX, 0});  // (구역, 구역 안 번호)
        for (size_t ri = 0; ri < regions.size(); ++ri)
            for (size_t i = 0; i < regions[ri].faces.size(); ++i)
                faceLocal[regions[ri].faces[i]] = {static_cast<uint32_t>(ri), static_cast<uint32_t>(i)};

        // 아틀라스에서 면 안쪽 점의 색 (면의 꼭짓점 a→b 변 위 t 지점을 맞은편 꼭짓점 쪽으로 15% 들임)
        auto edgeColor = [&](uint32_t fi, size_t va, size_t vb, float t, Eigen::Vector3f& col) {
            const auto [ri, i] = faceLocal[fi];
            const auto id = FaceIdx(mesh.faces[fi]);
            const auto a = atlasVerts(ri, i);
            int ka = -1, kb = -1;
            for (int k = 0; k < 3; ++k) {
                if (id[k] == va) ka = k;
                if (id[k] == vb) kb = k;
            }
            if (ka < 0 || kb < 0) return false;
            const int ko = 3 - ka - kb;
            const Eigen::Vector2f e = (1 - t) * a[ka] + t * a[kb];
            const Eigen::Vector2f q = 0.85f * e + 0.15f * a[ko];
            return covered(q.x(), q.y(), col);
        };

        // SimplicialLDLT consumes only the lower triangle. Preserve summation
        // order for those entries and skip the unused mirror coefficients.
        std::vector<Eigen::Triplet<double>> tr;
        tr.reserve(F*6);
        Eigen::MatrixXd rhs = Eigen::MatrixXd::Zero(nv, 3);
        size_t seams = 0;

        for (size_t fi = 0; fi < F; ++fi) {
            const int rl = faceRegion[fi];
            if (rl < 0) continue;
            const auto id = FaceIdx(mesh.faces[fi]);
            for (const uint32_t ni : adj[fi]) {
                if (ni <= fi) continue;
                const int rr = faceRegion[ni];
                if (rr < 0 || rr == rl) continue;
                const auto nid = FaceIdx(mesh.faces[ni]);
                // 공유 변
                size_t va = SIZE_MAX, vb = SIZE_MAX;
                for (int e = 0; e < 3; ++e)
                    for (int ne = 0; ne < 3; ++ne)
                        if (EdgeKey(id[e], id[(e + 1) % 3]) == EdgeKey(nid[ne], nid[(ne + 1) % 3])) va = id[e], vb = id[(e + 1) % 3];
                if (va == SIZE_MAX) continue;
                const int la = var[rl].at(va), lb = var[rl].at(vb), ra = var[rr].at(va), rb = var[rr].at(vb);
                for (const float t : {0.1f, 0.5f, 0.9f}) {
                    Eigen::Vector3f cl, cr;
                    if (!edgeColor(static_cast<uint32_t>(fi), va, vb, t, cl) || !edgeColor(ni, va, vb, t, cr)) continue;
                    // ((1-t) g_la + t g_lb) - ((1-t) g_ra + t g_rb) = f_r - f_l
                    const std::array<std::pair<int, double>, 4> row = {
                        std::pair{la, 1.0 - t}, std::pair{lb, static_cast<double>(t)}, std::pair{ra, -(1.0 - t)},
                        std::pair{rb, -static_cast<double>(t)}};
                    for (const auto& [i, wi] : row)
                        for (const auto& [j, wj] : row) if (i>=j) tr.emplace_back(i, j, wi * wj);
                    for (const auto& [i, wi] : row)
                        for (int c = 0; c < 3; ++c) rhs(i, c) += wi * static_cast<double>(cr[c] - cl[c]);
                    ++seams;
                }
            }
        }
        if (seams > 0) {
            // 구역 안 이웃 꼭짓점끼리 매끄럽게 (변마다 한 번)
            const double ws = opt.colorSmoothness;
            for (size_t ri = 0; ri < regions.size(); ++ri) {
                std::unordered_map<uint64_t, char> seen;
                for (const uint32_t fi : regions[ri].faces) {
                    const auto id = FaceIdx(mesh.faces[fi]);
                    for (int e = 0; e < 3; ++e) {
                        if (!seen.emplace(EdgeKey(id[e], id[(e + 1) % 3]), 1).second) continue;
                        const int a = var[ri].at(id[e]), b = var[ri].at(id[(e + 1) % 3]);
                        tr.emplace_back(a, a, ws), tr.emplace_back(b, b, ws), tr.emplace_back(std::max(a,b), std::min(a,b), -ws);
                    }
                }
            }
            for (int i = 0; i < nv; ++i) tr.emplace_back(i, i, opt.colorRegularization);
            Eigen::SparseMatrix<double> A(nv, nv);
            A.setFromTriplets(tr.begin(), tr.end());
            tr.clear();
            tr.shrink_to_fit();
            check();
            Eigen::SimplicialLDLT<Eigen::SparseMatrix<double>, Eigen::Lower> solver;
            solver.compute(A);
            if (solver.info() == Eigen::Success) {
                const Eigen::MatrixXd g = solver.solve(rhs);
                progress("color", 0.6, "색 보정 적용");
                // 구운 픽셀에 면마다 꼭짓점 보정값을 보간해 더한다 (픽셀마다 한 번).
                // 면 바로 밖에 사진을 한 픽셀 더 담아 둔 띠는 가장 가까운 면의 값을 받는다. 빼면 보정 전 색이 이음매를 따라 가는 선으로 비친다
                ParallelFor(static_cast<int64_t>(regions.size()), [&](int64_t ri) {
                    const auto& box = place[ri];
                    cv::Mat1f away(box.h, box.w, 3.0f);
                    cv::Mat3f shift(box.h, box.w, cv::Vec3f());
                    for (size_t i = 0; i < regions[ri].faces.size(); ++i) {
                        const uint32_t fi = regions[ri].faces[i];
                        const auto id = FaceIdx(mesh.faces[fi]);
                        Eigen::Matrix3f off;
                        for (int k = 0; k < 3; ++k) off.col(k) = g.row(var[ri].at(id[k])).transpose().cast<float>();
                        const bool rim = adj[fi].size() < 3 || std::ranges::any_of(adj[fi], [&](uint32_t ni) { return faceRegion[ni] != static_cast<int>(ri); });
                        const auto a = atlasVerts(static_cast<size_t>(ri), i);
                        const int x0 = std::max(box.x, static_cast<int>(std::floor(std::min({a[0].x(), a[1].x(), a[2].x()}))) - 2);
                        const int y0 = std::max(box.y, static_cast<int>(std::floor(std::min({a[0].y(), a[1].y(), a[2].y()}))) - 2);
                        const int x1 = std::min(box.x + box.w - 1, static_cast<int>(std::ceil(std::max({a[0].x(), a[1].x(), a[2].x()}))) + 2);
                        const int y1 = std::min(box.y + box.h - 1, static_cast<int>(std::ceil(std::max({a[0].y(), a[1].y(), a[2].y()}))) + 2);
                        for (int py = y0; py <= y1; ++py)
                            for (int px = x0; px <= x1; ++px) {
                                float& best = away(py - box.y, px - box.x);
                                if (best == 0 || !baked[static_cast<size_t>(py) * aw + px]) continue;
                                const Eigen::Vector2f p(px + 0.5f, py + 0.5f);
                                Eigen::Vector3f b = Barycentric(p, a[0], a[1], a[2]);
                                float gap = 0;
                                if (std::min({b.x(), b.y(), b.z()}) < -1e-4f) {
                                    if (!rim) continue;
                                    gap = best;
                                    Eigen::Vector3f nearest = Eigen::Vector3f::Zero();
                                    for (int k = 0; k < 3; ++k) {
                                        const Eigen::Vector2f e = a[(k + 1) % 3] - a[k];
                                        const float t = std::clamp((p - a[k]).dot(e) / std::max(1e-9f, e.squaredNorm()), 0.0f, 1.0f);
                                        const float d = (p - a[k] - t * e).norm();
                                        if (d < gap) gap = d, nearest.setZero(), nearest[k] = 1 - t, nearest[(k + 1) % 3] = t;
                                    }
                                    if (gap >= best) continue;
                                    b = nearest;
                                }
                                best = gap;
                                const Eigen::Vector3f o = off * b;
                                shift(py - box.y, px - box.x) = {o.x(), o.y(), o.z()};
                            }
                    }
                    for (int y = 0; y < box.h; ++y)
                        for (int x = 0; x < box.w; ++x) {
                            if (away(y, x) >= 3) continue;
                            auto* d = atlas.ptr<uint8_t>(box.y + y) + 3 * (box.x + x);
                            for (int c = 0; c < 3; ++c) d[c] = cv::saturate_cast<uchar>(d[c] + std::clamp(shift(y, x)[c], -32.0f, 32.0f));
                        }
                }, 16);
            }
        }
    }
    check();

    const bool hasColor = std::any_of(mesh.vertices.begin(), mesh.vertices.end(),
                                      [](const colmap::PlyMeshVertex& v) { return v.r || v.g || v.b; });
    // ---------- 5b. 사진을 못 입힌 면의 색 ----------
    // 찍혔지만 너무 비스듬해서 못 입힌 면: 정점 색에, 둘레에서 잰 '사진 - 정점 색'을 번지게 해서 더한다 (밝기만 맞고 무늬는 그대로)
    // 온전히 찍힌 적이 없는 면(unseen): 가운데가 찍힌 색을 쓰고, 그마저 없으면 둘레의 색을 안쪽으로 번지게 한다
    struct Grown {
        std::vector<Eigen::Vector3f> value;  // 면마다
        std::vector<uint8_t> known;
        std::vector<Eigen::Vector4f> at;     // 꼭짓점마다 합과 개수
        std::vector<uint32_t> faces;         // value가 있는 면
    };
    // 꺾인 곳 너머의 색은 섞지 않는다. 바닥의 색이 벽을 타고 오르지 않는다
    auto level = [&](uint32_t a, uint32_t b) { return normals[a].dot(normals[b]) > 0.5f; };
    // target 면을 채운다. own = 그 면이 스스로 아는 값, seed = 둘레의 다른 면이 주는 값. bent = 꺾인 곳도 넘어 번진다
    auto grow = [&](bool bent, auto&& target, auto&& own, auto&& seed) {
        Grown g{std::vector<Eigen::Vector3f>(F, Eigen::Vector3f::Zero()), std::vector<uint8_t>(F, 0), {}};
        std::vector<uint32_t> edge, fixed, order, layer, next;
        std::vector<uint8_t> queued(F, 0);
        for (const uint32_t fi : fallback)
            if (target(fi) && own(fi, g.value[fi])) g.known[fi] = queued[fi] = 1, fixed.push_back(fi);
        for (const uint32_t fi : fallback) {
            if (!target(fi)) continue;
            bool touches = false;
            for (const uint32_t ni : adj[fi]) {
                if (!target(ni) && !g.known[ni] && seed(ni, g.value[ni])) g.known[ni] = 1, edge.push_back(ni);
                touches |= g.known[ni] && (bent || level(fi, ni));
            }
            if (touches && !queued[fi]) queued[fi] = 1, layer.push_back(fi);
        }
        auto mean = [&](uint32_t fi) {
            Eigen::Vector3f sum = Eigen::Vector3f::Zero(), over = sum;
            int n = 0, m = 0;
            for (const uint32_t ni : adj[fi]) {
                if (!g.known[ni]) continue;
                if (bent || level(fi, ni)) sum += g.value[ni], ++n;
                else over += g.value[ni], ++m;
            }
            if (n) g.value[fi] = sum / float(n);
            else if (m) g.value[fi] = over / float(m);
        };
        do {
            while (!layer.empty()) {  // 바깥에서 안쪽으로 한 겹씩
                for (const uint32_t fi : layer) mean(fi);
                next.clear();
                for (const uint32_t fi : layer) {
                    g.known[fi] = 1;
                    order.push_back(fi);
                    for (const uint32_t ni : adj[fi])
                        if (!queued[ni] && target(ni) && (bent || level(fi, ni))) queued[ni] = 1, next.push_back(ni);
                }
                layer.swap(next);
            }
            for (const uint32_t fi : fallback)  // 같은 쪽에 아는 색이 하나도 없는 곳은 꺾인 곳 너머에서 받는다
                if (!queued[fi] && target(fi) && std::ranges::any_of(adj[fi], [&](uint32_t ni) { return g.known[ni] != 0; })) queued[fi] = 1, layer.push_back(fi);
        } while (!layer.empty());
        for (int round = 0; round < 100; ++round) {  // 겹의 자국이 남지 않게 고르게
            if (round % 2) for (auto it = order.rbegin(); it != order.rend(); ++it) mean(*it);
            else for (const uint32_t fi : order) mean(fi);
        }
        g.at.assign(mesh.vertices.size(), Eigen::Vector4f::Zero());
        for (const auto* list : {&order, &fixed, &edge})
            for (const uint32_t fi : *list)
                for (const size_t vi : FaceIdx(mesh.faces[fi])) g.at[vi] += Eigen::Vector4f(g.value[fi].x(), g.value[fi].y(), g.value[fi].z(), 1);
        for (const uint32_t fi : edge) g.known[fi] = 0;  // 경계의 사진 면은 채운 면이 아니다
        for (const auto* list : {&order, &fixed, &edge}) g.faces.insert(g.faces.end(), list->begin(), list->end());
        return g;
    };
    Grown shift, around;
    if (opt.growUnseen && !fallback.empty()) {
        auto photoColor = [&](uint32_t fi, Eigen::Vector3f& out) {
            if (faceRegion[fi] < 0) return false;
            const float* uv = res.faceUvs.data() + size_t(fi) * 6;
            Eigen::Vector3f sum = Eigen::Vector3f::Zero(), one;
            int n = 0;
            for (int k = 0; k < 4; ++k) {  // 가운데와, 거기서 꼭짓점 쪽으로 절반 간 세 점
                std::array<float, 3> b{1 / 3.f, 1 / 3.f, 1 / 3.f};
                if (k) b = {1 / 6.f, 1 / 6.f, 1 / 6.f}, b[k - 1] = 2 / 3.f;
                const float x = (b[0] * uv[0] + b[1] * uv[2] + b[2] * uv[4]) * aw, y = (1 - b[0] * uv[1] - b[1] * uv[3] - b[2] * uv[5]) * ah;
                if (covered(x, y, one)) sum += one, ++n;
            }
            if (n) out = sum / float(n);
            return n > 0;
        };
        auto vertexColor = [&](uint32_t fi) {
            Eigen::Vector3f sum = Eigen::Vector3f::Zero();
            for (const size_t vi : FaceIdx(mesh.faces[fi])) sum += Eigen::Vector3f(mesh.vertices[vi].b, mesh.vertices[vi].g, mesh.vertices[vi].r);
            return Eigen::Vector3f(sum / 3.0f);
        };
        shift = grow(true, [&](uint32_t fi) { return hasColor && label[fi] < 0 && !unseen[fi]; },
                     [](uint32_t, Eigen::Vector3f&) { return false; }, [&](uint32_t fi, Eigen::Vector3f& out) {
            if (!photoColor(fi, out)) return false;
            out = (out - vertexColor(fi)).cwiseMax(-64.f).cwiseMin(64.f);
            return true;
        });
        check();
        // 가운데가 찍힌 색은 여러 사진의 색을 그대로 평균한 것이라 색을 맞춘 둘레의 사진과 밝기가 다르다. 둘레의 사진 면에서 잰 차이를 번지게 해서 더한다
        const Grown lift = grow(true, [&](uint32_t fi) { return unseen[fi] != 0; },
                                [](uint32_t, Eigen::Vector3f&) { return false; }, [&](uint32_t fi, Eigen::Vector3f& out) {
            if (!(glimpse[fi].w() > 0) || !photoColor(fi, out)) return false;
            out = (out - Eigen::Vector3f(glimpse[fi].head<3>() / glimpse[fi].w())).cwiseMax(-64.f).cwiseMin(64.f);
            return true;
        });
        check();
        around = grow(false, [&](uint32_t fi) { return unseen[fi] != 0; }, [&](uint32_t fi, Eigen::Vector3f& out) {
            if (!(glimpse[fi].w() > 0)) return false;
            out = glimpse[fi].head<3>() / glimpse[fi].w();
            if (lift.known[fi]) out = (out + lift.value[fi]).cwiseMax(0.f).cwiseMin(255.f);
            return true;
        }, [&](uint32_t fi, Eigen::Vector3f& out) {
            if (photoColor(fi, out)) return true;
            if (!shift.known[fi]) return false;
            out = (vertexColor(fi) + shift.value[fi]).cwiseMax(0.f).cwiseMin(255.f);
            return true;
        });
        check();
    }

    std::vector<uint32_t> first(mesh.vertices.size() + 1, 0), beside(3 * around.faces.size());  // 꼭짓점마다 around의 면
    for (const uint32_t fi : around.faces)
        for (const size_t vi : FaceIdx(mesh.faces[fi])) ++first[vi + 1];
    std::partial_sum(first.begin(), first.end(), first.begin());
    auto slot = first;
    for (const uint32_t fi : around.faces)
        for (const size_t vi : FaceIdx(mesh.faces[fi])) beside[slot[vi]++] = fi;
    auto corner = [&](uint32_t fi, size_t vi) {  // 꺾인 곳의 꼭짓점도 제 쪽 면들의 색만 쓴다
        Eigen::Vector3f sum = around.value[fi];
        int n = 1;
        for (uint32_t k = first[vi]; k < first[vi + 1]; ++k)
            if (beside[k] != fi && level(fi, beside[k])) sum += around.value[beside[k]], ++n;
        return Eigen::Vector3f(sum / float(n));
    };
    for (size_t j = 0; j < fallback.size(); ++j) {
        const auto id = FaceIdx(mesh.faces[fallback[j]]);
        std::array<Eigen::Vector3f, 3> vc;
        for (int k = 0; k < 3; ++k) {
            const auto& V = mesh.vertices[id[k]];
            vc[k] = hasColor ? Eigen::Vector3f(V.b, V.g, V.r) : Eigen::Vector3f(128, 128, 128);  // BGR
        }
        if (opt.growUnseen && around.known[fallback[j]]) {
            for (int k = 0; k < 3; ++k) vc[k] = corner(fallback[j], id[k]);
        } else if (opt.growUnseen && shift.known[fallback[j]]) {
            for (int k = 0; k < 3; ++k) vc[k] += shift.at[id[k]].head<3>() / shift.at[id[k]].w();
        } else {
            const auto fi = fallback[j];
            Eigen::Vector3f sum = Eigen::Vector3f::Zero();
            int count = 0;
            for (const auto ni : adj[fi]) {
                if (faceRegion[ni] < 0 || std::abs(normals[fi].dot(normals[ni])) < 0.85f) continue;
                const auto* uv = res.faceUvs.data() + size_t(ni)*6;
                Eigen::Vector3f col;
                if (covered((uv[0]+uv[2]+uv[4])*aw/3, (3-uv[1]-uv[3]-uv[5])*ah/3, col)) {
                    sum += col;
                    ++count;
                }
            }
            if (count) {
                const Eigen::Vector3f mean = sum / float(count);
                for (auto& color : vc)
                    if (!hasColor) color = mean;
                    else color += (mean-color).cwiseMax(-32.f).cwiseMin(32.f)*0.5f;
            }
        }
        rasterize(fbVerts(j), [&](const Eigen::Vector3f& b, Eigen::Vector3f& col) {
            const Eigen::Vector3f bb = b.cwiseMax(0.0f) / std::max(1e-6f, b.cwiseMax(0.0f).sum());
            col = bb.x() * vc[0] + bb.y() * vc[1] + bb.z() * vc[2];
            return true;
        });
    }
    res.stats.colorSec=lap();
    // 흐린 무늬를 조금 또렷하게
    if (fbY0 > 2) {
        cv::Mat gray;
        cv::cvtColor(atlas.rowRange(0, fbY0), gray, cv::COLOR_BGR2GRAY);
        ParallelFor(fbY0 - 2, [&](int64_t row) {
            const int y = int(row)+1;
            const auto* l = gray.ptr<uint8_t>(y);
            const auto* a = gray.ptr<uint8_t>(y-1);
            const auto* b = gray.ptr<uint8_t>(y+1);
            auto* dst = atlas.ptr<uint8_t>(y);
            for (int x = 1; x+1 < aw; ++x) {
                const size_t i = size_t(y)*aw+x;
                if (!baked[i] || !baked[i-1] || !baked[i+1] || !baked[i-aw] || !baked[i+aw]) continue;
                const int high = 4*l[x]-a[x]-b[x]-l[x-1]-l[x+1];
                const int strength = std::min({6, (std::abs(high)-10)/12, int(l[x])/10});
                if (strength <= 0) continue;
                for (int c = 0; c < 3; ++c) {
                    auto& value = dst[3*x+c];
                    value = cv::saturate_cast<uchar>(value + (high > 0 ? strength : -strength));
                }
            }
        }, 16);
    }
    MatchBorders(mesh, adj, normals, res, baked, check);
    check();
    // ---------- 8. 빈 픽셀 메우기 (구운 픽셀에서 inpaintRadius까지 넓힘, COLMAP) ----------
    // Seed only boundary pixels, preserving row order and BFS tie breaks.
    std::vector<int> front, next;
    for (int y = 0; y < ah; ++y)
        for (int x = 0; x < aw; ++x) {
            const int i = y*aw+x;
            if (baked[i] && ((x && !baked[i-1]) || (x+1 < aw && !baked[i+1]) ||
                             (y && !baked[i-aw]) || (y+1 < ah && !baked[i+aw]))) front.push_back(i);
        }
    for (int step = 0; step < opt.inpaintRadius && !front.empty(); ++step) {
        check();
        next.clear();
        for (const int i : front) {
            auto visit = [&](int n) {
                if (baked[n]) return;
                baked[n] = 1;
                std::memcpy(atlas.data + size_t(n)*3, atlas.data + size_t(i)*3, 3);
                next.push_back(n);
            };
            const int x = i % aw;
            if (x) visit(i-1);
            if (x+1 < aw) visit(i+1);
            if (i >= aw) visit(i-aw);
            if (i+aw < aw*ah) visit(i+aw);
        }
        front.swap(next);
    }
    res.stats.finishSec=lap();
    progress("finish", 1, "텍스처 완료");
    return res;
}

}  // namespace scan360::tex
