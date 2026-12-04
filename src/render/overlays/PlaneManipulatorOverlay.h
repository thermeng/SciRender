#pragma once

#include "render/foundation/gl_raii.h"
#include <glm/glm.hpp>

struct ShaderSources;

// World-space plane section manipulator overlay.
// Draws: slide arrow along normal, two tilt rings around basis u/v axes,
// and a semi-transparent proxy plane quad when visible.
class PlaneManipulatorOverlay {
public:
    void init(const ShaderSources& sources);
    void shutdown();

    // visible: draw anything. origin/normal in world space. handleScale in world units.
    // hoverHandle/activeHandle: PlaneManipHandle int values (0=None,1=Slide,2=TiltU,3=TiltV).
    // viewportHeightPx: device pixels; handle thickness is constant in pixels.
    void draw(bool visible, const glm::vec3& origin, const glm::vec3& normal,
              double handleScale, int hoverHandle, int activeHandle,
              const glm::mat4& view, const glm::mat4& proj, int viewportHeightPx);

private:
    void ensureBuffers();
    // GL_LINES, only for the proxy-quad outline (1 px is enough there).
    void drawLines(const float* verts, int count, const glm::vec4& color,
                   const glm::mat4& mvp, float lineWidth);
    void drawTriangles(const float* verts, int count, const glm::vec4& color,
                       const glm::mat4& mvp);

    GlProgram m_program;
    GLint m_mvpLoc = -1;
    GLint m_colorLoc = -1;
    GlVao m_vao;
    GlBuffer m_vbo;
    bool m_init = false;
};
