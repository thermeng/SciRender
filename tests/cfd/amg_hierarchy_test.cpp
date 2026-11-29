#include "doctest/doctest.h"
#include "fvm/AMG.h"
#include "fvm/Types.h"
#include <Eigen/Sparse>
#include <vector>

TEST_SUITE("cfd") {

TEST_CASE("cfd.amg.coarsening_continues_below_128_cells") {
    constexpr int n = 512;
    fvm::SparseMatrix A(n, n);
    std::vector<Eigen::Triplet<double>> triplets;
    triplets.reserve(3 * n);
    for (int i = 0; i < n; ++i) {
        triplets.emplace_back(i, i, 2.0);
        if (i > 0) triplets.emplace_back(i, i - 1, -1.0);
        if (i + 1 < n) triplets.emplace_back(i, i + 1, -1.0);
    }
    A.setFromTriplets(triplets.begin(), triplets.end());

    cfd::AmgSettings cfg;
    cfg.maxLevels = 40;
    cfg.coarseningGroupSize = 2;
    fvm::AMGHierarchy amg(cfg);
    amg.build(A, 0);

    REQUIRE(amg.isBuilt());
    CHECK(amg.numLevels() >= 6);
    CHECK(amg.levelSizes().back() >= 3);
    CHECK(amg.levelSizes().back() <= 4);
}

TEST_CASE("cfd.amg.tiny_system_stops_before_a_sub_three_cell_level") {
    fvm::SparseMatrix A(3, 3);
    std::vector<Eigen::Triplet<double>> t{
        {0, 0, 2.0}, {1, 1, 2.0}, {2, 2, 2.0},
        {0, 1, -1.0}, {1, 0, -1.0},
        {1, 2, -0.01}, {2, 1, -0.01}};
    A.setFromTriplets(t.begin(), t.end());

    cfd::AmgSettings cfg;
    cfg.coarseningGroupSize = 2;
    fvm::AMGHierarchy amg(cfg);
    amg.build(A, 0);

    CHECK(amg.numLevels() == 1);
}

} // TEST_SUITE("cfd")
