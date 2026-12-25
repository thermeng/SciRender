// Generalized STL exporter: ASCII and binary round-trip through the
// production STL parser, plus the refusal cases.
#include "doctest/doctest.h"

#include "io/mesh_loader.h"
#include "io/stl_writer.h"
#include "support/test_support.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace {

// Octahedron: 6 vertices, 8 triangles - a closed surface with corners.
struct Fixture {
    std::vector<std::array<double, 3>> verts{
        {1.0, 0.0, 0.0},  {-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0},
        {0.0, -1.0, 0.0}, {0.0, 0.0, 1.0},  {0.0, 0.0, -1.0}};
    std::vector<std::array<std::uint32_t, 3>> tris{
        {0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4},
        {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
};

// Every corner of the parsed mesh must match the source position (STL stores
// floats, so compare at float precision).
void checkRoundTrip(const RenderMesh& back, const Fixture& ref) {
    REQUIRE(back.indices.size() == ref.tris.size() * 3);
    REQUIRE(back.vertices.size() % 3 == 0);
    for (std::size_t i = 0; i < ref.tris.size(); ++i)
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t id = back.indices[i * 3 + static_cast<std::size_t>(k)];
            REQUIRE(id * 3 + 2 < back.vertices.size());
            const auto& src = ref.verts[ref.tris[i][static_cast<std::size_t>(k)]];
            for (int d = 0; d < 3; ++d)
                CHECK(back.vertices[id * 3 + static_cast<std::size_t>(d)] ==
                      doctest::Approx(static_cast<float>(src[static_cast<std::size_t>(d)]))
                          .epsilon(1e-6));
        }
}

} // namespace

TEST_SUITE("core") {

TEST_CASE("core.stl_writer.ascii_round_trips") {
    const Fixture ref;
    const test_support::TempDir tmp("stl_writer_ascii");
    const std::string path = tmp.file("octa_ascii.stl").string();
    std::string error;
    REQUIRE(io::writeStl(path, ref.verts, ref.tris, io::StlFormat::Ascii, &error));
    CHECK(error.empty());

    std::ifstream in(path, std::ios::binary);
    REQUIRE(in);
    std::string head;
    std::getline(in, head);
    CHECK(head.rfind("solid", 0) == 0);

    checkRoundTrip(parseSTL(path), ref);
}

TEST_CASE("core.stl_writer.binary_round_trips") {
    const Fixture ref;
    const test_support::TempDir tmp("stl_writer_binary");
    const std::string path = tmp.file("octa_binary.stl").string();
    REQUIRE(io::writeStl(path, ref.verts, ref.tris, io::StlFormat::Binary));

    // Fixed binary layout: 80-byte header + count + 50 bytes per triangle.
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    REQUIRE(in);
    CHECK(in.tellg() == std::streamoff(84 + 50 * ref.tris.size()));

    checkRoundTrip(parseSTL(path), ref);
}

TEST_CASE("core.stl_writer.refuses_invalid_input") {
    const Fixture ref;
    const test_support::TempDir tmp("stl_writer_refuse");
    const std::string path = tmp.file("out.stl").string();
    std::string error;

    CHECK_FALSE(io::writeStl("", ref.verts, ref.tris, io::StlFormat::Ascii, &error));
    CHECK_FALSE(error.empty());

    error.clear();
    CHECK_FALSE(io::writeStl(path, ref.verts, {}, io::StlFormat::Ascii, &error));
    CHECK_FALSE(error.empty());

    error.clear();
    auto bad = ref.tris;
    bad[0] = {0, 1, 99};
    CHECK_FALSE(io::writeStl(path, ref.verts, bad, io::StlFormat::Binary, &error));
    CHECK_FALSE(error.empty());

    error.clear();
    auto nan = ref.verts;
    nan[0][1] = std::nan("");
    CHECK_FALSE(io::writeStl(path, nan, ref.tris, io::StlFormat::Ascii, &error));
    CHECK_FALSE(error.empty());

    error.clear();
    CHECK_FALSE(io::writeStl(tmp.file("missing_dir/out.stl").string(), ref.verts, ref.tris,
                            io::StlFormat::Binary, &error));
    CHECK_FALSE(error.empty());
}

} // namespace core


