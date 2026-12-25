#include "render/settings/animation_exporter_core.h"

#include "render/overlays/AviMjpegWriter.h"
#include "render/overlays/screenshot_capture.h"
#include "render/settings/animation_controller.h"

#include <stb_image_write.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <utility>

AnimationExporterCore::AnimationExporterCore() = default;
AnimationExporterCore::~AnimationExporterCore() = default;

void AnimationExporterCore::wire(AnimationController* controller, PublishFn publish) {
    m_controller = controller;
    m_publish = std::move(publish);
}

void AnimationExporterCore::setCaptureFn(CaptureFn fn) {
    m_capture = std::move(fn);
}

void AnimationExporterCore::finishNow(bool success, const std::string& message) {
    m_exporting = false;
    m_phase = Phase::Done;
    if (onFinished) onFinished(success, message);
}

void AnimationExporterCore::beginDrain(bool success, std::string message) {
    m_pendingSuccess = success;
    m_pendingMessage = std::move(message);
    m_phase = Phase::Draining;
    m_encodeDone = std::make_shared<std::atomic_bool>(false);
    auto writer = m_writer;
    auto done = m_encodeDone;
    if (!m_pool) m_pool = std::make_unique<async_core::ThreadPool>(1);
    m_pool->submit([writer, done]() mutable {
        if (writer) writer->finalize(); // valid header/index even for a cancelled partial run
        done->store(true);
    });
}

void AnimationExporterCore::enqueueEncode(PixelBuffer img, int frameIndex) {
    if (!m_pool) m_pool = std::make_unique<async_core::ThreadPool>(1);
    auto writer = m_writer;
    auto state = m_encodeState;
    const bool wantAvi = m_cfg.writeAvi && writer;
    const bool wantPng = m_cfg.writePng;
    const int quality = m_cfg.jpegQuality;
    const int w = img.width, h = img.height;
    std::string pngPath;
    if (wantPng) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "/frame_%04d.png", frameIndex);
        pngPath = m_cfg.pngDir + buf;
    }
    auto cancelPtr = m_cancelRequested;
    m_pool->submit([img = std::move(img), writer, state, wantAvi, wantPng, quality, pngPath, w, h, cancelPtr]() mutable {
        if (cancelPtr->load()) return;
        if (wantAvi) {
            // JPEG encode (strip alpha like the old QImage RGB888 conversion).
            std::vector<uint8_t> rgb;
            const uint8_t* data = img.pixels.data();
            int comp = img.channels;
            if (img.channels == 4) {
                rgb.resize(static_cast<std::size_t>(w) * h * 3);
                for (std::size_t i = 0, o = 0; i + 3 < img.pixels.size() && o + 2 < rgb.size(); i += 4, o += 3) {
                    rgb[o] = img.pixels[i];
                    rgb[o + 1] = img.pixels[i + 1];
                    rgb[o + 2] = img.pixels[i + 2];
                }
                data = rgb.data();
                comp = 3;
            }
            struct MemWriter { std::vector<uint8_t> bytes; };
            MemWriter mw;
            auto writeFn = [](void* ctx, void* data, int size) {
                auto* m = static_cast<MemWriter*>(ctx);
                auto* b = static_cast<const uint8_t*>(data);
                m->bytes.insert(m->bytes.end(), b, b + size);
            };
            const int ok = stbi_write_jpg_to_func(writeFn, &mw, w, h, comp, data, quality);
            if (ok != 1 || mw.bytes.empty()) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->error = "JPEG encode failed";
                state->failed = true;
                return;
            }
            const std::vector<uint8_t>& jpegBytes = mw.bytes;
            if (!writer->addJpegFrame(jpegBytes)) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->error = writer->errorString();
                state->failed = true;
                return;
            }
        }
        if (wantPng) {
            if (!saveImageFile(pngPath, img)) {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->error = "PNG write failed: " + pngPath;
                state->failed = true;
                return;
            }
        }
    });
}

void AnimationExporterCore::start(const AnimationExportCoreConfig& cfg, Renderer* scene) {
    if (m_exporting) return;
    auto failNow = [this](const std::string& msg) { finishNow(false, msg); };

    if (!m_controller || !m_controller->hasSequence() || !m_publish || !scene || !m_capture) {
        failNow("Animation export is not available");
        return;
    }

    const int total = m_controller->frameCount();
    const int first = std::clamp(cfg.firstFrame, 0, total - 1);
    const int last = std::clamp(cfg.lastFrame < 0 ? total - 1 : cfg.lastFrame, first, total - 1);
    const int count = last - first + 1;
    if (count <= 0) {
        failNow("Empty frame range");
        return;
    }
    if (!cfg.writeAvi && !cfg.writePng) {
        failNow("No output format selected");
        return;
    }

    m_writer.reset();
    if (cfg.writeAvi) {
        m_writer = std::make_shared<AviMjpegWriter>();
        if (!m_writer->open(cfg.aviPath, cfg.width, cfg.height, cfg.fps)) {
            const std::string err = m_writer->errorString();
            m_writer.reset();
            failNow(err);
            return;
        }
    }
    if (cfg.writePng) {
        std::error_code ec;
        const auto pngDir = utf8Path(cfg.pngDir);
        std::filesystem::create_directories(pngDir, ec);
        if (ec || !std::filesystem::is_directory(pngDir, ec)) {
            if (m_writer) { m_writer->finalize(); m_writer.reset(); } // no dangling placeholder file
            failNow("Cannot create PNG output folder");
            return;
        }
    }

    m_cfg = cfg;
    m_scene = scene;
    m_first = first;
    m_last = last;
    m_total = count;
    m_next = first;
    m_captured = 0;
    m_cancelRequested->store(false);
    m_exporting = true;
    m_encodeState = std::make_shared<EncodeState>();
    m_controller->pause();
    m_controller->seek(m_next); // cached frames may publish synchronously

    m_phase = Phase::AwaitFrame;
    m_waitStart = async_core::Clock::now();
    if (onProgress) onProgress(0, count);
}

void AnimationExporterCore::poll() {
    if (m_phase == Phase::Idle || m_phase == Phase::Done) return;
    if (m_controller) m_controller->poll();

    if (m_phase == Phase::Draining) {
        if (m_encodeDone && m_encodeDone->load()) {
            m_writer.reset();
            if (m_encodeState && m_encodeState->failed.load()) {
                std::string err;
                {
                    std::lock_guard<std::mutex> lock(m_encodeState->mutex);
                    err = m_encodeState->error;
                }
                finishNow(false, err);
            } else {
                finishNow(m_pendingSuccess, m_pendingMessage);
            }
        }
        return;
    }

    // AwaitFrame: capture every immediately-available frame, then wait.
    while (m_phase == Phase::AwaitFrame) {
        if (m_cancelRequested->load()) {
            beginDrain(true, "Export cancelled — partial file kept");
            break;
        }
        if (!m_controller || m_controller->currentFrame() != m_next) {
            if (m_cfg.timeoutMs > 0
                && async_core::Clock::now() - m_waitStart >= std::chrono::milliseconds(m_cfg.timeoutMs)) {
                beginDrain(false, "Timed out waiting for frame " + std::to_string(m_next + 1));
            }
            break;
        }

        if (m_publish) m_publish(m_scene);
        PixelBuffer img = m_capture(m_cfg.width, m_cfg.height, m_cfg.samples, m_cfg.transparent);
        if (img.pixels.empty()) {
            beginDrain(false, "Offscreen render failed at frame " + std::to_string(m_next + 1));
            break;
        }
        ++m_captured;
        enqueueEncode(std::move(img), m_next);
        const int doneFrames = m_next - m_first + 1;
        ++m_next;
        m_waitStart = async_core::Clock::now();
        if (onProgress) onProgress(doneFrames, m_total);

        if (m_cancelRequested->load()) {
            beginDrain(true, "Export cancelled — partial file kept");
            break;
        }
        if (m_next > m_last) {
            beginDrain(true, "Exported " + std::to_string(m_captured) + " frames");
            break;
        }
        m_controller->seek(m_next);
    }

    // A drain begun this poll may already have its finalize queued behind
    // pending encodes; completion is observed on a later poll (or below).
    if (m_phase == Phase::Draining && m_encodeDone && m_encodeDone->load()) {
        m_writer.reset();
        if (m_encodeState && m_encodeState->failed.load()) {
            std::string err;
            {
                std::lock_guard<std::mutex> lock(m_encodeState->mutex);
                err = m_encodeState->error;
            }
            finishNow(false, err);
        } else {
            finishNow(m_pendingSuccess, m_pendingMessage);
        }
    }
}
