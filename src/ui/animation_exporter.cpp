#include "ui/animation_exporter.h"

#include "render/settings/animation_controller.h"
#include "ui/render_settings.h"

#include <QCoreApplication>

#include <chrono>
#include <cstring>
#include <thread>

AnimationExporter::AnimationExporter(QObject* parent) : QObject(parent) {}

void AnimationExporter::wire(AnimationController* controller, RenderSettings* settings) {
    m_controller = controller;
    m_settings = settings;
}

void AnimationExporter::setCaptureFn(CaptureFn fn) {
    m_capture = std::move(fn);
}

void AnimationExporter::start(const AnimationExportConfig& cfg, ::Renderer* scene) {
    AnimationExportCoreConfig coreCfg;
    coreCfg.writeAvi = cfg.writeAvi;
    coreCfg.writePng = cfg.writePng;
    coreCfg.aviPath = cfg.aviPath.toStdString();
    coreCfg.pngDir = cfg.pngDir.toStdString();
    coreCfg.fps = cfg.fps;
    coreCfg.jpegQuality = cfg.jpegQuality;
    coreCfg.firstFrame = cfg.firstFrame;
    coreCfg.lastFrame = cfg.lastFrame;
    coreCfg.width = cfg.width;
    coreCfg.height = cfg.height;
    coreCfg.samples = cfg.samples;
    coreCfg.transparent = cfg.transparent;
    coreCfg.timeoutMs = cfg.timeoutMs;

    m_core.wire(m_controller, [this](::Renderer* s) {
        if (m_settings) m_settings->publishRenderState(s);
    });
    m_core.setCaptureFn([this](int w, int h, int samples, bool transparent) -> PixelBuffer {
        if (!m_capture) return {};
        const QImage img = m_capture(w, h, samples, transparent);
        if (img.isNull()) return {};
        const QImage conv = img.hasAlphaChannel() ? img.convertToFormat(QImage::Format_RGBA8888)
                                                  : img.convertToFormat(QImage::Format_RGB888);
        PixelBuffer pb;
        pb.width = conv.width();
        pb.height = conv.height();
        pb.channels = conv.hasAlphaChannel() ? 4 : 3;
        pb.pixels.resize(static_cast<std::size_t>(pb.width) * pb.height * pb.channels);
        const std::size_t rowBytes = static_cast<std::size_t>(pb.width) * pb.channels;
        for (int y = 0; y < pb.height; ++y)
            std::memcpy(pb.pixels.data() + static_cast<std::size_t>(y) * rowBytes,
                        conv.constScanLine(y), rowBytes);
        return pb;
    });

    bool done = false;
    bool ok = false;
    QString message;
    m_core.onProgress = [this](int framesDone, int totalFrames) {
        emit progress(framesDone, totalFrames);
    };
    m_core.onFinished = [&](bool success, const std::string& msg) {
        done = true;
        ok = success;
        message = QString::fromStdString(msg);
    };

    m_core.start(coreCfg, scene);
    while (!done) {
        m_core.poll();
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    emit finished(ok, message);
}
