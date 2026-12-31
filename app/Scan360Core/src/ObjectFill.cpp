// 물체 모드: 카메라가 못 본 안쪽(앞치마의 뒤, 머리카락 사이)에 남은 구멍을 둘레에 이어 매끈하게 메운다.
// Unity는 면의 뒤쪽을 그리지 않아서, 메우지 않으면 물체 너머가 비쳐 보인다. CGAL은 읽는 데 오래 걸려 파일을 따로 둔다

#include "ObjectParts.h"

#define CGAL_EIGEN3_ENABLED 1
// 여기서 쓰지 않는 갈래가 CGAL 안에 있다는 경고. 링크할 때 나서 외부 헤더의 경고를 끄는 설정(Directory.Build.props)이 듣지 않는다
#pragma warning(push)
#pragma warning(disable : 4702)
#include <CGAL/Exact_predicates_inexact_constructions_kernel.h>
#include <CGAL/Polygon_mesh_processing/orient_polygon_soup.h>
#include <CGAL/Polygon_mesh_processing/polygon_soup_to_polygon_mesh.h>
#include <CGAL/Polygon_mesh_processing/triangulate_hole.h>
#include <CGAL/Surface_mesh.h>
#include <CGAL/boost/graph/Euler_operations.h>
#include <CGAL/boost/graph/border.h>
#pragma warning(pop)

#include <array>
#include <vector>

namespace scan360::objects {

namespace PMP = CGAL::Polygon_mesh_processing;
using Kernel = CGAL::Exact_predicates_inexact_constructions_kernel;
using Surface = CGAL::Surface_mesh<Kernel::Point_3>;
using Eigen::Vector3f;

FillStats FillHoles(colmap::PlyMesh& mesh, const FillRule& allowed, const FillRule& rim) {
    FillStats stats;
    std::vector<Kernel::Point_3> points;
    std::vector<std::array<size_t, 3>> faces;
    for (const auto& v : mesh.vertices) points.emplace_back(v.x, v.y, v.z);
    for (const auto& f : mesh.faces) faces.push_back({static_cast<size_t>(f.vertex_idx1), static_cast<size_t>(f.vertex_idx2), static_cast<size_t>(f.vertex_idx3)});
    PMP::orient_polygon_soup(points, faces);  // 여러 면이 한 점에서만 닿는 곳은 점을 나눠, 구멍의 둘레가 하나로 이어지게 한다
    if (!PMP::is_polygon_soup_a_polygon_mesh(faces)) return stats;
    Surface surface;
    PMP::polygon_soup_to_polygon_mesh(points, faces, surface);
    const size_t known = surface.number_of_vertices(), before = surface.number_of_faces();
    const auto at = [&](Surface::Vertex_index v) {
        const auto& p = surface.point(v);
        return Vector3f(static_cast<float>(p.x()), static_cast<float>(p.y()), static_cast<float>(p.z()));
    };

    std::vector<Surface::Halfedge_index> holes;
    CGAL::extract_boundary_cycles(surface, std::back_inserter(holes));
    for (const auto hole : holes) {
        if (rim) {
            std::vector<Vector3f> around;
            for (const auto h : surface.halfedges_around_face(hole)) around.push_back(at(surface.target(h)));
            if (!rim(around)) continue;
        }
        std::vector<Surface::Face_index> patch;
        std::vector<Surface::Vertex_index> added;
        // C0으로 잇는다: 비누막처럼 둘레 안쪽에만 생겨서, 부풀어 다른 면을 뚫고 나오지 않는다
        PMP::triangulate_refine_and_fair_hole(surface, hole, CGAL::parameters::face_output_iterator(std::back_inserter(patch)).vertex_output_iterator(std::back_inserter(added)).fairing_continuity(0));
        if (patch.empty()) {
            ++stats.open;
            continue;
        }
        std::vector<Vector3f> middles;
        for (const auto f : patch) {
            Vector3f sum = Vector3f::Zero();
            for (const auto v : surface.vertices_around_face(surface.halfedge(f))) sum += at(v);
            middles.push_back(sum / 3);
        }
        if (allowed(middles)) {
            ++stats.holes;
            continue;
        }
        ++stats.open;
        for (const auto f : patch) CGAL::Euler::remove_face(surface.halfedge(f), surface);
    }
    stats.faces = surface.number_of_faces() - before;

    // 색은 이어진 옛 점에서 받는다
    struct Color {
        float r = 0, g = 0, b = 0, n = 0;
    };
    std::vector<Color> colors(surface.num_vertices());
    std::map<std::array<double, 3>, size_t> where;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) where.emplace(std::array{double(mesh.vertices[i].x), double(mesh.vertices[i].y), double(mesh.vertices[i].z)}, i);
    std::vector<Surface::Vertex_index> fresh;
    for (const auto v : surface.vertices()) {
        if (v.idx() >= known) { fresh.push_back(v); continue; }
        const auto& p = surface.point(v);
        const auto& from = mesh.vertices[where.at({p.x(), p.y(), p.z()})];
        colors[v.idx()] = {float(from.r), float(from.g), float(from.b), 1};
    }
    for (bool more = true; more;) {
        more = false;
        auto next = colors;
        for (const auto v : fresh) {
            if (colors[v.idx()].n > 0) continue;
            Color sum;
            for (const auto w : surface.vertices_around_target(surface.halfedge(v)))
                if (const Color& c = colors[w.idx()]; c.n > 0) sum.r += c.r, sum.g += c.g, sum.b += c.b, sum.n += 1;
            if (sum.n > 0) next[v.idx()] = {sum.r / sum.n, sum.g / sum.n, sum.b / sum.n, 1}, more = true;
        }
        colors = std::move(next);
    }
    std::vector<size_t> to(surface.num_vertices());
    mesh.vertices.clear();
    mesh.faces.clear();
    for (const auto v : surface.vertices()) {
        const Vector3f p = at(v);
        const Color& c = colors[v.idx()];
        to[v.idx()] = mesh.vertices.size();
        mesh.vertices.emplace_back(p.x(), p.y(), p.z(), static_cast<uint8_t>(c.r), static_cast<uint8_t>(c.g), static_cast<uint8_t>(c.b));
    }
    for (const auto f : surface.faces()) {
        size_t ids[3], n = 0;
        for (const auto v : surface.vertices_around_face(surface.halfedge(f))) ids[n++] = to[v.idx()];
        mesh.faces.emplace_back(ids[0], ids[1], ids[2]);
    }
    return stats;
}

}  // namespace scan360::objects
