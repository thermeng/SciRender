#include "render/overlays/PlaneManipulatorOverlay.h"

#include "core/plane_manipulator_math.h"
#include "core/plane_manipulator_model.h"
#include "render/foundation/renderer.h"
#include "render/foundation/shader_utils.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace {
constexpr double kArrowRadius = 0.045;
constexpr int kArrowSegments = 12;
constexpr double kPlaneHalf = 0.85; // proxy quad half-size relative to handleScale

glm::vec4 handleColor(int handle, int hover, int active) {
    // Base colors: Slide=yellow, TiltU=cyan, TiltV=magenta.
    glm::vec3 c;
    if (handle == 1) c = {1.0f, 0.85f, 0.2f};
    else if (handle == 2) c = {0.2f, 0.9f, 0.9f};
    else if (handle == 3) c = {0.95f, 0.35f, 0.9f};
    else c = {1.0f, 1.0f, 1.0f};
    if (handle == active) c = glm::mix(c, glm::vec3(1.0f), 0.45f);
    else if (handle == hover) c = glm::mix(c, glm::vec3(1.0f), 0.25f);
    return {c.r, c.g, c.b, 1.0f};
}
} // namespace

void PlaneManipulatorOverlay::init(const ShaderSources& sources) {
    m_init = false;
    if (sources.bboxVert.empty() || sources.bboxFrag.empty()) return;
    m_program.reset(compileProgram(sources.bboxVert.c_str(), sources.bboxFrag.c_str(), "PlaneManipulator"));
    if (m_program.has()) {
        m_mvpLoc = glGetUniformLocation(m_program, "uMVP");
        m_colorLoc = glGetUniformLocation(m_program, "uColor");
        m_init = true;
    }
}

void PlaneManipulatorOverlay::shutdown() {
    m_program.reset();
    m_vao.reset();
    m_vbo.reset();
    m_init = false;
}

void PlaneManipulatorOverlay::ensureBuffers() {
    // Dynamic buffer, grown on demand per draw call via NamedBufferData/SubData.
    if (!m_vao.has()) {
        float dummy = 0.0f;
        setupVertexBuffer(m_vao, m_vbo, &dummy, sizeof(dummy), 3 * sizeof(float), {{0, 3, 0}}, GL_DYNAMIC_DRAW);
    }
}

void PlaneManipulatorOverlay::drawLines(const float* verts, int count, const glm::vec4& color,
                                        const glm::mat4& mvp, float lineWidth) {
    if (count <= 1) return;
    ensureBuffers();
    glBindVertexArray(m_vao);
    glNamedBufferData(m_vbo, count * 3 * sizeof(float), verts, GL_DYNAMIC_DRAW);
    glLineWidth(lineWidth);
    glUniformMatrix4fv(m_mvpLoc, 1, GL_FALSE, glm::value_ptr(mvp));
    glUniform4fv(m_colorLoc, 1, glm::value_ptr(color));
    glDrawArrays(GL_LINES, 0, count);
    glBindVertexArray(0);
}

void PlaneManipulatorOverlay::drawTriangles(const float* verts, int count, const glm::vec4& color,
                                            const glm::mat4& mvp) {
    if (count <= 2) return;
    ensureBuffers();
    glBindVertexArray(m_vao);
    glNamedBufferData(m_vbo, count * 3 * sizeof(float), verts, GL_DYNAMIC_DRAW);
    glUniformMatrix4fv(m_mvpLoc, 1, GL_FALSE, glm::value_ptr(mvp));
    glUniform4fv(m_colorLoc, 1, glm::value_ptr(color));
    glDrawArrays(GL_TRIANGLES, 0, count);
    glBindVertexArray(0);
}

void PlaneManipulatorOverlay::draw(bool visible, const glm::vec3& origin, const glm::vec3& normal,
                                   double handleScale, int hoverHandle, int activeHandle,
                                   const glm::mat4& view, const glm::mat4& proj,
                                   int viewportHeightPx) {
    if (!visible || !m_init || !m_program.has()) return;
    const glm::dvec3 o(origin);
    const glm::dvec3 n(normal);
    if (!plane_manipulator::validPlaneNormal(n)) return;
    if (!(handleScale > 0.0) || !std::isfinite(handleScale)) return;

    const plane_manipulator::Basis b = plane_manipulator::makeBasis(n);
    const glm::mat4 mvp = proj * view;
    const double hs = handleScale;

    // Screen-constant ribbons: width in device pixels, so no reliance on glLineWidth.
    const glm::dmat4 mvpD = glm::dmat4(proj) * glm::dmat4(view);
    const plane_manipulator::ViewBasis vb = plane_manipulator::makeViewBasis(glm::dmat4(view));
    const double projScaleY = static_cast<double>(proj[1][1]);

    using Seg = std::pair<glm::dvec3, glm::dvec3>;
    auto appendRibbons = [&](std::vector<float>& dst, const std::vector<Seg>& segs, double widthPx) {
        for (const Seg& s : segs) {
            glm::dvec3 q[6];
            if (!plane_manipulator::screenRibbon(mvpD, s.first, s.second, vb, widthPx, projScaleY,
                                                 viewportHeightPx, q))
                continue;
            for (const glm::dvec3& v : q) {
                dst.push_back(static_cast<float>(v.x));
                dst.push_back(static_cast<float>(v.y));
                dst.push_back(static_cast<float>(v.z));
            }
        }
    };
    auto widthForHandle = [&](int handle) {
        if (handle == activeHandle) return plane_manipulator::kHandleActiveWidthPx;
        if (handle == hoverHandle) return plane_manipulator::kHandleHoverWidthPx;
        return plane_manipulator::kHandleWidthPx;
    };

    // Handle geometry, world space (same layout as the hit-test model).
    const std::vector<Seg> slideSegs = {
        {o + b.n * (plane_manipulator::kSlideStart * hs),
         o + b.n * ((plane_manipulator::kSlideStart + plane_manipulator::kSlideLength) * hs)},
    };
    auto makeRing = [&](const glm::dvec3& axisA, const glm::dvec3& axisB) {
        std::vector<Seg> segs;
        segs.reserve(plane_manipulator::kRingSegments);
        const double r = plane_manipulator::kRingRadius * hs;
        for (int i = 0; i < plane_manipulator::kRingSegments; ++i) {
            const double a0 = (2.0 * glm::pi<double>() * i) / plane_manipulator::kRingSegments;
            const double a1 = (2.0 * glm::pi<double>() * (i + 1)) / plane_manipulator::kRingSegments;
            segs.emplace_back(o + (axisA * std::cos(a0) + axisB * std::sin(a0)) * r,
                              o + (axisA * std::cos(a1) + axisB * std::sin(a1)) * r);
        }
        return segs;
    };
    const std::vector<Seg> ringUSegs = makeRing(b.u, b.n); // TiltU: rotation around v
    const std::vector<Seg> ringVSegs = makeRing(b.v, b.n); // TiltV: rotation around u

    // Slide rail: shows the travel direction even before hovering the arrow.
    const double railLen = (plane_manipulator::kSlideStart + plane_manipulator::kSlideLength) * hs;
    const std::vector<Seg> guideSegs = {{o - b.n * railLen, o + b.n * railLen}};

    // Pivot tick: camera-facing cross at the origin (also the tilt pivot).
    std::vector<Seg> pivotSegs;
    {
        const double halfTick = 0.5 * plane_manipulator::kPivotTickPx *
                                plane_manipulator::worldPerPixel(mvpD, o, projScaleY, viewportHeightPx);
        if (halfTick > 0.0) {
            pivotSegs = {{o, o + vb.right * halfTick},
                         {o, o - vb.right * halfTick},
                         {o, o + vb.up * halfTick},
                         {o, o - vb.up * halfTick}};
        }
    }

    const std::pair<const std::vector<Seg>*, int> handles[] = {{&slideSegs, 1}, {&ringUSegs, 2}, {&ringVSegs, 3}};

    GLStateGuard guard;
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glUseProgram(m_program);

    // Proxy plane outline quad (semi-transparent), centered at origin in u/v plane.
    {
        glDepthMask(GL_FALSE);
        const float q = static_cast<float>(kPlaneHalf * hs);
        const glm::vec3 O(origin);
        const glm::vec3 U(static_cast<float>(b.u.x), static_cast<float>(b.u.y), static_cast<float>(b.u.z));
        const glm::vec3 V(static_cast<float>(b.v.x), static_cast<float>(b.v.y), static_cast<float>(b.v.z));
        const glm::vec3 p0 = O - U * q - V * q;
        const glm::vec3 p1 = O + U * q - V * q;
        const glm::vec3 p2 = O + U * q + V * q;
        const glm::vec3 p3 = O - U * q + V * q;
        const float quad[] = {
            p0.x,p0.y,p0.z, p1.x,p1.y,p1.z, p2.x,p2.y,p2.z,
            p0.x,p0.y,p0.z, p2.x,p2.y,p2.z, p3.x,p3.y,p3.z,
        };
        drawTriangles(quad, 6, {0.9f, 0.9f, 0.9f, 0.12f}, mvp);
        const float outline[] = {
            p0.x,p0.y,p0.z, p1.x,p1.y,p1.z,
            p1.x,p1.y,p1.z, p2.x,p2.y,p2.z,
            p2.x,p2.y,p2.z, p3.x,p3.y,p3.z,
            p3.x,p3.y,p3.z, p0.x,p0.y,p0.z,
        };
        drawLines(outline, 8, {0.9f, 0.9f, 0.9f, 0.35f}, mvp, 1.5f);
        glDepthMask(GL_TRUE);
    }

    // Dark outline underlay: keeps the handles readable on light surfaces.
    {
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        std::vector<float> outline;
        for (const auto& h : handles) {
            appendRibbons(outline, *h.first,
                          widthForHandle(h.second) + plane_manipulator::kOutlineWidthPx);
        }
        appendRibbons(outline, guideSegs,
                      plane_manipulator::kAxisGuideWidthPx + plane_manipulator::kOutlineWidthPx * 0.5);
        appendRibbons(outline, pivotSegs,
                      plane_manipulator::kPivotTickPx + plane_manipulator::kOutlineWidthPx * 0.5);
        if (!outline.empty())
            drawTriangles(outline.data(), static_cast<int>(outline.size() / 3), {0, 0, 0, 0.45f}, mvp);

        // Hover/active halo (at most one handle).
        const int litHandle = (activeHandle != 0) ? activeHandle : hoverHandle;
        for (const auto& h : handles) {
            if (h.second != litHandle) continue;
            std::vector<float> halo;
            appendRibbons(halo, *h.first, widthForHandle(h.second) + plane_manipulator::kHaloWidthPx);
            glm::vec4 col = handleColor(h.second, hoverHandle, activeHandle);
            col.a = 0.25f;
            if (!halo.empty())
                drawTriangles(halo.data(), static_cast<int>(halo.size() / 3), col, mvp);
        }
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
    }

    // Fills.
    for (const auto& h : handles) {
        std::vector<float> fill;
        appendRibbons(fill, *h.first, widthForHandle(h.second));
        if (!fill.empty()) {
            drawTriangles(fill.data(), static_cast<int>(fill.size() / 3),
                          handleColor(h.second, hoverHandle, activeHandle), mvp);
        }
    }
    {
        std::vector<float> guide;
        appendRibbons(guide, guideSegs, plane_manipulator::kAxisGuideWidthPx);
        if (!guide.empty())
            drawTriangles(guide.data(), static_cast<int>(guide.size() / 3), {1, 1, 1, 0.35f}, mvp);

        std::vector<float> pivot;
        appendRibbons(pivot, pivotSegs, plane_manipulator::kPivotTickPx);
        if (!pivot.empty())
            drawTriangles(pivot.data(), static_cast<int>(pivot.size() / 3), {1, 1, 1, 0.9f}, mvp);
    }

    // Slide arrowhead: 3D cone, dark silhouette first so it reads on any background.
    {
        const glm::vec4 col = handleColor(1, hoverHandle, activeHandle);
        const glm::dvec3 tip = o + b.n * ((plane_manipulator::kSlideStart + plane_manipulator::kSlideLength) * hs);
        const double arrowLen = 0.18 * hs;
        const double arrowR = kArrowRadius * hs * 3.0;

        auto buildCone = [&](double length, double radius, std::vector<float>& cone) {
            const glm::dvec3 baseC = tip - b.n * length;
            cone.reserve(kArrowSegments * 9);
            for (int i = 0; i < kArrowSegments; ++i) {
                const double a0 = (2.0 * glm::pi<double>() * i) / kArrowSegments;
                const double a1 = (2.0 * glm::pi<double>() * (i + 1)) / kArrowSegments;
                const glm::dvec3 pA = baseC + (b.u * std::cos(a0) + b.v * std::sin(a0)) * radius;
                const glm::dvec3 pB = baseC + (b.u * std::cos(a1) + b.v * std::sin(a1)) * radius;
                cone.push_back(static_cast<float>(tip.x)); cone.push_back(static_cast<float>(tip.y)); cone.push_back(static_cast<float>(tip.z));
                cone.push_back(static_cast<float>(pA.x));  cone.push_back(static_cast<float>(pA.y));  cone.push_back(static_cast<float>(pA.z));
                cone.push_back(static_cast<float>(pB.x));  cone.push_back(static_cast<float>(pB.y));  cone.push_back(static_cast<float>(pB.z));
            }
        };

        std::vector<float> shade;
        buildCone(arrowLen * 1.15, arrowR * 1.15, shade);
        // Silhouette must not own depth: from the cone-base side it sits nearer
        // than the fill and would depth-reject the whole coloured cone.
        glDepthMask(GL_FALSE);
        drawTriangles(shade.data(), static_cast<int>(shade.size() / 3), {0, 0, 0, 0.45f}, mvp);
        glDepthMask(GL_TRUE);

        std::vector<float> cone;
        buildCone(arrowLen, arrowR, cone);
        drawTriangles(cone.data(), static_cast<int>(cone.size() / 3), col, mvp);
    }

    glUseProgram(0);
}
