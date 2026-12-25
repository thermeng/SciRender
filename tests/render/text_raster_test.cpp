#include "doctest/doctest.h"
#include "render/foundation/Raster2d.h"
#include "render/foundation/TextRaster.h"
#include "render/foundation/host_services.h"

#include <array>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> loadDejaVu() {
    const char* candidates[] = {
        "../../../src/resources/fonts/DejaVuSans.ttf", // tests-preset working dir
        "src/resources/fonts/DejaVuSans.ttf",          // repo-root working dir
        "../../src/resources/fonts/DejaVuSans.ttf",
        "../src/resources/fonts/DejaVuSans.ttf",
    };
    for (const char* p : candidates) {
        std::ifstream in(p, std::ios::binary);
        if (!in) continue;
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!bytes.empty()) return bytes;
    }
    return {};
}

PixelBuffer makeBuffer(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    PixelBuffer img;
    img.width = w;
    img.height = h;
    img.channels = 4;
    img.pixels.resize(static_cast<std::size_t>(w) * h * 4);
    for (std::size_t i = 0; i + 3 < img.pixels.size(); i += 4) {
        img.pixels[i] = r; img.pixels[i + 1] = g; img.pixels[i + 2] = b; img.pixels[i + 3] = a;
    }
    return img;
}

bool pixelIs(const PixelBuffer& img, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const std::size_t o = (static_cast<std::size_t>(y) * img.width + x) * 4;
    return img.pixels[o] == r && img.pixels[o + 1] == g && img.pixels[o + 2] == b && img.pixels[o + 3] == a;
}

} // namespace

TEST_CASE("render.text_raster.extent_and_ink") {
    const auto fontBytes = loadDejaVu();
    REQUIRE_FALSE(fontBytes.empty());

    TextRaster tr;
    REQUIRE(tr.init(fontBytes));
    CHECK(tr.ready());

    const auto ext = tr.measure("1024", 16.0f);
    CHECK(ext.width > 0.0f);
    CHECK(ext.ascent > 0.0f);

    auto img = makeBuffer(64, 32, 0, 0, 0, 255);
    tr.drawText(img, 4.0f, 24.0f, "1024", 16.0f, Color{1, 1, 1, 1});
    bool anyInk = false;
    for (std::size_t i = 0; i + 3 < img.pixels.size(); i += 4)
        if (img.pixels[i] > 0) anyInk = true;
    CHECK(anyInk);
}

TEST_CASE("render.text_raster.no_font_safe") {
    TextRaster tr;
    CHECK_FALSE(tr.ready());
    auto img = makeBuffer(16, 16, 0, 0, 0, 255);
    tr.drawText(img, 0.0f, 12.0f, "X", 12.0f, Color{1, 1, 1, 1}); // must not crash
    const auto ext = tr.measure("X", 12.0f);
    CHECK(ext.width == 0.0f);
}

TEST_CASE("render.raster2d.fill_rect_exact") {
    auto img = makeBuffer(8, 8, 0, 0, 0, 255);
    raster2d::fillRect(img, RectF{2, 3, 2, 2}, Color{1, 0, 0, 1});
    CHECK(pixelIs(img, 2, 3, 255, 0, 0, 255));
    CHECK(pixelIs(img, 3, 4, 255, 0, 0, 255));
    CHECK(pixelIs(img, 1, 3, 0, 0, 0, 255));
    CHECK(pixelIs(img, 4, 4, 0, 0, 0, 255));
}

TEST_CASE("render.raster2d.rounded_corner") {
    auto img = makeBuffer(16, 16, 0, 0, 0, 0);
    raster2d::fillRoundedRect(img, RectF{0, 0, 16, 16}, 6.0f, Color{0, 1, 0, 1});
    CHECK(pixelIs(img, 0, 0, 0, 0, 0, 0));       // corner cut out
    CHECK(pixelIs(img, 8, 8, 0, 255, 0, 255));   // centre filled
}
