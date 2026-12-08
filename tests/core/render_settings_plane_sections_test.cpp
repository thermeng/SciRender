// RenderSettings dynamic plane-section list API + legacy X/Y-Z migration.
//
// Qt-dependent: constructs RenderSettings and uses QSettings, so it only runs
// in the Qt build (SCIRENDER_BUILD_APP), i.e. the app-release/debug presets.
// Bare QSettings is redirected to a per-case temp file so the real SciRender
// settings are never touched and cases stay isolated.
#include "render/settings/render_settings.h"

#include <QCoreApplication>
#include <QSettings>

#include <glm/glm.hpp>

#include <doctest/doctest.h>

namespace {
// Ensure a QCoreApplication instance exists before any QObject (RenderSettings)
// or bare QSettings is constructed. doctest_main.cpp is pure doctest and
// creates no QApplication, so on Windows bare QSettings can crash without one.
// The static instance outlives the test binary.
static QCoreApplication& testQtApp() {
    if (QCoreApplication* app = QCoreApplication::instance()) return *app;
    static int argc = 0;
    static char* argv[] = { nullptr };
    static QCoreApplication owned(argc, argv);
    return owned;
}

// Redirect bare QSettings (used by RenderSettings) to a unique per-case
// organization/application name so each case gets its own settings file and
// the real SciRender settings are never touched. QSettings resolves the file
// from QCoreApplication::organizationName()/applicationName(), which may be
// set statically before a QCoreApplication exists.
void tempSettingsLocation(const QString& caseName) {
    testQtApp(); // make QObject/QSettings safe in this doctest-only binary
    QCoreApplication::setOrganizationName("SciRenderTest");
    QCoreApplication::setApplicationName("RenderSettingsPlaneSectionTest_" + caseName);
}
} // namespace

TEST_CASE("render.settings.plane_sections.add_remove_count") {
    tempSettingsLocation("add_remove_count");
    RenderSettings settings;
    CHECK(settings.planeSectionCount() == 0);

    const int i0 = settings.addPlaneSection({}); // default: enabled, X preset
    CHECK(i0 == 0);
    CHECK(settings.planeSectionCount() == 1);
    CHECK(settings.planeSectionAt(0).enabled);
    CHECK(settings.planeSectionAt(0).preset == 0);

    PlaneSection y{};
    y.preset = 1; // Y
    y.enabled = false;
    const int i1 = settings.addPlaneSection(y);
    CHECK(i1 == 1);
    CHECK(settings.planeSectionCount() == 2);
    CHECK_FALSE(settings.planeSectionAt(1).enabled);

    settings.setPlaneSectionEnabled(1, true);
    CHECK(settings.planeSectionAt(1).enabled);

    settings.removePlaneSection(0);
    CHECK(settings.planeSectionCount() == 1);
    CHECK(settings.planeSectionAt(0).preset == 1);

    settings.updatePlaneSection(0, PlaneSection{}); // back to default X
    CHECK(settings.planeSectionAt(0).preset == 0);
    CHECK(settings.planeSectionAt(0).enabled);
}

TEST_CASE("render.settings.plane_sections.roundtrip_n_sections") {
    tempSettingsLocation("roundtrip_n_sections");
    {
        RenderSettings a;
        PlaneSection s0{};
        s0.field = "temperature";
        s0.opacity = 0.7f;
        s0.showColorbar = true;
        CHECK(a.addPlaneSection(s0) == 0);

        PlaneSection s1{};
        s1.preset = 2; // Z
        s1.enabled = false;
        s1.origin = glm::vec3(1.0f, 2.0f, 3.0f);
        s1.normal = glm::vec3(0.0f, 0.0f, 1.0f);
        CHECK(a.addPlaneSection(s1) == 1);
        CHECK(a.planeSectionCount() == 2);

        a.saveStateToSettings();
    }
    // Fresh instance: nothing carried in memory.
    RenderSettings b;
    b.restoreStateFromSettings();
    CHECK(b.planeSectionCount() == 2);
    CHECK(b.planeSectionAt(0).enabled);
    CHECK(b.planeSectionAt(0).preset == 0);
    CHECK(b.planeSectionAt(0).field == "temperature");
    CHECK(b.planeSectionAt(0).opacity == doctest::Approx(0.7f));
    CHECK(b.planeSectionAt(0).showColorbar);
    CHECK_FALSE(b.planeSectionAt(1).enabled);
    CHECK(b.planeSectionAt(1).preset == 2);
    CHECK(glm::all(glm::equal(b.planeSectionAt(1).origin, glm::vec3(1.0f, 2.0f, 3.0f))));
    CHECK(glm::all(glm::equal(b.planeSectionAt(1).normal, glm::vec3(0.0f, 0.0f, 1.0f))));
}

TEST_CASE("render.settings.plane_sections.migrate_legacy_xyz_keys") {
    tempSettingsLocation("migrate_legacy_xyz_keys");
    {
        QSettings s;
        s.beginGroup("state");
        s.setValue("slicePlanePosX", 0.25);
        s.setValue("slicePlaneEnabledX", true);
        s.setValue("slicePlaneOrigin0X", 1.0); s.setValue("slicePlaneOrigin0Y", 2.0); s.setValue("slicePlaneOrigin0Z", 3.0);
        s.setValue("slicePlaneNormal0X", 0.0); s.setValue("slicePlaneNormal0Y", 1.0); s.setValue("slicePlaneNormal0Z", 0.0);
        s.setValue("slicePlaneOpacityX", 0.6);
        s.setValue("slicePlaneShowColorbarX", true);
        s.setValue("sliceScalarNameX", "vorticity");

        s.setValue("slicePlanePosY", 0.5);
        s.setValue("slicePlaneEnabledY", false);
        s.setValue("slicePlaneOrigin1X", 0.0); s.setValue("slicePlaneOrigin1Y", 0.0); s.setValue("slicePlaneOrigin1Z", 0.0);
        s.setValue("slicePlaneNormal1X", 0.0); s.setValue("slicePlaneNormal1Y", 1.0); s.setValue("slicePlaneNormal1Z", 0.0);
        s.setValue("slicePlaneOpacityY", 0.35);
        s.setValue("slicePlaneShowColorbarY", false);
        s.setValue("sliceScalarNameY", "");

        s.setValue("slicePlanePosZ", 0.5);
        s.setValue("slicePlaneEnabledZ", false);
        s.setValue("slicePlaneOrigin2X", 0.0); s.setValue("slicePlaneOrigin2Y", 0.0); s.setValue("slicePlaneOrigin2Z", 0.0);
        s.setValue("slicePlaneNormal2X", 0.0); s.setValue("slicePlaneNormal2Y", 0.0); s.setValue("slicePlaneNormal2Z", 1.0);
        s.setValue("slicePlaneOpacityZ", 0.35);
        s.setValue("slicePlaneShowColorbarZ", false);
        s.setValue("sliceScalarNameZ", "");
        s.endGroup();
    }
    RenderSettings settings;
    settings.restoreStateFromSettings();
    CHECK(settings.planeSectionCount() == 3);
    CHECK(settings.planeSectionAt(0).enabled);
    CHECK(settings.planeSectionAt(0).preset == 0);
    CHECK(glm::all(glm::equal(settings.planeSectionAt(0).origin, glm::vec3(1.0f, 2.0f, 3.0f))));
    CHECK(glm::all(glm::equal(settings.planeSectionAt(0).normal, glm::vec3(0.0f, 1.0f, 0.0f))));
    CHECK(settings.planeSectionAt(0).opacity == doctest::Approx(0.6f));
    CHECK(settings.planeSectionAt(0).showColorbar);
    CHECK(settings.planeSectionAt(0).field == "vorticity");
    CHECK_FALSE(settings.planeSectionAt(1).enabled);
    CHECK(settings.planeSectionAt(1).preset == 1);
    CHECK_FALSE(settings.planeSectionAt(2).enabled);
    CHECK(settings.planeSectionAt(2).preset == 2);
}

TEST_CASE("render.settings.plot_monitor_display_prefs_persist") {
    tempSettingsLocation("plot_monitor_display");
    RenderSettings fresh;
    CHECK(fresh.getMonitorDisplay(0).logScale);        // Residuals default: log on
    CHECK_FALSE(fresh.getMonitorDisplay(1).logScale);  // Reports default: log off
    CHECK(fresh.getMonitorDisplay(0).yMin == doctest::Approx(1e-6f));

    {
        RenderSettings a;
        auto d = a.getMonitorDisplay(1);
        d.logScale = true; d.historyWindow = 500; d.xAxis = 1;
        d.autoY = false; d.yMin = -2.5f; d.yMax = 7.5f; d.gridOpacity = 0.25;
        d.legendX = 0.35; d.legendY = 0.8;
        d.autoX = false; d.xMin = -5.0f; d.xMax = 42.0f;
        a.setMonitorDisplay(1, d);
        a.saveStateToSettings();
    }
    RenderSettings b;
    b.restoreStateFromSettings();
    const auto r = b.getMonitorDisplay(1);
    CHECK(r.logScale);
    CHECK(r.historyWindow == 500);
    CHECK(r.xAxis == 1);
    CHECK_FALSE(r.autoY);
    CHECK(r.yMin == doctest::Approx(-2.5f));
    CHECK(r.yMax == doctest::Approx(7.5f));
    CHECK(r.gridOpacity == doctest::Approx(0.25));
    CHECK(r.legendX == doctest::Approx(0.35));
    CHECK(r.legendY == doctest::Approx(0.8));
    CHECK_FALSE(r.autoX);
    CHECK(r.xMin == doctest::Approx(-5.0f));
    CHECK(r.xMax == doctest::Approx(42.0f));
    CHECK(b.getMonitorDisplay(0).logScale); // other monitor untouched
}

TEST_CASE("render.settings.plot_monitor_display_signal_and_roundtrip0") {
    tempSettingsLocation("plot_monitor_display_signal");
    RenderSettings s;
    int displayEmits = 0, plotEmits = 0;
    QObject::connect(&s, &RenderSettings::plotDisplayChanged, [&] { ++displayEmits; });
    QObject::connect(&s, &RenderSettings::plotSettingsChanged, [&] { ++plotEmits; });

    auto d = s.getMonitorDisplay(0);
    s.setMonitorDisplay(0, d); // unchanged: no emission
    CHECK(displayEmits == 0);
    CHECK(plotEmits == 0);

    d.logScale = false;
    d.historyWindow = 250;
    s.setMonitorDisplay(0, d); // changed: display signal only, no recompute trigger
    CHECK(displayEmits == 1);
    CHECK(plotEmits == 0);

    s.saveStateToSettings();
    RenderSettings t;
    t.restoreStateFromSettings();
    CHECK_FALSE(t.getMonitorDisplay(0).logScale);
    CHECK(t.getMonitorDisplay(0).historyWindow == 250);
}

TEST_CASE("render.settings.plane_sections.update_preserves_fields") {
    tempSettingsLocation("update_preserves_fields");
    RenderSettings settings;

    PlaneSection s;
    s.enabled = true;
    s.preset = 3;
    s.origin = glm::vec3(0.0f, 0.0f, 0.0f);
    s.normal = glm::vec3(0.0f, 0.0f, 1.0f);
    s.field = "temperature";
    s.opacity = 0.4f;
    s.showColorbar = true;
    CHECK(settings.addPlaneSection(s) == 0);

    PlaneSection draft = s;
    draft.origin = glm::vec3(1.0f, 2.0f, 3.0f);
    draft.normal = glm::vec3(0.0f, 1.0f, 0.0f);
    settings.updatePlaneSection(0, draft);

    const PlaneSection& out = settings.planeSectionAt(0);
    CHECK(glm::all(glm::equal(out.origin, glm::vec3(1.0f, 2.0f, 3.0f))));
    CHECK(glm::all(glm::equal(out.normal, glm::vec3(0.0f, 1.0f, 0.0f))));
    CHECK(out.field == "temperature");
    CHECK(out.opacity == doctest::Approx(0.4f));
    CHECK(out.showColorbar);
}
