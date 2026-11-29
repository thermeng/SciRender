// Transient knob renamed `nonOrthogonalCorrectors` -> `pressureCorrectors`.
#include "doctest/doctest.h"
#include "cfd/cfd_types.h"

TEST_SUITE("cfd") {

TEST_CASE("cfd.transient.pressureCorrectors_default") {
    cfd::TransientSettings s;
    CHECK(s.pressureCorrectors == 1);
}

} // TEST_SUITE("cfd")
