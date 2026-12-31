#pragma once
#include <memory>
#include <vector>

namespace scan360::tex::gpu {
struct Point {
    float x, y, z;
};
struct Triangle {
    Point a, b, c;
};
struct View {
    Point origin;
    float row[3][4];
    int width, height;
};
struct Visibility {
    // 0 outside / blocked, 1 visible, 2 recheck on CPU. Face-major order.
    virtual bool query(int first, int count, unsigned char* out) = 0;
    virtual int capacity() const = 0;
    virtual size_t bytes() const = 0;
    virtual ~Visibility() = default;
};
std::unique_ptr<Visibility> create(const std::vector<Triangle>& faces, const std::vector<View>& views);
} // namespace scan360::tex::gpu