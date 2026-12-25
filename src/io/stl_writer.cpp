#include "io/stl_writer.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>
#include <limits>

namespace io {
namespace {

using Vec3 = std::array<double, 3>;

bool finite(const Vec3& p) {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
}

// Unit normal of (a,b,c); zero for a degenerate triangle.
Vec3 facetNormal(const Vec3& a, const Vec3& b, const Vec3& c) {
    const Vec3 u{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const Vec3 v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const Vec3 n{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                 u[0] * v[1] - u[1] * v[0]};
    const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(len > 0.0)) return {0.0, 0.0, 0.0};
    return {n[0] / len, n[1] / len, n[2] / len};
}

void putFloat(std::vector<char>& buf, float f) {
    // STL binary is little-endian; serialize explicitly so the writer does not
    // depend on the host's byte order.
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    for (int i = 0; i < 4; ++i) buf.push_back(static_cast<char>((bits >> (8 * i)) & 0xffu));
}

void putU16(std::vector<char>& buf, std::uint16_t v) {
    buf.push_back(static_cast<char>(v & 0xffu));
    buf.push_back(static_cast<char>((v >> 8) & 0xffu));
}

bool fail(std::string* error, const std::string& msg) {
    if (error) *error = msg;
    return false;
}

} // namespace

bool writeStl(const std::string& path,
              std::span<const std::array<double, 3>> positions,
              std::span<const std::array<std::uint32_t, 3>> triangles,
              StlFormat format,
              std::string* error) {
    if (path.empty()) return fail(error, "STL export: empty file path");
    if (triangles.empty()) return fail(error, "STL export: no triangles to write");
    if (positions.empty()) return fail(error, "STL export: no vertices");
    for (const auto& t : triangles) {
        if (t[0] >= positions.size() || t[1] >= positions.size() || t[2] >= positions.size())
            return fail(error, "STL export: triangle index out of range");
        if (!finite(positions[t[0]]) || !finite(positions[t[1]]) || !finite(positions[t[2]]))
            return fail(error, "STL export: non-finite vertex coordinate");
    }

    // Binary mode for both formats: ASCII line endings stay '\n' on every host.
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return fail(error, "STL export: cannot open " + path);

    if (format == StlFormat::Ascii) {
        out.precision(9); // 9 significant digits round-trip a float exactly
        out << "solid surface\n";
        for (const auto& t : triangles) {
            const Vec3& a = positions[t[0]];
            const Vec3& b = positions[t[1]];
            const Vec3& c = positions[t[2]];
            const Vec3 n = facetNormal(a, b, c);
            out << "  facet normal " << n[0] << ' ' << n[1] << ' ' << n[2] << "\n";
            out << "    outer loop\n";
            for (const Vec3* p : {&a, &b, &c})
                out << "      vertex " << (*p)[0] << ' ' << (*p)[1] << ' ' << (*p)[2] << "\n";
            out << "    endloop\n  endfacet\n";
        }
        out << "endsolid surface\n";
    } else {
        std::vector<char> buf;
        buf.reserve(84 + 50 * triangles.size());
        for (int i = 0; i < 80; ++i) buf.push_back('\0');
        const std::uint32_t count = static_cast<std::uint32_t>(triangles.size());
        buf.push_back(static_cast<char>(count & 0xffu));
        buf.push_back(static_cast<char>((count >> 8) & 0xffu));
        buf.push_back(static_cast<char>((count >> 16) & 0xffu));
        buf.push_back(static_cast<char>((count >> 24) & 0xffu));
        for (const auto& t : triangles) {
            const Vec3& a = positions[t[0]];
            const Vec3& b = positions[t[1]];
            const Vec3& c = positions[t[2]];
            const Vec3 n = facetNormal(a, b, c);
            for (const double x : {n[0], n[1], n[2], a[0], a[1], a[2], b[0], b[1], b[2],
                                   c[0], c[1], c[2]})
                putFloat(buf, static_cast<float>(x));
            putU16(buf, 0); // attribute byte count
        }
        out.write(buf.data(), static_cast<std::streamsize>(buf.size()));
    }
    if (!out) return fail(error, "STL export: write failed for " + path);
    return true;
}

} // namespace io

