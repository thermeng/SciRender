#include "doctest/doctest.h"
#include "render/foundation/TextRaster.h"
#include "render/overlays/gizmo.h"

#include <fstream>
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

bool cellHasInk(const PixelBuffer& img, int cell) {
    const int cellW = 64;
    for (int y = 0; y < img.height; ++y)
        for (int x = cell * cellW; x < (cell + 1) * cellW && x < img.width; ++x) {
            const std::size_t o = (static_cast<std::size_t>(y) * img.width + x) * 4 + 3;
            if (img.pixels[o] > 0) return true;
        }
    return false;
}

} // namespace

TEST_CASE("render.gizmo_atlas.cells_have_ink") {
    const auto fontBytes = loadDejaVu();
    REQUIRE_FALSE(fontBytes.empty());
    TextRaster text;
    REQUIRE(text.init(fontBytes));

    const PixelBuffer atlas = Gizmo::buildAtlasImage(text);
    CHECK(atlas.width == 256);
    CHECK(atlas.height == 64);
    CHECK(atlas.channels == 4);
    for (int cell = 0; cell < 4; ++cell)
        CHECK(cellHasInk(atlas, cell));
}

TEST_CASE("render.gizmo_atlas.no_font_blank") {
    TextRaster text; // never initialized
    const PixelBuffer atlas = Gizmo::buildAtlasImage(text);
    CHECK(atlas.width == 256);
    for (int cell = 0; cell < 4; ++cell)
        CHECK_FALSE(cellHasInk(atlas, cell));
}
