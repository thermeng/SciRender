#include "render/foundation/renderer.h"
#include "render/passes/PlotKernel.h"
#include "core/FieldStore.h"
#include "core/FieldStore.h"
#include "render/foundation/shader_utils.h"
#include "render/foundation/NumberFormat.h"
#include "render/foundation/render_config.h"
#include "render/streamlines/StreamlineSet.h"
#include "render/passes/VectorTextureCache.h"
#include "core/Colormaps.h"
#include "core/Camera.h"
#include "core/camera_math.h"
#include "core/mesh_loader.h"
#include "core/plane_manipulator_model.h"
#include <QOpenGLFramebufferObject>

#include <cstring>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <new>
#include <vector>
#include <random>
#include <algorithm>
#include <algorithm>
#include <limits>
#include <QTimer>
#include <QPainter>
#include <QFont>

#include <QOpenGLContext>

Renderer::Renderer()
    : m_state(), m_plotKernel(std::make_unique<PlotKernel>()) {


    m_state.meshColor[0] = 0.0f; m_state.meshColor[1] = 0.0f; m_state.meshColor[2] = 0.0f;
    m_state.bboxColor[0] = 0.4f; m_state.bboxColor[1] = 0.9f; m_state.bboxColor[2] = 0.4f;
    m_state.surfaceColor[0] = 1.0f; m_state.surfaceColor[1] = 1.0f; m_state.surfaceColor[2] = 1.0f;
    m_state.bgColor[0] = 0.12f; m_state.bgColor[1] = 0.12f; m_state.bgColor[2] = 0.12f;
    m_state.worldCenterX = 0.0; m_state.worldCenterY = 0.0; m_state.worldCenterZ = 0.0;
    m_state.worldRadius = 1.0;
    m_lastOrthoRadius = m_state.worldRadius;
}

PlotKernel& Renderer::plotKernel() { return *m_plotKernel; }
const PlotKernel& Renderer::plotKernel() const { return *m_plotKernel; }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wattributes"
Renderer::~Renderer() {
    m_destroying = true;


    m_streamlines.cancelAndJoin();

    if (QOpenGLContext::currentContext()) {
    meshPass.shutdown();
    glyphPass.shutdown();
    particlePass.shutdown();
    m_volume.shutdown();
    m_volumeSliceOverlay.shutdown();
    colormap.shutdown();
        vectorGlyph.shutdown();
        streamlineSet.shutdown();
        gizmo.shutdown();
        m_lightMarkers.shutdown();
        colorbarOverlay.shutdown();
        m_bbox.shutdown();
        m_planeManip.shutdown();
        m_qualityOverlay.shutdown();
        m_lineProbe.shutdown();
        m_probe.shutdown();
        m_streamlines.shutdown();
        m_depthPeel.shutdown();
    }
}
#pragma GCC diagnostic pop

void Renderer::initGLAD() {
    QOpenGLContext* currentContext = QOpenGLContext::currentContext();
    if (!currentContext) {
        qFatal("Fatal: initGLAD called but no active Qt OpenGL context was found on this thread.");
        return;
    }

    if (!gladLoaderLoadGL()) {
        qFatal("Fatal: GLAD failed to load core OpenGL functions.");
    }

    m_clipControlAvailable = GLAD_GL_ARB_clip_control;

    GLint maxSsboBindings = 0;
    glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &maxSsboBindings);
    GLint maxWorkGroupSize[3] = {0, 0, 0};
    glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_SIZE, maxWorkGroupSize);
    GLint maxInvocations = 0;
    glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &maxInvocations);

    if (maxSsboBindings < 12) {
        qWarning() << "[GL CAPABILITY] GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS ="
                   << maxSsboBindings << "(below minimum 12; GPU LOD compute may fail)";
    }
    if (std::getenv("SCIRENDER_DEBUG")) {
        qDebug() << "[GL CAPABILITY] SSBO bindings:" << maxSsboBindings
                 << "| Max workgroup size:" << maxWorkGroupSize[0] << "x" << maxWorkGroupSize[1] << "x" << maxWorkGroupSize[2]
                 << "| Max invocations:" << maxInvocations;

        qDebug() << "[GL DIAGNOSTIC] VERSION:" << (const char*)glGetString(GL_VERSION)
                 << "| RENDERER:" << (const char*)glGetString(GL_RENDERER)
                 << "| GLSL:" << (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION)
                 << "| CLIP_CONTROL:" << m_clipControlAvailable;
    }
}

void Renderer::initShaders(const ShaderSources& sources) {
    if (sources.meshVert.empty() || sources.meshFrag.empty()) {
        qFatal("Shader compilation aborted due to unreadable file streams.");
        return;
    }

    meshPass.init(sources);
    glyphPass.init(sources);
    particlePass.init(sources);
    m_volume.init(sources);
    m_volumeSliceOverlay.init(sources);
    m_surfaceLicPass.init(sources);

    meshManager.setComputeShaderSources(sources.lodComp, sources.lodOutputComp, sources.lodTrisComp);
    if (!sources.plotHistogramComp.empty()) {
        m_plotKernel->setHistogramSource(sources.plotHistogramComp);
        // Lazy init will happen on first dispatch with current context;
        // eagerly init here if we have a context.
        if (QOpenGLContext::currentContext()) m_plotKernel->init(sources.plotHistogramComp);
    }

    m_bbox.init(sources);
    m_planeManip.init(sources);
    m_qualityOverlay.init(sources);
    m_lineProbe.init(sources);
    m_probe.init(sources);
    m_streamlines.init(sources);
    m_depthPeel.init(sources);
    // MeshPass defers sub-opaque surfaces to the peel pass; tell it whether
    // that pass is actually usable so a compile failure degrades to inline
    // alpha blending instead of silently dropping the mesh.
    meshPass.setOitAvailable(m_depthPeel.hasProgram());
}

void Renderer::initGizmo() {
    gizmo.init();
    m_lightMarkers.init();
}

void Renderer::initColorbarOverlay() {
    colorbarOverlay.init();
}

void Renderer::renderTransparent(const glm::mat4& view, const glm::mat4& proj,
                                   GLuint meshUbo,
                                   const std::vector<std::pair<GLuint, int>>& transparentMeshes) {
    (void)view; (void)proj;
    m_depthPeel.renderTransparent(effectiveDeviceW(), effectiveDeviceH(), m_state, meshUbo, colormap, transparentMeshes);
}

void Renderer::uploadMesh(std::shared_ptr<const RenderMesh> renderMesh) {
    if (!renderMesh) return;

    bool vectorChanged = true;
    if (m_dataMesh) {
        if (renderMesh->vectorHash != 0 && m_dataMesh->vectorHash == renderMesh->vectorHash
            && m_dataMesh->pointVectorCount == renderMesh->pointVectorCount
            && m_dataMesh->cellVectorCount == renderMesh->cellVectorCount) {
            vectorChanged = false;
        }
    }
    meshManager.upload(renderMesh);
    m_lastUploadedMesh = renderMesh;
    m_dataMesh = renderMesh;
    if (vectorChanged && !sectionModeActive()) {
        vectorGlyph.rebuild(*renderMesh, m_state.vectorStride, m_state.vectorField, m_state.vectorMagTransform, m_state.vectorPlacement, m_state.computed.get());
    }





    m_volumeCache.invalidateAll();
    m_vectorCache.invalidateAll();
    // New topology: the previous voxel grid describes the old mesh. A grid for
    // this mesh arrives through consumePendingMesh() right after the upload.
    m_derivedVolume.reset();

    if (m_state.showStreamlines) {
        m_streamlines.requestRecompute();
    }
}

void Renderer::setPendingMesh(std::shared_ptr<const RenderMesh> renderMesh) {
    std::lock_guard<std::mutex> lock(meshQueueMutex);
    m_pendingMesh = std::move(renderMesh);
    meshManager.meshChanged = true;
}

void Renderer::setPendingIsosurface(std::shared_ptr<const RenderMesh> isoMesh) {
    std::lock_guard<std::mutex> lock(meshQueueMutex);
    m_pendingIsosurface = std::move(isoMesh);
    isosurfaceDirty = true;
}

void Renderer::setPendingSections(
    const std::vector<std::shared_ptr<const RenderMesh>>& meshes) {
    std::lock_guard<std::mutex> lock(meshQueueMutex);
    m_pendingSections = meshes;
    sectionsDirty = true;
}

void Renderer::setPendingDerivedVolume(std::shared_ptr<const volume::DerivedGrid> grid) {
    std::lock_guard<std::mutex> lock(meshQueueMutex);
    m_pendingDerivedVolume = std::move(grid);
    derivedVolumeDirty = true;
}

void Renderer::consumePendingMesh() {
    std::lock_guard<std::mutex> lock(meshQueueMutex);
    if (m_pendingMesh) {
        uploadMesh(m_pendingMesh);
        m_pendingMesh.reset();
        m_qualityOverlay.markDirty();
        m_streamlines.requestRecompute();
    }
    if (derivedVolumeDirty.exchange(false)) {
        m_derivedVolume = std::move(m_pendingDerivedVolume);
        m_pendingDerivedVolume.reset();
        m_volumeCache.invalidateAll();
    }
    if (m_pendingVectorMesh) {
        // Geometry did NOT change (that is why this branch exists) — only the
        // data did. Never repoint m_lastUploadedMesh here: it must keep
        // describing the buffers the GPU actually holds.
        auto next = std::move(m_pendingVectorMesh);
        m_pendingVectorMesh.reset();
        const bool vectorsChanged = !m_dataMesh
            || next->vectorHash == 0
            || m_dataMesh->vectorHash != next->vectorHash
            || m_dataMesh->pointVectorCount != next->pointVectorCount
            || m_dataMesh->cellVectorCount != next->cellVectorCount;
        m_dataMesh = std::move(next);
        if (vectorsChanged) {
            m_vectorCache.invalidateAll();
            vectorGlyphDirty = true;
        }
    }
    if (isosurfaceDirty.exchange(false)) {
        m_lastIsosurfaceMesh = m_pendingIsosurface;
        meshManager.uploadIsosurface(m_lastIsosurfaceMesh);
        m_pendingIsosurface.reset();
    }
    if (sectionsDirty.exchange(false)) {
        m_sections = m_pendingSections;
        meshManager.uploadSections(m_sections);
        rebuildSectionGlyphMesh();
        vectorGlyphDirty = true;
        m_colorbarModelDirty = true;
    }
}

bool Renderer::sectionModeActive() const {
    return m_dataMesh && plane_section::canExtract(*m_dataMesh)
        && m_state.anySlicePlaneEnabled();
}

void Renderer::rebuildSectionGlyphMesh() {
    m_sectionGlyphMesh.reset();

    std::vector<int> used(m_sections.size(), -1);
    int count = 0;
    for (std::size_t s = 0; s < m_sections.size(); ++s) {
        if (m_sections[s] && !m_sections[s]->indices.empty()) {
            used[s] = static_cast<int>(s);
            ++count;
        }
    }
    if (count == 0) return;
    int first = -1;
    for (std::size_t s = 0; s < m_sections.size(); ++s) if (used[s] >= 0) { first = static_cast<int>(s); break; }
    // One section: alias it — no copy.
    if (count == 1) {
        m_sectionGlyphMesh = m_sections[static_cast<std::size_t>(first)];
        return;
    }

    const RenderMesh& lead = *m_sections[static_cast<std::size_t>(first)];
    auto merged = std::make_shared<RenderMesh>();
    merged->datasetType = "PLANE_SECTION";
    merged->bounds = lead.bounds;
    merged->hasBounds = true;
    merged->scalarName = lead.scalarName;
    merged->vectorName = lead.vectorName;
    merged->cellVectorName = lead.cellVectorName;

    // Runs are the same on every section (one extractor), so the lead's name
    // order defines the merged layout. Each source keeps its own offsets.
    const std::vector<std::string> pointNames = lead.availableVectorNames;
    const std::vector<std::string> cellNames = lead.availableCellVectorNames;
    std::vector<std::size_t> pointBase(pointNames.size(), 0);
    std::vector<std::size_t> cellBase(cellNames.size(), 0);

    // Geometry first: merged vertex order defines vector run order.
    for (std::size_t s = 0; s < m_sections.size(); ++s) {
        if (used[s] < 0) continue;
        const RenderMesh& src = *m_sections[s];
        const std::uint32_t vertexBase = static_cast<std::uint32_t>(merged->vertices.size() / 3);
        merged->vertices.insert(merged->vertices.end(), src.vertices.begin(), src.vertices.end());
        merged->normals.insert(merged->normals.end(), src.normals.begin(), src.normals.end());
        merged->scalars.insert(merged->scalars.end(), src.scalars.begin(), src.scalars.end());
        for (std::uint32_t idx : src.indices) merged->indices.push_back(vertexBase + idx);

        const std::size_t nTris = src.indices.size() / 3;
        merged->cellCenters.insert(merged->cellCenters.end(), src.cellCenters.begin(),
                                   src.cellCenters.begin() + static_cast<std::ptrdiff_t>(std::min(nTris, src.cellCenters.size())));
    }

    // Runs are concatenated run-major across the merged vertex order: [run0 all
    // verts][run1 all verts]..., so offsets stay valid for the whole merged mesh.
    merged->pointVectorCount = merged->vertices.size() / 3;
    for (const auto& name : pointNames) {
        merged->pointVectorOffset[name] = merged->pointVectorsData.size();
        merged->availableVectorNames.push_back(name);
        for (std::size_t s = 0; s < m_sections.size(); ++s) {
            if (used[s] < 0) continue;
            const RenderMesh& src = *m_sections[s];
            const std::size_t nVerts = src.vertices.size() / 3;
            std::size_t cnt = 0;
            const glm::vec3* data = src.vectorFieldData(name, cnt);
            const std::size_t take = (data && cnt >= nVerts) ? nVerts : 0;
            if (take > 0) {
                merged->pointVectorsData.insert(merged->pointVectorsData.end(), data, data + take);
            } else {
                merged->pointVectorsData.insert(merged->pointVectorsData.end(), nVerts, glm::vec3(0.0f));
            }
        }
    }

    merged->cellVectorCount = merged->indices.size() / 3;
    for (const auto& name : cellNames) {
        merged->cellVectorOffset[name] = merged->cellVectorsData.size();
        merged->availableCellVectorNames.push_back(name);
        for (std::size_t s = 0; s < m_sections.size(); ++s) {
            if (used[s] < 0) continue;
            const RenderMesh& src = *m_sections[s];
            const std::size_t nTris = src.indices.size() / 3;
            std::size_t cnt = 0;
            const glm::vec3* data = src.cellVectorFieldData(name, cnt);
            const std::size_t take = (data && cnt >= nTris) ? nTris : 0;
            if (take > 0) {
                merged->cellVectorsData.insert(merged->cellVectorsData.end(), data, data + take);
            } else {
                merged->cellVectorsData.insert(merged->cellVectorsData.end(), nTris, glm::vec3(0.0f));
            }
        }
    }

    merged->sourcePointCount = static_cast<int>(merged->vertices.size() / 3);

    m_sectionGlyphMesh = std::move(merged);
}

void Renderer::markCameraMoving() {
    lodScheduler.setCameraMoving();
}

void Renderer::computeLightDirections(glm::vec3& key, glm::vec3& fill, glm::vec3& back1, glm::vec3& back2, glm::vec3& head) {
    m_state.lighting.computeDirections(m_state.camera.position, m_state.camera.focalPoint, m_state.camera.viewUp,
                               key, fill, back1, back2, head);
}

void Renderer::applyLightingPreset(int preset) {
    m_state.lighting.applyPreset(preset);
}

void Renderer::resetLighting() {
    m_state.lighting.reset();
}

void Renderer::setState(const RenderRenderState& state) {
    bool colormapChanged = m_state.colormapChoice != state.colormapChoice
        || m_state.colormapReversed != state.colormapReversed
        || m_state.vectorColormapChoice != state.vectorColormapChoice
        || m_state.vectorColormapReversed != state.vectorColormapReversed
        || m_state.streamlineColormapChoice != state.streamlineColormapChoice
        || m_state.streamlineColormapReversed != state.streamlineColormapReversed
        || m_state.volumeColormapChoice != state.volumeColormapChoice
        || m_state.volumeColormapReversed != state.volumeColormapReversed
        || m_state.volumeSliceColormapChoice != state.volumeSliceColormapChoice
        || m_state.volumeSliceColormapReversed != state.volumeSliceColormapReversed;
    bool scalarRangeChanged = m_state.dataScalarMin != state.dataScalarMin
        || m_state.dataScalarMax != state.dataScalarMax
        || m_state.sliceScalarMin != state.sliceScalarMin
        || m_state.sliceScalarMax != state.sliceScalarMax
        || m_state.activeScalarName != state.activeScalarName
        || m_state.colorbarTicks != state.colorbarTicks
        || m_state.colorRangeOverrideEnabled != state.colorRangeOverrideEnabled
        || m_state.colorRangeLo != state.colorRangeLo
        || m_state.colorRangeHi != state.colorRangeHi
        || m_state.volumeColorRangeOverrideEnabled != state.volumeColorRangeOverrideEnabled
        || m_state.volumeColorRangeLo != state.volumeColorRangeLo
        || m_state.volumeColorRangeHi != state.volumeColorRangeHi
        || m_state.sliceColorRangeOverrideEnabled != state.sliceColorRangeOverrideEnabled
        || m_state.sliceColorRangeLo != state.sliceColorRangeLo
        || m_state.sliceColorRangeHi != state.sliceColorRangeHi
    || m_state.glyphMagRangeOverrideEnabled != state.glyphMagRangeOverrideEnabled
    || m_state.glyphMagRangeLo != state.glyphMagRangeLo
    || m_state.glyphMagRangeHi != state.glyphMagRangeHi
    || m_state.glyphCompRangeOverrideEnabled[0] != state.glyphCompRangeOverrideEnabled[0]
    || m_state.glyphCompRangeOverrideEnabled[1] != state.glyphCompRangeOverrideEnabled[1]
    || m_state.glyphCompRangeOverrideEnabled[2] != state.glyphCompRangeOverrideEnabled[2]
    || m_state.glyphCompRangeLo[0] != state.glyphCompRangeLo[0]
    || m_state.glyphCompRangeHi[0] != state.glyphCompRangeHi[0]
    || m_state.glyphCompRangeLo[1] != state.glyphCompRangeLo[1]
    || m_state.glyphCompRangeHi[1] != state.glyphCompRangeHi[1]
    || m_state.glyphCompRangeLo[2] != state.glyphCompRangeLo[2]
    || m_state.glyphCompRangeHi[2] != state.glyphCompRangeHi[2]
        || m_state.streamlineMagRangeOverrideEnabled != state.streamlineMagRangeOverrideEnabled
        || m_state.streamlineMagRangeLo != state.streamlineMagRangeLo
        || m_state.streamlineMagRangeHi != state.streamlineMagRangeHi
        || m_state.streamlineColorMode != state.streamlineColorMode
        || m_state.streamlineCompRangeOverrideEnabled[0] != state.streamlineCompRangeOverrideEnabled[0]
        || m_state.streamlineCompRangeOverrideEnabled[1] != state.streamlineCompRangeOverrideEnabled[1]
        || m_state.streamlineCompRangeOverrideEnabled[2] != state.streamlineCompRangeOverrideEnabled[2]
        || m_state.streamlineCompRangeLo[0] != state.streamlineCompRangeLo[0]
        || m_state.streamlineCompRangeHi[0] != state.streamlineCompRangeHi[0]
        || m_state.streamlineCompRangeLo[1] != state.streamlineCompRangeLo[1]
        || m_state.streamlineCompRangeHi[1] != state.streamlineCompRangeHi[1]
        || m_state.streamlineCompRangeLo[2] != state.streamlineCompRangeLo[2]
        || m_state.streamlineCompRangeHi[2] != state.streamlineCompRangeHi[2];
    bool colorbarStyleChanged = m_state.colorbarFontFamily != state.colorbarFontFamily
        || m_state.colorbarFontBold != state.colorbarFontBold
        || m_state.colorbarFontItalic != state.colorbarFontItalic
        || m_state.colorbarFontScale != state.colorbarFontScale
        || m_state.colorbarTickFontScale != state.colorbarTickFontScale
        || m_state.colorbarLengthScale != state.colorbarLengthScale
        || m_state.colorbarThicknessScale != state.colorbarThicknessScale
        || m_state.colorbarPanelEnabled != state.colorbarPanelEnabled
        || m_state.colorbarPanelOpacity != state.colorbarPanelOpacity
        || m_state.colorbarShowAnnotation != state.colorbarShowAnnotation;
    // The set of colorbars shown is derived from these visibility/availability
    // and band-count fields, not just colormap/range. Without this the model
    // goes stale until an unrelated event (e.g. enabling a slice) marks it dirty.
    bool colorbarBarsChanged =
        m_state.hasMeshLoaded != state.hasMeshLoaded
        || m_state.meshHasScalars != state.meshHasScalars
        || m_state.meshHasVectors != state.meshHasVectors
        || m_state.meshHasCellVectors != state.meshHasCellVectors
        || m_state.meshUseScalarColor != state.meshUseScalarColor
        || m_state.scalarCategorical != state.scalarCategorical
        || m_state.scalarCategoryCount != state.scalarCategoryCount
        || m_state.scalarCategoryLabels != state.scalarCategoryLabels
        || m_state.showScalarColorbar != state.showScalarColorbar
        || m_state.showIsosurface != state.showIsosurface
        || m_state.showVectors != state.showVectors
        || m_state.vectorColorMode != state.vectorColorMode
        || m_state.vectorPlacement != state.vectorPlacement
        || m_state.vectorMagTransform != state.vectorMagTransform
        || m_state.vectorField != state.vectorField
        || m_state.showStreamlines != state.showStreamlines
        || m_state.streamlineColorMode != state.streamlineColorMode
        || m_state.streamlineVectorField != state.streamlineVectorField
        || m_state.showVolume != state.showVolume
        || m_state.volumeUseColormap != state.volumeUseColormap
        || m_state.volumeSliceUseColormap != state.volumeSliceUseColormap
        || m_state.slicePlaneEnabled[0] != state.slicePlaneEnabled[0]
        || m_state.slicePlaneEnabled[1] != state.slicePlaneEnabled[1]
        || m_state.slicePlaneEnabled[2] != state.slicePlaneEnabled[2]
        || m_state.slicePlaneShowColorbar[0] != state.slicePlaneShowColorbar[0]
        || m_state.slicePlaneShowColorbar[1] != state.slicePlaneShowColorbar[1]
        || m_state.slicePlaneShowColorbar[2] != state.slicePlaneShowColorbar[2]
        || m_state.sliceScalarName[0] != state.sliceScalarName[0]
        || m_state.sliceScalarName[1] != state.sliceScalarName[1]
        || m_state.sliceScalarName[2] != state.sliceScalarName[2]
        || m_state.slicePlanes != state.slicePlanes
        || m_state.scalarColorBands != state.scalarColorBands
        || m_state.vectorColorBands != state.vectorColorBands
        || m_state.streamlineColorBands != state.streamlineColorBands
        || m_state.volumeColorBands != state.volumeColorBands
        || m_state.volumeSliceColorBands != state.volumeSliceColorBands
        || m_state.showPlaneSections != state.showPlaneSections;
    if (colormapChanged || scalarRangeChanged || colorbarStyleChanged || colorbarBarsChanged) {
        markColorbarDirty();
    }
    // A new computed-fields snapshot invalidates everything derived from
    // field arrays: 3D textures, glyph instances, streamline paths.
    if (m_state.computed != state.computed) {
        m_volumeCache.invalidateAll();
        m_vectorCache.invalidateAll();
        vectorGlyphDirty = true;
        m_streamlines.streamlineDirty = true;
    }
    m_state = state;


    m_lastOrthoRadius = m_state.worldRadius;
}

void Renderer::resetCamera() {
    Camera& camera = m_state.camera;
    camera.focalPoint = glm::dvec3(m_state.worldCenterX, m_state.worldCenterY, m_state.worldCenterZ);

    const double dx = m_state.worldMaxX - m_state.worldMinX;
    const double dy = m_state.worldMaxY - m_state.worldMinY;
    const double dz = m_state.worldMaxZ - m_state.worldMinZ;
    const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double fitRadius = diag * 0.5;

    const double aspect = (height > 0) ? (static_cast<double>(width) / static_cast<double>(height)) : 1.0;
    const double fov = glm::radians(45.0);
    const double vFov = fov;
    const double hFov = 2.0 * std::atan(std::tan(fov * 0.5) * aspect);
    const double effFov = std::min(vFov, hFov);
    double dist = fitRadius / std::tan(effFov * 0.5);
    dist *= RenderConfig::defaults().cameraFitMultiplier;

    camera.distance = dist;


    m_orthoRefDist = camera.distance;
    if (camera.distance < 1.0) camera.distance = 1.0;
    camera.maxDistance = std::max(1000.0, camera.distance * 50.0);
    nearPlane = std::max(0.01, camera.distance * 0.001);
    farPlane  = std::max(100.0, camera.distance * 20.0);
    camera.position = camera.focalPoint + glm::dvec3(0.0, 0.0, camera.distance);
    camera.viewUp = glm::dvec3(0.0, 1.0, 0.0);
    camera.orthogonalizeViewUp();
}

void Renderer::snapToOrthoView(int axis) {
    m_state.camera.snapToOrthoView(axis);
}

void Renderer::snapToAxisView(int axis, bool flip) {
    int preset = flip ? (axis * 2 + 1) : (axis * 2);
    m_state.camera.snapToOrthoView(preset);
}

void Renderer::resizeViewport(int w, int h) {
    width = w;
    height = h;
}

void Renderer::clearGpuMeshes() {

    m_streamlines.cancelAndJoin();

    meshManager.clear();
    meshManager.cleanupLodCompute();
    m_plotKernel->shutdown();
    vectorGlyph.shutdown();
    streamlineSet.shutdown();
    m_lastUploadedMesh.reset();
    m_dataMesh.reset();
    m_pendingMesh.reset();
    m_pendingVectorMesh.reset();
    m_lastIsosurfaceMesh.reset();
    m_pendingIsosurface.reset();
    isosurfaceDirty.store(false);

    m_pendingVolumeMesh.reset();
    volumeDirty.store(false);
    m_derivedVolume.reset();
    m_pendingDerivedVolume.reset();
    derivedVolumeDirty.store(false);
    m_pendingScalarSrc.reset();
    scalarDirty.store(false);
    m_lastLicError.clear();
    m_loggedLicError.clear();

    // Free 3D texture caches (VRAM + PBO) — otherwise they survive Clear and
    // accumulate per-field entries across Load/Clear cycles.
    m_volumeCache.invalidateAll();
    m_vectorCache.invalidateAll();

    lodScheduler.reset();
    lodSettleDirty.store(false);

    m_state.hasMeshLoaded = false;
    m_qualityOverlay.markDirty();
    m_qualityOverlay.shutdown();
}

void Renderer::preserveMeshesAcrossContextLoss() {
    const std::shared_ptr<const RenderMesh> mesh =
        m_dataMesh ? m_dataMesh : m_lastUploadedMesh;
    const std::shared_ptr<const volume::DerivedGrid> grid =
        m_derivedVolume ? m_derivedVolume : m_pendingDerivedVolume;
    const bool hadMesh = m_state.hasMeshLoaded;

    clearGpuMeshes();

    // CPU payloads survive; the pending handoffs make the new context upload
    // the mesh and rebuild the volume/slice textures on its first frame.
    m_dataMesh = mesh;
    if (mesh) {
        std::lock_guard<std::mutex> lock(meshQueueMutex);
        m_pendingMesh = mesh;
    }
    if (grid) {
        std::lock_guard<std::mutex> lock(meshQueueMutex);
        m_pendingDerivedVolume = grid;
        derivedVolumeDirty = true;
    }
    m_state.hasMeshLoaded = hadMesh;
    m_qualityOverlay.markDirty();
}

void Renderer::reinitForNewContext() {




    const bool haveCtx = QOpenGLContext::currentContext() != nullptr;
    if (haveCtx) {
        meshPass.shutdown();
        glyphPass.shutdown();
        particlePass.shutdown();
        m_volume.shutdown();
        m_volumeCache.shutdown();
        m_depthPeel.shutdown();


        m_bbox.shutdown();
        m_planeManip.shutdown();
        m_qualityOverlay.shutdown();
        m_streamlines.shutdown();
        gizmo.shutdown();
        m_lightMarkers.shutdown();
        colorbarOverlay.shutdown();
        colormap.shutdown();
        vectorGlyph.shutdown();
        streamlineSet.shutdown();
        m_volumeSliceOverlay.shutdown();
        m_vectorCache.shutdown();
        m_surfaceLicPass.shutdown();





        meshManager.clear();
        meshManager.cleanupLodCompute();
        m_plotKernel->shutdown();
    }



    m_depthPeel.reinitForNewContext();
    // Programs are lazily rebuilt after a context loss; assume peel is
    // unavailable until the next init() confirms otherwise.
    meshPass.setOitAvailable(false);





    m_lastFrameTime = {};
    m_lastFrameDt = 0.0;
    m_animationTime = 0.0;
    lodScheduler.reset();
    vectorGlyphDirty.store(false);
    scalarDirty.store(false);
    m_pendingScalarSrc.reset();
}

void Renderer::reinitMeshData() {
    // Geometry comes from the mesh the GPU last received; field data from the
    // newest mesh (they differ after a vector-only frame update).
    const std::shared_ptr<const RenderMesh>& dataMesh =
        m_dataMesh ? m_dataMesh : m_lastUploadedMesh;
    if (dataMesh) {
        if (m_lastUploadedMesh) meshManager.upload(m_lastUploadedMesh);
        // Backstop: a mesh reload can arrive mid-animation from any path
        // (not just the gated UI). Detach particles before rebuild()
        // replaces the paths they index into.
        quiesceStreamlineParticles();
        vectorGlyph.rebuild(*dataMesh, m_state.vectorStride,
                            m_state.vectorField, m_state.vectorMagTransform,
                            m_state.vectorPlacement, m_state.computed.get());
        // 0 step = auto full-domain tracing, no user caps.
        streamlineSet.rebuild(*dataMesh, m_state.seed, 0.0f, 0, m_state.streamlineVectorField, m_state.streamlineDirection, m_state.showStreamlineArrows, m_state.streamlineArrowSpacingFrac, m_state.streamlineArrowSize, m_state.streamlineRibbonWidth, m_state.streamlineTaperFactor, m_state.streamlineStyle, 0.0f, m_state.computed.get());
        for (int i = 0; i < 3; ++i) {
            m_state.streamlineCompMin[i] = streamlineSet.compMin[i];
            m_state.streamlineCompMax[i] = streamlineSet.compMax[i];
        }
        streamlineSet.initParticles(m_state.particleCount);
        m_state.streamlineLastSeedCount = streamlineSet.seedCount;
        m_state.streamlineLastPathCount = static_cast<int>(streamlineSet.paths.size());
        m_state.streamlineLastTruncatedCount = std::max(0, m_state.streamlineLastSeedCount - m_state.streamlineLastPathCount);

        if (dataMesh->hasVolumeData() || volume::eligible(*dataMesh)) {
            m_volumeCache.invalidateAll();
        }

        if (m_state.showIsosurface && m_lastIsosurfaceMesh) {
            meshManager.uploadIsosurface(m_lastIsosurfaceMesh);
        }
    }
    colormap.update();
}

bool Renderer::consumeScalarDirty() {
    return scalarDirty.exchange(false);
}

bool Renderer::consumeVolumeDirty() {
    return volumeDirty.exchange(false);
}

void Renderer::uploadVolumeFromScalarDirty(const RenderRenderState& state,
    std::shared_ptr<const std::vector<float>> scalars,
    std::shared_ptr<const RenderMesh> mesh) {
    if (!mesh) return;
    const bool structured = mesh->gridDimX > 0 && mesh->gridDimY > 0 && mesh->gridDimZ > 0;
    if (!structured && !volume::eligible(*mesh)) return;

    m_volumeCache.invalidate(m_state.activeScalarName);
    for (int axis = 0; axis < 3; ++axis) {
        const std::string& field = m_state.sliceScalarName[axis].empty()
            ? m_state.activeScalarName : m_state.sliceScalarName[axis];
        m_volumeCache.invalidate(field);
    }
}

void Renderer::updateScalarsOnGPU(std::shared_ptr<const std::vector<float>> scalars) {
    {
        std::lock_guard<std::mutex> lock(meshQueueMutex);
        m_pendingScalarSrc = scalars;
    }
    meshManager.updateScalars(scalars);
}

void Renderer::drawGizmo(int deviceW, int deviceH) {
    if (!gizmo.isInitialized() && !gizmo.init()) return; // lazy, idempotent
    GLStateGuard guard;
    glDisable(GL_DEPTH_TEST);
    const float dpr = static_cast<float>(devicePixelRatio);
    const int corner = m_state.gizmoCorner;
    const int foot = Gizmo::footprintFor(m_state.gizmoSizeChoice);
gizmo.draw(m_state.camera.getViewMatrix(), dpr, deviceW, deviceH, corner, foot,
                m_gizmoHoverAxis.load(std::memory_order_relaxed),
                m_state.showGizmoNegative);
    if (m_state.lighting.lightKitEnabled && m_state.lighting.showLightMarkers) {
        glm::vec3 kitDirs[5] = {
            LightingModel::kitDirection(m_state.lighting.lightKeyAzimuth,  m_state.lighting.lightKeyElevation),
            LightingModel::kitDirection(m_state.lighting.lightFillAzimuth, m_state.lighting.lightFillElevation),
            LightingModel::kitDirection(m_state.lighting.lightBackAzimuth,  m_state.lighting.lightBackElevation),
            LightingModel::kitDirection(m_state.lighting.lightBackAzimuth + 180.0f, -m_state.lighting.lightBackElevation),
            LightingModel::kitDirection(m_state.lighting.lightHeadAzimuth,  m_state.lighting.lightHeadElevation),
        };
        glm::vec3 tint = LightingModel::warmTint(m_state.lighting.lightWarm);
        glm::vec3 cols[5] = { tint, tint * 0.9f, tint * 0.95f, tint * 0.95f, glm::vec3(1.0f, 1.0f, 1.0f) };
        m_lightMarkers.draw(kitDirs, cols, dpr, deviceW, deviceH, corner, foot);
    }
}

std::string Renderer::vectorGlyphTitle(const RenderRenderState& state, const RenderMesh* mesh) {
    if (!mesh) return state.vectorField;
    auto p = state.vectorPlacement == 1 ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
    if (!state.vectorField.empty()) {
        auto f = FieldStore::resolveVector(*mesh, state.vectorField, p, state.computed.get());
        if (f.data) return state.vectorField;
    }
    return FieldStore::resolveVectorName(*mesh, state.vectorField, p, state.computed.get());
}

namespace {



QString colorbarPosKey(const ColorbarData& d) {
    return QString("colorbarPos/%1").arg(d.subtitle);
}

}
void Renderer::drawColorbarLegends(int deviceW, int deviceH) {
    if (deviceW <= 0 || deviceH <= 0) return;
    const float dpr = static_cast<float>(devicePixelRatio);
    rebuildColorbarModelIfDirty(deviceW, deviceH, dpr);
    colorbarOverlay.drawBars(dpr, deviceW, deviceH, m_colorbarBars);
}

void Renderer::buildColorbarModel() {
    const auto stopsFor = [&](int choice, bool reversed) {
        QVariantList out;
        const int steps = 16;
        for (int i = 0; i <= steps; ++i) {
            float t = static_cast<float>(i) / static_cast<float>(steps);
            float s = reversed ? (1.0f - t) : t;
            glm::vec3 c = Colormaps::evaluate(s, static_cast<ColormapType>(choice));
            QVariantList stop;
            stop << t << c.r << c.g << c.b;
            out.append(QVariant(stop));
        }
        return out;
    };

    m_colorbarBars.clear();
    const int tickCount = m_state.colorbarTicks;
    int colorbarIdx = 0;

    auto defaultSlot = [&](int idx) -> std::pair<float, float> {
        // Stack downward from top-right so fresh bars never overlap / go off-screen.
        const float fx = 1.0f;
        const float fy = std::clamp(0.06f + static_cast<float>(idx) * 0.11f, 0.0f, 1.0f);
        return { fx, fy };
    };

    auto loadBarPosition = [this, &defaultSlot](ColorbarData& d, int idx) {
        const QString key = colorbarPosKey(d);
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        auto it = m_colorbarPosCache.find(key);
        if (it == m_colorbarPosCache.end()) {
            QSettings s;
            float fx = 1.0f, fy = 1.0f;
            bool hadValid = false;

            const QString byField = QString("colorbarPos/%1/%2").arg(d.subtitle, d.title);
            const QString legacy = QString("colorbarPos_%1").arg(d.title);
            auto read = [&](const QString& k) -> bool {
                if (!s.contains(k + "_x")) return false;
                fx = s.value(k + "_x", 1.0f).toFloat();
                fy = s.value(k + "_y", 1.0f).toFloat();
                hadValid = ColorbarOverlay::sanitizeFrac(fx) == fx
                    && ColorbarOverlay::sanitizeFrac(fy) == fy
                    && std::isfinite(fx) && std::isfinite(fy);
                return true;
            };
            if (!read(key) && !read(byField) && !read(legacy)) {
                auto slot = defaultSlot(idx);
                fx = slot.first; fy = slot.second;
            }
            // Sanitize any persisted bad value and migrate it back to QSettings.
            auto slot = defaultSlot(idx);
            fx = ColorbarOverlay::sanitizeFrac(fx, slot.first);
            fy = ColorbarOverlay::sanitizeFrac(fy, slot.second);
            if (!hadValid) {
                s.setValue(key + "_x", fx);
                s.setValue(key + "_y", fy);
            }
            it = m_colorbarPosCache.emplace(key, std::make_pair(fx, fy)).first;
        }
        d.fracX = it->second.first;
        d.fracY = it->second.second;
    };

    auto loadBarOrientation = [this](ColorbarData& d) {
        const QString key = colorbarPosKey(d);
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        auto it = m_colorbarOrientCache.find(key);
        if (it == m_colorbarOrientCache.end()) {
            QSettings s;
            const QString byField = QString("colorbarPos/%1/%2").arg(d.subtitle, d.title);
            int o = s.value(key + "_orient", -1).toInt();
            if (o < 0) o = s.value(byField + "_orient",
                                   static_cast<int>(ColorbarStyle::Horizontal)).toInt();
            it = m_colorbarOrientCache.emplace(
                key, o == ColorbarStyle::Vertical ? ColorbarStyle::Vertical
                                                  : ColorbarStyle::Horizontal).first;
        }
        d.style.orientation = static_cast<ColorbarStyle::Orientation>(it->second);
    };

    auto loadBarVisible = [this](ColorbarData& d) {
        const QString key = colorbarPosKey(d);
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        auto it = m_colorbarVisibleCache.find(key);
        if (it == m_colorbarVisibleCache.end()) {
            QSettings s;
            it = m_colorbarVisibleCache.emplace(key, s.value(key + "_visible", true).toBool()).first;
        }
        d.visible = it->second;
    };

    auto makeTickLabels = [](auto&& valueAt, int count) {
        QStringList labels;
        if (count <= 0) return labels;
        for (int prec = 2;; ++prec) {
            labels.clear();
            for (int i = 0; i < count; ++i)
                labels.append(formatLabel(valueAt(i), prec));
            bool distinct = true;
            for (int i = 1; i < count; ++i) {
                if (labels[i] == labels[i - 1]) { distinct = false; break; }
            }
            if (distinct || prec >= 6) break;
        }
        return labels;
    };

    auto makeBar = [&](const char* subtitle, const QString& title,
                       const QVariantList& stops, auto&& valueAt, int bandCount = 0,
                       const QStringList* labelOverride = nullptr) {
        ColorbarData d;
        d.title = title;
        d.subtitle = subtitle;
        d.stops = stops;
        d.bandCount = bandCount;
        d.tickLabels = labelOverride ? *labelOverride
                                     : makeTickLabels(std::forward<decltype(valueAt)>(valueAt), tickCount);
        const int idx = colorbarIdx++;
        loadBarPosition(d, idx);
        loadBarOrientation(d);
        loadBarVisible(d);
        d.style.fontFamily = m_state.colorbarFontFamily;
        d.style.fontBold = m_state.colorbarFontBold;
        d.style.fontItalic = m_state.colorbarFontItalic;
        d.style.fontScale = m_state.colorbarFontScale;
        d.style.tickFontScale = m_state.colorbarTickFontScale;
        d.style.lengthScale = m_state.colorbarLengthScale;
        d.style.thicknessScale = m_state.colorbarThicknessScale;
        d.style.panelEnabled = m_state.colorbarPanelEnabled;
        d.style.panelOpacity = m_state.colorbarPanelOpacity;
        d.style.showAnnotation = m_state.colorbarShowAnnotation;
        d.textColor = QColor::fromRgbF(m_state.textColor[0], m_state.textColor[1], m_state.textColor[2]);
        m_colorbarBars.push_back(std::move(d));
    };

    if (m_state.hasMeshLoaded && m_state.meshHasScalars &&
        m_state.meshUseScalarColor &&
        m_state.showScalarColorbar &&
        !m_state.showIsosurface) {
        if (m_state.scalarCategorical && m_state.scalarCategoryCount > 0) {
            const auto names = Colormaps::categoricalLegendLabels(m_state.scalarCategoryLabels);
            QStringList labels;
            QVariantList colors;
            for (std::size_t i = 0; i < names.size(); ++i) {
                labels << QString::fromStdString(names[i]);
                const bool summaryRow = names.size() > static_cast<std::size_t>(m_state.scalarCategoryCount)
                                     && i + 1 == names.size();
                if (!summaryRow && i < static_cast<std::size_t>(m_state.scalarCategoryCount)) {
                    const glm::vec3 c = Colormaps::categoricalColor(static_cast<int>(i));
                    colors.append(QColor::fromRgbF(c.r, c.g, c.b));
                } else {
                    colors.append(QColor()); // "+N more" summary gets no swatch
                }
            }
            makeBar("Scalar", QString::fromStdString(m_state.activeScalarName), {},
                    [](int) { return 0.0f; }, 0, &labels);
            ColorbarData& d = m_colorbarBars.back();
            d.categorical = true;
            d.categoryColors = std::move(colors);
        } else {
        const float mapMin = m_state.colorMapMin();
        const float mapMax = m_state.colorMapMax();
        const float range = mapMax - mapMin;
        makeBar("Scalar", QString::fromStdString(m_state.activeScalarName),
                stopsFor(m_state.colormapChoice, m_state.colormapReversed),
                [&](int i) {
                    const float frac = tickCount > 1 ? static_cast<float>(i) / static_cast<float>(tickCount - 1) : 0.0f;
                    return mapMin + range * frac;
                }, m_state.scalarColorBands);
        }
    }

    if (m_state.showVectors && m_state.vectorColorMode > 0 && m_state.hasMeshLoaded &&
        (m_state.vectorPlacement == 0 ? m_state.meshHasVectors : m_state.meshHasCellVectors)) {
        if (m_state.vectorColorMode == 1) {
            auto txMag = [&](float m) -> float {
                if (m_state.vectorMagTransform == 1) return std::sqrt(std::max(m, 0.0f));
                if (m_state.vectorMagTransform == 2) return std::log(1.0f + std::max(m, 0.0f));
                return m;
            };
            auto invTxMag = [&](float t) -> float {
                if (m_state.vectorMagTransform == 1) return t * t;
                if (m_state.vectorMagTransform == 2) return std::exp(t) - 1.0f;
                return t;
            };
            const float tMin = m_state.glyphMagRangeOverrideEnabled
                ? applyVectorMagTransform(m_state.glyphMagRangeLo, m_state.vectorMagTransform)
                : txMag(vectorGlyph.magMin);
            const float tMax = m_state.glyphMagRangeOverrideEnabled
                ? applyVectorMagTransform(m_state.glyphMagRangeHi, m_state.vectorMagTransform)
                : txMag(vectorGlyph.magMax);
            const float tRange = tMax - tMin;
            makeBar("Vector", QString::fromStdString(vectorGlyphTitle(m_state, m_dataMesh.get())),
                    stopsFor(m_state.vectorColormapChoice, m_state.vectorColormapReversed),
                    [&](int i) {
                        const float frac = tickCount > 1 ? static_cast<float>(i) / static_cast<float>(tickCount - 1) : 0.0f;
                        return invTxMag(tMin + tRange * frac);
                    }, m_state.vectorColorBands);
        } else {
            int compIdx = m_state.vectorColorMode - 2;
            const float cMin = m_state.glyphCompRangeOverrideEnabled[compIdx]
                ? m_state.glyphCompRangeLo[compIdx] : vectorGlyph.compMin[compIdx];
            const float cMax = m_state.glyphCompRangeOverrideEnabled[compIdx]
                ? m_state.glyphCompRangeHi[compIdx] : vectorGlyph.compMax[compIdx];
            const float cRange = cMax - cMin;
            const char* labels[3] = { " (X)", " (Y)", " (Z)" };
            QString compTitle = QString::fromStdString(vectorGlyphTitle(m_state, m_dataMesh.get())) + labels[compIdx];
            makeBar("Vector", compTitle,
                    stopsFor(m_state.vectorColormapChoice, m_state.vectorColormapReversed),
                    [&](int i) {
                        const float frac = tickCount > 1 ? static_cast<float>(i) / static_cast<float>(tickCount - 1) : 0.0f;
                        return cMin + cRange * frac;
                    }, m_state.vectorColorBands);
        }
    }

    if (m_state.showStreamlines && m_state.streamlineColorMode > 0 && m_state.meshHasVectors && m_state.hasMeshLoaded) {
        if (m_state.streamlineColorMode == 1) {
            const float sMin = m_state.streamlineMagRangeOverrideEnabled ? m_state.streamlineMagRangeLo : streamlineSet.magMin;
            const float sMax = m_state.streamlineMagRangeOverrideEnabled ? m_state.streamlineMagRangeHi : streamlineSet.magMax;
            const float sRange = sMax - sMin;
            makeBar("Streamline", QString::fromStdString(m_state.streamlineVectorField),
                    stopsFor(m_state.streamlineColormapChoice, m_state.streamlineColormapReversed),
                    [&](int i) {
                        const float frac = tickCount > 1 ? static_cast<float>(i) / static_cast<float>(tickCount - 1) : 0.0f;
                        return sMin + sRange * frac;
                    }, m_state.streamlineColorBands);
        } else {
            int compIdx = m_state.streamlineColorMode - 2;
            const float cMin = m_state.streamlineCompRangeOverrideEnabled[compIdx]
                ? m_state.streamlineCompRangeLo[compIdx] : streamlineSet.compMin[compIdx];
            const float cMax = m_state.streamlineCompRangeOverrideEnabled[compIdx]
                ? m_state.streamlineCompRangeHi[compIdx] : streamlineSet.compMax[compIdx];
            const float cRange = cMax - cMin;
            const char* labels[3] = { " (X)", " (Y)", " (Z)" };
            QString compTitle = QString::fromStdString(m_state.streamlineVectorField) + labels[compIdx];
            makeBar("Streamline", compTitle,
                    stopsFor(m_state.streamlineColormapChoice, m_state.streamlineColormapReversed),
                    [&](int i) {
                        const float frac = tickCount > 1 ? static_cast<float>(i) / static_cast<float>(tickCount - 1) : 0.0f;
                        return cMin + cRange * frac;
                    }, m_state.streamlineColorBands);
        }
    }

    if (m_state.showVolume && m_state.volumeUseColormap && m_state.hasMeshLoaded) {
        const float vMin = m_state.volumeColorRangeOverrideEnabled ? m_state.volumeColorRangeLo : m_state.dataScalarMin;
        const float vMax = m_state.volumeColorRangeOverrideEnabled ? m_state.volumeColorRangeHi : m_state.dataScalarMax;
        const float range = vMax - vMin;
        makeBar("Volume", QString::fromStdString(m_state.activeScalarName),
                stopsFor(m_state.volumeColormapChoice, m_state.volumeColormapReversed),
                [&](int i) {
                    const float frac = tickCount > 1 ? static_cast<float>(i) / static_cast<float>(tickCount - 1) : 0.0f;
                    return vMin + range * frac;
                }, m_state.volumeColorBands);
    }

    const bool sections = sectionModeActive();
    for (std::size_t s = 0; s < m_state.slicePlanes.size(); ++s) {
        const PlaneSection& p = m_state.slicePlanes[s];
        // Master toggle off: no plane-section colorbars show at all.
        if (!m_state.showPlaneSections || !p.enabled || !p.showColorbar) continue;
        // Exact sections use the main scalar colormap; the voxel fallback keeps
        // the slice palette. Both only make sense with a colour-mapped plane.
        if (!sections && !m_state.volumeSliceUseColormap) continue;
        if (!m_state.hasMeshLoaded) continue;
        const char* axisLabel[3] = { "X", "Y", "Z" };
        const float slMin = m_state.sliceColorRangeOverrideEnabled ? m_state.sliceColorRangeLo : m_state.sliceScalarMin[s];
        const float slMax = m_state.sliceColorRangeOverrideEnabled ? m_state.sliceColorRangeHi : m_state.sliceScalarMax[s];
        const float range = slMax - slMin;
        std::string subtitle;
        if (sections) {
            subtitle = (p.preset < 3) ? (std::string("Section ") + axisLabel[p.preset])
                                      : (std::string("Section ") + std::to_string(s + 1));
        } else {
            subtitle = (p.preset < 3) ? (std::string("Slice ") + axisLabel[p.preset])
                                      : (std::string("Slice ") + std::to_string(s + 1));
        }
        const std::string& field = p.field.empty()
            ? m_state.activeScalarName : p.field;
        QString title = QString::fromStdString(field);
        makeBar(subtitle.c_str(), title,
                sections ? stopsFor(m_state.colormapChoice, m_state.colormapReversed)
                         : stopsFor(m_state.volumeSliceColormapChoice, m_state.volumeSliceColormapReversed),
                [&](int i) {
                    const float frac = tickCount > 1 ? static_cast<float>(i) / static_cast<float>(tickCount - 1) : 0.0f;
                    return slMin + range * frac;
                }, sections ? m_state.scalarColorBands : m_state.volumeSliceColorBands);
    }
}

void Renderer::rebuildColorbarModelIfDirty(int deviceW, int deviceH, float dpr) {
    if (deviceW <= 0 || deviceH <= 0) return;
    if (!m_colorbarModelDirty && qFuzzyCompare(m_colorbarLastDpr, dpr)) return;
    buildColorbarModel();
    m_colorbarModelDirty = false;
    m_colorbarLastDpr = dpr;
}
int Renderer::colorbarIndexAt(int px, int py, const std::vector<ColorbarData>& bars) const {
    return colorbarOverlay.barIndexAt(devicePixelRatio, effectiveDeviceW(), effectiveDeviceH(), bars, px, py);
}

int Renderer::gizmoAxisAt(int pxDev, int pyDev) const {
    if (!m_state.showGizmo || !m_state.hasMeshLoaded) return -1;
    return Gizmo::hitTestAxis(m_state.camera.getViewMatrix(),
                              static_cast<float>(devicePixelRatio),
                              effectiveDeviceW(), effectiveDeviceH(),
                              static_cast<float>(pxDev), static_cast<float>(pyDev),
                              m_state.gizmoCorner,
                              Gizmo::footprintFor(m_state.gizmoSizeChoice));
}

int Renderer::planeManipulatorHitTest(int pxDev, int pyDevTopLeft) const {
    if (!m_planeManipVisible) return 0; // PlaneManipHandle::None
    const int w = effectiveDeviceW();
    const int h = effectiveDeviceH();
    if (w <= 0 || h <= 0) return 0;

    double nearP = 0.1, farP = 100.0;
    const glm::mat4 proj = computeProjection(w, h, nearP, farP);
    const glm::dvec3 camPos(m_state.camera.position);
    const glm::dvec3 center(m_state.worldCenterX, m_state.worldCenterY, m_state.worldCenterZ);
    const double distToCenter = glm::length(camPos - center);
    const double handleScale = std::max(static_cast<double>(m_state.worldRadius) * 0.03, distToCenter * 0.12);

    PlaneManipState s;
    s.origin = glm::dvec3(m_planeManipOrigin);
    s.normal = glm::dvec3(m_planeManipNormal);
    s.handleScale = handleScale;
    const auto hit = plane_manipulator::hitTest(s, glm::dmat4(m_state.camera.getViewMatrix()),
                                                glm::dmat4(proj),
                                                glm::dvec4(0.0, 0.0, static_cast<double>(w), static_cast<double>(h)),
                                                static_cast<double>(pxDev),
                                                static_cast<double>(pyDevTopLeft),
                                                plane_manipulator::kPickRadiusPx);
    return static_cast<int>(hit);
}

void Renderer::setPlaneManipulatorState(bool visible, glm::vec3 origin,
                                        glm::vec3 normal, int hoverHandle, int activeHandle) {
    m_planeManipVisible = visible;
    m_planeManipOrigin = origin;
    m_planeManipNormal = normal;
    m_planeManipHover = hoverHandle;
    m_planeManipActive = activeHandle;
}

void Renderer::setColorbarPosition(int index, float fracX, float fracY) {
    if (index >= 0 && index < static_cast<int>(m_colorbarBars.size())) {
        auto& bar = m_colorbarBars[index];
        bar.fracX = ColorbarOverlay::sanitizeFrac(fracX, bar.fracX);
        bar.fracY = ColorbarOverlay::sanitizeFrac(fracY, bar.fracY);
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        m_colorbarPosCache[colorbarPosKey(bar)] = { bar.fracX, bar.fracY };
    }
}

void Renderer::setColorbarOrientation(int index, ColorbarStyle::Orientation orient) {
    if (index >= 0 && index < static_cast<int>(m_colorbarBars.size())) {
        auto& bar = m_colorbarBars[index];
        bar.style.orientation = orient;
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        m_colorbarOrientCache[colorbarPosKey(bar)] = static_cast<int>(orient);
    }
}

void Renderer::setColorbarVisible(int index, bool vis) {
    if (index >= 0 && index < static_cast<int>(m_colorbarBars.size())) {
        auto& bar = m_colorbarBars[index];
        bar.visible = vis;
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        m_colorbarVisibleCache[colorbarPosKey(bar)] = vis;
    }
}

void Renderer::commitColorbarPositions() {
    std::map<QString, std::pair<float, float>> posSnapshot;
    std::map<QString, int> orientSnapshot;
    std::map<QString, bool> visibleSnapshot;
    {
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        posSnapshot = m_colorbarPosCache;
        orientSnapshot = m_colorbarOrientCache;
        visibleSnapshot = m_colorbarVisibleCache;
    }
    QSettings s;
    for (const auto& [key, pos] : posSnapshot) {
        s.setValue(key + "_x", pos.first);
        s.setValue(key + "_y", pos.second);
    }
    for (const auto& [key, orient] : orientSnapshot) {
        s.setValue(key + "_orient", orient);
    }
    for (const auto& [key, vis] : visibleSnapshot) {
        s.setValue(key + "_visible", vis);
    }
}

void Renderer::resetColorbarLayout() {
    {
        std::lock_guard<std::mutex> lock(m_colorbarCacheMutex);
        m_colorbarPosCache.clear();
        m_colorbarOrientCache.clear();
        m_colorbarVisibleCache.clear();
    }
    QSettings s;
    for (const QString& k : s.allKeys()) {
        if (k.startsWith("colorbarPos")) s.remove(k);
    }
    m_colorbarModelDirty = true;
    colorbarOverlay.markDirty();
}

QRectF Renderer::colorbarBarRect(float dpr, int deviceW, int deviceH, const ColorbarData& bar) const {
    return colorbarOverlay.barRectAt(dpr, deviceW, deviceH, bar);
}

void Renderer::updateSliceScalarRange(const VolumeTexture* sliceTextures) {
    const RenderMesh* mesh = m_dataMesh.get();
    const bool structured = mesh && mesh->gridDimX > 0 && mesh->gridDimY > 0 && mesh->gridDimZ > 0;

    // sliceScalarMin/Max are per-section vectors, index-aligned with slicePlanes.
    // Grow (never shrink) storage so the section-indexed writes below stay in bounds.
    if (m_state.sliceScalarMin.size() < m_state.slicePlanes.size()) {
        const std::size_t need = m_state.slicePlanes.size();
        m_state.sliceScalarMin.resize(need, 0.0f);
        m_state.sliceScalarMax.resize(need, 1.0f);
    }

    // PlaneSection.origin is world-space; normalise to a fractional 0..1 position
    // along the section's axis so it mirrors the legacy slicePlanePos[axis] input.
    const auto sectionFraction = [&](const PlaneSection& p, int axis) -> float {
        if (!mesh) return 0.5f;
        const float lo = axis == 0 ? mesh->bounds.minX : axis == 1 ? mesh->bounds.minY : mesh->bounds.minZ;
        const float hi = axis == 0 ? mesh->bounds.maxX : axis == 1 ? mesh->bounds.maxY : mesh->bounds.maxZ;
        const float span = hi - lo;
        return span > 0.0f ? (p.origin[axis] - lo) / span : 0.5f;
    };

    // Derived (unstructured) grids carry the per-slice ranges from the scatter.
    if (sliceTextures && !structured) {
        for (std::size_t s = 0; s < m_state.slicePlanes.size(); ++s) {
            const PlaneSection& p = m_state.slicePlanes[s];
            if (!p.enabled) continue;
            const int axis = p.preset;
            if (axis < 0 || axis > 2) continue; // custom cuts have no axis-aligned scatter range
            const auto& planes = sliceTextures[axis].planes;
            float mn = 0.0f, mx = 1.0f;
            if (planes && planes->range(axis, sectionFraction(p, axis), mn, mx)) {
                if (mx - mn < 1e-6f) mx = mn + 1.0f;
                if (std::fabs(mn - m_state.sliceScalarMin[s]) > 1e-5f || std::fabs(mx - m_state.sliceScalarMax[s]) > 1e-5f) m_colorbarModelDirty = true;
                m_state.sliceScalarMin[s] = mn;
                m_state.sliceScalarMax[s] = mx;
            } else {
                // Empty slice (plane misses the mesh) — keep the map stable.
                if (m_state.sliceScalarMin[s] != 0.0f || m_state.sliceScalarMax[s] != 1.0f) m_colorbarModelDirty = true;
                m_state.sliceScalarMin[s] = 0.0f;
                m_state.sliceScalarMax[s] = 1.0f;
            }
        }
        return;
    }

    if (!mesh || mesh->gridDimX <= 0 || mesh->gridDimY <= 0 || mesh->gridDimZ <= 0) {
        for (std::size_t s = 0; s < m_state.slicePlanes.size(); ++s) {
            m_state.sliceScalarMin[s] = 0.0f;
            m_state.sliceScalarMax[s] = 1.0f;
        }
        return;
    }
    const int dx = mesh->gridDimX, dy = mesh->gridDimY, dz = mesh->gridDimZ;

    for (std::size_t s = 0; s < m_state.slicePlanes.size(); ++s) {
        const PlaneSection& p = m_state.slicePlanes[s];
        if (!p.enabled) continue;
        const int axis = p.preset;
        if (axis < 0 || axis > 2) continue; // custom cuts have no axis-aligned slab
        const std::string& field = p.field.empty()
            ? m_state.activeScalarName : p.field;
        float rngMin, rngMax;
        auto placement = m_state.scalarPlacement == 1 ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
        const std::vector<float>* sv = FieldStore::scalarData(*mesh, field, rngMin, rngMax, placement, m_state.computed.get());
        if (!sv || sv->empty()) {
            m_state.sliceScalarMin[s] = 0.0f;
            m_state.sliceScalarMax[s] = 1.0f;
            continue;
        }
        const int total = static_cast<int>(sv->size());
        const int dim = (axis == 0) ? dx : (axis == 1) ? dy : dz;
        int i0 = static_cast<int>(std::floor(sectionFraction(p, axis) * static_cast<float>(dim - 1)));
        if (i0 < 0) i0 = 0;
        if (i0 >= dim) i0 = dim - 1;
        int i1 = i0 + 1;
        if (i1 >= dim) i1 = dim - 1;

        float mn = std::numeric_limits<float>::max();
        float mx = std::numeric_limits<float>::lowest();
        auto scanPlane = [&](int plane) {
            if (axis == 0) {
                for (int iy = 0; iy < dy; ++iy)
                    for (int iz = 0; iz < dz; ++iz) {
                        int i = plane + iy * dx + iz * dx * dy;
                        if (i < total) { float v = (*sv)[i]; if (v < mn) mn = v; if (v > mx) mx = v; }
                    }
            } else if (axis == 1) {
                for (int ix = 0; ix < dx; ++ix)
                    for (int iz = 0; iz < dz; ++iz) {
                        int i = ix + plane * dx + iz * dx * dy;
                        if (i < total) { float v = (*sv)[i]; if (v < mn) mn = v; if (v > mx) mx = v; }
                    }
            } else {
                for (int ix = 0; ix < dx; ++ix)
                    for (int iy = 0; iy < dy; ++iy) {
                        int i = ix + iy * dx + plane * dx * dy;
                        if (i < total) { float v = (*sv)[i]; if (v < mn) mn = v; if (v > mx) mx = v; }
                    }
            }
        };
        scanPlane(i0);
        if (i1 != i0) scanPlane(i1);
        if (mn > mx) {
            mn = 0.0f;
            mx = 1.0f;
        } else if (mx - mn < 1e-6f) {
            mx = mn + 1.0f;
        }
        if (std::fabs(mn - m_state.sliceScalarMin[s]) > 1e-5f || std::fabs(mx - m_state.sliceScalarMax[s]) > 1e-5f) m_colorbarModelDirty = true;
        m_state.sliceScalarMin[s] = mn;
        m_state.sliceScalarMax[s] = mx;
    }
}

// LIC noise/convolution is owned by SurfaceLicPass.

glm::mat4 Renderer::computeProjection(int deviceW, int deviceH, double& nearP, double& farP) const {
    return computeCameraProjection(m_state.camera,
                                   glm::dvec3(m_state.worldCenterX, m_state.worldCenterY, m_state.worldCenterZ),
                                   m_state.worldRadius, m_state.orthographic, m_orthoRefDist,
                                   deviceW, deviceH, nearP, farP);
}

void Renderer::renderFrame() {

    {
        auto now = std::chrono::steady_clock::now();
        if (m_lastFrameTime.time_since_epoch().count() == 0) m_lastFrameTime = now;
        double dt = std::chrono::duration<double>(now - m_lastFrameTime).count();
        m_lastFrameTime = now;
        m_lastFrameDt = dt;
        m_animationTime += dt;
    }




    if (lodScheduler.tick(m_state, meshManager)) {
        lodSettleDirty = true;
    }



    {
        std::lock_guard<std::mutex> lock(meshQueueMutex);
        if (m_pendingMesh) {
            uploadMesh(m_pendingMesh);
            m_pendingMesh.reset();
    m_qualityOverlay.markDirty();
    m_lineProbe.shutdown();
            m_streamlines.requestRecompute();


        }


        if (isosurfaceDirty.exchange(false)) {
            m_lastIsosurfaceMesh = m_pendingIsosurface;
            meshManager.uploadIsosurface(m_lastIsosurfaceMesh);
            m_pendingIsosurface.reset();
        }
        if (sectionsDirty.exchange(false)) {
            m_sections = m_pendingSections;
            meshManager.uploadSections(m_sections);
            rebuildSectionGlyphMesh();
            vectorGlyphDirty = true;
            m_colorbarModelDirty = true;
        }
    }

    if (vectorGlyphDirty.exchange(false)) {
        // On a section the computed snapshot holds per-volume-grid fields, so
        // pair the cut with its own native runs (null snapshot) instead.
        const bool onSection = sectionModeActive() && m_sectionGlyphMesh;
        if (onSection) {
            vectorGlyph.rebuild(*m_sectionGlyphMesh, m_state.vectorStride, m_state.vectorField,
                                m_state.vectorMagTransform, m_state.vectorPlacement, nullptr);
        } else if (m_dataMesh) {
            vectorGlyph.rebuild(*m_dataMesh, m_state.vectorStride, m_state.vectorField,
                                m_state.vectorMagTransform, m_state.vectorPlacement, m_state.computed.get());
        }
        for (int i = 0; i < 3; ++i) {
            m_state.vectorCompMin[i] = vectorGlyph.compMin[i];
            m_state.vectorCompMax[i] = vectorGlyph.compMax[i];
        }
    }

    if (m_streamlines.streamlineDirty.exchange(false)) {
        m_streamlines.requestRecompute();
    }


    m_streamlines.dispatchCompute(m_state, m_dataMesh, streamlineSet);
    m_streamlines.consumeResult(m_state, streamlineSet);
    m_streamlines.publishComponentRanges(m_state, streamlineSet);

    // GPU histogram kernel — dispatch pending plot work (needs GL context, runs before GL state setup)
    if (QOpenGLContext::currentContext()) {
        m_plotKernel->tryDispatch();
    }

    if (m_streamlines.particleCountDirty.exchange(false)) {
        streamlineSet.initParticles(m_state.particleCount);
        particlePass.resetCount();
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDisable(GL_CULL_FACE);

    if (m_clipControlAvailable) {
        glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
    }

    int deviceW = effectiveDeviceW();
    int deviceH = effectiveDeviceH();
    glViewport(0, 0, deviceW, deviceH);

    glDepthMask(GL_TRUE);
    glDisable(GL_SCISSOR_TEST);


    glEnable(GL_FRAMEBUFFER_SRGB);

    const float clearAlpha = m_state.screenshotTransparent ? 0.0f : 1.0f;
    glClearColor(m_state.bgColor[0], m_state.bgColor[1], m_state.bgColor[2], clearAlpha);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glm::mat4 view = m_state.camera.getViewMatrix();

    double np = 0.1, fp = 100.0;
    glm::mat4 proj = computeProjection(deviceW, deviceH, np, fp);
    nearPlane = np;
    farPlane = fp;
    if (m_state.orthographic && m_orthoRefDist <= 0.0)
        m_orthoRefDist = std::max(m_state.camera.distance, 1e-6);
    m_state.fovY = glm::radians(45.0f);

    glm::mat4 model = glm::mat4(1.0f);
    glm::mat4 mvp = proj * view * model;

    const bool sections = sectionModeActive();

    std::vector<std::pair<GLuint, int>> normalDrawList;
    std::vector<int> normalVerts;
    std::vector<std::pair<GLuint, int>> normalEdges;
    if (meshManager.hasMeshes()) {
        // Decimated LOD averages neighbouring scalars; categorical patch ids
        // must stay exact, so keep the full-resolution mesh while Patch is active.
        const bool useLod = m_state.useLod && !m_state.scalarCategorical;
        meshManager.snapshotDrawList(normalDrawList, useLod, lodScheduler.isCameraMoving(), normalVerts, &normalEdges, &mvp);
    }

    std::vector<std::pair<GLuint, int>> sectionLists;
    std::vector<int> sectionVerts;
    std::vector<std::pair<GLuint, int>> sectionUnion;
    std::vector<int> sectionUnionVerts;
    if (sections) {
        meshManager.snapshotSectionDrawList(sectionLists, sectionVerts, &mvp);
        for (std::size_t s = 0; s < m_state.slicePlanes.size(); ++s) {
            if (!m_state.slicePlanes[s].enabled || s >= sectionLists.size()
                || sectionLists[s].second == 0) continue;
            sectionUnion.push_back(sectionLists[s]);
            sectionUnionVerts.push_back(sectionVerts[s]);
        }
    }

    std::vector<std::pair<GLuint, int>> isoDrawList;
    std::vector<int> isoDrawVerts;
    static const std::vector<std::pair<GLuint, int>> emptyEdges;
    if (m_state.showIsosurface && meshManager.hasIsosurfaceMeshes()) {
        meshManager.snapshotIsosurfaceDrawList(isoDrawList,
                                               m_state.useLod,
                                               lodScheduler.isCameraMoving(),
                                               isoDrawVerts,
                                               &mvp);
    }

    colormap.sync(m_state);

    auto renderLic = [&](const std::vector<std::pair<GLuint, int>>& dl) -> GLuint {
        GLuint licTex = 0;
        m_lastLicError.clear();
        if (m_state.showLic && meshPass.hasLicProgram() && m_dataMesh && m_surfaceLicPass.hasProgram()) {
            if (m_state.vectorField.empty()) {
                m_lastLicError = "LIC disabled: no vector field selected";
            } else if (!m_dataMesh->meshHasVectors() && !m_dataMesh->meshHasCellVectors()) {
                m_lastLicError = "LIC disabled: mesh has no vector data";
            } else {
                const glm::vec3 boxMinF(static_cast<float>(m_dataMesh->bounds.minX),
                                        static_cast<float>(m_dataMesh->bounds.minY),
                                        static_cast<float>(m_dataMesh->bounds.minZ));
                const glm::vec3 boxMaxF(static_cast<float>(m_dataMesh->bounds.maxX),
                                        static_cast<float>(m_dataMesh->bounds.maxY),
                                        static_cast<float>(m_dataMesh->bounds.maxZ));
                GLuint vecTex = m_vectorCache.textureForField(
                    m_state.vectorField, m_dataMesh.get(), boxMinF, boxMaxF, m_state.vectorPlacement, m_state.computed.get());
                if (vecTex == 0) {
                    m_lastLicError = "LIC disabled: vector field '" + m_state.vectorField + "' unavailable for placement " +
                        std::to_string(m_state.vectorPlacement) + " (check cellCenters)";
                } else {
                    SurfaceLicPass::Resources res;
                    res.vectorTex = vecTex;
                    res.boxMin = boxMinF;
                    res.boxMax = boxMaxF;
                    m_vectorCache.getTextureDims(m_state.vectorField, m_state.vectorPlacement, m_dataMesh.get(),
                                                 res.texDimX, res.texDimY, res.texDimZ, m_state.computed.get());
                    res.maxMagnitude = m_vectorCache.getMaxMagnitude(m_state.vectorField, m_state.vectorPlacement, m_dataMesh.get(), m_state.computed.get());
                    res.robustFloor = m_vectorCache.getRobustFloor(m_state.vectorField, m_state.vectorPlacement, m_dataMesh.get(), m_state.computed.get());
                    GLint defaultFbo = 0;
                    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &defaultFbo);
                    licTex = m_surfaceLicPass.render(m_state, dl, meshManager,
                                                     meshPass.uboHandle(), static_cast<GLuint>(defaultFbo),
                                                     deviceW, deviceH, res);
                    if (licTex == 0) m_lastLicError = "LIC disabled: screen-space LIC pass failed";
                }
            }
            if (!m_lastLicError.empty() && m_lastLicError.find("LIC disabled") == 0) {
                if (m_lastLicError != m_loggedLicError) {
                    qWarning() << QString::fromStdString(m_lastLicError);
                    m_loggedLicError = m_lastLicError;
                }
            } else {
                m_loggedLicError.clear();
            }
        }
        return licTex;
    };

    // Original mesh surface: drawn unconditionally (even when a plane section is
    // active), so the user can keep context around the cut. Visibility still
    // follows the Surface/Wireframe/Points toggles.
    if (!normalDrawList.empty() && meshPass.hasProgram()) {
        GLuint licTex = renderLic(normalDrawList);
        if (licTex != 0) {
            meshPass.drawLic(m_state, view, proj, model, normalDrawList, normalVerts, normalEdges, meshManager, colormap, licTex);
        } else {
            auto result = meshPass.draw(m_state, view, proj, model, normalDrawList, normalVerts, normalEdges, meshManager, colormap);
            if (!result.transparentMeshes.empty()) {
                glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
                renderTransparent(view, proj, meshPass.uboHandle(), result.transparentMeshes);
                meshPass.drawOverlaysAfterTransparent(m_state, view, proj, model,
                                                      normalDrawList, normalVerts, normalEdges, meshManager, colormap);
            }
        }
    }

    if (sections && !sectionUnion.empty() && meshPass.hasProgram()) {
        GLuint licTex = renderLic(sectionUnion);
        for (std::size_t s = 0; s < m_state.slicePlanes.size(); ++s) {
            if (!m_state.slicePlanes[s].enabled || s >= sectionLists.size()
                || sectionLists[s].second == 0) continue;
            // Depth test ON so planes are occluded by the surface where the
            // surface is closer; depth mask ON so planes properly occlude
            // each other based on depth. renderLic() may change GL state,
            // so set depth state inside the loop before each draw.
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(GL_LESS);
            glDepthMask(GL_TRUE);
            RenderRenderState st = m_state;
            // Surface toggle controls the mesh surface, not plane sections.
            st.showSurface = true;
            st.surfaceOpacity = m_state.slicePlanes[s].opacity;
            st.scalarMin = m_state.sliceScalarMin[s];
            st.scalarMax = m_state.sliceScalarMax[s];
            // A section is always a continuous scalar view, like the voxel
            // slice it replaces: never categorical, always colormapped.
            st.scalarCategorical = false;
            st.meshUseScalarColor = true;
            st.meshHasScalars = s < m_sections.size() && m_sections[s]
                && !m_sections[s]->scalars.empty();
            if (m_state.sliceColorRangeOverrideEnabled) {
                st.colorRangeOverrideEnabled = true;
                st.colorRangeLo = m_state.sliceColorRangeLo;
                st.colorRangeHi = m_state.sliceColorRangeHi;
            }
            const std::vector<std::pair<GLuint, int>> one{sectionLists[s]};
            const std::vector<int> oneVerts{sectionVerts[s]};
            if (licTex != 0) {
                auto result = meshPass.drawLic(st, view, proj, model, one, oneVerts, emptyEdges,
                                               meshManager, colormap, licTex);
                if (!result.transparentMeshes.empty()) {
                    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
                    renderTransparent(view, proj, meshPass.uboHandle(), result.transparentMeshes);
                    meshPass.drawOverlaysAfterTransparent(st, view, proj, model,
                                                          one, oneVerts, emptyEdges,
                                                          meshManager, colormap);
                }
            } else {
                // A section is one flat layer: single-pass blending is exact
                // there and keeps it independent of depth-peel state.
                auto result = meshPass.draw(st, view, proj, model, one, oneVerts, emptyEdges,
                                            meshManager, colormap, false);
                if (!result.transparentMeshes.empty()) {
                    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
                    renderTransparent(view, proj, meshPass.uboHandle(), result.transparentMeshes);
                    meshPass.drawOverlaysAfterTransparent(st, view, proj, model,
                                                          one, oneVerts, emptyEdges,
                                                          meshManager, colormap);
                }
            }
        }
        // Restore depth mask for subsequent drawing.
        glDepthMask(GL_TRUE);
    }






    if (!isoDrawList.empty() && meshPass.hasProgram()) {
        RenderRenderState isoState = m_state;
        isoState.showSurface = true;
        // Flat user color, never the colormap LUT — even when the base
        // surface has scalar coloring enabled.
        isoState.meshUseScalarColor = false;
        isoState.surfaceColor[0] = m_state.isosurfaceColor[0];
        isoState.surfaceColor[1] = m_state.isosurfaceColor[1];
        isoState.surfaceColor[2] = m_state.isosurfaceColor[2];
        auto isoResult = meshPass.draw(isoState, view, proj, model,
                                       isoDrawList, isoDrawVerts,
                                       emptyEdges,
                                       meshManager, colormap);
        if (!isoResult.transparentMeshes.empty()) {
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            renderTransparent(view, proj, meshPass.uboHandle(), isoResult.transparentMeshes);
            meshPass.drawOverlaysAfterTransparent(isoState, view, proj, model,
                                                  isoDrawList, isoDrawVerts, emptyEdges,
                                                  meshManager, colormap);
        }
    }

    {
        const glm::dvec3 camPos(m_state.camera.position);
        const glm::dvec3 center(m_state.worldCenterX, m_state.worldCenterY, m_state.worldCenterZ);
        const double camDist = glm::length(camPos - center);
        const double handleScale = std::max(static_cast<double>(m_state.worldRadius) * 0.03, camDist * 0.12);
        m_planeManip.draw(m_planeManipVisible, m_planeManipOrigin, m_planeManipNormal,
                          handleScale, m_planeManipHover, m_planeManipActive, view, proj,
                          effectiveDeviceH());
    }
    {
        const float bboxPps = deviceH > 0
            ? std::tan(m_state.fovY * 0.5f) * 2.0f / static_cast<float>(deviceH) : 0.0f;
        m_bbox.draw(m_state, view, proj, meshManager.hasMeshes(), bboxPps,
                    static_cast<float>(devicePixelRatio));
    }
    m_lineProbe.draw(m_state, view, proj);
    m_probe.draw(m_state, view, proj);

    m_qualityOverlay.draw(m_state, glm::value_ptr(view), glm::value_ptr(proj));

    glyphPass.draw(m_state, view, proj, vectorGlyph, colormap);


    {
        glm::vec3 kDir, fDir, b1Dir, b2Dir, hDir;
        computeLightDirections(kDir, fDir, b1Dir, b2Dir, hDir);
        m_streamlines.draw(m_state, streamlineSet, colormap, mvp, m_animationTime, kDir);
    }

    particlePass.draw(m_state, static_cast<float>(m_lastFrameDt), mvp, streamlineSet, colormap);

    float pixelFootprintScale = deviceH > 0 ? std::tan(m_state.fovY * 0.5f) * 2.0f / static_cast<float>(deviceH) : 1.0f;

    glm::vec3 boxMin(0.0f), boxMax(0.0f);
    if (m_dataMesh) {
        boxMin = glm::vec3(m_dataMesh->bounds.minX, m_dataMesh->bounds.minY, m_dataMesh->bounds.minZ);
        boxMax = glm::vec3(m_dataMesh->bounds.maxX, m_dataMesh->bounds.maxY, m_dataMesh->bounds.maxZ);
    }

    VolumeTexture volTex = m_volumeCache.textureFor(m_state.activeScalarName, m_dataMesh,
                                                   m_derivedVolume, boxMin, boxMax,
                                                   m_state.scalarPlacement, m_state.computed.get());
    // Volume and plane sections are independent; honour the user's Volume toggle.
    m_volume.draw(m_state, view, proj, colormap, pixelFootprintScale, volTex.scalar,
                  volTex.occupancy, boxMin, boxMax);

    if (!sections) {
        GLuint sliceTex[3] = {0, 0, 0};
        GLuint sliceOcc[3] = {0, 0, 0};
        VolumeTexture sliceTextures[3];
        for (std::size_t s = 0; s < m_state.slicePlanes.size(); ++s) {
            const PlaneSection& p = m_state.slicePlanes[s];
            if (!p.enabled) continue;
            if (p.preset == 3) continue; // Custom = exact cut, not a voxel quad
            const int axis = p.preset;
            const std::string& field = p.field.empty()
                ? m_state.activeScalarName : p.field;
            sliceTextures[axis] = m_volumeCache.textureFor(field, m_dataMesh, m_derivedVolume,
                                                           boxMin, boxMax, m_state.scalarPlacement,
                                                           m_state.computed.get());
            sliceTex[axis] = sliceTextures[axis].scalar;
            sliceOcc[axis] = sliceTextures[axis].occupancy;
        }
        // Ranges come from the scatter for derived grids, so this must run after
        // the textures are built.
        if (m_state.anySlicePlaneEnabled()) updateSliceScalarRange(sliceTextures);
        m_volumeSliceOverlay.draw(m_state, view, proj, colormap, sliceTex, sliceOcc, boxMin, boxMax, m_dataMesh.get());
    }

    // Gizmo is a scene-orientation aid: only once a mesh is loaded.
    if (m_state.showGizmo && m_state.hasMeshLoaded) drawGizmo(deviceW, deviceH);

    drawColorbarLegends(deviceW, deviceH);

    glBindVertexArray(0);
}

