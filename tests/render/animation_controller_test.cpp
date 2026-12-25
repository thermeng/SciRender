#include "doctest/doctest.h"
#include "render/settings/animation_controller.h"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace {

std::string samplePvd() {
    return std::string(SCIRENDER_SAMPLES_DIR) + "/pvd_animation/pvd_animation.pvd";
}

// Polls until `done` or the bounded timeout (10 s wall).
bool pollUntil(AnimationController& anim, const std::atomic<bool>& done) {
    for (int i = 0; i < 1000 && !done.load(); ++i) {
        anim.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    anim.poll();
    return done.load();
}

} // namespace

TEST_CASE("render.animation_controller.missing_file_errors") {
    AnimationController anim;
    std::string error;
    anim.onErrorOccurred = [&](const std::string& m) { error = m; };
    anim.loadPvd(std::string(SCIRENDER_SAMPLES_DIR) + "/does_not_exist.pvd");
    CHECK_FALSE(error.empty());
    CHECK_FALSE(anim.hasSequence());
}

TEST_CASE("render.animation_controller.poll_delivers_first_frame") {
    AnimationController anim;
    std::atomic<bool> gotFrame{false};
    int gotIndex = -1;
    anim.onFrameReady = [&](std::shared_ptr<const RenderMesh>, int idx, double) {
        gotIndex = idx;
        gotFrame.store(true);
    };
    anim.loadPvd(samplePvd());
    REQUIRE(anim.hasSequence());
    CHECK(anim.frameCount() > 0);
    CHECK(pollUntil(anim, gotFrame));
    CHECK(gotIndex == 0);
}

TEST_CASE("render.animation_controller.clear_drops_pending") {
    AnimationController anim;
    std::atomic<bool> gotFrame{false};
    anim.onFrameReady = [&](std::shared_ptr<const RenderMesh>, int, double) {
        gotFrame.store(true);
    };
    anim.loadPvd(samplePvd());
    REQUIRE(anim.hasSequence());
    anim.clear();
    CHECK_FALSE(anim.hasSequence());
    // Give any in-flight worker time to (try to) deliver; must be dropped.
    for (int i = 0; i < 50; ++i) {
        anim.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_FALSE(gotFrame.load());
}
