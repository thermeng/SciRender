// Front recovery: tetrahedral face adjacency and constrained-face recovery.
#include "doctest/doctest.h"

#include "meshgen/front_recovery.h"

#include <array>
#include <cstdint>
#include <set>
#include <vector>

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.front_recovery.adjacency_maps_faces") {
    const auto adj = meshgen::buildTetAdjacency({{{0, 1, 2, 3}}});
    REQUIRE(adj.tets.size() == 1);
    CHECK(adj.faceToTets.size() == 4); // each face of one tet used once
    for (const auto& [face, tets] : adj.faceToTets) {
        (void)face;
        CHECK(tets.size() == 1);
    }
    // Two tets sharing one face: that face lists both.
    const auto two = meshgen::buildTetAdjacency({{{0, 1, 2, 3}}, {{0, 2, 1, 4}}});
    std::size_t shared = 0;
    for (const auto& [face, tets] : two.faceToTets) {
        (void)face;
        shared += tets.size() == 2 ? 1 : 0;
    }
    CHECK(shared == 1);
}

TEST_CASE("meshgen.front_recovery.existing_face_any_order") {
    // The face map is keyed by the sorted triple: an already-present face must
    // be reported as recovered whatever order the caller passes it in.
    const std::vector<std::array<double, 3>> pts{
        {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    auto adj = meshgen::buildTetAdjacency({{{0, 1, 2, 3}}});
    REQUIRE(adj.faceToTets.count({0, 1, 2}) == 1);
    CHECK(meshgen::recoverTriangle(adj, {2, 0, 1}, pts));
}

TEST_CASE("meshgen.front_recovery.flip32_creates_the_outer_face") {
    // Three tets around edge (0,1) with outer vertices 2,3,4: the 3-2 flip
    // replaces them by the two tets sharing face {2,3,4}.
    const std::vector<std::array<double, 3>> pts{
        {0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {-1.0, -1.0, 0.0}};
    auto adj = meshgen::buildTetAdjacency({{{0, 1, 2, 3}}, {{0, 1, 3, 4}}, {{0, 1, 4, 2}}});
    REQUIRE(adj.faceToTets.count({2, 3, 4}) == 0);
    REQUIRE(meshgen::flip32(adj, 0, 1, pts));
    CHECK(adj.faceToTets.count({2, 3, 4}) == 1);
    CHECK(adj.tets.size() == 2);
    for (const auto& t : adj.tets)
        CHECK(meshgen::tetVolumeSigned(pts[t[0]], pts[t[1]], pts[t[2]], pts[t[3]]) > 0.0);
}

TEST_CASE("meshgen.front_recovery.flip32_rejects_a_flat_result") {
    // Outer vertex 4 lies on segment {2,3}: both new tets would be flat.
    const std::vector<std::array<double, 3>> pts{
        {0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.5, 0.5, 0.0}};
    auto adj = meshgen::buildTetAdjacency({{{0, 1, 2, 3}}, {{0, 1, 3, 4}}, {{0, 1, 4, 2}}});
    CHECK_FALSE(meshgen::flip32(adj, 0, 1, pts));
    CHECK(adj.tets.size() == 3);
    CHECK(adj.faceToTets.count({2, 3, 4}) == 0);
}

TEST_CASE("meshgen.front_recovery.recovers_missing_face") {    // Two tets sharing {0,1,2} with apexes 3 and 4 on opposite sides of it;
    // the triangle {0,3,4} is recovered by one 2-3 flip around edge (3,4).
    const std::vector<std::array<double, 3>> pts{
        {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}, {0.2, 0.2, -1.0}};
    auto adj = meshgen::buildTetAdjacency({{{0, 2, 1, 3}}, {{0, 1, 2, 4}}});
    REQUIRE(adj.faceToTets.count({0, 1, 2}) == 1);
    CHECK(adj.faceToTets.at({0, 1, 2}).size() == 2);
    CHECK(adj.faceToTets.count({0, 3, 4}) == 0);
    REQUIRE(meshgen::recoverTriangle(adj, {0, 4, 3}, pts));
    CHECK(adj.faceToTets.count({0, 3, 4}) == 1);
    for (const auto& t : adj.tets)
        CHECK(meshgen::tetVolumeSigned(pts[t[0]], pts[t[1]], pts[t[2]], pts[t[3]]) > 0.0);
}

TEST_CASE("meshgen.front_recovery.protected_face_blocks_the_flip") {
    const std::vector<std::array<double, 3>> pts{
        {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}, {0.2, 0.2, -1.0}};
    auto adj = meshgen::buildTetAdjacency({{{0, 2, 1, 3}}, {{0, 1, 2, 4}}});
    const std::set<std::array<std::uint32_t, 3>> locked{{0, 1, 2}}; // the face the flip would remove
    CHECK_FALSE(meshgen::recoverTriangle(adj, {0, 4, 3}, pts, &locked));
    CHECK(adj.faceToTets.count({0, 3, 4}) == 0);
}

} // namespace meshgen

