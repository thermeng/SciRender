#pragma once
#include "render/foundation/gl_raii.h"
#include <glm/glm.hpp>
#include <vector>
#include <utility>

struct RenderRenderState;
struct ShaderSources;
struct MeshUBOData;

// Deep module for wireframe. Owns wire Program + thickness, auto-prefers
// cell edges when edgeDrawList present, else triangle edges. Hides GS vs
// glLineWidth fallback and crinkle-clip guard.
class WireframePass {
public:
    void init(const ShaderSources& sources);
    void shutdown();

    // Draw wireframe (cell or triangle) using provided UBO handle and mvp.
    // Caller owns UBO data; this pass binds and updates meshColor_wire flag.
    void draw(const RenderRenderState& state,
              MeshUBOData& ubo,
              GLuint meshUbo,
              const std::vector<std::pair<GLuint,int>>& drawList,
              const std::vector<std::pair<GLuint,int>>& edgeDrawList);

    // Whole-cell crinkle wireframe: uses the volume cell-edge VAO with owner
    // cell ids/bounds and the crinkle GS. Falls back to the generic draw when
    // the program/edges are unavailable.
    void drawCrinkle(const RenderRenderState& state,
                     MeshUBOData& ubo,
                     GLuint meshUbo,
                     const std::vector<std::pair<GLuint,int>>& cellDraw,
                     const std::vector<std::pair<GLuint,int>>& cellEdges,
                     GLuint boundsBuffer);

private:
    GlProgram wireProgram;
    GlProgram wireCrinkleProgram;
    GLint wireViewportLoc = -1;
    GLint wireHalfWidthLoc = -1;
    GLint wireMvpLoc = -1;
    GLint wireColorLoc = -1;
    GLint wireModelLoc = -1;
    GLint wireSliceYLoc = -1;
    GLint wireSliceEnLoc = -1;
    GLint wireInvertLoc = -1;
    GLint wireClipEnabledLoc = -1;
    GLint wireCrinkleMvpLoc = -1;
    GLint wireCrinkleModelLoc = -1;
    GLint wireCrinkleViewportLoc = -1;
    GLint wireCrinkleHalfWidthLoc = -1;
    GLint wireCrinkleColorLoc = -1;
    GLint wireCrinkleClipYLoc = -1;
    GLint wireCrinkleClipEnLoc = -1;
    GLint wireCrinkleInvertLoc = -1;
    GLint wireCrinkleEnabledLoc = -1;
};
