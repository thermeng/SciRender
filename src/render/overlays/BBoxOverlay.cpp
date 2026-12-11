#include "render/overlays/BBoxOverlay.h"

#include "render/foundation/shader_utils.h"
#include "render/foundation/renderer.h"
#include "render/overlays/bbox_ticks.h"
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <array>

// FreeType (Qt bundled) must be included OUTSIDE the anonymous
// namespace below — its headers pull in standard headers.
#if __has_include(<ft2build.h>)
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include <QFile>
#define SCR_HAVE_FREETYPE 1
#else
#define SCR_HAVE_FREETYPE 0
#endif
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace {

// Stroke glyphs in a unit box (x: 0..0.62, y: 0..1). These polylines are
// the single source for both the SDF atlas rasterization below and (in
// tests) nothing else — text is drawn as filled SDF quads, not strokes.
using Stroke = std::vector<std::pair<float, float>>;
using Glyph = std::vector<Stroke>;

const Glyph& glyphFor(char c) {
    static const Glyph g0 = {{{0.10f,0.00f},{0.52f,0.00f},{0.62f,0.14f},{0.62f,0.86f},{0.52f,1.00f},{0.10f,1.00f},{0.00f,0.86f},{0.00f,0.14f},{0.10f,0.00f}}};
    static const Glyph g1 = {{{0.10f,0.70f},{0.34f,1.00f},{0.34f,0.00f}}, {{0.14f,0.00f},{0.54f,0.00f}}};
    static const Glyph g2 = {{{0.08f,0.78f},{0.20f,0.96f},{0.48f,0.96f},{0.56f,0.84f},{0.56f,0.68f},{0.08f,0.06f},{0.56f,0.06f}}};
    static const Glyph g3 = {{{0.10f,0.88f},{0.48f,0.88f},{0.56f,0.78f},{0.56f,0.64f},{0.40f,0.52f},{0.56f,0.40f},{0.56f,0.16f},{0.46f,0.06f},{0.08f,0.06f}}, {{0.40f,0.52f},{0.12f,0.52f}}};
    static const Glyph g4 = {{{0.42f,0.00f},{0.42f,1.00f}}, {{0.42f,0.62f},{0.08f,0.30f}}, {{0.08f,0.30f},{0.56f,0.30f}}};
    static const Glyph g5 = {{{0.54f,0.96f},{0.14f,0.96f},{0.14f,0.58f},{0.44f,0.58f},{0.54f,0.48f},{0.54f,0.14f},{0.44f,0.04f},{0.08f,0.04f}}};
    static const Glyph g6 = {{{0.50f,0.92f},{0.24f,0.82f},{0.10f,0.62f},{0.08f,0.30f},{0.16f,0.10f},{0.30f,0.02f},{0.48f,0.08f},{0.54f,0.24f},{0.44f,0.40f},{0.24f,0.42f},{0.10f,0.34f}}};
    static const Glyph g7 = {{{0.06f,0.96f},{0.56f,0.96f},{0.30f,0.04f}}};
    static const Glyph g8 = {{{0.14f,0.04f},{0.48f,0.04f},{0.56f,0.16f},{0.56f,0.34f},{0.47f,0.46f},{0.15f,0.46f},{0.06f,0.34f},{0.06f,0.16f},{0.14f,0.04f}},
                             {{0.15f,0.46f},{0.07f,0.58f},{0.07f,0.82f},{0.16f,0.96f},{0.46f,0.96f},{0.55f,0.82f},{0.55f,0.58f},{0.47f,0.46f}}};
    static const Glyph g9 = {{{0.12f,0.08f},{0.38f,0.18f},{0.52f,0.38f},{0.54f,0.70f},{0.46f,0.90f},{0.32f,0.98f},{0.14f,0.92f},{0.08f,0.76f},{0.18f,0.60f},{0.38f,0.58f},{0.52f,0.66f}}};
    static const Glyph gMinus = {{{0.08f,0.50f},{0.54f,0.50f}}};
    static const Glyph gDot = {{{0.24f,0.00f},{0.38f,0.00f},{0.38f,0.14f},{0.24f,0.14f},{0.24f,0.00f}}};
    static const Glyph gE = {{{0.08f,0.38f},{0.08f,0.72f},{0.54f,0.72f},{0.54f,0.38f},{0.08f,0.38f},{0.08f,0.06f},{0.54f,0.06f}}};
    static const Glyph gPlus = {{{0.31f,0.18f},{0.31f,0.82f}}, {{0.08f,0.50f},{0.54f,0.50f}}};
    static const Glyph gx = {{{0.06f,0.06f},{0.56f,0.74f}}, {{0.06f,0.74f},{0.56f,0.06f}}};
    static const Glyph gy = {{{0.06f,0.75f},{0.30f,0.38f},{0.54f,0.75f}}, {{0.30f,0.38f},{0.30f,0.00f}}};
    static const Glyph gz = {{{0.08f,0.72f},{0.54f,0.72f},{0.10f,0.06f},{0.56f,0.06f}}};
    static const Glyph gEmpty;

    switch (c) {
        case '0': return g0; case '1': return g1; case '2': return g2;
        case '3': return g3; case '4': return g4; case '5': return g5;
        case '6': return g6; case '7': return g7; case '8': return g8;
        case '9': return g9; case '-': return gMinus; case '.': return gDot;
        case 'e': return gE; case '+': return gPlus;
        case 'x': return gx; case 'y': return gy; case 'z': return gz;
        default: return gEmpty;
    }
}

// Manual SDF atlas: for every glyph cell, store the signed distance to
// the nearest stroke segment (positive inside the stroke half-width),
// remapped from the glyph-unit range scaled to texels. No Qt involved.
constexpr char kGlyphSet[] = "0123456789-.exyz+";
constexpr int kCell = 256;
constexpr int kCols = 5;
constexpr int kRows = 4;
constexpr int kPad = 36;
constexpr int kAtlasW = kCols * kCell;
constexpr int kAtlasH = kRows * kCell;
// Glyph unit space: cap height 1.0, baseline y=0. The SDF distance
// range and erosion are defined in glyph units first, then scaled to
// texels at build time, so thickness stays consistent if the cell size
// or padding changes. The vertical scale is derived from the actual
// glyph bounds (see buildAtlasTexture), not a fixed span constant.
constexpr float kRangeUnits = 0.16f;   // stored SDF range (±) in glyph units
constexpr float kErodeUnits = 0.014f;  // field erosion in glyph units
constexpr float kMarginUnits = kRangeUnits + 0.02f;
float g_scalePx = 100.0f;       // texels per glyph unit (set at build)
float g_spanMinY = 0.0f;        // glyph-unit Y at the cell's inner bottom
float g_halfWTexels = 14.0f;    // kRangeUnits scaled to texels (shader uniform)

struct GlyphMetrics {
    float width = 0.62f;
    float advance = 0.80f;
    float minY = 0.0f;
    float maxY = 1.0f;
};
std::array<GlyphMetrics, 17> g_metrics; // filled by buildAtlasTexture

int glyphIndex(char c) {
    for (int i = 0; kGlyphSet[i] != '\0'; ++i)
        if (kGlyphSet[i] == c) return i;
    return -1;
}

float distToSegment(float px, float py, float ax, float ay, float bx, float by) {
    const float vx = bx - ax, vy = by - ay;
    const float wx = px - ax, wy = py - ay;
    const float len2 = vx * vx + vy * vy;
    float t = len2 > 0.0f ? (wx * vx + wy * vy) / len2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    const float dx = wx - t * vx, dy = wy - t * vy;
    return std::sqrt(dx * dx + dy * dy);
}

using SegList = std::vector<std::pair<std::pair<float, float>, std::pair<float, float>>>;

#if SCR_HAVE_FREETYPE
namespace ftcollect {
struct Collector {
    std::vector<std::vector<std::pair<float, float>>> contours;
    std::vector<std::pair<float, float>> cur;
    void finish() {
        if (cur.size() >= 2) contours.push_back(cur);
        cur.clear();
    }
};
inline std::pair<float, float> pt(const FT_Vector* v) {
    return {v->x / 64.0f, v->y / 64.0f};
}
int moveTo(const FT_Vector* to, void* user) {
    auto* c = static_cast<Collector*>(user);
    c->finish();
    c->cur.push_back(pt(to));
    return 0;
}
int lineTo(const FT_Vector* to, void* user) {
    static_cast<Collector*>(user)->cur.push_back(pt(to));
    return 0;
}
int conicTo(const FT_Vector* ctrl, const FT_Vector* to, void* user) {
    auto* c = static_cast<Collector*>(user);
    if (c->cur.empty()) return 0;
    const auto p0 = c->cur.back();
    const auto pc = pt(ctrl);
    const auto p1 = pt(to);
    for (int i = 1; i <= 16; ++i) {
        const float t = i / 16.0f;
        const float mt = 1.0f - t;
        c->cur.push_back({mt * mt * p0.first + 2.0f * mt * t * pc.first + t * t * p1.first,
                          mt * mt * p0.second + 2.0f * mt * t * pc.second + t * t * p1.second});
    }
    return 0;
}
int cubicTo(const FT_Vector*, const FT_Vector*, const FT_Vector* to, void* user) {
    static_cast<Collector*>(user)->cur.push_back(pt(to));
    return 0;
}
} // namespace ftcollect

// Decompose the bundled DejaVu Sans glyphs into normalized segment
// lists (cap height 1.0, baseline 0, x shifted so min x = 0). Returns
// false on any failure; caller falls back to stroke glyphs.
bool buildFTGlyphs(std::array<SegList, 17>& out) {
    static FT_Library lib = nullptr;
    static QByteArray fontBytes;
    static FT_Face face = nullptr;
    static bool tried = false;
    static bool haveFace = false;
    if (!tried) {
        tried = true;
        if (FT_Init_FreeType(&lib) != 0) return false;
        QFile file(QStringLiteral(":/src/resources/fonts/DejaVuSans.ttf"));
        if (!file.open(QIODevice::ReadOnly)) return false;
        fontBytes = file.readAll();
        if (fontBytes.isEmpty()) return false;
        if (FT_New_Memory_Face(lib, reinterpret_cast<const FT_Byte*>(fontBytes.constData()),
                               static_cast<FT_Long>(fontBytes.size()), 0, &face) != 0)
            return false;
        if (FT_Set_Pixel_Sizes(face, 0, 128) != 0) return false;
        haveFace = true;
    }
    if (!haveFace) return false;

    // Cap height from the 'H' glyph outline (older bundled FreeType
    // has no FT_FaceRec.cap_height field).
    float capPx = 128.0f * 0.73f;
    {
        const FT_UInt hIdx = FT_Get_Char_Index(face, static_cast<FT_ULong>('H'));
        if (hIdx != 0 && FT_Load_Glyph(face, hIdx, FT_LOAD_NO_HINTING) == 0) {
            ftcollect::Collector hc;
            FT_Outline_Funcs hfuncs{};
            hfuncs.move_to = &ftcollect::moveTo;
            hfuncs.line_to = &ftcollect::lineTo;
            hfuncs.conic_to = &ftcollect::conicTo;
            hfuncs.cubic_to = &ftcollect::cubicTo;
            hfuncs.shift = 0;
            hfuncs.delta = 0;
            if (FT_Outline_Decompose(&face->glyph->outline, &hfuncs, &hc) == 0) {
                float mx = 0.0f;
                for (const auto& contour : hc.contours)
                    for (const auto& p : contour) mx = std::max(mx, p.second);
                if (mx > 0.0f) capPx = mx;
            }
        }
    }
    if (!(capPx > 0.0f)) return false;
    const float norm = 1.0f / capPx; // px -> cap-normalized units

    for (int i = 0; kGlyphSet[i] != '\0'; ++i) {
        const FT_UInt idx = FT_Get_Char_Index(face, static_cast<FT_ULong>(static_cast<unsigned char>(kGlyphSet[i])));
        if (idx == 0) return false;
        if (FT_Load_Glyph(face, idx, FT_LOAD_NO_HINTING) != 0) return false;
        ftcollect::Collector col;
        FT_Outline_Funcs funcs{};
        funcs.move_to = &ftcollect::moveTo;
        funcs.line_to = &ftcollect::lineTo;
        funcs.conic_to = &ftcollect::conicTo;
        funcs.cubic_to = &ftcollect::cubicTo;
        funcs.shift = 0;
        funcs.delta = 0;
        if (FT_Outline_Decompose(&face->glyph->outline, &funcs, &col) != 0) return false;
        col.finish();

        float minX = 1e30f, maxX = -1e30f, minY = 1e30f, maxY = -1e30f;
        for (const auto& contour : col.contours) {
            for (const auto& p : contour) {
                minX = std::min(minX, p.first); maxX = std::max(maxX, p.first);
                minY = std::min(minY, p.second); maxY = std::max(maxY, p.second);
            }
        }
        if (col.contours.empty() || !(maxX >= minX)) return false;
        GlyphMetrics& m = g_metrics[static_cast<std::size_t>(i)];
        m.width = (maxX - minX) * norm;
        m.minY = minY * norm;
        m.maxY = maxY * norm;
        m.advance = (face->glyph->advance.x / 64.0f) * norm;

        SegList& segs = out[static_cast<std::size_t>(i)];
        for (const auto& contour : col.contours) {
            for (std::size_t s = 1; s < contour.size(); ++s) {
                segs.push_back({{ (contour[s - 1].first - minX) * norm, contour[s - 1].second * norm },
                                { (contour[s].first - minX) * norm, contour[s].second * norm }});
            }
            if (contour.size() > 2) { // close the loop
                segs.push_back({{ (contour.back().first - minX) * norm, contour.back().second * norm },
                                { (contour.front().first - minX) * norm, contour.front().second * norm }});
            }
        }
        if (segs.empty()) return false;
    }
    return true;
}
#else
bool buildFTGlyphs(std::array<SegList, 17>&) { return false; }
#endif

bool buildAtlasTexture(GlTexture& tex) {
    std::vector<unsigned char> data(static_cast<size_t>(kAtlasW) * kAtlasH, 0);

    // Segment source: FreeType outlines (signed fill) or, on failure,
    // the hand stroke glyphs (unsigned stroke distance, as before).
    std::array<SegList, 17> sources;
    bool signedFill = buildFTGlyphs(sources);
    if (!signedFill) {
        for (int i = 0; kGlyphSet[i] != '\0'; ++i) {
            GlyphMetrics& m = g_metrics[static_cast<std::size_t>(i)];
            float minX = 1e30f, maxX = -1e30f, minY = 1e30f, maxY = -1e30f;
            for (const Stroke& stroke : glyphFor(kGlyphSet[i])) {
                for (const auto& p : stroke) {
                    minX = std::min(minX, p.first); maxX = std::max(maxX, p.first);
                    minY = std::min(minY, p.second); maxY = std::max(maxY, p.second);
                }
            }
            if (!(maxX >= minX)) { minX = 0.0f; maxX = 0.0f; minY = 0.0f; maxY = 0.0f; }
            m.width = maxX - minX;
            m.minY = minY;
            m.maxY = maxY;
            for (const Stroke& stroke : glyphFor(kGlyphSet[i])) {
                for (std::size_t s = 1; s < stroke.size(); ++s) {
                    sources[static_cast<std::size_t>(i)].push_back(
                        {{stroke[s - 1].first - minX, stroke[s - 1].second},
                         {stroke[s].first - minX, stroke[s].second}});
                }
            }
        }
    }

    // Derive the vertical scale from the actual glyph bounds (cap
    // height extent plus descenders) plus margin, so it stays correct
    // for any font. Range/erosion follow in texels from unit values.
    {
        float gMinY = 1e30f, gMaxY = -1e30f;
        for (int i = 0; kGlyphSet[i] != '\0'; ++i) {
            gMinY = std::min(gMinY, g_metrics[static_cast<std::size_t>(i)].minY);
            gMaxY = std::max(gMaxY, g_metrics[static_cast<std::size_t>(i)].maxY);
        }
        if (!(gMaxY > gMinY)) { gMinY = 0.0f; gMaxY = 1.0f; }
        const float span = (gMaxY - gMinY) + 2.0f * kMarginUnits;
        g_scalePx = static_cast<float>(kCell - 2 * kPad) / span;
        g_spanMinY = gMinY - kMarginUnits;
        g_halfWTexels = kRangeUnits * g_scalePx;
    }
    const float erodePx = kErodeUnits * g_scalePx;

    auto glyphPx = [](float gx, float gy, float& px, float& pyUp) {
        px = kPad + gx * g_scalePx;
        pyUp = kPad + (gy - g_spanMinY) * g_scalePx;
    };

    for (int i = 0; kGlyphSet[i] != '\0'; ++i) {
        const int cellCol = i % kCols;
        const int cellRow = i / kCols; // row 0 = atlas top
        // Pre-transform this glyph's segments into cell pixel space.
        struct PxSeg { float ax, ay, bx, by; };
        std::vector<PxSeg> pxSegs;
        pxSegs.reserve(sources[static_cast<std::size_t>(i)].size());
        for (const auto& sg : sources[static_cast<std::size_t>(i)]) {
            PxSeg s;
            glyphPx(sg.first.first, sg.first.second, s.ax, s.ay);
            glyphPx(sg.second.first, sg.second.second, s.bx, s.by);
            pxSegs.push_back(s);
        }
        // Cull to the glyph's active pixel bounds (glyph extent plus
        // SDF range); texels outside stay at the far field (byte 0).
        const GlyphMetrics& gm = g_metrics[static_cast<std::size_t>(i)];
        const int colLo = std::clamp(static_cast<int>(std::floor(kPad - kRangeUnits * g_scalePx)), 0, kCell - 1);
        const int colHi = std::clamp(static_cast<int>(std::ceil(kPad + (gm.width + kRangeUnits) * g_scalePx)), 0, kCell - 1);
        const float pyLoBound = kPad + (gm.minY - kRangeUnits - g_spanMinY) * g_scalePx;
        const float pyHiBound = kPad + (gm.maxY + kRangeUnits - g_spanMinY) * g_scalePx;
        const int rowLo = std::clamp(kCell - 1 - static_cast<int>(std::ceil(pyHiBound)), 0, kCell - 1);
        const int rowHi = std::clamp(kCell - 1 - static_cast<int>(std::floor(pyLoBound)), 0, kCell - 1);

        // 2x2 subpixel sampling, averaged before quantizing: reduces
        // aliasing on diagonals, small punctuation, and curved edges.
        // Mip averaging of the signed field at minification fattens
        // glyphs (bold look); the erosion bias counters it.
        constexpr float kSub[2] = {-0.25f, 0.25f};
        for (int row = rowLo; row <= rowHi; ++row) {
            const float pyUp = static_cast<float>(kCell - 1 - row);
            for (int col = colLo; col <= colHi; ++col) {
                float fieldSum = 0.0f;
                for (float sy : kSub) {
                    for (float sx : kSub) {
                        const float px = static_cast<float>(col) + sx;
                        const float py = pyUp + sy;
                        float best = 1e9f;
                        bool inside = false;
                        for (const PxSeg& s : pxSegs) {
                            best = std::min(best, distToSegment(px, py, s.ax, s.ay, s.bx, s.by));
                            if (signedFill && ((s.ay > py) != (s.by > py)) &&
                                px < (s.bx - s.ax) * (py - s.ay) / (s.by - s.ay) + s.ax) {
                                inside = !inside;
                            }
                        }
                        fieldSum += signedFill ? (inside ? best : -best) - erodePx
                                               : (g_halfWTexels - best) - erodePx;
                    }
                }
                const float field = std::clamp(fieldSum * 0.25f, -g_halfWTexels, g_halfWTexels);
                const int gx = cellCol * kCell + col;
                const int gy = cellRow * kCell + row;
                data[static_cast<size_t>(gy) * kAtlasW + gx] = static_cast<unsigned char>(
                    std::lround((field + g_halfWTexels) / (2.0f * g_halfWTexels) * 255.0f));
            }
        }
    }

    GLuint id = 0;
    glCreateTextures(GL_TEXTURE_2D, 1, &id);
    if (id == 0) return false;
    tex = GlTexture(id);
    int levels = 1;
    while ((std::max(kAtlasW, kAtlasH) >> levels) > 0) ++levels;
    glTextureStorage2D(id, levels, GL_R8, kAtlasW, kAtlasH);
    glTextureSubImage2D(id, 0, 0, 0, kAtlasW, kAtlasH,
                        GL_RED, GL_UNSIGNED_BYTE, data.data());
    glTextureParameteri(id, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTextureParameteri(id, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(id, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTextureParameteri(id, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenerateTextureMipmap(id);
    return true;
}

// UV of glyph-space point (gx, gy) for character c's atlas cell.
void glyphUV(char c, float gx, float gy, float& u, float& v) {
    const int idx = glyphIndex(c);
    const int col = idx % kCols;
    const int row = idx / kCols;
    const float px = col * kCell + kPad + gx * g_scalePx;
    const float pyUp = kPad + (gy - g_spanMinY) * g_scalePx;
    const float pyTop = row * kCell + (kCell - 1 - pyUp);
    u = px / static_cast<float>(kAtlasW);
    // Atlas data row 0 (cell tops) is uploaded first, i.e. texture t=0.
    v = pyTop / static_cast<float>(kAtlasH);
}

} // namespace

void BBoxOverlay::init(const ShaderSources& sources) {
    if (sources.bboxVert.empty() || sources.bboxFrag.empty()) return;

    m_program.reset(compileProgram(sources.bboxVert.c_str(), sources.bboxFrag.c_str(), "BBox"));
    if (m_program.has()) {
        m_mvpLoc = glGetUniformLocation(m_program, "uMVP");
        m_colorLoc = glGetUniformLocation(m_program, "uColor");
    }

    if (!sources.bboxTextVert.empty() && !sources.bboxTextFrag.empty()) {
        m_textProgram.reset(compileProgram(sources.bboxTextVert.c_str(),
                                           sources.bboxTextFrag.c_str(), "BBoxText"));
        if (m_textProgram.has()) {
            m_textMvpLoc = glGetUniformLocation(m_textProgram, "uMVP");
            m_textTexLoc = glGetUniformLocation(m_textProgram, "uTex");
            m_textHalfLoc = glGetUniformLocation(m_textProgram, "uHalfWidth");
            if (!buildAtlasTexture(m_textTex)) m_textTex.reset();
        }
    }
}

void BBoxOverlay::draw(const RenderRenderState& state, const glm::mat4& view, const glm::mat4& proj,
                       bool hasMeshes, float pixelFootprintScale, float dpr) {
    if (!state.showBounds || !m_program.has()) return;
    if (!hasMeshes) return;

    const glm::vec3 mn(static_cast<float>(state.worldMinX),
                       static_cast<float>(state.worldMinY),
                       static_cast<float>(state.worldMinZ));
    const glm::vec3 mx(static_cast<float>(state.worldMaxX),
                       static_cast<float>(state.worldMaxY),
                       static_cast<float>(state.worldMaxZ));
    if (!(mx.x >= mn.x && mx.y >= mn.y && mx.z >= mn.z)) return;

    std::vector<float> verts;
    auto seg = [&verts](const glm::vec3& a, const glm::vec3& b) {
        verts.push_back(a.x); verts.push_back(a.y); verts.push_back(a.z);
        verts.push_back(b.x); verts.push_back(b.y); verts.push_back(b.z);
    };

    double diagLen0 = static_cast<double>(glm::length(mx - mn));
    if (diagLen0 < 1e-12) diagLen0 = 2.0 * state.worldRadius;
    if (!(diagLen0 > 0.0) || !std::isfinite(diagLen0)) diagLen0 = 1.0;

    // Expanded frame: planes sit outside the mesh like a room corner
    // (reference-style axes), not on the mesh surface.
    auto marginFor = [&](double range) {
        return 0.12 * (range > 1e-12 ? range : diagLen0);
    };
    const double mgnX = marginFor(state.worldMaxX - state.worldMinX);
    const double mgnY = marginFor(state.worldMaxY - state.worldMinY);
    const double mgnZ = marginFor(state.worldMaxZ - state.worldMinZ);
    const glm::vec3 fmn = {mn.x - static_cast<float>(mgnX), mn.y - static_cast<float>(mgnY),
                           mn.z - static_cast<float>(mgnZ)};
    const glm::vec3 fmx = {mx.x + static_cast<float>(mgnX), mx.y + static_cast<float>(mgnY),
                           mx.z + static_cast<float>(mgnZ)};

    // Camera-side selection for the far faces / near label edges.
    const glm::vec3 center = (mn + mx) * 0.5f;
    const glm::vec3 camPos = glm::inverse(view) * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    const float farX = camPos.x >= center.x ? fmn.x : fmx.x;
    const float farY = camPos.y >= center.y ? fmn.y : fmx.y;
    const float farZ = camPos.z >= center.z ? fmn.z : fmx.z;
    const float topYf = camPos.y >= center.y ? fmx.y : fmn.y; // Y face opposite farY
    const float nearXf = camPos.x >= center.x ? fmx.x : fmn.x;
    const float nearZf = camPos.z >= center.z ? fmx.z : fmn.z;

    // The three far faces as shaded surfaces (18 verts first in the
    // buffer: floor, far-X wall, far-Z wall). Drawn translucent with
    // per-face alpha, then edges and grid lines go over them.
    {
        auto pushTri = [&](const glm::vec3& p) {
            verts.push_back(p.x); verts.push_back(p.y); verts.push_back(p.z);
        };
        auto pushQuad = [&](const glm::vec3& a, const glm::vec3& b,
                            const glm::vec3& cc, const glm::vec3& d) {
            pushTri(a); pushTri(cc); pushTri(b);
            pushTri(a); pushTri(d); pushTri(cc);
        };
        pushQuad({fmn.x, farY, fmn.z}, {fmx.x, farY, fmn.z},
                 {fmx.x, farY, fmx.z}, {fmn.x, farY, fmx.z});          // far-Y face
        pushQuad({farX, fmn.y, fmn.z}, {farX, fmn.y, fmx.z},
                 {farX, fmx.y, fmx.z}, {farX, fmx.y, fmn.z});          // far-X wall
        pushQuad({fmn.x, fmn.y, farZ}, {fmx.x, fmn.y, farZ},
                 {fmx.x, fmx.y, farZ}, {fmn.x, fmx.y, farZ});          // far-Z wall
    }

    // Non-intersection plane-outline edges (thin). The three edges
    // where shaded planes intersect are appended after the grid lines
    // and drawn thick below (axes emphasis).
    seg({fmn.x, farY, nearZf}, {fmx.x, farY, nearZf});   // far-Y front (X)
    seg({nearXf, farY, fmn.z}, {nearXf, farY, fmx.z});   // far-Y side (Z)
    seg({farX, topYf, fmn.z}, {farX, topYf, fmx.z});     // far-X top (Z)
    seg({farX, fmn.y, nearZf}, {farX, fmx.y, nearZf});   // far-X front vertical (Y)
    seg({fmn.x, topYf, farZ}, {fmx.x, topYf, farZ});     // far-Z top (X)
    seg({nearXf, fmn.y, farZ}, {nearXf, fmx.y, farZ});   // far-Z front vertical (Y)

    // Grid lines only on the three shaded far faces (room corner behind
    // the mesh): far-X and far-Z faces by camera side, plus the floor.
    const auto ticksX = bbox_detail::niceTicks(state.worldMinX - mgnX, state.worldMaxX + mgnX);
    const auto ticksY = bbox_detail::niceTicks(state.worldMinY - mgnY, state.worldMaxY + mgnY);
    const auto ticksZ = bbox_detail::niceTicks(state.worldMinZ - mgnZ, state.worldMaxZ + mgnZ);
    for (double t : ticksY) { // far-X face: lines along Z
        const float y = static_cast<float>(t);
        seg({farX, y, fmn.z}, {farX, y, fmx.z});
    }
    for (double t : ticksZ) { // far-X face: lines along Y
        const float z = static_cast<float>(t);
        seg({farX, fmn.y, z}, {farX, fmx.y, z});
    }
    for (double t : ticksX) { // far-Z face: lines along Y
        const float x = static_cast<float>(t);
        seg({x, fmn.y, farZ}, {x, fmx.y, farZ});
    }
    for (double t : ticksY) { // far-Z face: lines along X
        const float y = static_cast<float>(t);
        seg({fmn.x, y, farZ}, {fmx.x, y, farZ});
    }
    for (double t : ticksX) { // far-Y face: lines along Z
        const float x = static_cast<float>(t);
        seg({x, farY, fmn.z}, {x, farY, fmx.z});
    }
    for (double t : ticksZ) { // far-Y face: lines along X
        const float z = static_cast<float>(t);
        seg({fmn.x, farY, z}, {fmx.x, farY, z});
    }

    const std::size_t gridEndVerts = verts.size() / 3;
    // Plane-intersection edges (drawn thick below, axes emphasis).
    seg({farX, farY, fmn.z}, {farX, farY, fmx.z});   // far-Y ∩ far-X
    seg({fmn.x, farY, farZ}, {fmx.x, farY, farZ});   // far-Y ∩ far-Z
    seg({farX, fmn.y, farZ}, {farX, fmx.y, farZ});   // far-X ∩ far-Z

    // SDF labels, all billboarded against the camera. Camera right/up
    // in world space are the first two rows of the view rotation
    // transposed.
    const glm::vec3 right(view[0][0], view[1][0], view[2][0]);
    const glm::vec3 up(view[0][1], view[1][1], view[2][1]);
    const float h = static_cast<float>(0.042 * diagLen0);

    // Per-axis label colors, matching gizmo.cpp baseColors.
    const glm::vec3 kAxisColorX(1.0f, 0.2f, 0.2f);
    const glm::vec3 kAxisColorY(0.2f, 1.0f, 0.2f);
    const glm::vec3 kAxisColorZ(0.3f, 0.5f, 1.0f);

    std::vector<float> textVerts; // interleaved pos(3) + uv(2) + color(3)
    auto addText = [&](const std::string& text, const glm::vec3& start,
                       const glm::vec3& basisR, const glm::vec3& basisU,
                       const glm::vec3& color, float glyphH = -1.0f) {
        const float gh = glyphH > 0.0f ? glyphH : h;
        const float marginU = kRangeUnits;
        float penX = 0.0f;
        for (char ch : text) {
            const int idx = glyphIndex(ch);
            if (idx >= 0) {
                const GlyphMetrics& m = g_metrics[static_cast<std::size_t>(idx)];
                const float gx0 = -marginU, gx1 = m.width + marginU;
                const float gy0 = m.minY - marginU, gy1 = m.maxY + marginU;
                auto corner = [&](float gx, float gy) {
                    const glm::vec3 p = start + basisR * (penX + gx * gh) + basisU * (gy * gh);
                    float u, v;
                    glyphUV(ch, gx, gy, u, v);
                    textVerts.push_back(p.x); textVerts.push_back(p.y); textVerts.push_back(p.z);
                    textVerts.push_back(u); textVerts.push_back(v);
                    textVerts.push_back(color.x); textVerts.push_back(color.y);
                    textVerts.push_back(color.z);
                };
                corner(gx0, gy0); corner(gx1, gy0); corner(gx0, gy1);
                corner(gx1, gy0); corner(gx1, gy1); corner(gx0, gy1);
                penX += m.advance * gh;
            } else {
                penX += 0.80f * gh;
            }
        }
    };
    auto textWidth = [&](const std::string& text, float gh) {
        float units = 0.0f;
        for (char ch : text) {
            const int idx = glyphIndex(ch);
            units += idx >= 0 ? g_metrics[static_cast<std::size_t>(idx)].advance : 0.80f;
        }
        return units * gh;
    };

    // ParaView-style placement: for each axis, label the two edges
    // whose projected midpoints lie farthest from the projected box
    // centre (the silhouette pair from the current viewpoint — robust
    // under any orbit, unlike per-axis sign flips). Labels offset
    // perpendicular to the edge in screen space, away from the centre,
    // by enough to clear their own width; axis titles mid-edge. All
    // labels billboard upright and are depth-tested, so far-side
    // labels hide behind the mesh.
    const glm::mat4 vp = proj * view;
    auto toNdc = [&](const glm::vec3& p) {
        const glm::vec4 clip = vp * glm::vec4(p, 1.0f);
        return clip.w != 0.0f ? glm::vec2(clip.x / clip.w, clip.y / clip.w)
                              : glm::vec2(1e30f);
    };
    // Screen-perpendicular to the projected edge direction, signed
    // away from the centre. Anchors stay bound to plane edges (labels
    // move with their plane); only the offset direction is screen-based
    // so labels stay aligned with their tick marks from any viewpoint.
    auto screenPerp = [&](const glm::vec3& axisDir, const glm::vec3& anchor) {
        const glm::vec2 e(glm::dot(axisDir, right), glm::dot(axisDir, up));
        glm::vec2 p(-e.y, e.x);
        const float len = glm::length(p);
        if (len < 1e-6f) return glm::vec3(0.0f);
        p /= len;
        glm::vec3 w = right * p.x + up * p.y;
        if (glm::dot(w, anchor - center) < 0.0f) w = -w;
        return w;
    };
    struct PlacedLabel { glm::vec2 ndc; float hw; float hh; };
    std::vector<PlacedLabel> placed;
    auto tryTickLabel = [&](const std::string& text, const glm::vec3& anchor,
                            const glm::vec3& perp, const glm::vec3& color,
                            float extraOut = 0.0f) {
        if (glm::length(perp) < 0.5f) return;
        // Screen-constant size near the gizmo's: gizmo ink is ~10px
        // (20px quad, ~50% ink fraction) which reads too faint/small
        // for tick labels; 15px ink is the readability compromise.
        // Converted via pixel footprint scale.
        const float viewDepth = -(view * glm::vec4(anchor, 1.0f)).z;
        const float gh = (pixelFootprintScale > 0.0f && dpr > 0.0f && viewDepth > 0.0f)
            ? 15.0f * dpr * pixelFootprintScale * viewDepth
            : h;
        const float w = textWidth(text, gh);
        const float offDist = 0.5f * gh + 0.5f * w * std::abs(glm::dot(perp, right)) + extraOut * gh;
        const glm::vec3 centre = anchor + perp * offDist;
        const glm::vec3 start = centre - right * (w * 0.5f) - up * (0.5f * gh);
        const glm::vec2 cNdc = toNdc(centre);
        if (cNdc.x < 1e29f) {
            const glm::vec2 sNdc = toNdc(start);
            const glm::vec2 eNdc = toNdc(start + right * w);
            const glm::vec2 tNdc = toNdc(start + up * gh);
            const float hw = std::abs(eNdc.x - sNdc.x) * 0.5f;
            const float hh = std::abs(tNdc.y - sNdc.y) * 0.5f;
            for (const PlacedLabel& p : placed) {
                if (std::abs(cNdc.x - p.ndc.x) < (hw + p.hw) * 1.05f &&
                    std::abs(cNdc.y - p.ndc.y) < (hh + p.hh) * 1.05f)
                    return; // deduped: no label and no tick mark
            }
            placed.push_back({cNdc, hw * 1.25f, hh * 1.25f});
        }
        addText(text, start, right, up, color, gh);
    };
    auto labelsOnEdge = [&](const glm::vec3& axisDir,
                            const std::vector<double>& ticks, const glm::vec3& color,
                            auto&& anchorAt) {
        for (double t : ticks) {
            const glm::vec3 anchor = anchorAt(t);
            tryTickLabel(bbox_detail::formatTickValue(t), anchor,
                         screenPerp(axisDir, anchor), color);
        }
    };
    // Labels bound to the three shaded planes' perimeter edges. They
    // are generated from the planes themselves (farY / farX / farZ
    // faces), so when a plane flips side during orbiting, its labels
    // move rigidly with it. Shared edges between planes are labeled
    // once (NDC dedupe handles the duplicates).
    auto letterOnPlane = [&](const char* text, const glm::vec3& midAnchor,
                             const glm::vec3& axisDir, const glm::vec3& color) {
        tryTickLabel(text, midAnchor, screenPerp(axisDir, midAnchor),
                     color, 1.6f);
    };
    // Axis titles first, so tick labels dedupe around them.
    letterOnPlane("x", glm::vec3(center.x, farY, nearZf), {1, 0, 0}, kAxisColorX);
    letterOnPlane("z", glm::vec3(nearXf, farY, center.z), {0, 0, 1}, kAxisColorZ);
    letterOnPlane("y", glm::vec3(farX, center.y, nearZf), {0, 1, 0}, kAxisColorY);

    // Labels only on non-intersection plane edges (shared edges carry
    // no tick labels). Per plane: its two edges not shared with another
    // shaded plane.
    // Far-Y plane: X ticks on front edge, Z ticks on side edge.
    labelsOnEdge({1, 0, 0}, ticksX, kAxisColorX,
                 [farY, nearZf](double t) { return glm::vec3(static_cast<float>(t), farY, nearZf); });
    labelsOnEdge({0, 0, 1}, ticksZ, kAxisColorZ,
                 [nearXf, farY](double t) { return glm::vec3(nearXf, farY, static_cast<float>(t)); });
    // Far-X plane: Y ticks on front vertical, Z ticks on top edge.
    labelsOnEdge({0, 1, 0}, ticksY, kAxisColorY,
                 [farX, nearZf](double t) { return glm::vec3(farX, static_cast<float>(t), nearZf); });
    labelsOnEdge({0, 0, 1}, ticksZ, kAxisColorZ,
                 [farX, topYf](double t) { return glm::vec3(farX, topYf, static_cast<float>(t)); });
    // Far-Z plane: X ticks on top edge, Y ticks on front vertical.
    labelsOnEdge({1, 0, 0}, ticksX, kAxisColorX,
                 [topYf, farZ](double t) { return glm::vec3(static_cast<float>(t), topYf, farZ); });
    labelsOnEdge({0, 1, 0}, ticksY, kAxisColorY,
                 [nearXf, farZ](double t) { return glm::vec3(nearXf, static_cast<float>(t), farZ); });
    if (!m_vao.has()) {
        setupVertexBuffer(m_vao, m_vbo, nullptr, 0, 3 * sizeof(float), { { 0, 3, 0 } }, GL_DYNAMIC_DRAW);
    }
    glNamedBufferData(m_vbo, verts.size() * sizeof(float), verts.data(), GL_DYNAMIC_DRAW);
    glVertexArrayVertexBuffer(m_vao, 0, m_vbo, 0, 3 * sizeof(float));

    const glm::mat4 mvp = proj * view;

    // Save engine state we mutate; restored automatically on scope exit.
    // Depth test on for the cage: the mesh occludes interior lines.
    GLStateGuard guard;
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_FALSE);
    glLineWidth(1.0f);

    glUseProgram(m_program);
    glUniformMatrix4fv(m_mvpLoc, 1, GL_FALSE, glm::value_ptr(mvp));

    glBindVertexArray(m_vao);
    // Shaded far surfaces first (floor stronger than the walls for a
    // depth cue), then frame edges at full strength, then the grid
    // lines faded so they read thinner.
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    auto setColor = [&](float r, float g, float b, float a) {
        glUniform4f(m_colorLoc, r, g, b, a);
    };
    setColor(0.45f, 0.55f, 0.75f, 0.32f);
    glDrawArrays(GL_TRIANGLES, 0, 6);   // floor
    setColor(0.45f, 0.55f, 0.75f, 0.22f);
    glDrawArrays(GL_TRIANGLES, 6, 12);  // far-X + far-Z walls
    setColor(0.75f, 0.75f, 0.78f, 1.0f);
    glDrawArrays(GL_LINES, 18, 12);     // 6 non-intersection plane edges
    setColor(0.75f, 0.75f, 0.78f, 0.35f);
    glDrawArrays(GL_LINES, 30, static_cast<GLsizei>(gridEndVerts) - 30);
    // Intersection edges thick, like axes.
    setColor(0.85f, 0.85f, 0.88f, 1.0f);
    glLineWidth(2.5f);
    glDrawArrays(GL_LINES, static_cast<GLsizei>(gridEndVerts),
                 static_cast<GLsizei>(verts.size() / 3) - static_cast<GLsizei>(gridEndVerts));
    glLineWidth(1.0f);

    glBindVertexArray(0);
    glUseProgram(0);

    // Filled SDF labels in a second pass: heavier, anti-aliased glyphs.
    // Depth test stays ON (see cage pass): far-side labels must hide
    // behind the mesh; silhouette labels are outside its projection.
    if (m_textProgram.has() && m_textTex.has() && !textVerts.empty()) {
        if (!m_textVao.has()) {
            setupVertexBuffer(m_textVao, m_textVbo, nullptr, 0, 8 * sizeof(float),
                              { { 0, 3, 0 }, { 1, 2, 3 * sizeof(float) },
                                { 2, 3, 5 * sizeof(float) } }, GL_DYNAMIC_DRAW);
        }
        glNamedBufferData(m_textVbo, textVerts.size() * sizeof(float),
                          textVerts.data(), GL_DYNAMIC_DRAW);
        glVertexArrayVertexBuffer(m_textVao, 0, m_textVbo, 0, 8 * sizeof(float));

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        // Depth test stays ON for labels: far-side labels must hide
        // behind the mesh; silhouette labels are outside its projection
        // and remain visible.

        glUseProgram(m_textProgram);
        glUniformMatrix4fv(m_textMvpLoc, 1, GL_FALSE, glm::value_ptr(mvp));
        glUniform1i(m_textTexLoc, 0);
        glUniform1f(m_textHalfLoc, g_halfWTexels);
        glBindTextureUnit(0, m_textTex.get());

        glBindVertexArray(m_textVao);
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(textVerts.size() / 8));
        glBindVertexArray(0);
        glUseProgram(0);
    }
}

void BBoxOverlay::shutdown() {
    m_program.reset();
    m_vao.reset();
    m_vbo.reset();
    m_textProgram.reset();
    m_textVao.reset();
    m_textVbo.reset();
    m_textTex.reset();
}
