// Colorbar layout invariants + golden advisory (phase-1 goldens captured
// from the QPainter version; the port must preserve layout geometry, pixel
// diffs are advisory only — different font/rasterizer).
//
// Font metrics come from the host-supplied DejaVu face, so exact
// text-dependent rects are face-specific: this test pins font-independent
// geometry (pad/bar sizes at dpr=1) and structural invariants (tick
// count, end labels kept, kept labels never overlap). Regenerate goldens
// with SCIRENDER_WRITE_GOLDENS=<dir>.
#include "doctest/doctest.h"
#include "render/overlays/colorbar_overlay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> loadDejaVu() {
    const char* candidates[] = {
        "../../../src/resources/fonts/DejaVuSans.ttf",
        "src/resources/fonts/DejaVuSans.ttf",
        "../../src/resources/fonts/DejaVuSans.ttf",
        "../src/resources/fonts/DejaVuSans.ttf",
        "../../../../src/resources/fonts/DejaVuSans.ttf",
    };
    for (const char* p : candidates) {
        std::ifstream in(p, std::ios::binary);
        if (!in) continue;
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!bytes.empty()) return bytes;
    }
    return {};
}

bool rectEmpty(const RectI& r) { return r.w <= 0 || r.h <= 0; }

ColorbarData makeHorizontalFixture() {
    ColorbarData bar;
    bar.title = "Pressure";
    bar.subtitle = "Scalar";
    bar.units = "Pa";
    bar.stops = {{0.0f, 1, 0, 0}, {0.5f, 0, 1, 0}, {1.0f, 0, 0, 1}};
    bar.tickLabels = {"0", "20", "40", "60", "80", "100"};
    bar.visible = true;
    bar.textColor = Color{1, 1, 1, 1};
    bar.style.orientation = ColorbarStyle::Horizontal;
    return bar;
}

void initOverlay(ColorbarOverlay& overlay) {
    overlay.setFontBytes(loadDejaVu()); // GL program not needed for layout/raster
}

} // namespace

TEST_CASE("render.colorbar_layout.fixture_rects") {
    ColorbarOverlay overlay; initOverlay(overlay);
    const auto lay = overlay.computeLayout(1.0f, makeHorizontalFixture());

    // Font-independent geometry at dpr=1: pad=8, barMain=200, barCross=12.
    CHECK(lay.bar.x == 8);
    CHECK(lay.bar.w == 200);
    CHECK(lay.bar.h == 12);
    CHECK(lay.panel.w == lay.size.x);
    CHECK(lay.panel.h == lay.size.y);
    CHECK_FALSE(rectEmpty(lay.title));
    CHECK_FALSE(rectEmpty(lay.annotation));

    REQUIRE(lay.ticks.size() == 6);
    CHECK_FALSE(rectEmpty(lay.ticks.front().label)); // end labels always kept
    CHECK_FALSE(rectEmpty(lay.ticks.back().label));

    // Kept labels never overlap horizontally.
    std::vector<RectI> kept;
    for (const auto& t : lay.ticks)
        if (!rectEmpty(t.label)) kept.push_back(t.label);
    std::sort(kept.begin(), kept.end(), [](const RectI& a, const RectI& b) { return a.x < b.x; });
    for (std::size_t i = 1; i < kept.size(); ++i)
        CHECK(kept[i].x > kept[i - 1].x + kept[i - 1].w);
}

TEST_CASE("render.colorbar_layout.categorical_vertical") {
    ColorbarData bar;
    bar.title = "Patch";
    bar.categorical = true;
    bar.tickLabels = {"inlet", "wall", "outlet"};
    bar.categoryColors = {Color{1, 0, 0, 1}, Color{0, 1, 0, 1}, Color{0, 0, 1, 1}};
    bar.visible = true;
    bar.style.orientation = ColorbarStyle::Vertical;

    ColorbarOverlay overlay; initOverlay(overlay);
    const auto lay = overlay.computeLayout(1.0f, bar);
    REQUIRE(lay.ticks.size() == 3);
    for (const auto& t : lay.ticks)
        CHECK_FALSE(rectEmpty(t.label)); // categorical labels are never thinned
    CHECK(lay.bar.h > 0);
}

TEST_CASE("render.colorbar_layout.empty_labels_safe") {
    ColorbarData bar;
    bar.title = "Field";
    bar.visible = true;
    ColorbarOverlay overlay; initOverlay(overlay);
    const auto lay = overlay.computeLayout(1.0f, bar);
    CHECK(lay.ticks.empty());
    CHECK(lay.bar.w == 200);
}

TEST_CASE("render.colorbar_layout.write_golden") {
    const char* dir = std::getenv("SCIRENDER_WRITE_GOLDENS");
    if (!dir) return; // advisory dump only
    ColorbarOverlay overlay; initOverlay(overlay);
    const PixelBuffer img = overlay.buildBarImage(1.0f, makeHorizontalFixture());
    REQUIRE(img.width > 0);
    REQUIRE(img.channels == 4);
    const std::string base = std::string(dir) + "/colorbar_fixture";
    std::ofstream bin(base + ".rgba", std::ios::binary);
    REQUIRE(bin.good());
    bin.write(reinterpret_cast<const char*>(img.pixels.data()),
              static_cast<std::streamsize>(img.pixels.size()));
    std::ofstream meta(base + ".txt");
    meta << img.width << " " << img.height << "\n";
    CHECK(bin.good());
}

TEST_CASE("render.colorbar_raster.golden_advisory") {
    ColorbarOverlay overlay; initOverlay(overlay);
    const PixelBuffer img = overlay.buildBarImage(1.0f, makeHorizontalFixture());
    REQUIRE(img.width > 0);
    REQUIRE(img.height > 0);
    REQUIRE_FALSE(img.pixels.empty());

    // Advisory only: report mean abs diff vs the QPainter golden when the
    // golden is present and same-sized. Layout identity is pinned above.
    std::ifstream meta("tests/render/goldens/colorbar_fixture.txt");
    if (!meta) return;
    int gw = 0, gh = 0;
    if (!(meta >> gw >> gh)) return;
    if (gw != img.width || gh != img.height) {
        INFO("golden size differs (font metrics): golden ", gw, "x", gh, " vs ported ", img.width, "x", img.height);
        return;
    }
    std::ifstream bin("tests/render/goldens/colorbar_fixture.rgba", std::ios::binary);
    if (!bin) return;
    std::vector<uint8_t> golden((std::istreambuf_iterator<char>(bin)), std::istreambuf_iterator<char>());
    if (golden.size() != img.pixels.size()) return;
    double sum = 0.0;
    for (std::size_t i = 0; i < golden.size(); ++i)
        sum += std::abs(static_cast<int>(golden[i]) - static_cast<int>(img.pixels[i]));
    INFO("mean abs pixel diff vs QPainter golden: ", sum / static_cast<double>(golden.size()));
}
