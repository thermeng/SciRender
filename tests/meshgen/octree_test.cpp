// Linear octree: refinement, lookup, deterministic order and 2:1 balance.
#include "doctest/doctest.h"

#include "meshgen/octree.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace {

meshgen::OctreeBox box2() { return {{0.0, 0.0, 0.0}, {2.0, 2.0, 2.0}}; }

// Independent O(n^2) check of the 2:1 invariant: any two leaves sharing a
// whole face differ by at most one level.
void checkBalanced(const meshgen::Octree& t) {
    const auto& leaves = t.leaves();
    for (std::size_t i = 0; i < leaves.size(); ++i) {
        for (std::size_t j = i + 1; j < leaves.size(); ++j) {
            const auto aMn = t.cellMin(leaves[i]), aMx = t.cellMax(leaves[i]);
            const auto bMn = t.cellMin(leaves[j]), bMx = t.cellMax(leaves[j]);
            int touching = 0;
            bool adjacent = true;
            for (int d = 0; d < 3; ++d) {
                const double lo = std::max(aMn[d], bMn[d]);
                const double hi = std::min(aMx[d], bMx[d]);
                if (hi < lo - 1e-12) { adjacent = false; break; }
                if (hi - lo <= 1e-12) ++touching;
            }
            if (!adjacent || touching != 1) continue; // not a face-sharing pair
            CHECK(std::abs(leaves[i].level - leaves[j].level) <= 1);
        }
    }
}

} // namespace

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.octree.refine_and_find") {
    meshgen::Octree t(box2(), 2);
    REQUIRE(t.leafCount() == 1);
    const auto* root = t.find(0, 0, 0, 0);
    REQUIRE(root != nullptr);
    CHECK(t.cellSize(0)[0] == doctest::Approx(2.0));
    CHECK(t.cellSize(1)[0] == doctest::Approx(1.0));

    REQUIRE(t.refine(0, 0, 0, 0));
    CHECK(t.leafCount() == 8);
    CHECK(t.find(0, 0, 0, 0) == nullptr);
    REQUIRE(t.find(1, 1, 1, 1) != nullptr);
    CHECK(t.cellCenter(*t.find(1, 1, 1, 1))[0] == doctest::Approx(1.5));

    // At maxLevel refinement is refused.
    REQUIRE(t.refine(0, 0, 0, 1));
    CHECK_FALSE(t.refine(0, 0, 0, 2));
    CHECK(t.find(0, 0, 0, 1) == nullptr);
    CHECK(t.find(0, 0, 0, 2) != nullptr);
}

TEST_CASE("meshgen.octree.refine_where_is_idempotent") {
    meshgen::Octree t(box2(), 2);
    int calls = 0;
    t.refineWhere([&](const meshgen::Octree::Leaf& l) {
        ++calls;
        return l.level < 1;
    });
    CHECK(t.leafCount() == 8);
    // Second call has nothing left to do.
    t.refineWhere([](const meshgen::Octree::Leaf& l) { return l.level < 1; });
    CHECK(t.leafCount() == 8);
}

TEST_CASE("meshgen.octree.balance_removes_two_level_jumps") {
    meshgen::Octree t(box2(), 3);
    REQUIRE(t.refine(0, 0, 0, 0));
    REQUIRE(t.refine(0, 0, 0, 1));
    REQUIRE(t.refine(0, 0, 0, 2)); // level-3 leaves next to level-1 leaves
    checkBalanced(t);             // may already hold; balance must keep it
    t.balance();
    checkBalanced(t);
    // The level-1 neighbours of the deep corner had to be refined.
    CHECK(t.find(1, 0, 0, 1) == nullptr);
    CHECK(t.find(2, 0, 0, 2) != nullptr);
    // Idempotent.
    const auto before = t.leafCount();
    t.balance();
    CHECK(t.leafCount() == before);
}

TEST_CASE("meshgen.octree.sorted_leaves_deterministic") {
    auto build = [] {
        meshgen::Octree t(box2(), 3);
        t.refine(0, 0, 0, 0);
        t.refine(0, 0, 0, 1);
        t.refine(1, 1, 1, 1);
        t.balance();
        return t.sortedLeaves();
    };
    const auto a = build();
    const auto b = build();
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].level == b[i].level);
        CHECK(a[i].x == b[i].x);
        CHECK(a[i].y == b[i].y);
        CHECK(a[i].z == b[i].z);
    }
    for (std::size_t i = 1; i < a.size(); ++i)
        CHECK(a[i - 1].level <= a[i].level);
}

} // namespace meshgen



