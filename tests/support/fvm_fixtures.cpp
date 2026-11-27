#include "support/fvm_fixtures.h"

#include <cstdint>
#include <vector>

namespace test_support {

fvm::Mesh<2> uniform2D(int n, double L) {
    return fvm::Mesh<2>(std::array<std::size_t, 2>{static_cast<std::size_t>(n),
                                                     static_cast<std::size_t>(n)},
                         std::array<double, 2>{L, L});
}

fvm::Mesh<2> stretched2D(int n, double ratio) {
    return fvm::Mesh<2>::makeStretching(
        std::array<std::size_t, 2>{static_cast<std::size_t>(n), static_cast<std::size_t>(n)},
        std::array<double, 2>{1.0, 1.0}, std::array<double, 2>{ratio, ratio});
}

fvm::Mesh<3> uniform3D(int n, double L) {
    return fvm::Mesh<3>(std::array<std::size_t, 3>{static_cast<std::size_t>(n),
                                                     static_cast<std::size_t>(n),
                                                     static_cast<std::size_t>(n)},
                         std::array<double, 2 + 1>{L, L, L});
}

fvm::Mesh<2> triangles2D() {
    // 3 x 3 vertex grid on the unit square. The middle vertex is pushed to
    // (0.56, 0.44) so the interior faces are skewed: the owner->neighbour
    // direction is then not perpendicular to the face normal, and the exact
    // interpolation weight differs visibly from 0.5.
    std::vector<std::array<double, 2>> vertices = {
        {0.00, 0.00}, {0.50, 0.00}, {1.00, 0.00},
        {0.00, 0.50}, {0.56, 0.44}, {1.00, 0.50},
        {0.00, 1.00}, {0.50, 1.00}, {1.00, 1.00},
    };
    std::vector<std::vector<std::size_t>> cells = {
        {0, 1, 4}, {0, 4, 3},   // lower-left quad
        {1, 2, 5}, {1, 5, 4},   // lower-right quad
        {3, 4, 7}, {3, 7, 6},   // upper-left quad
        {4, 5, 8}, {4, 8, 7},   // upper-right quad
    };
    return fvm::Mesh<2>(std::move(vertices), std::move(cells));
}

namespace {

double skewUnit(std::size_t i, std::size_t j, std::size_t salt) {
    std::uint64_t h = 0x9e3779b97f4a7c15ULL;
    for (std::uint64_t p : {static_cast<std::uint64_t>(i),
                             static_cast<std::uint64_t>(j),
                             static_cast<std::uint64_t>(salt)}) {
        h ^= p + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
    }
    return static_cast<double>(h % 20001u) / 10000.0 - 1.0;
}

std::size_t gridIndex(int n, int i, int j) {
    return static_cast<std::size_t>(i) +
           static_cast<std::size_t>(n + 1) * static_cast<std::size_t>(j);
}

} // namespace

fvm::Mesh<2> skewed2D(int n, double distortion) {
    const double h = 1.0 / static_cast<double>(n);
    std::vector<std::array<double, 2>> vertices(
        static_cast<std::size_t>(n + 1) * static_cast<std::size_t>(n + 1));
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i) {
            double x = static_cast<double>(i) * h;
            double y = static_cast<double>(j) * h;
            if (i > 0 && i < n && j > 0 && j < n) {
                x += distortion * h * skewUnit(static_cast<std::size_t>(i),
                                               static_cast<std::size_t>(j), 1);
                y += distortion * h * skewUnit(static_cast<std::size_t>(i),
                                               static_cast<std::size_t>(j), 2);
            }
            vertices[gridIndex(n, i, j)] = {x, y};
        }
    }

    std::vector<std::vector<std::size_t>> cells;
    cells.reserve(static_cast<std::size_t>(n) * static_cast<std::size_t>(n) * 2);
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const std::size_t v00 = gridIndex(n, i, j);
            const std::size_t v10 = gridIndex(n, i + 1, j);
            const std::size_t v01 = gridIndex(n, i, j + 1);
            const std::size_t v11 = gridIndex(n, i + 1, j + 1);
            cells.push_back({v00, v10, v11});
            cells.push_back({v00, v11, v01});
        }
    }
    return fvm::Mesh<2>(std::move(vertices), std::move(cells));
}

} // namespace test_support
