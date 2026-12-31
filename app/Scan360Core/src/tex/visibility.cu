#include "visibility.h"
#include <cuda_runtime.h>
#include <algorithm>
#include <numeric>
#include <cmath>
#include <climits>

namespace scan360::tex::gpu {
namespace {
#define HD __host__ __device__
HD Point sub(Point a, Point b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
HD Point add(Point a, Point b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
HD Point mul(Point a, float b) { return {a.x * b, a.y * b, a.z * b}; }
HD float dot(Point a, Point b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
HD Point cross(Point a, Point b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
HD Point center(const Triangle& t) { return mul(add(add(t.a, t.b), t.c), 1.f / 3); }
HD Point low(Point a, Point b) { return {fminf(a.x, b.x), fminf(a.y, b.y), fminf(a.z, b.z)}; }
HD Point high(Point a, Point b) { return {fmaxf(a.x, b.x), fmaxf(a.y, b.y), fmaxf(a.z, b.z)}; }
struct Node {
    Point lo, hi;
    int end, begin;
};
struct Tree {
    std::vector<Node> nodes;
    std::vector<int> order;
    std::vector<Point> centers;
    int build(const std::vector<Triangle>& f, int a, int b) {
        int id = int(nodes.size());
        Point lo = f[order[a]].a, hi = lo;
        for (int i = a; i < b; i++) {
            auto& t = f[order[i]];
            lo = low(lo, low(t.a, low(t.b, t.c)));
            hi = high(hi, high(t.a, high(t.b, t.c)));
        }
        // Depth-first order allows a missed subtree to be skipped without a stack.
        Point pad = {2e-5f, 2e-5f, 2e-5f};
        nodes.push_back({sub(lo, pad), add(hi, pad), 0, -1});
        if (b - a <= 4) {
            nodes[id].begin = a;
            nodes[id].end = b;
        } else {
            auto d = sub(hi, lo);
            int axis = d.x > d.y ? (d.x > d.z ? 0 : 2) : (d.y > d.z ? 1 : 2);
            auto key = [&](int i) {
                auto p = centers[i];
                return axis == 0 ? p.x : axis == 1 ? p.y : p.z;
            };
            int m = a + (b - a) / 2;
            std::nth_element(order.begin() + a, order.begin() + m, order.begin() + b, [&](int i, int j) { return key(i) < key(j); });
            build(f, a, m);
            build(f, m, b);
            nodes[id].end = int(nodes.size());
        }
        return id;
    }
};
__device__ float project(const float* r, Point p) { return r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3]; }
__device__ bool outside(const View& v, Point p) {
    float z = project(v.row[2], p), x = project(v.row[0], p), y = project(v.row[1], p);
    // Deliberately loose. Final subpixel bounds and masks are checked by the CPU.
    if (z < -1e-4f) return true;
    if (z < 1e-4f) return false;
    return x < -.02f || y < -.02f || x > v.width * z + .02f || y > v.height * z + .02f;
}
__device__ float inv(float x) { return 1.f / (fabsf(x) < 1e-20f ? 1e-20f : x); }
struct Scene {
    const Triangle* f;
    const Node* nodes;
    const int* order;
    int size;
    // Return 1 for blocked, 0 for clear, 2 for ambiguous. A thin layer near
    // the target can change CGAL any_intersection ordering, so recheck it.
    __device__ int ray(int face, Point o, Point target) const {
        Point d = sub(target, o);
        float dist = sqrtf(dot(d, d));
        if (dist < 1e-4f) return 0;
        float stop = 1.f - 1e-4f / dist, limit = stop - .003f;
        Point r = {inv(d.x), inv(d.y), inv(d.z)};
        bool hit = false, thin = false;
        for (int i = 0; i < size;) {
            Node n = nodes[i];
            Point a = sub(n.lo, o), b = sub(n.hi, o);
            a = {a.x * r.x, a.y * r.y, a.z * r.z};
            b = {b.x * r.x, b.y * r.y, b.z * r.z};
            Point l = low(a, b), h = high(a, b);
            float nearT = fmaxf(fmaxf(l.x, l.y), fmaxf(l.z, 0.f));
            float farT = fminf(fminf(h.x, h.y), fminf(h.z, stop));
            bool leaf = n.begin >= 0;
            if (nearT > farT || (hit && farT < limit - 1e-5f)) {
                i = leaf ? i + 1 : n.end;
                continue;
            }
            ++i;
            if (!leaf) continue;
            for (int j = n.begin; j < n.end; ++j) {
                int idx = order[j];
                if (idx == face) continue;
                Triangle t = f[idx];
                Point e = sub(t.b, t.a), g = sub(t.c, t.a), s = sub(o, t.a);
                Point p = cross(d, g), q = cross(s, e);
                float det = dot(e, p);
                if (det == 0) {
                    if (dot(cross(e, g), s) == 0) return 2; // coplanar segment
                    continue;
                }
                float k = 1.f / det;
                float u = dot(s, p) * k, v = dot(d, q) * k, w = 1 - u - v, z = dot(g, q) * k;
                float margin = fminf(u, fminf(v, w));
                if (z < -2e-5f || z > stop + 2e-5f) continue;
                // Round-off is magnified for thin triangles and grazing rays.
                // Keep a world-space edge guard, scaled by projected height.
                float scale = fmaxf(dot(e, e), dot(g, g));
                float guard = .0001f + 2e-5f * dist * sqrtf(scale) * fabsf(k);
                if (margin < -guard) continue;
                if (margin < guard || z < 2e-5f || fabsf(z - limit) < 2e-5f || dot(cross(e, g), cross(e, g)) < 1e-20f) return 2;
                if (z < limit)
                    hit = true;
                else
                    thin = true;
                if (hit && thin) return 2;
            }
        }
        return hit ? 1 : 0;
    }
};
__global__ void classify(Scene s, const View* views, int n, int first, int count, unsigned char* out) {
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= count) return;
    int j = blockIdx.y;
    auto& v = views[j];
    int id = first + i;
    auto t = s.f[id];
    auto& result = out[i * n + j];
    result = 0;
    if (outside(v, t.a) || outside(v, t.b) || outside(v, t.c)) return;
    Point c = center(t);
    Point pts[] = {c, add(t.a, mul(sub(c, t.a), .15f)), add(t.b, mul(sub(c, t.b), .15f)), add(t.c, mul(sub(c, t.c), .15f))};
    int blocked = 0, clear = 0;
    for (int k = 0; k < 4; ++k) {
        int b = s.ray(id, v.origin, pts[k]);
        blocked += b == 1;
        clear += b == 0;
        if (blocked >= 3) return;
        if (b == 2 || (clear && blocked)) {
            result = 2;
            return;
        }
    }
    result = clear == 4 ? 1 : 2;
}
struct Device final : Visibility {
    Triangle* f = nullptr;
    Node* nodes = nullptr;
    int* order = nullptr;
    View* views = nullptr;
    unsigned char* out = nullptr;
    int n = 0, cap = 0, size = 0;
    size_t used = 0;
    ~Device() override {
        cudaFree(out);
        cudaFree(views);
        cudaFree(order);
        cudaFree(nodes);
        cudaFree(f);
    }
    template <class T> bool copy(T*& ptr, const std::vector<T>& src) {
        size_t len = src.size() * sizeof(T);
        used += len;
        return cudaMalloc(&ptr, len) == cudaSuccess && cudaMemcpy(ptr, src.data(), len, cudaMemcpyHostToDevice) == cudaSuccess;
    }
    int capacity() const override { return cap; }
    size_t bytes() const override { return used; }
    bool query(int first, int count, unsigned char* dest) override {
        classify<<<dim3((count + 127) / 128, n), 128>>>({f, nodes, order, size}, views, n, first, count, out);
        return cudaGetLastError() == cudaSuccess && cudaMemcpy(dest, out, size_t(n) * count, cudaMemcpyDeviceToHost) == cudaSuccess;
    }
};
} // namespace
std::unique_ptr<Visibility> create(const std::vector<Triangle>& faces, const std::vector<View>& views) {
    size_t avail, total;
    if (views.empty() || views.size() > 65535 || faces.empty() || faces.size() > INT_MAX / 2 ||
        cudaMemGetInfo(&avail, &total) != cudaSuccess || avail < faces.size() * 80 + 128 * 1024 * 1024)
        return {};
    Tree tree;
    int count = int(faces.size());
    tree.order.resize(count);
    std::iota(tree.order.begin(), tree.order.end(), 0);
    tree.centers.reserve(count);
    for (auto& t : faces)
        tree.centers.push_back(center(t));
    tree.nodes.reserve(count);
    tree.build(faces, 0, count);
    auto d = std::make_unique<Device>();
    d->n = int(views.size());
    d->size = int(tree.nodes.size());
    if (!d->copy(d->f, faces) || !d->copy(d->views, views) || !d->copy(d->nodes, tree.nodes) || !d->copy(d->order, tree.order)) return {};
    for (int cap = std::min(16384, 16777216 / d->n); cap >= 128; cap /= 2) {
        size_t bytes = size_t(cap) * d->n;
        if (cudaMalloc(&d->out, bytes) == cudaSuccess) {
            cudaGetLastError();
            d->cap = cap;
            d->used += bytes;
            return d;
        }
    }
    return {};
}
} // namespace scan360::tex::gpu