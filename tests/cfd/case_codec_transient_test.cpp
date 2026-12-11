// Transient knob renamed `nonOrthogonalCorrectors` -> `pressureCorrectors`.
#include "doctest/doctest.h"
#include "cfd/cfd_types.h"

#if __has_include(<QByteArray>)
#include "cfd/case_codec.h"
#define SCR_HAVE_CASE_CODEC 1
#endif

TEST_SUITE("cfd") {

TEST_CASE("cfd.transient.pressureCorrectors_default") {
    cfd::TransientSettings s;
    CHECK(s.pressureCorrectors == 1);
}

#ifdef SCR_HAVE_CASE_CODEC
TEST_CASE("cfd.case.buoyancy_roundtrip") {
    cfd::CaseSettings s;
    s.energy = true;
    s.buoyancy = true;
    s.beta = 3.4e-3;
    s.tRef = 310.0;
    s.gravityX = 0.0;
    s.gravityY = -9.81;
    s.gravityZ = -2.5;

    const QByteArray bytes = cfd::serializeCaseSettings(s, {});
    cfd::CaseSettings back;
    std::vector<cfd::PatchBC> bcs;
    REQUIRE(cfd::deserializeCaseSettings(bytes, back, bcs));
    CHECK(back.buoyancy == true);
    CHECK(back.beta == doctest::Approx(3.4e-3));
    CHECK(back.tRef == doctest::Approx(310.0));
    CHECK(back.gravityX == doctest::Approx(0.0));
    CHECK(back.gravityY == doctest::Approx(-9.81));
    CHECK(back.gravityZ == doctest::Approx(-2.5));
}
#endif // SCR_HAVE_CASE_CODEC

} // TEST_SUITE("cfd")
