#include "render/passes/MeshPass.h"
#include "render/foundation/renderer.h"
#include "render/foundation/LightingModel.h"
#include "render/foundation/shader_utils.h"
#include "render/passes/MeshGLManager.h"
#include "render/passes/ColormapManager.h"

#include <algorithm>

void MeshPass::init(const ShaderSources& sources) {
    if (sources.meshVert.empty() || sources.meshFrag.empty()) return;

    const std::string fragFull = injectPbrCommon(sources.meshFrag.c_str(), sources.pbrFragCommon);
    shaderProgram.reset(compileProgram(sources.meshVert.c_str(), fragFull.c_str(), "Mesh"));
    if (shaderProgram.has()) {
        meshUboIndex = glGetUniformBlockIndex(shaderProgram, "MeshUBO");
        glUniformBlockBinding(shaderProgram, meshUboIndex, 0);
        lutTextureLoc = glGetUniformLocation(shaderProgram, "uColormapLUT");
        numBandsLoc = glGetUniformLocation(shaderProgram, "uNumBands");
    }

    if (!sources.meshVert.empty() && !sources.surfaceLicFrag.empty()) {
        const std::string licFragFull = injectPbrCommon(sources.surfaceLicFrag.c_str(), sources.pbrFragCommon);
        licShaderProgram.reset(compileProgram(sources.meshVert.c_str(), licFragFull.c_str(), "SurfaceLIC"));
        if (licShaderProgram.has()) {
            licUboIndex = glGetUniformBlockIndex(licShaderProgram, "MeshUBO");
            if (licUboIndex != GL_INVALID_INDEX)
                glUniformBlockBinding(licShaderProgram, licUboIndex, 0);
            licLutTextureLoc = glGetUniformLocation(licShaderProgram, "uColormapLUT");
            licNumBandsLoc = glGetUniformLocation(licShaderProgram, "uNumBands");
            licTexLoc = glGetUniformLocation(licShaderProgram, "uLicTex");
            licOnlyLoc = glGetUniformLocation(licShaderProgram, "uLicOnly");
        }
        if (!sources.meshClipGeo.empty() && licShaderProgram.has()) {
            licClipShaderProgram.reset(compileProgramWithGS(
                sources.meshVert.c_str(), sources.meshClipGeo.c_str(),
                licFragFull.c_str(), "SurfaceLICCrinkleClip"));
            if (licClipShaderProgram.has()) {
                licClipUboIndex = glGetUniformBlockIndex(licClipShaderProgram, "MeshUBO");
                if (licClipUboIndex != GL_INVALID_INDEX)
                    glUniformBlockBinding(licClipShaderProgram, licClipUboIndex, 0);
                licClipLutTextureLoc = glGetUniformLocation(licClipShaderProgram, "uColormapLUT");
                licClipNumBandsLoc = glGetUniformLocation(licClipShaderProgram, "uNumBands");
                licClipTexLoc = glGetUniformLocation(licClipShaderProgram, "uLicTex");
                licClipOnlyLoc = glGetUniformLocation(licClipShaderProgram, "uLicOnly");
            }
        }
    }

    if (!sources.meshClipGeo.empty()) {
        clipShaderProgram.reset(compileProgramWithGS(
            sources.meshVert.c_str(), sources.meshClipGeo.c_str(),
            fragFull.c_str(), "MeshCrinkleClip"));
        if (clipShaderProgram.has()) {
            GLuint clipIdx = glGetUniformBlockIndex(clipShaderProgram, "MeshUBO");
            if (clipIdx != GL_INVALID_INDEX)
                glUniformBlockBinding(clipShaderProgram, clipIdx, 0);
            clipLutTextureLoc = glGetUniformLocation(clipShaderProgram, "uColormapLUT");
            clipNumBandsLoc = glGetUniformLocation(clipShaderProgram, "uNumBands");
        }
    }

    wireframePass.init(sources);
}

MeshPassResult MeshPass::draw(const RenderRenderState& state,
                                const glm::mat4& view,
                                const glm::mat4& proj,
                                const glm::mat4& model,
                                const std::vector<std::pair<GLuint, int>>& drawList,
                                const std::vector<int>& drawVerts,
                                const std::vector<std::pair<GLuint, int>>& edgeDrawList,
                                const MeshGLManager& meshManager,
                                const ColormapManager& colormap,
                                bool deferTransparent) {
    if (!meshManager.hasMeshes() || !shaderProgram.has())
        return {};
    return drawCommon(state, view, proj, model, drawList, drawVerts, edgeDrawList,
                      meshManager, colormap,
                      [&](const RenderRenderState& s, const ColormapManager& c) {
                          activateProgram(s, c);
                      },
                      false, deferTransparent);
}

void MeshPass::activateProgram(const RenderRenderState& state, const ColormapManager& colormap) {
    const bool useCrinkleClip = state.crinkleClipMode && clipShaderProgram.has();
    GlProgram& prog = useCrinkleClip ? clipShaderProgram : shaderProgram;
    glUseProgram(prog);

    if (meshUboIndex != GL_INVALID_INDEX)
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, meshUbo);

    GLint activeLutLoc = useCrinkleClip ? clipLutTextureLoc : lutTextureLoc;
    GLint activeNumBandsLoc = useCrinkleClip ? clipNumBandsLoc : numBandsLoc;
    if (activeNumBandsLoc != -1) {
        // Continuous banding is meaningless for categorical fields; the LUT is
        // already made of solid per-category blocks.
        glUniform1f(activeNumBandsLoc, state.scalarCategorical ? 0.0f
                                                              : static_cast<float>(state.scalarColorBands));
    }
    if (state.meshHasScalars && state.meshUseScalarColor && colormap.scalarTexture() != 0) {
        glBindTextureUnit(0, colormap.scalarTexture());
        glUniform1i(activeLutLoc, 0);
    }
}

MeshUBOData MeshPass::makeUbo(const RenderRenderState& state,
                              const glm::mat4& view,
                              const glm::mat4& proj,
                              const glm::mat4& model,
                              bool volumeClip) {
    if (!meshUbo.has()) {
        glCreateBuffers(1, meshUbo.ptr());
        glNamedBufferData(meshUbo, sizeof(MeshUBOData), nullptr, GL_DYNAMIC_DRAW);
    }

    MeshUBOData ubo{};
    glm::mat4 mvp = proj * view * model;
    ubo.mvp = mvp;
    ubo.model = model;
    ubo.viewPos_ps = glm::vec4(glm::vec3(state.camera.position), state.pointSize);
    ubo.meshColor_wire = glm::vec4(state.meshColor[0], state.meshColor[1], state.meshColor[2], 0.0f);



    // Linear alpha, straight through. Blending already happens in linear light, so
// a perceptual remap double-corrects: it makes the slider lie about what you
// see, and it compounds with layer count, so the meaning of a given slider
// value would silently change with maxPeelLayers. Layer accumulation 1-(1-a)^N
// is inherent to depth peeling, not something to paper over.
const float alpha = std::clamp(state.surfaceOpacity, 0.0f, 1.0f);
ubo.surfaceColor_sop = glm::vec4(state.surfaceColor[0], state.surfaceColor[1], state.surfaceColor[2], alpha);
    ubo.point_clip = glm::vec4(0.0f, state.pointUseScalar ? 1.0f : 0.0f, state.pointOpacity, state.clipEnabled ? 1.0f : 0.0f);

    glm::vec3 kDir, fDir, b1Dir, b2Dir, hDir;
    state.lighting.computeDirections(state.camera.position, state.camera.focalPoint, state.camera.viewUp,
        kDir, fDir, b1Dir, b2Dir, hDir);
    ubo.lightDir = glm::vec4(kDir, 0.0f);
    ubo.lightFill = glm::vec4(fDir, 0.0f);
    ubo.lightBack1 = glm::vec4(b1Dir, 0.0f);
    ubo.lightBack2 = glm::vec4(b2Dir, 0.0f);
    ubo.lightHead = glm::vec4(hDir, 0.0f);

    glm::vec3 tint = LightingModel::warmTint(state.lighting.lightWarm);
    ubo.keyColor = glm::vec4(tint, 0.0f);
    ubo.fillColor = glm::vec4(tint * glm::vec3(0.90f, 0.92f, 1.00f), 0.0f);
    ubo.backColor = glm::vec4(tint * glm::vec3(0.95f, 0.95f, 0.98f), 0.0f);
    ubo.headColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
    const float scalarLo = state.scalarCategorical ? state.scalarMin : state.colorMapMin();
    const float scalarHi = state.scalarCategorical ? state.scalarMax : state.colorMapMax();
    ubo.scalars = glm::vec4(scalarLo, scalarHi, (state.meshHasScalars && state.meshUseScalarColor) ? 1.0f : 0.0f, 0.0f);
    ubo.clipY = glm::vec4(state.clipHeightX, state.clipHeightY, state.clipHeightZ, 0.0f);
    ubo.clipEn = glm::vec4(state.clipEnabledX ? 1.0f : 0.0f, state.clipEnabledY ? 1.0f : 0.0f, state.clipEnabledZ ? 1.0f : 0.0f, 0.0f);
    ubo.invert = glm::vec4(state.invertX ? 1.0f : 0.0f, state.invertY ? 1.0f : 0.0f, state.invertZ ? 1.0f : 0.0f, 0.0f);
    ubo.filter = glm::vec4(state.filterMin, state.filterMax, state.filterEnabled ? 1.0f : 0.0f, 0.0f);
    float keyI = state.lighting.lightKitEnabled ? state.lighting.lightKeyIntensity : 0.0f;
    float kf = std::max(state.lighting.lightKF, 0.001f);
    float kh = std::max(state.lighting.lightKH, 0.001f);
    float kb = std::max(state.lighting.lightKB, 0.001f);
    ubo.intensities = glm::vec4(keyI, state.lighting.lightKitEnabled ? keyI / kf : 0.0f, state.lighting.lightKitEnabled ? keyI / kb : 0.0f, state.lighting.lightKitEnabled ? keyI / kh : 0.0f);
    ubo.material = glm::vec4(state.lighting.matAmbient, state.lighting.matDiffuse, state.lighting.matSpecular, 0.0f);
    ubo.pbr = glm::vec4(state.lighting.matRoughness, state.lighting.matMetallic, 0.0f, 0.0f);
    const bool useCrinkleClip = state.crinkleClipMode && clipShaderProgram.has();
    ubo.shadingMode = glm::vec4(state.flatShading ? 1.0f : 0.0f, useCrinkleClip ? 1.0f : 0.0f,
                                volumeClip ? 1.0f : 0.0f, volumeClip ? 1.0f : 0.0f);
    glNamedBufferSubData(meshUbo, 0, sizeof(MeshUBOData), &ubo);
    return ubo;
}

void MeshPass::drawOverlaysAfterTransparent(const RenderRenderState& state,
                                            const glm::mat4& view,
                                            const glm::mat4& proj,
                                            const glm::mat4& model,
                                            const std::vector<std::pair<GLuint, int>>& drawList,
                                            const std::vector<int>& drawVerts,
                                            const std::vector<std::pair<GLuint, int>>& edgeDrawList,
                                            const MeshGLManager& meshManager,
                                            const ColormapManager& colormap) {
    if (!shaderProgram.has() || drawList.empty()) return;
    activateProgram(state, colormap);
    MeshUBOData ubo = makeUbo(state, view, proj, model);
    drawOverlays(state, ubo, drawList, drawVerts, edgeDrawList, drawList, false, 0, meshManager);
    glUseProgram(0);
}


void MeshPass::drawOpaque(const RenderRenderState& state,
                           const std::vector<std::pair<GLuint, int>>& drawList) {
    for (size_t di = 0; di < drawList.size(); ++di) {
        glBindVertexArray(drawList[di].first);
        const bool cull = state.cullMode != 0;
        if (cull) { glEnable(GL_CULL_FACE); glCullFace(state.cullMode == 2 ? GL_FRONT : GL_BACK); }
        else glDisable(GL_CULL_FACE);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(1.0f, 1.0f);
        glDrawElements(GL_TRIANGLES, drawList[di].second, GL_UNSIGNED_INT, 0);
        glDisable(GL_POLYGON_OFFSET_FILL);
        if (cull) glDisable(GL_CULL_FACE);
    }
    glBindVertexArray(0);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

void MeshPass::activateLicProgram(const RenderRenderState& state, const ColormapManager& colormap, GLuint licTex) {
    const bool useCrinkleClip = state.crinkleClipMode && licClipShaderProgram.has();
    GlProgram& prog = useCrinkleClip ? licClipShaderProgram : licShaderProgram;
    glUseProgram(prog);
    GLuint activeUboIndex = useCrinkleClip ? licClipUboIndex : licUboIndex;
    if (activeUboIndex != GL_INVALID_INDEX)
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, meshUbo);
    GLint numBandsLocActive = useCrinkleClip ? licClipNumBandsLoc : licNumBandsLoc;
    GLint lutLocActive = useCrinkleClip ? licClipLutTextureLoc : licLutTextureLoc;
    GLint licTexLocActive = useCrinkleClip ? licClipTexLoc : licTexLoc;
    GLint onlyLocActive = useCrinkleClip ? licClipOnlyLoc : licOnlyLoc;
    if (numBandsLocActive != -1) glUniform1f(numBandsLocActive, static_cast<float>(state.scalarColorBands));
    if (licTexLocActive != -1) {
        glBindTextureUnit(4, licTex);
        glUniform1i(licTexLocActive, 4);
    }
    if (onlyLocActive != -1) glUniform1i(onlyLocActive, state.licOnly ? 1 : 0);
    GLuint lutTex = colormap.scalarTexture() ? colormap.scalarTexture() : colormap.vectorTexture();
    if (lutLocActive != -1) {
        if (lutTex != 0) glBindTextureUnit(1, lutTex);
        glUniform1i(lutLocActive, 1);
    }
}

MeshPassResult MeshPass::drawLic(const RenderRenderState& state,
                        const glm::mat4& view,
                        const glm::mat4& proj,
                        const glm::mat4& model,
                        const std::vector<std::pair<GLuint, int>>& drawList,
                        const std::vector<int>& drawVerts,
                        const std::vector<std::pair<GLuint, int>>& edgeDrawList,
                        const MeshGLManager& meshManager,
                        const ColormapManager& colormap,
                        GLuint licTex) {
    if (!meshManager.hasMeshes() || !licShaderProgram.has() || licTex == 0)
        return {};
    return drawCommon(state, view, proj, model, drawList, drawVerts, edgeDrawList,
                      meshManager, colormap,
                      [&](const RenderRenderState& s, const ColormapManager& c) { activateLicProgram(s, c, licTex); },
                      false, true);
}

template <typename Activator>
MeshPassResult MeshPass::drawCommon(const RenderRenderState& state,
                                    const glm::mat4& view,
                                    const glm::mat4& proj,
                                    const glm::mat4& model,
                                    const std::vector<std::pair<GLuint, int>>& drawList,
                                    const std::vector<int>& drawVerts,
                                    const std::vector<std::pair<GLuint, int>>& edgeDrawList,
                                    const MeshGLManager& meshManager,
                                    const ColormapManager& colormap,
                                    Activator activate,
                                    bool licTransparent,
                                    bool deferTransparent) {
    MeshPassResult result;
    const bool useComputeCrinkle = state.clipEnabled && state.crinkleClipMode
        && state.showSurface && state.surfaceOpacity >= 1.0f && !state.showLic
        && meshManager.canClipCull();
    if (useComputeCrinkle) {
        RenderRenderState basicState = state;
        basicState.crinkleClipMode = false; // compute already culled the faces
        activate(basicState, colormap);
    } else {
        activate(state, colormap);
    }
    // Volume meshes: while clipping, draw every cell face (not just the skin)
    // so the cut goes through the interior, and let the clip shader keep whole
    // cells in crinkle mode. Falls back to the skin when there is no volume
    // face set.
    std::vector<std::pair<GLuint, int>> volumeDraw, volumeEdges;
    GLuint volumeBounds = 0;
    if (state.clipEnabled) meshManager.snapshotVolumeDrawList(volumeDraw, volumeEdges, volumeBounds);
    const bool volumeClip = state.clipEnabled && !volumeDraw.empty();
    const std::vector<std::pair<GLuint, int>>& cellDraw = volumeClip ? volumeDraw : drawList;
    const std::vector<std::pair<GLuint, int>>& cellEdges = volumeClip ? volumeEdges : edgeDrawList;
    MeshUBOData ubo = makeUbo(state, view, proj, model, volumeClip);
    if (volumeClip && volumeBounds != 0)
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, volumeBounds);
    // The whole-cell flag applies to the cell draw only; the overlays below
    // draw the skin, which has no cell ids.
    auto dropVolumeFlag = [&]() {
        if (!volumeClip) return;
        ubo.shadingMode.z = 0.0f;
        ubo.shadingMode.w = 0.0f;
        glNamedBufferSubData(meshUbo, GLintptr(offsetof(MeshUBOData, shadingMode)),
                             sizeof(glm::vec4), &ubo.shadingMode);
    };

    if (state.showSurface) {
        const bool opaque = state.surfaceOpacity >= 1.0f;
        // Nothing to show when the surface is fully transparent - skip the
        // whole draw rather than rasterizing every peel layer of an invisible
        // mesh. The remap below never maps a positive opacity to 0, so this
        // test is exact.
        const bool fullyTransparent = state.surfaceOpacity <= 0.0f;
        if (fullyTransparent) {
            dropVolumeFlag();
            drawOverlays(state, ubo, drawList, drawVerts, cellEdges, cellDraw, volumeClip, volumeBounds, meshManager);
        } else if (opaque) {
            bool drewCrinkle = false;
            if (volumeClip && useComputeCrinkle) {
                const glm::vec4 clipY(state.clipHeightX, state.clipHeightY, state.clipHeightZ, 0.0f);
                const glm::vec4 clipEn(state.clipEnabledX ? 1.0f : 0.0f,
                                       state.clipEnabledY ? 1.0f : 0.0f,
                                       state.clipEnabledZ ? 1.0f : 0.0f, 0.0f);
                const glm::vec4 invert(state.invertX ? 1.0f : 0.0f,
                                       state.invertY ? 1.0f : 0.0f,
                                       state.invertZ ? 1.0f : 0.0f, 0.0f);
                drewCrinkle = meshManager.drawCrinkleVolume(clipY, clipEn, invert);
            }
            if (!drewCrinkle) drawOpaque(state, cellDraw);
            dropVolumeFlag();
            drawOverlays(state, ubo, drawList, drawVerts, cellEdges, cellDraw, volumeClip, volumeBounds, meshManager);
        } else if (licTransparent || !deferTransparent || !m_oitAvailable) {
            // Single-pass translucent blending. Guaranteed to draw; no
            // dependency on depth-peel shader programs. Order-dependent for
            // multiple overlapping translucent layers, but correct for a
            // single section plane. Must not write depth or later fragments
            // self-occlude.
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            for (size_t di = 0; di < cellDraw.size(); ++di) {
                glBindVertexArray(cellDraw[di].first);
                const bool cull = state.cullMode != 0;
                if (cull) { glEnable(GL_CULL_FACE); glCullFace(state.cullMode == 2 ? GL_FRONT : GL_BACK); }
                else glDisable(GL_CULL_FACE);
                glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
                glDrawElements(GL_TRIANGLES, cellDraw[di].second, GL_UNSIGNED_INT, 0);
                if (cull) glDisable(GL_CULL_FACE);
            }
            glBindVertexArray(0);
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
            dropVolumeFlag();
            drawOverlays(state, ubo, drawList, drawVerts, cellEdges, cellDraw, volumeClip, volumeBounds, meshManager);
        } else {
            result.transparentMeshes = drawList;
        }
    } else {
        dropVolumeFlag();
        drawOverlays(state, ubo, drawList, drawVerts, cellEdges, cellDraw, volumeClip, volumeBounds, meshManager);
    }
    glUseProgram(0);
    return result;
}

void MeshPass::drawOverlays(const RenderRenderState& state,
                            MeshUBOData& ubo,
                            const std::vector<std::pair<GLuint, int>>& drawList,
                            const std::vector<int>& drawVerts,
                            const std::vector<std::pair<GLuint, int>>& cellEdges,
                            const std::vector<std::pair<GLuint, int>>& cellDraw,
                            bool volumeClip,
                            GLuint volumeBounds,
                            const MeshGLManager& meshManager) {
    const bool useCrinkleClip = state.crinkleClipMode && clipShaderProgram.has();

    if (volumeClip && state.crinkleClipMode)
        wireframePass.drawCrinkle(state, ubo, meshUbo, cellDraw, cellEdges, volumeBounds);
    else
        wireframePass.draw(state, ubo, meshUbo, cellDraw, cellEdges);


    for (size_t di = 0; di < drawList.size(); ++di) {
        glBindVertexArray(drawList[di].first);

        if (state.showPoints && drawVerts[di] > 0) {

            glUseProgram(useCrinkleClip ? clipShaderProgram : shaderProgram);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, meshUbo);
            GLboolean pointSizeWas = glIsEnabled(GL_PROGRAM_POINT_SIZE);
            glEnable(GL_PROGRAM_POINT_SIZE);

            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);


            constexpr GLintptr kPointClipOff = GLintptr(offsetof(MeshUBOData, point_clip));
            ubo.point_clip.x = 1.0f;
            glNamedBufferSubData(meshUbo, kPointClipOff, sizeof(glm::vec4), &ubo.point_clip);
            glDrawArrays(GL_POINTS, 0, drawVerts[di]);
            ubo.point_clip.x = 0.0f;
            glNamedBufferSubData(meshUbo, kPointClipOff, sizeof(glm::vec4), &ubo.point_clip);
            glDisable(GL_BLEND);

            if (pointSizeWas) glEnable(GL_PROGRAM_POINT_SIZE); else glDisable(GL_PROGRAM_POINT_SIZE);
            if (useCrinkleClip) {
                glUseProgram(clipShaderProgram);
            }
        }
    }
    glBindVertexArray(0);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
}

void MeshPass::shutdown() {
    shaderProgram.reset();
    clipShaderProgram.reset();
    licShaderProgram.reset();
    licClipShaderProgram.reset();
    meshUbo.reset();
    meshUboIndex = GL_INVALID_INDEX;
    licUboIndex = GL_INVALID_INDEX;
    licClipUboIndex = GL_INVALID_INDEX;
    lutTextureLoc = -1;
    clipLutTextureLoc = -1;
    numBandsLoc = -1;
    clipNumBandsLoc = -1;
    licLutTextureLoc = -1;
    licClipLutTextureLoc = -1;
    licNumBandsLoc = -1;
    licClipNumBandsLoc = -1;
    licTexLoc = -1;
    licClipTexLoc = -1;
    licOnlyLoc = -1;
    licClipOnlyLoc = -1;
    wireframePass.shutdown();
}
