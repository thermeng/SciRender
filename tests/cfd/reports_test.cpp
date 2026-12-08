// cfd::evaluateReports - boundary reports on the solver mesh.
//
// Expected values are written out by hand from the fixture geometry:
// uniform2D(4) is [0,1]^2 with edge length 0.25, so one side has 4 boundary
// edges of total length 1. uniform3D(2) is [0,1]^3 with face area 0.25 per
// boundary quad, i.e. area 1 per cube side.

#include "cfd/reports.h"

#include "cfd/solution_state.h"
#include "support/fvm_fixtures.h"

#include <doctest/doctest.h>

#include <cmath>

namespace {

cfd::SolutionSnapshot makeState(std::size_t cells, std::size_t dim,
                                glm::dvec3 velocity = glm::dvec3(0.0),
                                double pressure = 0.0) {
    cfd::SolutionSnapshot s;
    s.dim = static_cast<int>(dim);
    s.cells = cells;
    s.velocity.assign(dim, std::vector<double>(cells, 0.0));
    for (std::size_t d = 0; d < dim && d < 3; ++d)
        for (std::size_t i = 0; i < cells; ++i) s.velocity[d][i] = velocity[static_cast<int>(d)];
    s.pressure.assign(cells, pressure);
    return s;
}

fvm::Mesh<2> box2D() {
    fvm::Mesh<2> mesh = test_support::uniform2D(4);
    mesh.setBoundaryGroups({
        {"right", mesh.boundaryFaces(0, +1)},
        {"left", mesh.boundaryFaces(0, -1)},
        {"top", mesh.boundaryFaces(1, +1)},
        {"bottom", mesh.boundaryFaces(1, -1)},
    });
    return mesh;
}

cfd::ReportSpec spec(cfd::ReportType type, std::vector<std::string> patches) {
    cfd::ReportSpec s;
    s.name = "t";
    s.type = type;
    s.patches = std::move(patches);
    return s;
}

double valueOf(const cfd::ReportSample& sample, const std::string& label) {
    for (const auto& v : sample.values)
        if (v.label == label) return v.value;
    return std::nan("");
}

} // namespace

TEST_CASE("cfd.reports.pressure_force_on_patch") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 2.0);
    cfd::CaseSettings settings;
    settings.rho = 1.0;
    settings.nu = 0.5;

    const auto out = cfd::evaluateReports(mesh, state, settings,
                                          {spec(cfd::ReportType::Force, {"right"})});
    REQUIRE(out.size() == 1);
    // 4 edges of length 0.25, outward normal +x, p = 2 -> Fx = 2 * 1.
    CHECK(valueOf(out[0], "Fp_x") == doctest::Approx(2.0));
    CHECK(valueOf(out[0], "Fp_y") == doctest::Approx(0.0));
    CHECK(valueOf(out[0], "Fv_x") == doctest::Approx(0.0));
    CHECK(valueOf(out[0], "F_x") == doctest::Approx(2.0));
    CHECK(valueOf(out[0], "F_mag") == doctest::Approx(2.0));
}

TEST_CASE("cfd.reports.force_coefficients_scale") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 2.0);
    cfd::CaseSettings settings;

    cfd::ReportSpec s = spec(cfd::ReportType::ForceCoefficients, {"right"});
    s.rhoRef = 1.0;
    s.uRef = 1.0;
    s.aRef = 1.0; // q * A = 0.5
    const auto out = cfd::evaluateReports(mesh, state, settings, {s});
    REQUIRE(out.size() == 1);
    CHECK(valueOf(out[0], "Cd") == doctest::Approx(4.0)); // 2 / 0.5
    CHECK(valueOf(out[0], "Cl") == doctest::Approx(0.0));

    // Top patch: pressure force along +y is lift in the XY plane (2D),
    // not side force. Moment about the origin: sum(x_i * 0.5) = 1.
    cfd::ReportSpec top = spec(cfd::ReportType::ForceCoefficients, {"top"});
    top.rhoRef = 1.0;
    top.uRef = 1.0;
    top.aRef = 1.0;
    top.lRef = 1.0;
    const auto topOut = cfd::evaluateReports(mesh, state, settings, {top});
    REQUIRE(topOut.size() == 1);
    CHECK(valueOf(topOut[0], "Cd") == doctest::Approx(0.0));
    CHECK(valueOf(topOut[0], "Cl") == doctest::Approx(4.0));
    CHECK(valueOf(topOut[0], "Cs") == doctest::Approx(0.0));
    CHECK(valueOf(topOut[0], "Cm") == doctest::Approx(2.0));

    // Reference area defaults to the patch area (1.0 here): same coefficient.
    s.aRef = 0.0;
    const auto autoOut = cfd::evaluateReports(mesh, state, settings, {s});
    CHECK(valueOf(autoOut[0], "Cd") == doctest::Approx(4.0));

    // Zero reference velocity is unusable: NaN, not inf.
    s.uRef = 0.0;
    const auto badOut = cfd::evaluateReports(mesh, state, settings, {s});
    CHECK(std::isnan(valueOf(badOut[0], "Cd")));
}

TEST_CASE("cfd.reports.viscous_shear_on_wall") {
    const auto mesh = box2D();
    cfd::SolutionSnapshot state = makeState(mesh.nCells(), 2);
    // u_x = y: the bottom row's cell centres sit at y = 0.125, the wall at 0.
    for (std::size_t i = 0; i < mesh.nCells(); ++i)
        state.velocity[0][i] = mesh.cellCenter(i)[1];
    cfd::CaseSettings settings;
    settings.rho = 1.0;
    settings.nu = 0.5;

    const auto out = cfd::evaluateReports(mesh, state, settings,
                                          {spec(cfd::ReportType::Force, {"bottom"})});
    REQUIRE(out.size() == 1);
    // mu * (u_cell - u_wall) / d = 0.5 for the linear profile, independent of
    // the (uniform) normal distance and total area.
    CHECK(valueOf(out[0], "Fv_x") == doctest::Approx(0.5));

    // A moving wall at the cell velocity has no relative motion -> no shear.
    cfd::PatchBC bc;
    bc.patchName = "bottom";
    bc.type = cfd::BCType::MovingWall;
    bc.u = 0.125;
    const auto movingOut = cfd::evaluateReports(mesh, state, settings,
                                                {spec(cfd::ReportType::Force, {"bottom"})},
                                                {bc});
    CHECK(valueOf(movingOut[0], "Fv_x") == doctest::Approx(0.0));
}

TEST_CASE("cfd.reports.scalar_statistics") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 3.0);
    cfd::CaseSettings settings;

    const auto area = cfd::evaluateReports(mesh, state, settings,
                                           {spec(cfd::ReportType::Area, {"right", "top"})});
    CHECK(valueOf(area[0], "area") == doctest::Approx(2.0));

    const auto integral = cfd::evaluateReports(mesh, state, settings,
                                               {spec(cfd::ReportType::SurfaceIntegral, {"right"})});
    CHECK(valueOf(integral[0], "integral") == doctest::Approx(3.0)); // p * A

    const auto avg = cfd::evaluateReports(mesh, state, settings,
                                          {spec(cfd::ReportType::AreaAverage, {"right"})});
    CHECK(valueOf(avg[0], "average") == doctest::Approx(3.0));

    const auto sum = cfd::evaluateReports(mesh, state, settings,
                                          {spec(cfd::ReportType::Sum, {"right"})});
    CHECK(valueOf(sum[0], "sum") == doctest::Approx(12.0)); // 4 faces * 3

    const auto mm = cfd::evaluateReports(mesh, state, settings,
                                         {spec(cfd::ReportType::MinMax, {"right"})});
    CHECK(valueOf(mm[0], "min") == doctest::Approx(3.0));
    CHECK(valueOf(mm[0], "max") == doctest::Approx(3.0));
}

TEST_CASE("cfd.reports.unknown_patch_is_empty_not_nan") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 2.0);
    cfd::CaseSettings settings;
    const auto out = cfd::evaluateReports(mesh, state, settings,
                                          {spec(cfd::ReportType::Force, {"does-not-exist"})});
    REQUIRE(out.size() == 1);
    CHECK(valueOf(out[0], "F_x") == doctest::Approx(0.0));
    const auto area = cfd::evaluateReports(mesh, state, settings,
                                           {spec(cfd::ReportType::Area, {"does-not-exist"})});
    CHECK(valueOf(area[0], "area") == doctest::Approx(0.0));
}

TEST_CASE("cfd.reports.missing_data_is_nan") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 1.0);
    cfd::CaseSettings settings;
    cfd::ReportSpec kSpec = spec(cfd::ReportType::Sum, {"right"});
    kSpec.field = "k";
    const auto out = cfd::evaluateReports(mesh, state, settings, {kSpec});
    REQUIRE(out.size() == 1);
    CHECK(std::isnan(valueOf(out[0], "sum"))); // laminar snapshot has no k

    // No fields at all -> no samples (the caller shows "no solution").
    cfd::SolutionSnapshot empty;
    CHECK(cfd::evaluateReports(mesh, empty, settings,
                               {spec(cfd::ReportType::Area, {"right"})}).empty());
}

TEST_CASE("cfd.reports.closed_surface_pressure_invariants") {
    // Analytic validation over the WHOLE closed boundary:
    //   p = const        -> integral of p*n dA = 0
    //   p = b . x + c    -> integral of p*n dA = b * Volume   (divergence theorem)
    // This validates face orientation, area and coverage independently of any
    // single patch's expected value.
    fvm::Mesh<3> mesh = test_support::uniform3D(2); // unit cube, volume 1
    cfd::CaseSettings settings;

    auto allArea = cfd::evaluateReports(mesh, makeState(mesh.nCells(), 3, {0, 0, 0}, 5.0), settings,
                                        {spec(cfd::ReportType::Area, {})});
    CHECK(valueOf(allArea[0], "area") == doctest::Approx(6.0)); // unit cube

    const auto constantForce = cfd::evaluateReports(
        mesh, makeState(mesh.nCells(), 3, {0, 0, 0}, 5.0), settings,
        {spec(cfd::ReportType::Force, {})});
    CHECK(valueOf(constantForce[0], "Fp_x") == doctest::Approx(0.0).epsilon(1e-12));
    CHECK(valueOf(constantForce[0], "Fp_y") == doctest::Approx(0.0).epsilon(1e-12));
    CHECK(valueOf(constantForce[0], "Fp_z") == doctest::Approx(0.0).epsilon(1e-12));

    cfd::SolutionSnapshot linear = makeState(mesh.nCells(), 3);
    double totalVolume = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        linear.pressure[i] = mesh.cellCenter(i)[0]; // p = x
        totalVolume += mesh.cellVolume(i);
    }
    // Boundary face values are the owner cell's (first order), so on an n-cell
    // cube the discrete integral is V*(1 - h), not exactly V. Asserting the
    // exact discrete value documents that limit instead of hiding it.
    const double h = 1.0 / 2.0;
    const auto linearForce = cfd::evaluateReports(mesh, linear, settings,
                                                  {spec(cfd::ReportType::Force, {})});
    CHECK(valueOf(linearForce[0], "Fp_x") == doctest::Approx(totalVolume * (1.0 - h)));
    CHECK(valueOf(linearForce[0], "Fp_y") == doctest::Approx(0.0).epsilon(1e-12));
    CHECK(valueOf(linearForce[0], "Fp_z") == doctest::Approx(0.0).epsilon(1e-12));

    // Refining the mesh shrinks the boundary sampling error linearly.
    fvm::Mesh<3> fine = test_support::uniform3D(4);
    cfd::SolutionSnapshot fineLinear = makeState(fine.nCells(), 3);
    for (std::size_t i = 0; i < fine.nCells(); ++i)
        fineLinear.pressure[i] = fine.cellCenter(i)[0];
    const auto fineForce = cfd::evaluateReports(fine, fineLinear, settings,
                                               {spec(cfd::ReportType::Force, {})});
    CHECK(valueOf(fineForce[0], "Fp_x") == doctest::Approx(1.0 * (1.0 - 0.25)));
}

TEST_CASE("cfd.reports.flux_reports") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {1, 0, 0}, 0.0);
    cfd::CaseSettings settings;
    settings.rho = 2.0;

    const auto out = cfd::evaluateReports(
        mesh, state, settings,
        {spec(cfd::ReportType::VolumeFlow, {"right"}),
         spec(cfd::ReportType::MassFlow, {"right"}),
         spec(cfd::ReportType::VolumeFlow, {"left"})});
    REQUIRE(out.size() == 3);
    // U.n * A: outflow on the right, inflow (negative) on the left.
    CHECK(valueOf(out[0], "Q") == doctest::Approx(1.0));
    CHECK(valueOf(out[1], "mdot") == doctest::Approx(2.0));
    CHECK(valueOf(out[2], "Q") == doctest::Approx(-1.0));
}

TEST_CASE("cfd.reports.moment_about_center") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 2.0);
    cfd::CaseSettings settings;

    const auto out = cfd::evaluateReports(mesh, state, settings,
                                          {spec(cfd::ReportType::Moment, {"right"})});
    REQUIRE(out.size() == 1);
    // Fx = 0.5 per face at x = 1, lever arm y: Mz = -0.5 * sum(y) = -1.
    CHECK(valueOf(out[0], "M_z") == doctest::Approx(-1.0));
    CHECK(valueOf(out[0], "M_mag") == doctest::Approx(1.0));

    // Moving the centre to the patch centre zeroes the z moment.
    cfd::ReportSpec s = spec(cfd::ReportType::Moment, {"right"});
    s.momentCenter = {1.0, 0.5, 0.0};
    const auto centered = cfd::evaluateReports(mesh, state, settings, {s});
    CHECK(valueOf(centered[0], "M_z") == doctest::Approx(0.0).epsilon(1e-12));
}

TEST_CASE("cfd.reports.pressure_and_viscous_force_split") {
    const auto mesh = box2D();
    cfd::SolutionSnapshot state = makeState(mesh.nCells(), 2, {0, 0, 0}, 2.0);
    for (std::size_t i = 0; i < mesh.nCells(); ++i)
        state.velocity[0][i] = mesh.cellCenter(i)[1]; // u_x = y
    cfd::CaseSettings settings;
    settings.nu = 0.5;

    const auto pressure = cfd::evaluateReports(mesh, state, settings,
                                               {spec(cfd::ReportType::PressureForce, {"right"})});
    CHECK(valueOf(pressure[0], "Fp_x") == doctest::Approx(2.0));
    CHECK(valueOf(pressure[0], "Fp_mag") == doctest::Approx(2.0));

    const auto viscous = cfd::evaluateReports(mesh, state, settings,
                                              {spec(cfd::ReportType::ViscousForce, {"bottom"})});
    CHECK(valueOf(viscous[0], "Fv_x") == doctest::Approx(0.5));
    CHECK(valueOf(viscous[0], "Fv_mag") == doctest::Approx(0.5));
}

TEST_CASE("cfd.reports.average_is_unweighted") {
    // Stretched mesh -> unequal face areas, so the plain mean and the
    // area-weighted mean must differ. Expected values are the definitions,
    // read from the mesh geometry.
    fvm::Mesh<2> mesh = test_support::stretched2D(6, 1.5);
    mesh.setBoundaryGroups({{"right", mesh.boundaryFaces(0, +1)}});
    cfd::SolutionSnapshot state = makeState(mesh.nCells(), 2);
    for (std::size_t i = 0; i < mesh.nCells(); ++i)
        state.pressure[i] = mesh.cellCenter(i)[1];
    cfd::CaseSettings settings;

    double sum = 0.0, weighted = 0.0, area = 0.0, count = 0.0;
    for (std::size_t f : *mesh.boundaryGroupFaces("right")) {
        const double v = state.pressure[mesh.owner(f)];
        const double a = mesh.faceArea(f);
        sum += v; weighted += v * a; area += a; count += 1.0;
    }
    const auto out = cfd::evaluateReports(
        mesh, state, settings,
        {spec(cfd::ReportType::Average, {"right"}),
         spec(cfd::ReportType::AreaAverage, {"right"})});
    REQUIRE(out.size() == 2);
    CHECK(valueOf(out[0], "average") == doctest::Approx(sum / count));
    CHECK(valueOf(out[1], "average") == doctest::Approx(weighted / area));
    CHECK(valueOf(out[0], "average") != doctest::Approx(valueOf(out[1], "average")));
}

TEST_CASE("cfd.reports.three_d_patch_area_and_force") {
    fvm::Mesh<3> mesh = test_support::uniform3D(2);
    mesh.setBoundaryGroups({{"xmax", mesh.boundaryFaces(0, +1)}});
    const auto state = makeState(mesh.nCells(), 3, {0, 0, 0}, 2.0);
    cfd::CaseSettings settings;

    const auto area = cfd::evaluateReports(mesh, state, settings,
                                           {spec(cfd::ReportType::Area, {"xmax"})});
    CHECK(valueOf(area[0], "area") == doctest::Approx(1.0));

    const auto force = cfd::evaluateReports(mesh, state, settings,
                                            {spec(cfd::ReportType::Force, {"xmax"})});
    CHECK(valueOf(force[0], "Fp_x") == doctest::Approx(2.0));
    CHECK(valueOf(force[0], "Fp_z") == doctest::Approx(0.0));
}

// Temperature is a first-class report field: surface integral and area
// average over the right patch (area 1) of a uniform T=2 snapshot.
TEST_CASE("cfd.reports.temperature_field_integral") {
    const auto& catalog = cfd::reportFieldCatalog();
    CHECK(std::find_if(catalog.begin(), catalog.end(),
                       [](const cfd::ReportFieldInfo& f) { return f.name == "Temperature"; })
          != catalog.end());

    const auto mesh = box2D();
    cfd::SolutionSnapshot state = makeState(mesh.nCells(), 2, {0, 0, 0}, 0.0);
    state.energy.valid = true;
    state.energy.temperature.assign(mesh.nCells(), 2.0);
    cfd::CaseSettings settings;

    cfd::ReportSpec avgSpec = spec(cfd::ReportType::AreaAverage, {"right"});
    avgSpec.field = "Temperature";
    const auto avg = cfd::evaluateReports(mesh, state, settings, {avgSpec});
    REQUIRE(avg.size() == 1);
    CHECK(valueOf(avg[0], "average") == doctest::Approx(2.0));

    cfd::ReportSpec intSpec = spec(cfd::ReportType::SurfaceIntegral, {"right"});
    intSpec.field = "Temperature";
    const auto integral = cfd::evaluateReports(mesh, state, settings, {intSpec});
    REQUIRE(integral.size() == 1);
    CHECK(valueOf(integral[0], "integral") == doctest::Approx(2.0)); // T * A(=1)
}

TEST_CASE("cfd.reports.unknown_field_is_nan") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 1.0);
    cfd::CaseSettings settings;
    cfd::ReportSpec bogus = spec(cfd::ReportType::Sum, {"right"});
    bogus.field = "bogus";
    const auto out = cfd::evaluateReports(mesh, state, settings, {bogus});
    REQUIRE(out.size() == 1);
    CHECK(std::isnan(valueOf(out[0], "sum")));
}

TEST_CASE("cfd.reports.temperature_absent_is_nan") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {0, 0, 0}, 1.0);
    cfd::CaseSettings settings;
    cfd::ReportSpec tempSpec = spec(cfd::ReportType::Sum, {"right"});
    tempSpec.field = "Temperature";
    const auto out = cfd::evaluateReports(mesh, state, settings, {tempSpec});
    REQUIRE(out.size() == 1);
    CHECK(std::isnan(valueOf(out[0], "sum"))); // no energy state in snapshot
}

TEST_CASE("cfd.reports.velocity_fields_2d_semantics") {
    const auto mesh = box2D();
    const auto state = makeState(mesh.nCells(), 2, {3.0, 4.0, 0.0}, 0.0);
    cfd::CaseSettings settings;
    auto averageOf = [&](const char* field) {
        cfd::ReportSpec s = spec(cfd::ReportType::Average, {"right"});
        s.field = field;
        const auto out = cfd::evaluateReports(mesh, state, settings, {s});
        REQUIRE(out.size() == 1);
        return valueOf(out[0], "average");
    };
    CHECK(averageOf("velocity [X]") == doctest::Approx(3.0));
    CHECK(averageOf("velocity [Z]") == doctest::Approx(0.0)); // missing component reads 0
    CHECK(averageOf("velocity [Magnitude]") == doctest::Approx(5.0));
}
