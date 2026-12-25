#include "doctest/doctest.h"
#include "render/foundation/host_services.h"
#include "render/foundation/renderer.h"
#include "render/settings/animation_controller.h"
#include "render/settings/animation_exporter_core.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string samplePvd() {
    return std::string(SCIRENDER_SAMPLES_DIR) + "/pvd_animation/pvd_animation.pvd";
}

PixelBuffer makeFrame(int seed) {
    PixelBuffer img;
    img.width = 8;
    img.height = 8;
    img.channels = 4;
    img.pixels.resize(8 * 8 * 4);
    for (std::size_t i = 0; i < img.pixels.size(); i += 4) {
        img.pixels[i] = static_cast<uint8_t>(seed * 40);
        img.pixels[i + 1] = 30;
        img.pixels[i + 2] = 60;
        img.pixels[i + 3] = 255;
    }
    return img;
}

struct RunResult {
    bool finished = false;
    bool success = false;
    std::string message;
    std::vector<std::pair<int, int>> progress;
};

void installCallbacks(AnimationExporterCore& exporter, RunResult& result) {
    exporter.onProgress = [&](int done, int total) { result.progress.emplace_back(done, total); };
    exporter.onFinished = [&](bool ok, const std::string& msg) {
        result.finished = true;
        result.success = ok;
        result.message = msg;
    };
}

RunResult runExport(AnimationExporterCore& exporter) {
    RunResult result;
    installCallbacks(exporter, result);
    for (int i = 0; i < 2000 && !result.finished; ++i) {
        exporter.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    exporter.poll();
    return result;
}

AnimationExportCoreConfig pngConfig(int frames) {
    AnimationExportCoreConfig cfg;
    cfg.writeAvi = false;
    cfg.writePng = true;
    cfg.pngDir = (std::filesystem::temp_directory_path() / "scirender_exporter_test").string();
    cfg.firstFrame = 0;
    cfg.lastFrame = frames - 1;
    cfg.width = 8;
    cfg.height = 8;
    cfg.samples = 0;
    cfg.timeoutMs = 10000;
    return cfg;
}

} // namespace

// The exporter only forwards the scene pointer to the (no-op) publish
// callback, so a never-constructed storage stands in for a Renderer in
// this GL-free test (RenderLib is not linked in the tests preset).
Renderer* fakeScene() {
    alignas(Renderer) static unsigned char storage[sizeof(Renderer)];
    return reinterpret_cast<Renderer*>(storage);
}

TEST_CASE("render.animation_exporter.progress_monotonic") {
    Renderer* renderer = fakeScene();
    AnimationController anim;
    anim.loadPvd(samplePvd());
    REQUIRE(anim.hasSequence());

    AnimationExporterCore exporter;
    exporter.wire(&anim, [](Renderer*) {});
    std::atomic<int> captures{0};
    exporter.setCaptureFn([&](int, int, int, bool) { return makeFrame(++captures); });

    std::error_code ec;
    std::filesystem::remove_all(pngConfig(3).pngDir, ec);

    RunResult r;
    installCallbacks(exporter, r);
    exporter.start(pngConfig(3), renderer);
    for (int i = 0; i < 2000 && !r.finished; ++i) {
        exporter.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(r.finished);
    CHECK(r.success);
    REQUIRE(r.progress.size() >= 2);
    CHECK(r.progress.front() == std::pair<int, int>(0, 3));
    CHECK(r.progress.back() == std::pair<int, int>(3, 3));
    for (std::size_t i = 1; i < r.progress.size(); ++i)
        CHECK(r.progress[i].first >= r.progress[i - 1].first);
    for (int i = 0; i < 3; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "/frame_%04d.png", i);
        CHECK(std::filesystem::exists(pngConfig(3).pngDir + name));
    }
    std::filesystem::remove_all(pngConfig(3).pngDir, ec);
}

TEST_CASE("render.animation_exporter.cancel_stops") {
    Renderer* renderer = fakeScene();
    AnimationController anim;
    anim.loadPvd(samplePvd());
    REQUIRE(anim.hasSequence());

    AnimationExporterCore exporter;
    exporter.wire(&anim, [](Renderer*) {});
    std::atomic<int> captures{0};
    exporter.setCaptureFn([&](int, int, int, bool) {
        const int n = ++captures;
        if (n == 2) exporter.cancel();
        return makeFrame(n);
    });

    RunResult r;
    installCallbacks(exporter, r);
    exporter.start(pngConfig(5), renderer);
    for (int i = 0; i < 2000 && !r.finished; ++i) {
        exporter.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(r.finished);
    CHECK(r.success); // cancelled partial export keeps the file (legacy semantics)
    CHECK(r.message.find("cancel") != std::string::npos);
}
