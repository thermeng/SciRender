#include "doctest/doctest.h"
#include "render/overlays/AviMjpegWriter.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::filesystem::path tempAviPath(const char* name) {
    return std::filesystem::temp_directory_path() / name;
}

std::vector<uint8_t> readFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("render.avi_writer.header_magic") {
    const auto path = tempAviPath("scirender_avi_writer_test.avi");
    std::error_code ec;
    std::filesystem::remove(path, ec);

    AviMjpegWriter w;
    REQUIRE(w.open(path.string(), 64, 48, 8.0));
    const std::vector<uint8_t> jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 0xFF, 0xD9};
    REQUIRE(w.addJpegFrame(jpeg));
    REQUIRE(w.addJpegFrame(jpeg));
    CHECK(w.frameCount() == 2);
    REQUIRE(w.finalize());

    const auto bytes = readFile(path);
    REQUIRE(bytes.size() > 64);
    CHECK(std::string(reinterpret_cast<const char*>(bytes.data()), 4) == "RIFF");
    CHECK(std::string(reinterpret_cast<const char*>(bytes.data() + 8), 4) == "AVI ");
    std::filesystem::remove(path, ec);
}

TEST_CASE("render.avi_writer.bad_path_fails_softly") {
    AviMjpegWriter w;
    CHECK_FALSE(w.open("/nonexistent_dir_xyz/out.avi", 64, 48, 8.0));
    CHECK_FALSE(w.errorString().empty());
    CHECK_FALSE(w.addJpegFrame({1, 2, 3}));
}
