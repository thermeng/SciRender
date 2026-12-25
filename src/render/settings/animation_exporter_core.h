#pragma once

// AnimationExporterCore — deterministic .pvd frame-sequence export,
// poll-driven and Qt-free. Per frame: seek the AnimationController, await
// the frame (via poll()), publish, capture pixels through the injected
// host callback (GL work stays on the host thread), and queue
// encode+write on a single worker so encoding overlaps the next capture.
// The Qt wrapper (src/ui/animation_exporter.*) preserves the old
// synchronous start() semantics for existing callers.

#include "render/foundation/host_services.h"
#include "render/settings/async_task.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

class AnimationController;
class AviMjpegWriter;
class Renderer;

struct AnimationExportCoreConfig {
    bool writeAvi = true;
    bool writePng = false;
    std::string aviPath;
    std::string pngDir;
    double fps = 8.0;
    int jpegQuality = 90;
    int firstFrame = 0;   // inclusive, 0-based
    int lastFrame = -1;   // inclusive; resolved to sequence end when negative
    int width = 1920;
    int height = 1080;
    int samples = 4;
    bool transparent = false;
    int timeoutMs = 30000; // per-frame load timeout (0 = infinite)
};

class AnimationExporterCore {
public:
    // Viewport-provided: renders the CURRENT published state offscreen and
    // returns the pixels (GL context work, host thread).
    using CaptureFn = std::function<PixelBuffer(int w, int h, int samples, bool transparent)>;
    // Publishes the current state to the renderer (host-thread).
    using PublishFn = std::function<void(Renderer*)>;

    AnimationExporterCore();
    ~AnimationExporterCore();

    void wire(AnimationController* controller, PublishFn publish);
    void setCaptureFn(CaptureFn fn);

    void start(const AnimationExportCoreConfig& cfg, Renderer* scene);
    void cancel() { m_cancelRequested->store(true); }
    bool isExporting() const { return m_exporting; }
    void poll();

    std::function<void(int framesDone, int totalFrames)> onProgress;
    std::function<void(bool success, const std::string& message)> onFinished;

private:
    enum class Phase { Idle, AwaitFrame, Draining, Done };

    void beginDrain(bool success, std::string message);
    void finishNow(bool success, const std::string& message);
    void enqueueEncode(PixelBuffer img, int frameIndex);

    AnimationController* m_controller = nullptr;
    PublishFn m_publish;
    CaptureFn m_capture;

    AnimationExportCoreConfig m_cfg;
    Renderer* m_scene = nullptr;
    Phase m_phase = Phase::Idle;

    int m_first = 0;
    int m_last = -1;
    int m_total = 0;
    int m_next = 0;
    int m_captured = 0;

    // Shared so encode workers never capture `this` for the cancel flag.
    std::shared_ptr<std::atomic_bool> m_cancelRequested = std::make_shared<std::atomic_bool>(false);
    bool m_exporting = false;
    async_core::Clock::time_point m_waitStart{};

    // Encode worker (serializes writer access) + shared encode state.
    std::unique_ptr<async_core::ThreadPool> m_pool;
    std::shared_ptr<AviMjpegWriter> m_writer;
    struct EncodeState {
        std::atomic_bool failed{false};
        std::mutex mutex;
        std::string error;
    };
    std::shared_ptr<EncodeState> m_encodeState;
    std::shared_ptr<std::atomic_bool> m_encodeDone;

    bool m_pendingSuccess = false;
    std::string m_pendingMessage;
};
