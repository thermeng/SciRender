#include "doctest/doctest.h"
#include "cfd/mesh_quality.h"
#include "support/fvm_fixtures.h"

#include <cmath>

using namespace test_support;

TEST_SUITE("cfd") {

TEST_CASE("cfd.mesh_quality.uniform_mesh_is_orthogonal") {
    const auto mesh = uniform2D(6);
    const auto r = cfd::analyzeMesh(mesh);
    CHECK(r.dim == 2);
    CHECK(r.cells == 36);
    CHECK(r.nonPositiveVolumes == 0);
    CHECK(r.facesWithNonPositiveProjection == 0);
    CHECK(r.maxNonOrthogonality < 1e-8);
    CHECK(r.facesOver30 == 0);
    CHECK(r.minFaceWeight > 0.49);
    CHECK(r.maxFaceWeight < 0.51);
}

TEST_CASE("cfd.mesh_quality.skewed_mesh_is_measured") {
    const auto mesh = skewed2D(8, 0.2);
    const auto r = cfd::analyzeMesh(mesh);
    CHECK(r.cells > 0);
    CHECK(r.nonPositiveVolumes == 0);
    CHECK(r.facesWithNonPositiveProjection == 0);
    CHECK(r.maxNonOrthogonality > 1.0);
    CHECK(r.facesOver30 > 0);
    CHECK(r.worstFace < r.faces);
}

TEST_CASE("cfd.mesh_quality.report_is_plain_text") {
    const auto r = cfd::analyzeMesh(uniform2D(4));
    const std::string text = r.format();
    CHECK(text.find("Mesh quality report (2D)") != std::string::npos);
    CHECK(text.find("non-orthogonality") != std::string::npos);
    CHECK(text.find("cell volume") != std::string::npos);
    CHECK(text.find("skewness") != std::string::npos);
    CHECK(text.find("concavity") != std::string::npos);
    CHECK(text.find("verdict") != std::string::npos);
}

} // TEST_SUITE("cfd")
