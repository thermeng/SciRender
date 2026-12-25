#pragma once

#include "render/foundation/gl_raii.h"
#include <glm/glm.hpp>

#include <cstdint>
#include <span>

struct RenderRenderState;
struct ShaderSources;

class BBoxOverlay {
public:
    void init(const ShaderSources& sources);
    // Host-supplied TTF bytes for the SDF label atlas (empty = stroke fallback).
    void setFontBytes(std::span<const uint8_t> fontBytes);
    // pixelFootprintScale = world units per device pixel at unit depth
    // (2*tan(fovY/2)/deviceH); dpr = device pixel ratio. Together they
    // give gizmo-identical constant screen-size labels (20 logical px).
    void draw(const RenderRenderState& state, const glm::mat4& view, const glm::mat4& proj,
              bool hasMeshes, float pixelFootprintScale = 0.0f, float dpr = 1.0f);
    void shutdown();

private:
    GlProgram m_program;
    GLint m_mvpLoc = -1;
    GLint m_colorLoc = -1;
    GlVao m_vao;
    GlBuffer m_vbo;

    // SDF stroke-text pass (manual atlas, no Qt rasterization).
    GlProgram m_textProgram;
    GLint m_textMvpLoc = -1;
    GLint m_textTexLoc = -1;
    GLint m_textHalfLoc = -1;
    GlVao m_textVao;
    GlBuffer m_textVbo;
    GlTexture m_textTex;
};


