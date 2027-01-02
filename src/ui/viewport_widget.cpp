#include <glad/gl.h>
#include "viewport_widget.h"
#include "gl_context_scope.h"
#include "ui/plane_manipulator_target.h"
#include <glm/gtc/matrix_transform.hpp>
#include "colorbar_style_dialog.h"
#include "render/foundation/render_config.h"
#include <QApplication>
#include <QColorSpace>
#include <QPalette>
#include <QContextMenuEvent>
#include <QFileDialog>
#include <QMenu>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPaintEvent>
#include <QStyle>
#include <QWheelEvent>
#include <QToolTip>
#include <QDebug>
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include <QElapsedTimer>
#include <QPainter>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
// Hover label per plane-manipulator handle (PlaneManipHandle int values).
const char* planeManipHandleLabel(int handle) {
    switch (handle) {
        case 1: return "Slide along normal";
        case 2: return "Tilt plane (U)";
        case 3: return "Tilt plane (V)";
        default: return nullptr;
    }
}

void GLAPIENTRY glDebugCallback(GLenum source, GLenum type, GLuint id, GLenum severity,
                                GLsizei length, const GLchar* message, const void* userParam) {
    (void)length; (void)userParam;
    if (type == GL_DEBUG_TYPE_PERFORMANCE) return;
    const char* sev = severity == GL_DEBUG_SEVERITY_HIGH ? "HIGH"
                    : severity == GL_DEBUG_SEVERITY_MEDIUM ? "MED"
                    : severity == GL_DEBUG_SEVERITY_LOW ? "LOW" : "NOTE";
    const char* typ = type == GL_DEBUG_TYPE_ERROR ? "ERROR"
                    : type == GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR ? "UB"
                    : type == GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR ? "DEPRECATED" : "OTHER";
    const char* tmp = std::getenv("TEMP");
    if (FILE* f = std::fopen((std::string(tmp ? tmp : ".") + "/scirender_gldebug.log").c_str(), "a")) {
        std::fprintf(f, "[GLDBG] %s/%s src=0x%x id=%u: %s\n", sev, typ, source, id, message);
        std::fclose(f);
    }
}
}

ViewportWidget::ViewportWidget(int msaaSamples, QWidget* parent)
    : QOpenGLWidget(parent), m_msaaSamples(msaaSamples) {
    QSurfaceFormat fmt;
    fmt.setRenderableType(QSurfaceFormat::OpenGL);
    fmt.setVersion(4, 6);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    fmt.setSamples(msaaSamples);
    // Request sRGB-capable color buffer so GL_FRAMEBUFFER_SRGB does
    // linear -> sRGB conversion and blending stays in linear space
    // (translucency is only correct if blending happens in linear light).
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    fmt.setColorSpace(QColorSpace(QColorSpace::SRgb));
#else
    fmt.setOption(QSurfaceFormat::sRGBColorSpace);
#endif
    setFormat(fmt);

    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setMouseTracking(true); // hover feedback for colorbar drag handles

    m_fpsLabel = new QLabel(this);
    m_fpsLabel->setAlignment(Qt::AlignRight | Qt::AlignTop);
    m_fpsLabel->hide();

    // FPS HUD samples elapsed() in paintGL(); start the clock or the first
    // frame delta is always 0 and the HUD never updates.
    m_fpsClock.start();

    // Spinner timer for loading indicator
    m_spinnerTimer = new QTimer(this);
    m_spinnerTimer->setInterval(16); // ~60fps
    connect(m_spinnerTimer, &QTimer::timeout, this, &ViewportWidget::advanceSpinner);
}

ViewportWidget::~ViewportWidget() = default;

void ViewportWidget::setSettings(::RenderSettings* s) {
    if (m_settings == s) return;
    m_settings = s;

    if (m_settings) {
        connect(m_settings, &::RenderSettings::meshDataUpdated, this, [this]() {
            updatePlaneManipulatorOverlay();
            m_dirty = true;
            update();
        });
        connect(m_settings, &::RenderSettings::screenshotRequested, this, [this](const QString& path) {
            m_pendingScreenshot = path;
            m_dirty = true;
            update();
        });
        connect(m_settings, &::RenderSettings::viewChanged, this, [this](ChangeFlags) {
            updatePlaneManipulatorOverlay();
            m_dirty = true;
            update();
        });
        connect(m_settings, &::RenderSettings::meshLoadStateChanged, this, [this]() {
            if (m_settings->isLoading()) {
                if (!m_spinnerTimer->isActive()) m_spinnerTimer->start();
            } else {
                m_spinnerTimer->stop();
                update();
            }
        });
        if (m_settings->isLoading()) m_spinnerTimer->start();
    }
    update();
}

void ViewportWidget::requestScreenshot(const QString& path) {
    m_pendingScreenshot = path;
    m_dirty = true;
    update();
}

QImage ViewportWidget::captureFrameImage(int width, int height, int samples, bool transparent) {
    ::Renderer* scene = m_settings ? m_settings->backend() : nullptr;
    if (!scene || width <= 0 || height <= 0) return QImage();

    GlCurrentScope ctx(this);
    m_screenshotCapture.ensureScreenshotFbo(width, height, samples);
    glBindFramebuffer(GL_FRAMEBUFFER, m_screenshotCapture.screenshotFboId());
    scene->setViewportOverride(width, height);
    scene->renderFrame();
    scene->clearViewportOverride();
    const PixelBuffer pixels = m_screenshotCapture.readFboToPixels(
        m_screenshotCapture.screenshotFboId(), width, height, samples, transparent);
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
    if (pixels.pixels.empty()) return QImage();
    const QImage::Format qf = pixels.channels == 4 ? QImage::Format_RGBA8888 : QImage::Format_RGB888;
    return QImage(pixels.pixels.data(), pixels.width, pixels.height,
                  pixels.width * pixels.channels, qf).copy();
}


void ViewportWidget::initializeGL() {
    initializeOpenGLFunctions();
    // Install Qt context check so GL RAII destructors only delete with a live context.
    setGlContextCheck([]() noexcept -> bool {
        return QOpenGLContext::currentContext() != nullptr;
    });

    if (QOpenGLContext* ctx = context()) {
        // Tear down context-owned resources on the RIGHT context before it dies.
        connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this]() {
            makeCurrent();
            m_screenshotCapture.destroyAll();
            if (m_settings) {
                if (::Renderer* scene = m_settings->backend()) {
                    scene->preserveMeshesAcrossContextLoss();
                }
            }
            doneCurrent();
        }, Qt::DirectConnection);
    }

    if (!m_settings) return;
    ::Renderer* scene = m_settings->backend();
    if (!scene) return;

    scene->initGLAD();
    // GL 4.6 has ARB_debug_output in core: capture driver diagnostics so GL
    // errors can be attributed to the exact offending call.
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDebugMessageCallback(glDebugCallback, nullptr);
    glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, nullptr, GL_TRUE);
    scene->reinitForNewContext();
    {
        const QColor panel = QApplication::palette().color(QPalette::Window);
        scene->setColorbarPanelColor(Color{panel.redF(), panel.greenF(), panel.blueF(), 1.0f});
    }
    {
        // Interim (Qt app): supply the bundled font bytes from qrc.
        // A non-Qt host supplies its own TTF bytes via setFontBytes().
        // Must run before loadShaders(): initShaders builds the bbox atlas.
        QFile fontFile(QStringLiteral(":/src/resources/fonts/DejaVuSans.ttf"));
        if (fontFile.open(QIODevice::ReadOnly)) {
            const QByteArray bytes = fontFile.readAll();
            scene->setFontBytes(std::vector<uint8_t>(
                reinterpret_cast<const uint8_t*>(bytes.constData()),
                reinterpret_cast<const uint8_t*>(bytes.constData()) + bytes.size()));
        }
    }
    loadShaders();
    scene->initColorbarOverlay();
    // Gizmo programs/atlas initialise lazily on first draw (mesh loaded),
    // not at startup — no mesh means no gizmo cost.
    scene->reinitMeshData();
    m_initialized = true;
}

void ViewportWidget::loadShaders() {
    if (!m_settings) return;
    ::Renderer* scene = m_settings->backend();
    if (!scene) return;

    auto loadShader = [](const QString& rscPath) -> std::string {
        QFile file(rscPath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            qCritical() << "Required shader asset missing:" << rscPath;
            return "";
        }
        return QTextStream(&file).readAll().toStdString();
    };

    ShaderSources sources;
    sources.meshVert        = loadShader(":/src/shaders/mesh.vert");
    sources.meshFrag        = loadShader(":/src/shaders/mesh.frag");
    sources.meshClipGeo     = loadShader(":/src/shaders/mesh_clip.geo");
    sources.clipCullComp    = loadShader(":/src/shaders/clip_cull.comp");
    sources.meshWireVert    = loadShader(":/src/shaders/wire.vert");
    sources.meshWireGeo     = loadShader(":/src/shaders/wire.geo");
    sources.meshWireFrag    = loadShader(":/src/shaders/wire.frag");
    sources.meshWireClipVert = loadShader(":/src/shaders/wire_clip.vert");
    sources.meshWireClipGeo  = loadShader(":/src/shaders/wire_clip.geo");
    sources.glyphVert       = loadShader(":/src/shaders/glyph.vert");
    sources.glyphFrag       = loadShader(":/src/shaders/glyph.frag");
    sources.bboxVert        = loadShader(":/src/shaders/bbox.vert");
    sources.bboxFrag        = loadShader(":/src/shaders/bbox.frag");
    sources.bboxTextVert    = loadShader(":/src/shaders/bbox_text.vert");
    sources.bboxTextFrag    = loadShader(":/src/shaders/bbox_text.frag");
    sources.streamlineVert  = loadShader(":/src/shaders/streamline.vert");
    sources.streamlineFrag  = loadShader(":/src/shaders/streamline.frag");
    sources.seedVert        = loadShader(":/src/shaders/seed.vert");
    sources.seedFrag        = loadShader(":/src/shaders/seed.frag");
    sources.particleVert    = loadShader(":/src/shaders/particle.vert");
    sources.particleFrag    = loadShader(":/src/shaders/particle.frag");
    sources.volumeVert      = loadShader(":/src/shaders/volume.vert");
    sources.volumeFrag      = loadShader(":/src/shaders/volume.frag");
    sources.volumeSliceVert = loadShader(":/src/shaders/volume_slice.vert");
    sources.volumeSliceFrag = loadShader(":/src/shaders/volume_slice.frag");
    sources.surfaceLicFrag = loadShader(":/src/shaders/surface_lic.frag");
    sources.licFlowFrag     = loadShader(":/src/shaders/lic_flow.frag");
    sources.licConvolveFrag = loadShader(":/src/shaders/lic_convolve.frag");
    sources.lodComp         = loadShader(":/src/shaders/lod.comp");
    sources.lodOutputComp   = loadShader(":/src/shaders/lod_output.comp");
    sources.lodTrisComp     = loadShader(":/src/shaders/lod_tris.comp");
    sources.qualityOverlayVert = loadShader(":/src/shaders/quality_overlay.vert");
    sources.qualityOverlayFrag = loadShader(":/src/shaders/quality_overlay.frag");
    sources.depthPeelVert = loadShader(":/src/shaders/depth_peel.vert");
    sources.depthPeelFrag = loadShader(":/src/shaders/depth_peel.frag");
    sources.compositeVert = loadShader(":/src/shaders/composite.vert");
    sources.peelBlitFrag = loadShader(":/src/shaders/peel_blit.frag");
    sources.plotHistogramComp = loadShader(":/src/shaders/plot_histogram.comp");
    sources.pbrFragCommon = loadShader(":/src/shaders/pbr_common.glsl");

    scene->initShaders(sources);
}

void ViewportWidget::resizeGL(int w, int h) {
    if (!m_settings) { m_dirty = true; update(); return; }
    ::Renderer* scene = m_settings->backend();
    if (!scene) { m_dirty = true; update(); return; }
    const float dpr = static_cast<float>(devicePixelRatioF());
    scene->setDevicePixelRatio(dpr);
    scene->resizeViewport(w, h);
    m_resizeSettle = 3;
    m_dirty = true;
    update();

    if (m_fpsLabel) {
        m_fpsLabel->move(width() - m_fpsLabel->width() - 8, 8);
    }
}

void ViewportWidget::paintGL() {
    if (!m_settings || !m_initialized) return;
    ::Renderer* scene = m_settings->backend();
    if (!scene) return;

    // Publish the current GUI state into the renderer snapshot.
    m_settings->publishRenderState(scene);

    updatePlaneManipulatorOverlay();
    const bool continuous = (scene->autoRotate() || scene->showFps()
                             || scene->isParticlesAnimating()
                             || scene->consumeLodSettle()
                             || m_resizeSettle > 0
                             || planeManipulatorActiveAndReady() || m_planeManipDragging);
    if (!m_dirty && !continuous && m_pendingScreenshot.isEmpty()) return;

    // Process any pending mesh upload first so that scalar updates bind to
    // the mesh that will be rendered this frame. Without this, a derived
    // scalar payload arriving alongside a new animation frame would be
    // uploaded to the previous frame's VAOs, then the new frame would be
    // built without an SBO (buildMeshGL skips the scalar buffer when
    // renderMesh.scalars is empty).
    scene->consumePendingMesh();

    // Scalar-only re-upload if needed.
    if (scene->consumeScalarDirty() && scene->hasGpuMeshes()) {
        auto scalars = scene->cachedScalars();
        if (scalars) scene->updateScalarsOnGPU(scalars);
        if (scene->consumeVolumeDirty() && scene->hasVolumeData()) {
            auto volMesh = scene->cachedVolumeMesh();
            if (volMesh) scene->uploadVolumeFromScalarDirty(m_settings->snapshot(), scalars, volMesh);
        }
    }

    // Render into the persistent display FBO, then blit to Qt's FBO. Size the
    // FBO from the SAME source renderFrame() uses for glViewport — during a
    // rapid splitter drag, width() here can be newer than the renderer's
    // cached size and the two would disagree, leaving a stale/garbage frame.
    const int fbW = scene->effectiveDeviceW();
    const int fbH = scene->effectiveDeviceH();
    m_screenshotCapture.ensureDisplayFbo(fbW, fbH, m_msaaSamples);
    glBindFramebuffer(GL_FRAMEBUFFER, m_screenshotCapture.displayFboId());
    scene->renderFrame();

    const GLuint defaultFbo = static_cast<GLuint>(defaultFramebufferObject());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, defaultFbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_screenshotCapture.displayFboId());
    glBlitFramebuffer(0, 0, fbW, fbH, 0, 0, fbW, fbH,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFbo);

    if (m_resizeSettle > 0) {
        --m_resizeSettle;
        update(); // the extra settle frames must actually be scheduled
    }
    m_dirty = continuous;

    // FPS measurement.
    if (scene->showFps()) {
        const double now = m_fpsClock.elapsed() / 1000.0;
        const double dt = now - m_fpsLast;
        m_fpsLast = now;
        if (dt > 0.0 && dt < 1.0) {
            const double inst = 1.0 / dt;
            m_fpsSmoothed = (m_fpsSmoothed <= 0.0) ? inst : (m_fpsSmoothed * 0.9 + inst * 0.1);
            m_fpsAccum += dt;
            if (m_fpsAccum >= 0.25) {
                m_fpsAccum = 0.0;
                const int fps = static_cast<int>(std::round(m_fpsSmoothed));
                m_settings->setFpsText(QString("FPS: %1").arg(fps));
            }
        }
        m_fpsLabel->setText(m_settings->getFpsText());
        m_fpsLabel->adjustSize();
        QColor fpsColor = m_settings ? m_settings->getTextColorQml() : palette().color(QPalette::Text);
        m_fpsLabel->setStyleSheet(QString("QLabel { color: %1; }").arg(fpsColor.name()));
        m_fpsLabel->show();
    } else {
        m_fpsLabel->hide();
    }

    // Deferred screenshot: schedule capture after Qt composites the displayed frame.
    if (!m_pendingScreenshot.isEmpty()) {
        QString path = m_pendingScreenshot;
        m_pendingScreenshot.clear();
        QTimer::singleShot(0, this, [this, path]() { deferredCapture(path); });
    }
}

void ViewportWidget::deferredCapture(const QString& path) {
    if (!m_settings) return;

    if (!context()) {
        m_settings->screenshotCaptured(QString());
        return;
    }
    GlCurrentScope ctx(this);

    ::Renderer* scene = m_settings->backend();
    if (!scene) {
        m_settings->screenshotCaptured(QString());
        return;
    }

    m_settings->publishRenderState(scene);

    static constexpr struct { int w, h; } kResolutions[] = {
        {0, 0},       // [0] current viewport (special case)
        {1280, 720},  // [1] HD
        {1920, 1080}, // [2] Full HD
        {2560, 1440}, // [3] 2K
        {3840, 2160}, // [4] 4K
    };

    const int resMode = m_settings->getScreenshotResolution();
    const bool viewportRes = (resMode == 0);

    int fbW = 0;
    int fbH = 0;
    if (viewportRes) {
        // Match the display FBO that paintGL actually rendered into.
        fbW = scene->effectiveDeviceW();
        fbH = scene->effectiveDeviceH();
    } else {
        const int idx = (resMode >= 1 && resMode <= 4) ? resMode : 0;
        fbW = kResolutions[idx].w;
        fbH = kResolutions[idx].h;
    }

    const int samples = m_settings->getScreenshotAASamples();
    const bool transparent = m_settings->getScreenshotTransparent();

    ScreenshotCapture::Result result;

    if (viewportRes) {
        // Viewport resolution: read directly from the persistent display FBO (no re-render).
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_screenshotCapture.displayFboId());
        result = m_screenshotCapture.readFboAndSave(
            m_screenshotCapture.displayFboId(),
            fbW, fbH, m_screenshotCapture.displayFboSamples(),
            transparent, path.toStdString());
    } else {
        // Higher resolution: re-render into the persistent screenshot FBO.
        m_screenshotCapture.ensureScreenshotFbo(fbW, fbH, samples);

        glBindFramebuffer(GL_FRAMEBUFFER, m_screenshotCapture.screenshotFboId());
        scene->setViewportOverride(fbW, fbH);
        scene->renderFrame();
        scene->clearViewportOverride();

        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_screenshotCapture.screenshotFboId());
        result = m_screenshotCapture.readFboAndSave(
            m_screenshotCapture.screenshotFboId(),
            fbW, fbH, samples,
            transparent, path.toStdString());
    }

    const GLuint defaultFbo = static_cast<GLuint>(defaultFramebufferObject());
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFbo);

    glFinish();
    m_settings->screenshotCaptured(result.success ? path : QString());
}

bool ViewportWidget::planeManipulatorActiveAndReady() const {
    return m_planeManipActive && m_planeManipTarget && m_settings && m_planeManipTarget->canManipulate();
}

bool ViewportWidget::planeManipDragTargetValid() const {
    return m_planeManipDragging && m_planeManipTarget && m_planeManipTarget->canManipulate();
}

void ViewportWidget::cancelPlaneManipDrag(bool restoreDraft) {
    if (!m_planeManipDragging) return;
    if (restoreDraft && m_planeManipTarget && m_planeManipTarget->canManipulate()) {
        m_planeManipTarget->setDraftPlane(
            {glm::vec3(m_planeManipStartOrigin), glm::vec3(m_planeManipStartNormal)});
    }
    m_planeManipDragging = false;
    m_planeManipDragHandle = PlaneManipHandle::None;
    m_planeManipHoverHandle = 0;
    QToolTip::hideText();
    setCursor(Qt::ArrowCursor);
    updatePlaneManipulatorOverlay();
    m_dirty = true;
    update();
}

void ViewportWidget::updatePlaneManipulatorOverlay() {
    ::Renderer* scene = m_settings ? m_settings->backend() : nullptr;
    if (!scene) return;
    if (m_planeManipDragging && (!planeManipulatorActiveAndReady() || !planeManipDragTargetValid())) {
        cancelPlaneManipDrag(true);
        return;
    }
    if (!planeManipulatorActiveAndReady()) {
        scene->setPlaneManipulatorState(false, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f), 0, 0);
        return;
    }
    const PlaneGeometry p = m_planeManipTarget->plane();
    glm::vec3 origin = p.origin;
    glm::vec3 normal = p.normal;
    if (m_planeManipDragging) {
        origin = glm::vec3(m_planeManipCurrentOrigin);
        normal = glm::vec3(m_planeManipCurrentNormal);
    }
    scene->setPlaneManipulatorState(true, origin, normal, m_planeManipHoverHandle,
                                    m_planeManipDragging ? static_cast<int>(m_planeManipDragHandle) : 0);
}

void ViewportWidget::updatePlaneManipulatorHover(const QPoint& pos) {
    if (!planeManipulatorActiveAndReady() || m_planeManipDragging) {
        if (m_planeManipHoverHandle != 0) {
            m_planeManipHoverHandle = 0;
            QToolTip::hideText();
            updatePlaneManipulatorOverlay();
            m_dirty = true;
            update();
        }
        return;
    }
    ::Renderer* scene = m_settings ? m_settings->backend() : nullptr;
    if (!scene) return;
    const float dpr = static_cast<float>(devicePixelRatioF());
    const int hit = scene->planeManipulatorHitTest(
        static_cast<int>(pos.x() * dpr), static_cast<int>(pos.y() * dpr));
    // Colorbar and gizmo hover win the cursor and the label; their hit tests run
    // first and the manipulator must not steal focus from a bar drawn over it.
    const bool otherOverlayHover = m_colorbarHover || m_gizmoHoverAxis >= 0;
    if (hit != m_planeManipHoverHandle) {
        m_planeManipHoverHandle = hit;
        updatePlaneManipulatorOverlay();
        m_dirty = true;
        update();
        if (!otherOverlayHover) {
            if (hit == static_cast<int>(PlaneManipHandle::None)) {
                QToolTip::hideText();
            } else {
                QToolTip::showText(mapToGlobal(pos), QString::fromUtf8(planeManipHandleLabel(hit)),
                                   this);
            }
        }
    }
    if (otherOverlayHover) return;
    if (hit == static_cast<int>(PlaneManipHandle::Slide)) {
        setCursor(Qt::SizeAllCursor);
    } else if (hit == static_cast<int>(PlaneManipHandle::TiltU)
               || hit == static_cast<int>(PlaneManipHandle::TiltV)) {
        setCursor(Qt::OpenHandCursor);
    } else {
        setCursor(Qt::ArrowCursor);
    }
}

void ViewportWidget::setPlaneManipulatorTarget(sidebar::PlaneManipulatorTarget* target, bool active) {
    if (m_planeManipDragging)
        cancelPlaneManipDrag(true);
    m_planeManipTarget = target;
    m_planeManipActive = active;
    if (!planeManipulatorActiveAndReady()) {
        m_planeManipHoverHandle = 0;
        QToolTip::hideText();
    }
    updatePlaneManipulatorOverlay();
    m_dirty = true;
    update();
}

void ViewportWidget::mousePressEvent(QMouseEvent* event) {
    m_lastMousePos = event->pos();
    m_isMiddleClick = (event->button() == Qt::MiddleButton);
    if (event->button() == Qt::RightButton) {
        m_isRightDragging = true;
        m_rightDragging = false;
        m_rightPressPos = event->pos();
    }

    if (event->button() == Qt::LeftButton && m_settings) {
        ::Renderer* scene = m_settings->backend();
        if (scene) {
            const float dpr = static_cast<float>(devicePixelRatioF());
            const int dw = static_cast<int>(width() * dpr);
            const int dh = static_cast<int>(height() * dpr);
            // Plane manipulator hit test first (if active)
            if (planeManipulatorActiveAndReady()) {
                const int manipHit = scene->planeManipulatorHitTest(
                    static_cast<int>(event->pos().x() * dpr),
                    static_cast<int>(event->pos().y() * dpr));
                if (manipHit != static_cast<int>(PlaneManipHandle::None)) {
                    // Begin drag from the target's current plane.
                    const PlaneGeometry targetPlane = m_planeManipTarget->plane();
                    if (!plane_geometry::valid(targetPlane)) {
                        event->accept();
                        return;
                    }
                    m_planeManipDragging = true;
                    m_planeManipDragHandle = static_cast<PlaneManipHandle>(manipHit);
                    m_planeManipStartOrigin = glm::dvec3(targetPlane.origin);
                    m_planeManipStartNormal = glm::dvec3(targetPlane.normal);
                    m_planeManipCurrentOrigin = m_planeManipStartOrigin;
                    m_planeManipCurrentNormal = m_planeManipStartNormal;
                    m_planeManipDragStartPos = event->pos();
                    // Compute drag parameters from the same projection the renderer uses.
                    const RenderRenderState& snap = m_settings->snapshot();
                    glm::dmat4 viewMat = glm::dmat4(snap.camera.getViewMatrix());
                    double nearP = 0.1, farP = 100.0;
                    glm::dmat4 projMat = glm::dmat4(scene->computeProjection(dw, dh, nearP, farP));
                    glm::dvec4 viewport(0.0, 0.0, static_cast<double>(dw), static_cast<double>(dh));
                    const auto basis = plane_manipulator::makeBasis(m_planeManipStartNormal);
                    const glm::dvec3 camPos(snap.camera.position);
                    const glm::dvec3 center(snap.worldCenterX, snap.worldCenterY, snap.worldCenterZ);
                    const double distToCenter = glm::length(camPos - center);
                    m_planeManipHandleScale = std::max(static_cast<double>(snap.worldRadius) * 0.03, distToCenter * 0.12);
                    const double dist = std::max(glm::length(camPos - m_planeManipStartOrigin), 1e-6);
                    if (!snap.orthographic) {
                        const double fov = glm::radians(45.0);
                        m_planeManipWorldPerPixel = 2.0 * dist * std::tan(fov * 0.5) / static_cast<double>(dh);
                    } else {
                        const double orthoRef = scene->orthoRefDistance() > 0.0
                            ? scene->orthoRefDistance() : std::max(snap.camera.distance, 1e-6);
                        const double d = snap.camera.distance / orthoRef;
                        const double effR = std::max(static_cast<double>(snap.worldRadius), 0.01);
                        m_planeManipWorldPerPixel = (2.0 * effR * d) / static_cast<double>(dh);
                    }
                    auto projectDir = [&](const glm::dvec3& dir, glm::dvec2& out) -> bool {
                        const glm::dvec3 win0 = glm::project(m_planeManipStartOrigin, viewMat, projMat, viewport);
                        const glm::dvec3 win1 = glm::project(m_planeManipStartOrigin + dir * 0.01, viewMat, projMat, viewport);
                        if (win0.z < 0.0 || win0.z > 1.0 || win1.z < 0.0 || win1.z > 1.0) return false;
                        glm::dvec2 s0(win0.x, viewport[1] + viewport[3] - win0.y);
                        glm::dvec2 s1(win1.x, viewport[1] + viewport[3] - win1.y);
                        glm::dvec2 d = s1 - s0;
                        if (glm::length(d) <= 1e-6) return false;
                        out = glm::normalize(d);
                        return true;
                    };
                    m_planeManipSlideAxisValid = projectDir(basis.n, m_planeManipSlideAxisScreen);
                    glm::dvec3 tangentDir = (m_planeManipDragHandle == PlaneManipHandle::TiltU) ? basis.u : basis.v;
                    m_planeManipTiltTangentValid = projectDir(tangentDir, m_planeManipTiltTangentScreen);
                    m_planeManipHoverHandle = manipHit;
                    updatePlaneManipulatorOverlay();
                    QToolTip::hideText();
                    setCursor(Qt::ClosedHandCursor);
                    event->accept();
                    return;
                }
            }
            m_colorbarBars = scene->colorbarBars();
            int hitIdx = scene->colorbarIndexAt(static_cast<int>(event->pos().x() * dpr),
                                                 static_cast<int>(event->pos().y() * dpr),
                                                 m_colorbarBars);
            if (hitIdx >= 0) {
                beginColorbarDrag(event->pos(), hitIdx);
                event->accept();
                return;
            }
            // Axis triad: click an arrowhead to align the camera to that face;
            // clicking the same face again flips to its opposite.
            if (m_settings->isGizmoVisible()) {
                const int axisHit = scene->gizmoAxisAt(static_cast<int>(event->pos().x() * dpr),
                                                       static_cast<int>(event->pos().y() * dpr));
                if (axisHit >= 0) {
                    m_settings->snapGizmoAxis(axisHit);
                    event->accept();
                    return;
                }
            }
        }
    }
    event->accept();
}

void ViewportWidget::mouseMoveEvent(QMouseEvent* event) {
    if (!m_settings) return;

    if (m_draggingColorbar) {
        updateColorbarDrag(event->pos());
        event->accept();
        return;
    }

    if (m_planeManipDragging && m_settings && m_planeManipTarget) {
        if (!planeManipulatorActiveAndReady() || !planeManipDragTargetValid()) {
            cancelPlaneManipDrag(true);
            event->accept();
            return;
        }
        const float dpr = static_cast<float>(devicePixelRatioF());
        const QPoint delta = event->pos() - m_planeManipDragStartPos;
        const double dx = static_cast<double>(delta.x()) * dpr;
        const double dy = static_cast<double>(delta.y()) * dpr;
        PlaneManipState startState;
        startState.origin = m_planeManipStartOrigin;
        startState.normal = m_planeManipStartNormal;
        startState.handleScale = m_planeManipHandleScale;

        if (m_planeManipDragHandle == PlaneManipHandle::Slide) {
            const double along = m_planeManipSlideAxisValid
                ? (dx * m_planeManipSlideAxisScreen.x + dy * m_planeManipSlideAxisScreen.y) : 0.0;
            m_planeManipCurrentOrigin = plane_manipulator::applySlide(startState, along, m_planeManipWorldPerPixel);
            m_planeManipCurrentNormal = m_planeManipStartNormal;
        } else if (m_planeManipDragHandle == PlaneManipHandle::TiltU ||
                   m_planeManipDragHandle == PlaneManipHandle::TiltV) {
            const double along = m_planeManipTiltTangentValid
                ? (dx * m_planeManipTiltTangentScreen.x + dy * m_planeManipTiltTangentScreen.y) : 0.0;
            const double radius = std::max(m_planeManipHandleScale * plane_manipulator::kRingRadius, 1e-6);
            const double radians = along * m_planeManipWorldPerPixel / radius;
            m_planeManipCurrentNormal = plane_manipulator::applyTilt(startState, m_planeManipDragHandle, radians);
            m_planeManipCurrentOrigin = m_planeManipStartOrigin;
        }

        // Update the target live (no commit).
        m_planeManipTarget->setDraftPlane(
            {glm::vec3(m_planeManipCurrentOrigin), glm::vec3(m_planeManipCurrentNormal)});

        // Proxy update
        ::Renderer* scene = m_settings->backend();
        if (scene) {
            scene->setPlaneManipulatorState(true,
                                            glm::vec3(m_planeManipCurrentOrigin),
                                            glm::vec3(m_planeManipCurrentNormal),
                                            static_cast<int>(m_planeManipDragHandle),
                                            static_cast<int>(m_planeManipDragHandle));
        }
        m_dirty = true;
        update();
        event->accept();
        return;
    }

    if (event->buttons() == Qt::NoButton) {
        m_lastMousePos = event->pos();
        updateColorbarHitState();
        updateGizmoHover(event->pos());
        updatePlaneManipulatorHover(event->pos());
        event->accept();
        return;
    }

    // Right-button drag = pan (thresholded to keep single click for menu)
    if ((event->buttons() & Qt::RightButton) && m_isRightDragging) {
        int dist = (event->pos() - m_rightPressPos).manhattanLength();
        if (!m_rightDragging && dist < QApplication::startDragDistance())
        {
            // Not yet dragging — update last pos to avoid jump, no pan/orbit
            m_lastMousePos = event->pos();
            event->accept();
            return;
        }
        if (!m_rightDragging) {
            m_rightDragging = true;
            setCursor(Qt::ClosedHandCursor);
        }
        QPoint delta = event->pos() - m_lastMousePos;
        m_lastMousePos = event->pos();
        m_settings->pan(delta.x(), delta.y());
        m_dirty = true;
        update();
        event->accept();
        return;
    }

    // Middle button (or shift+left) = pan, Left button = orbit (middle kept as alias)
    const bool middleOrShift = m_isMiddleClick || (event->buttons() & Qt::MiddleButton);
    QPoint delta = event->pos() - m_lastMousePos;
    m_lastMousePos = event->pos();
    if (middleOrShift) {
        m_settings->pan(delta.x(), delta.y());
    } else {
        m_settings->azimuth(-delta.x() * RenderConfig::defaults().mouseSensitivity);
        m_settings->elevation(delta.y() * RenderConfig::defaults().mouseSensitivity);
    }
    m_dirty = true;
    update();
    event->accept();
}

void ViewportWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (m_draggingColorbar) {
        endColorbarDrag();
        event->accept();
        return;
    }
    if (m_planeManipDragging) {
        if (!planeManipulatorActiveAndReady() || !planeManipDragTargetValid()) {
            cancelPlaneManipDrag(true);
            event->accept();
            return;
        }
        // Normalize and commit on release (A/R1: re-cut on mouse release)
        if (m_planeManipTarget) {
            glm::dvec3 n = m_planeManipCurrentNormal;
            const double len = glm::length(n);
            if (len > 1e-8) n /= len;
            else n = m_planeManipStartNormal;
            m_planeManipCurrentNormal = n;
            m_planeManipTarget->setDraftPlane({glm::vec3(m_planeManipCurrentOrigin), glm::vec3(n)});
            m_planeManipTarget->commitPlane();
        }
        m_planeManipDragging = false;
        m_planeManipDragHandle = PlaneManipHandle::None;
        m_planeManipHoverHandle = 0;
        updatePlaneManipulatorOverlay();
        updatePlaneManipulatorHover(event->pos());
        m_dirty = true;
        update();
        event->accept();
        return;
    }
    if (event->button() == Qt::RightButton && m_isRightDragging) {
        bool wasDragging = m_rightDragging;
        m_isRightDragging = false;
        m_rightDragging = false;
        setCursor(Qt::ArrowCursor);
        if (!wasDragging && !m_isMiddleClick) {
            QContextMenuEvent* cme = new QContextMenuEvent(QContextMenuEvent::Mouse, event->pos(), event->globalPosition().toPoint());
            QCoreApplication::postEvent(this, cme);
        } else {
            // Was a pan drag — suppress both synthetic and Qt auto menu
            m_suppressContextMenu = true;
        }
        event->accept();
        QTimer::singleShot(RenderConfig::defaults().postMotionRedrawMs, this, [this]() {
            m_dirty = true;
            update();
        });
        return;
    }
    // Fallback: right-click without our tracking (should not happen)
    if (event->button() == Qt::RightButton && !m_isMiddleClick && !m_rightDragging) {
        QContextMenuEvent* cme = new QContextMenuEvent(QContextMenuEvent::Mouse, event->pos(), event->globalPosition().toPoint());
        QCoreApplication::postEvent(this, cme);
    }
    if (event->button() == Qt::MiddleButton) m_isMiddleClick = false;
    event->accept();
    QTimer::singleShot(RenderConfig::defaults().postMotionRedrawMs, this, [this]() {
        m_dirty = true;
        update();
    });
}

void ViewportWidget::wheelEvent(QWheelEvent* event) {
    if (!m_settings) return;
    // Inverted: wheel forward (positive delta) zooms out, wheel back zooms in
    double deltaY = 0;
    if (!event->angleDelta().isNull()) deltaY = event->angleDelta().y();
    else if (!event->pixelDelta().isNull()) deltaY = event->pixelDelta().y();
    if (deltaY == 0) { event->accept(); return; }
    double factor = (deltaY > 0) ? 0.9 : 1.1;
    m_settings->dolly(factor);
    m_dirty = true;
    update();
    QTimer::singleShot(RenderConfig::defaults().postMotionRedrawMs, this, [this]() {
        m_dirty = true;
        update();
    });
    event->accept();
}

void ViewportWidget::contextMenuEvent(QContextMenuEvent* event) {
    if (m_suppressContextMenu) {
        m_suppressContextMenu = false;
        event->accept();
        return;
    }
    if (!m_settings) return;
    ::Renderer* scene = m_settings->backend();

    // Right-click on a colorbar -> per-bar menu (orientation for now)
    if (scene) {
        const float dpr = static_cast<float>(devicePixelRatioF());
        m_colorbarBars = scene->colorbarBars();
        const int hitIdx = scene->colorbarIndexAt(static_cast<int>(event->pos().x() * dpr),
                                                  static_cast<int>(event->pos().y() * dpr),
                                                  m_colorbarBars);
        if (hitIdx >= 0) {
            const ColorbarData& bar = m_colorbarBars[hitIdx];
            const QString name = bar.subtitle.empty()
                ? QString::fromStdString(bar.title)
                : QString("[%1] %2").arg(QString::fromStdString(bar.subtitle), QString::fromStdString(bar.title));

            QMenu menu(this);
            menu.addAction(name)->setDisabled(true);
            menu.addSeparator();
            QAction* showAct = menu.addAction("Show Bar");
            showAct->setCheckable(true);
            showAct->setChecked(bar.visible);
            QAction* horiz = menu.addAction("Horizontal");
            QAction* vert = menu.addAction("Vertical");
            horiz->setCheckable(true);
            vert->setCheckable(true);
            horiz->setChecked(bar.style.orientation == ColorbarStyle::Horizontal);
            vert->setChecked(bar.style.orientation == ColorbarStyle::Vertical);
            menu.addSeparator();
            QAction* styleAct = menu.addAction("Style...");

            QAction* chosen = menu.exec(event->globalPos());
            if (!chosen) {
                event->accept();
                return;
            }
            if (chosen == showAct) {
                scene->setColorbarVisible(hitIdx, showAct->isChecked());
                scene->commitColorbarPositions();
                m_dirty = true;
                update();
            } else if (chosen == styleAct) {
                ColorbarStyleDialog dlg(m_settings, QString::fromStdString(bar.subtitle), bar.bandCount, this);
                dlg.exec();
            } else {
                const ColorbarStyle::Orientation target =
                    (chosen == vert) ? ColorbarStyle::Vertical : ColorbarStyle::Horizontal;
                if (target != bar.style.orientation) {
                    scene->setColorbarOrientation(hitIdx, target);
                    scene->commitColorbarPositions();
                    m_dirty = true;
                    update();
                }
            }
            event->accept();
            return;
        }
    }

    QMenu menu(this);
    menu.addAction("Reset Camera", this, [this]() { m_settings->resetCamera(); });
    menu.addAction("Zoom to Fit", this, [this]() { m_settings->resetCamera(); });
    menu.addSeparator();

    QAction* wireAction = menu.addAction("Toggle Wireframe", this, [this]() {
        m_settings->setWireframe(!m_settings->isWireframe());
    });
    wireAction->setCheckable(true);
    wireAction->setChecked(m_settings->isWireframe());

    QAction* surfAction = menu.addAction("Toggle Surface", this, [this]() {
        m_settings->toggleSurface(!m_settings->isSurfaceVisible());
    });
    surfAction->setCheckable(true);
    surfAction->setChecked(m_settings->isSurfaceVisible());

    // FD-P0-4: toggle the resolved domain box outline (single source of
    // truth: RenderSettings, shared with the meshing page checkbox).
    QAction* domAction = menu.addAction("Show Domain Box");
    domAction->setCheckable(true);
    domAction->setChecked(m_settings->getShowDomainBox());
    connect(domAction, &QAction::triggered, this, [this]() {
        // Triggered (not toggled) so setting the initial checked state cannot
        // emit a spurious toggle at menu-open time.
        m_settings->setShowDomainBox(!m_settings->getShowDomainBox());
    });

    // Colorbars submenu: per-bar show/hide for every currently-gated bar.
    // Hidden bars stay listed (unchecked) so they can always be restored.
    if (scene) {
        const std::vector<ColorbarData>& bars = scene->colorbarBars();
        if (!bars.empty()) {
            QMenu* cbMenu = menu.addMenu("Colorbars");
            for (const ColorbarData& bar : bars) {
                const QString barName = bar.subtitle.empty()
                    ? QString::fromStdString(bar.title)
                    : QString("[%1] %2").arg(QString::fromStdString(bar.subtitle), QString::fromStdString(bar.title));
                QAction* act = cbMenu->addAction(barName);
                act->setCheckable(true);
                act->setChecked(bar.visible);
                connect(act, &QAction::toggled, this,
                        [this, scene, subtitle = bar.subtitle](bool on) {
                    const std::vector<ColorbarData>& current = scene->colorbarBars();
                    for (int k = 0; k < static_cast<int>(current.size()); ++k) {
                        if (current[k].subtitle == subtitle) {
                            scene->setColorbarVisible(k, on);
                            scene->commitColorbarPositions();
                            break;
                        }
                    }
                    m_dirty = true;
                    update();
                });
            }
            cbMenu->addSeparator();
            cbMenu->addAction("Reset layout / bring back", this, [scene]() {
                if (!scene) return;
                scene->resetColorbarLayout();
                scene->commitColorbarPositions();
            });
        }
    }

    menu.addSeparator();
    menu.addAction("Save Screenshot...", this, [this]() {
        QString path = QFileDialog::getSaveFileName(nullptr, "Save Screenshot", QString(),
            "PNG (*.png);;JPEG (*.jpg);;All files (*)");
        if (!path.isEmpty()) requestScreenshot(path);
    });

    menu.exec(event->globalPos());
}


// FD-P0-4: draw the resolved meshing domain as a 2D overlay (projected
// wireframe, axis labels and flow arrow) using the last frame's projection.
// Kept out of the GL scene so it stays readable over the mesh and cannot
// interfere with picking/camera input (it only paints in paintEvent).
namespace {

QPointF toPoint(const glm::vec2& v) { return QPointF(v.x, v.y); }

void drawLabelPlate(QPainter& painter, const QPoint& anchor, const QString& text,
                    const QColor& fg) {
    QFont f = painter.font();
    f.setPixelSize(10);
    painter.setFont(f);
    const QRect tr = painter.boundingRect(QRect(), Qt::AlignLeft | Qt::AlignVCenter, text);
    const QRect plate(anchor.x() - 4, anchor.y() - 2 - tr.height(), tr.width() + 8,
                      tr.height() + 4);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, 170));
    painter.drawRect(plate);
    painter.setPen(fg);
    painter.drawText(plate, Qt::AlignLeft | Qt::AlignVCenter, text);
}

void drawDomainOverlay(QPainter& painter, ::Renderer* scene,
                       const std::array<double, 3>& mn, const std::array<double, 3>& mx,
                       meshgen::FlowDir flow, float dpr, bool show) {
    if (!scene || !show) return;
    if (!(mx[0] > mn[0] && mx[1] > mn[1] && mx[2] > mn[2])) return;

    const double corners[8][3] = {
        {mn[0], mn[1], mn[2]}, {mx[0], mn[1], mn[2]},
        {mx[0], mx[1], mn[2]}, {mn[0], mx[1], mn[2]},
        {mn[0], mn[1], mx[2]}, {mx[0], mn[1], mx[2]},
        {mx[0], mx[1], mx[2]}, {mn[0], mx[1], mx[2]},
    };
    glm::vec2 p[8];
    bool ok = true;
    for (int i = 0; i < 8; ++i) {
        if (!scene->worldToScreen({corners[i][0], corners[i][1], corners[i][2]}, dpr, &p[i])) {
            ok = false;
            break;
        }
    }
    if (!ok) return; // camera inside/behind the box; nothing meaningful to draw

    float minX = p[0].x, maxX = p[0].x, minY = p[0].y, maxY = p[0].y;
    for (int i = 1; i < 8; ++i) {
        minX = std::min(minX, p[i].x);
        maxX = std::max(maxX, p[i].x);
        minY = std::min(minY, p[i].y);
        maxY = std::max(maxY, p[i].y);
    }
    const bool showValues = (maxX - minX) > 220.0f && (maxY - minY) > 120.0f;

    // Wireframe: a dark underlay keeps it readable over bright meshes.
    const QPen under(QColor(0, 0, 0, 170), 3.4);
    const QPen over(QColor(255, 196, 64, 235), 1.4);
    painter.setRenderHint(QPainter::Antialiasing, true);
    auto edge = [&](int a, int b) {
        painter.setPen(under);
        painter.drawLine(toPoint(p[a]), toPoint(p[b]));
        painter.setPen(over);
        painter.drawLine(toPoint(p[a]), toPoint(p[b]));
    };
    edge(0, 1); edge(1, 2); edge(2, 3); edge(3, 0); // z = min
    edge(4, 5); edge(5, 6); edge(6, 7); edge(7, 4); // z = max
    edge(0, 4); edge(1, 5); edge(2, 6); edge(3, 7); // verticals

    const glm::vec2 center2D((minX + maxX) * 0.5f, (minY + maxY) * 0.5f);
    auto placeLabel = [&](const glm::dvec3& world, const QString& text, const QColor& fg) {
        glm::vec2 s;
        if (!scene->worldToScreen(world, dpr, &s)) return;
        glm::vec2 dir = s - center2D;
        if (glm::length(dir) < 1.0f) dir = glm::vec2(0.0f, 1.0f);
        dir = glm::normalize(dir);
        drawLabelPlate(painter,
                       QPoint(static_cast<int>(std::lround(s.x + dir.x * 14.0f)),
                              static_cast<int>(std::lround(s.y + dir.y * 14.0f))),
                       text, fg);
    };

    const double cx = (mn[0] + mx[0]) * 0.5;
    const double cy = (mn[1] + mx[1]) * 0.5;
    const double cz = (mn[2] + mx[2]) * 0.5;
    const QColor amber(255, 196, 64, 240);
    const QColor green(120, 235, 150, 240);

    // Six axis-aligned face labels: "<axis> min/max" (values when the box is
    // large enough on screen; axis letters only when it is tiny).
    struct Face {
        double x, y, z;
        int axis;
        bool isMax;
    };
    const Face faces[6] = {
        {mn[0], cy, cz, 0, false}, {mx[0], cy, cz, 0, true},
        {cx, mn[1], cz, 1, false}, {cx, mx[1], cz, 1, true},
        {cx, cy, mn[2], 2, false}, {cx, cy, mx[2], 2, true},
    };
    for (const Face& f : faces) {
        const QString axis = QString(QChar("XYZ"[f.axis]));
        const QString text = showValues
            ? QStringLiteral("%1 %2 %3").arg(axis).arg(f.isMax ? "max" : "min")
                                       .arg(QString::number(f.isMax ? mx[f.axis] : mn[f.axis], 'g', 6))
            : QStringLiteral("%1 %2").arg(axis).arg(f.isMax ? "max" : "min");
        placeLabel({f.x, f.y, f.z}, text, amber);
    }

    // Flow arrow: upstream face center -> downstream face center.
    const int fa = meshgen::detail::flowAxisOf(flow);
    const bool pos = meshgen::detail::flowPositive(flow);
    glm::dvec3 up(cx, cy, cz), dn(cx, cy, cz);
    up[fa] = pos ? mn[fa] : mx[fa];
    dn[fa] = pos ? mx[fa] : mn[fa];
    glm::vec2 su, sd;
    if (scene->worldToScreen(up, dpr, &su) && scene->worldToScreen(dn, dpr, &sd)) {
        const glm::vec2 d = sd - su;
        const float len = glm::length(d);
        if (len > 24.0f) {
            const glm::vec2 dir = d / len;
            const glm::vec2 perp(-dir.y, dir.x);
            const float hl = 6.0f, ha = 0.45f;
            painter.setPen(QPen(green, 2.0));
            painter.setBrush(green);
            painter.drawLine(toPoint(su),
                             toPoint(glm::vec2(sd.x - dir.x * 8.0f, sd.y - dir.y * 8.0f)));
            painter.drawLine(toPoint(sd),
                             toPoint(glm::vec2(sd.x - dir.x * hl + perp.x * hl * ha,
                                               sd.y - dir.y * hl + perp.y * hl * ha)));
            painter.drawLine(toPoint(sd),
                             toPoint(glm::vec2(sd.x - dir.x * hl - perp.x * hl * ha,
                                               sd.y - dir.y * hl - perp.y * hl * ha)));
            drawLabelPlate(painter,
                           QPoint(static_cast<int>((su.x + sd.x) * 0.5f),
                                  static_cast<int>((su.y + sd.y) * 0.5f) - 12),
                           QStringLiteral("flow"), green);
        }
    }
}

} // namespace

void ViewportWidget::paintEvent(QPaintEvent* event) {
    m_dirty = true;
    QOpenGLWidget::paintEvent(event);

    if (!m_settings) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    drawDomainOverlay(painter, m_settings->backend(), m_settings->getDomainMin(),
                        m_settings->getDomainMax(), m_settings->getDomainFlow(),
                        static_cast<float>(devicePixelRatioF()),
                        m_settings->getShowDomainBox());
    if (m_settings->isLoading()) {
        drawSpinner(painter);
    } else if (!m_settings->getHasMeshLoaded()) {
        drawEmptyState(painter);
    }
}

void ViewportWidget::drawEmptyState(QPainter& painter) {
    const int cx = width() / 2;
    const int cy = height() / 2;

    QPixmap pix = style()->standardPixmap(QStyle::SP_FileIcon);
    QPixmap scaled = pix.scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    painter.drawPixmap(cx - scaled.width() / 2, cy - 40, scaled);

    QColor textColor = palette().color(QPalette::Text);
    if (m_settings) textColor = m_settings->getTextColorQml();
    QFont f = painter.font();
    f.setPixelSize(16);
    painter.setFont(f);
    painter.setPen(textColor);
    QRect textRect(cx - 120, cy, 240, 24);
    painter.drawText(textRect, Qt::AlignCenter, "Drop a file here");

    f.setPixelSize(13);
    painter.setFont(f);
    textRect.translate(0, 28);
    painter.drawText(textRect, Qt::AlignCenter, "or  File > Open Mesh");
}

void ViewportWidget::drawSpinner(QPainter& painter) {
    const int cx = width() / 2;
    const int cy = height() / 2;
    const int radius = 22;

    QPalette pal = palette();
    QColor bg = pal.color(QPalette::Window);
    bg.setAlpha(180);
    painter.setPen(Qt::NoPen);
    painter.setBrush(bg);
    painter.drawEllipse(QPoint(cx, cy), radius + 8, radius + 8);

    QPen pen(pal.color(QPalette::Highlight), 3);
    pen.setCapStyle(Qt::RoundCap);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    const int startAngle = m_spinnerAngle * 16;
    painter.drawArc(cx - radius, cy - radius, radius * 2, radius * 2,
                    startAngle, 270 * 16);

    QColor textColor = pal.color(QPalette::Text);
    if (m_settings) textColor = m_settings->getTextColorQml();
    QFont f = painter.font();
    f.setPixelSize(12);
    painter.setFont(f);
    painter.setPen(textColor);
    QRect textRect(cx - 60, cy + radius + 12, 120, 20);
    painter.drawText(textRect, Qt::AlignCenter, "Parsing mesh...");
}

void ViewportWidget::advanceSpinner() {
    m_spinnerAngle = (m_spinnerAngle + 6) % 360;
    update();
}

void ViewportWidget::updateColorbarHitState() {
    m_colorbarHover = false;
    if (!m_settings || m_draggingColorbar) return;
    ::Renderer* scene = m_settings->backend();
    if (!scene) return;
    m_colorbarBars = scene->colorbarBars();
    const float dpr = static_cast<float>(devicePixelRatioF());
    int hitIdx = scene->colorbarIndexAt(static_cast<int>(m_lastMousePos.x() * dpr),
                                         static_cast<int>(m_lastMousePos.y() * dpr),
                                         m_colorbarBars);
    m_colorbarHover = (hitIdx >= 0);
    setCursor(m_colorbarHover ? Qt::OpenHandCursor : Qt::ArrowCursor);
}

void ViewportWidget::updateGizmoHover(const QPoint& pos) {
    ::Renderer* scene = m_settings ? m_settings->backend() : nullptr;
    int axis = -1;
    if (scene && m_settings->isGizmoVisible()) {
        const float dpr = static_cast<float>(devicePixelRatioF());
        axis = scene->gizmoAxisAt(static_cast<int>(pos.x() * dpr),
                                  static_cast<int>(pos.y() * dpr));
    }
    // Tooltip with axis name.
    if (axis >= 0) {
        static const char* kNames[6] = { "+X", "-X", "+Y", "-Y", "+Z", "-Z" };
        QToolTip::showText(mapToGlobal(pos), QString(kNames[axis]), this);
    } else {
        QToolTip::hideText();
    }
    if (axis == m_gizmoHoverAxis) return;
    m_gizmoHoverAxis = axis;
    if (scene) scene->setGizmoHoverAxis(axis);
    // Cursor priority: triad > colorbar > default. updateColorbarHitState()
    // has already run this event, so only assert PointingHand here and yield
    // to the colorbar's OpenHand when we just left the triad.
    if (axis >= 0) {
        setCursor(Qt::PointingHandCursor);
    } else if (!m_colorbarHover) {
        setCursor(Qt::ArrowCursor);
    }
    m_dirty = true;
    update();
}

void ViewportWidget::leaveEvent(QEvent* event) {
    if (m_gizmoHoverAxis >= 0) {
        m_gizmoHoverAxis = -1;
        if (m_settings) {
            if (::Renderer* scene = m_settings->backend()) scene->setGizmoHoverAxis(-1);
        }
        setCursor(Qt::ArrowCursor);
        QToolTip::hideText();
        m_dirty = true;
        update();
    }
    if (m_planeManipHoverHandle != 0) {
        m_planeManipHoverHandle = 0;
        QToolTip::hideText();
        if (m_settings) {
            if (::Renderer* scene = m_settings->backend()) updatePlaneManipulatorOverlay();
        }
        if (!m_planeManipDragging) setCursor(Qt::ArrowCursor);
        m_dirty = true;
        update();
    }
    QOpenGLWidget::leaveEvent(event);
}

void ViewportWidget::beginColorbarDrag(const QPoint& pos, int barIndex) {
    m_draggingColorbar = true;
    m_dragBarIndex = barIndex;
    m_dragStartPos = pos;
    setCursor(Qt::ClosedHandCursor);
}

void ViewportWidget::updateColorbarDrag(const QPoint& pos) {
    if (!m_settings || m_dragBarIndex < 0) return;
    ::Renderer* scene = m_settings->backend();
    if (!scene) return;

    // Refresh from renderer — it holds the updated position
    m_colorbarBars = scene->colorbarBars();

    const float dpr = static_cast<float>(devicePixelRatioF());
    const int dw = static_cast<int>(width() * dpr);
    const int dh = static_cast<int>(height() * dpr);

    // Get current bar rect
    RectF rect = scene->colorbarBarRect(dpr, dw, dh, m_colorbarBars[m_dragBarIndex]);
    const float contentW = rect.w;
    const float contentH = rect.h;

    const QPoint delta = pos - m_dragStartPos;

    float fracX = qBound(0.0f, (rect.x + delta.x() * dpr) / (dw - contentW), 1.0f);
    float fracY = qBound(0.0f, (rect.y + delta.y() * dpr) / (dh - contentH), 1.0f);

    scene->setColorbarPosition(m_dragBarIndex, fracX, fracY);
    m_dragStartPos = pos;
    m_dirty = true;
    update();
}

void ViewportWidget::endColorbarDrag() {
    if (m_settings) {
        if (::Renderer* scene = m_settings->backend())
            scene->commitColorbarPositions();
    }
    m_draggingColorbar = false;
    m_dragBarIndex = -1;
    setCursor(Qt::ArrowCursor);
}

bool ViewportWidget::event(QEvent* event) {
    if (event->type() == QEvent::Expose || event->type() == QEvent::WindowActivate) {
        m_dirty = true;
        update();
    }
    return QOpenGLWidget::event(event);
}


