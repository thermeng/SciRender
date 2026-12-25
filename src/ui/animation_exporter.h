#pragma once
// AnimationExporter — Qt wrapper over AnimationExporterCore. Preserves the
// legacy synchronous start() semantics (blocking pump loop; caller reads
// the result message after start() returns) and progress/finished signals.
// The export pipeline itself lives in the Qt-free core.

#include "render/settings/animation_exporter_core.h"

#include <QImage>
#include <QObject>
#include <QString>

#include <functional>

class AnimationController;
class RenderSettings;

struct AnimationExportConfig {
    bool writeAvi = true;
    bool writePng = false;
    QString aviPath;
    QString pngDir;
    double fps = 8.0;
    int jpegQuality = 90;
    int firstFrame = 0;
    int lastFrame = -1;
    int width = 1920;
    int height = 1080;
    int samples = 4;
    bool transparent = false;
    int timeoutMs = 30000;
};

class AnimationExporter : public QObject {
    Q_OBJECT
public:
    using CaptureFn = std::function<QImage(int w, int h, int samples, bool transparent)>;

    explicit AnimationExporter(QObject* parent = nullptr);

    void wire(AnimationController* controller, RenderSettings* settings);
    void setCaptureFn(CaptureFn fn);

    // Synchronous (legacy): pumps the core until finished or cancelled.
    void start(const AnimationExportConfig& cfg, ::Renderer* scene);
    void cancel() { m_core.cancel(); }
    bool isExporting() const { return m_core.isExporting(); }

signals:
    void progress(int framesDone, int totalFrames);
    void finished(bool success, const QString& message);

private:
    AnimationController* m_controller = nullptr;
    RenderSettings* m_settings = nullptr;
    CaptureFn m_capture;
    AnimationExporterCore m_core;
};
