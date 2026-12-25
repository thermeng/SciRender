#include "doctest/doctest.h"
#include "render/foundation/host_services.h"
#include "render/overlays/screenshot_capture.h"

#include <filesystem>
#include <fstream>
#include <vector>

namespace {

PixelBuffer makeBuffer() {
    PixelBuffer img;
    img.width = 4;
    img.height = 4;
    img.channels = 4;
    img.pixels.resize(4 * 4 * 4);
    for (std::size_t i = 0; i < img.pixels.size(); i += 4) {
        img.pixels[i] = 200;
        img.pixels[i + 1] = 30;
        img.pixels[i + 2] = 60;
        img.pixels[i + 3] = 255;
    }
    return img;
}

std::vector<uint8_t> readHead(const std::filesystem::path& p, std::size_t n) {
    std::ifstream in(p, std::ios::binary);
    std::vector<uint8_t> buf(n);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(n));
    buf.resize(static_cast<std::size_t>(in.gcount()));
    return buf;
}

std::filesystem::path tempPath(const char* name) {
    return std::filesystem::temp_directory_path() / name;
}

} // namespace

TEST_CASE("render.image_save.png_magic") {
    const auto path = tempPath("scirender_image_save_test.png");
    std::error_code ec;
    std::filesystem::remove(path, ec);
    REQUIRE(saveImageFile(path.string(), makeBuffer()));
    const auto head = readHead(path, 4);
    REQUIRE(head.size() == 4);
    CHECK(head[0] == 0x89);
    CHECK(head[1] == 'P');
    CHECK(head[2] == 'N');
    CHECK(head[3] == 'G');
    std::filesystem::remove(path, ec);
}

TEST_CASE("render.image_save.jpg_magic") {
    const auto path = tempPath("scirender_image_save_test.jpg");
    std::error_code ec;
    std::filesystem::remove(path, ec);
    REQUIRE(saveImageFile(path.string(), makeBuffer(), 90));
    const auto head = readHead(path, 2);
    REQUIRE(head.size() == 2);
    CHECK(head[0] == 0xFF);
    CHECK(head[1] == 0xD8);
    std::filesystem::remove(path, ec);
}

TEST_CASE("render.image_save.bad_inputs") {
    CHECK_FALSE(saveImageFile(tempPath("x.tga").string(), makeBuffer())); // unknown ext
    const PixelBuffer empty;
    CHECK_FALSE(saveImageFile(tempPath("x.png").string(), empty));        // zero-size
    PixelBuffer shortBuf = makeBuffer();
    shortBuf.pixels.resize(4);                                            // truncated
    CHECK_FALSE(saveImageFile(tempPath("x.png").string(), shortBuf));
}
