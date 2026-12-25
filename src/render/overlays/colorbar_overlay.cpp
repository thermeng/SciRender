#include "render/overlays/colorbar_overlay.h"

#include <glad/gl.h>
#include "render/foundation/Raster2d.h"
#include "render/foundation/shader_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

const char* vsSrc = R"(
#version 460 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
out vec2 vUV;
void main() {
    vUV = aUV;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

const char* fsSrc = R"(
#version 460 core
in vec2 vUV;
uniform sampler2D uTex;
out vec4 frag;
void main() {
    vec4 c = texture(uTex, vUV);
    if (c.a < 0.02) discard;
    frag = c;
}
)";

enum class FontKind { Title, Tick };

float fontPixelSize(const ColorbarStyle& st, FontKind kind, float dpr) {
    const float basePx = (kind == FontKind::Title) ? 14.0f : 12.0f;
    const float scale = (kind == FontKind::Title) ? st.fontScale : st.tickFontScale;
    return basePx * scale * dpr;
}

std::string displayNameOf(const ColorbarData& bar) {
    std::string t = bar.title;
    if (!bar.units.empty()) t += " (" + bar.units + ")";
    return t;
}

std::string annotationOf(const ColorbarData& bar) {
    return bar.subtitle.empty() ? std::string() : "[" + bar.subtitle + "]";
}

bool rectIsEmpty(const RectI& r) { return r.w <= 0 || r.h <= 0; }
int rectRight(const RectI& r) { return r.x + r.w - 1; }
int rectBottom(const RectI& r) { return r.y + r.h - 1; }

// Trims whole UTF-8 codepoints off the end (keeps the byte string valid).
std::string dropLastCodepoint(std::string s) {
    if (s.empty()) return s;
    std::size_t i = s.size() - 1;
    while (i > 0 && (static_cast<uint8_t>(s[i]) & 0xC0) == 0x80) --i;
    s.erase(i);
    return s;
}

Color sampleGradient(const std::vector<GradientStop>& stops, float t) {
    if (stops.empty()) return Color{0, 0, 0, 0};
    const float tc = std::clamp(t, 0.0f, 1.0f);
    if (tc <= stops.front().pos) return Color{stops.front().r, stops.front().g, stops.front().b, 1};
    if (tc >= stops.back().pos) return Color{stops.back().r, stops.back().g, stops.back().b, 1};
    for (std::size_t i = 0; i + 1 < stops.size(); ++i) {
        const auto& a = stops[i];
        const auto& b = stops[i + 1];
        if (tc >= a.pos && tc <= b.pos) {
            const float f = (b.pos - a.pos) > 1e-9f ? (tc - a.pos) / (b.pos - a.pos) : 0.0f;
            auto mix = [&](float x, float y) { return std::clamp(x + f * (y - x), 0.0f, 1.0f); };
            return Color{mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), 1};
        }
    }
    return Color{stops.back().r, stops.back().g, stops.back().b, 1};
}

} // namespace

glm::vec2 ColorbarOverlay::barOrigin(float dpr, int deviceW, int deviceH,
                                     const ColorbarData& bar) const {
    const Vec2I sz = computeLayout(dpr, bar).size;
    const int availW = std::max(0, deviceW - sz.x);
    const int availH = std::max(0, deviceH - sz.y);
    const float fx = sanitizeFrac(bar.fracX, 1.0f);
    const float fy = sanitizeFrac(bar.fracY, 1.0f);
    return glm::vec2(fx * availW, fy * availH);
}

bool ColorbarOverlay::init(std::span<const uint8_t> fontBytes) {
    if (isInitialized()) return true;
    if (!buildProgram()) return false;

    const float verts[6][4] = {
        {-1, -1, 0, 0},
        { 1, -1, 1, 0},
        {-1,  1, 0, 1},
        {-1,  1, 0, 1},
        { 1, -1, 1, 0},
        { 1,  1, 1, 1},
    };
    setupVertexBuffer(vao_, vbo_, verts, sizeof(verts), 4 * sizeof(float),
                      { { 0, 2, 0 }, { 1, 2, 2 * sizeof(float) } }, GL_DYNAMIC_DRAW);
    setFontBytes(fontBytes); // absence degrades to no labels, not failure
    return true;
}

bool ColorbarOverlay::buildProgram() {
    program_.reset(compileProgram(vsSrc, fsSrc, "ColorbarOverlay"));
    if (!program_.has()) return false;
    samplerLoc_ = glGetUniformLocation(program_, "uTex");
    return true;
}

void ColorbarOverlay::shutdown() {
    if (!glContextAlive()) return;
    for (auto& tc : cachedTextures_) {
        if (tc.texId) glDeleteTextures(1, &tc.texId);
    }
    cachedTextures_.clear();
    vao_.reset();
    vbo_.reset();
    program_.reset();
    samplerLoc_ = -1;
}

void ColorbarOverlay::markDirty() {
    for (auto& tc : cachedTextures_) tc.valid = false;
}

// Greedy label selection along the reading direction (bottom→top when
// vertical, left→right otherwise). The end label (max) always wins: interior
// selections that block it are dropped.
void ColorbarOverlay::selectTickLabels(std::vector<TickItem>& ticks,
                                       const std::vector<std::string>& labels, int minGap, bool vertical) {
    const int n = static_cast<int>(ticks.size());
    if (n <= 1) return;
    auto fitsAfter = [&](int cand, int prev) {
        if (labels[cand] == labels[prev]) return false;
        return vertical
            ? rectBottom(ticks[cand].label) <= ticks[prev].label.y - minGap
            : ticks[cand].label.x >= rectRight(ticks[prev].label) + minGap;
    };
    std::vector<int> selected{0};
    for (int i = 1; i < n; ++i) {
        if (i == n - 1) {
            while (!selected.empty()) {
                if (fitsAfter(i, selected.back())) { selected.push_back(i); break; }
                if (selected.size() == 1) break; // min label keeps priority
                selected.pop_back();
            }
        } else if (fitsAfter(i, selected.back())) {
            selected.push_back(i);
        }
    }
    std::vector<char> keep(n, 0);
    for (int idx : selected) keep[idx] = 1;
    for (int i = 0; i < n; ++i) {
        if (!keep[i]) ticks[i].label = RectI{};
    }
}

ColorbarOverlay::Layout ColorbarOverlay::computeLayout(float dpr, const ColorbarData& bar) const {
    Layout lay;
    const ColorbarStyle& st = bar.style;

    const float titlePx = fontPixelSize(st, FontKind::Title, dpr);
    const float tickPx = fontPixelSize(st, FontKind::Tick, dpr);
    const TextRaster::Extent titleExt = m_text.measure(displayNameOf(bar), titlePx);
    const auto titleHOf = [&](const TextRaster::Extent& e) {
        return static_cast<int>(std::lround(e.ascent + e.descent));
    };

    const bool categorical = bar.categorical;
    const int n = static_cast<int>(bar.tickLabels.size());
    const int gap = static_cast<int>(4 * dpr);
    const int tickLen = categorical
        ? static_cast<int>(12 * dpr * st.tickFontScale)
        : static_cast<int>(5 * dpr);
    const int pad = static_cast<int>(8 * dpr);
    const int titleH = titleHOf(titleExt);
    const int tickH = titleHOf(m_text.measure("0", tickPx));
    // One readable row per category instead of the gradient's fixed length.
    const int catRowPitch = tickH + static_cast<int>(3 * dpr);
    const int barMain = categorical
        ? (st.orientation == ColorbarStyle::Vertical
               ? static_cast<int>(std::max(1, n) * catRowPitch * st.lengthScale)
               : static_cast<int>(std::max(200, std::max(1, n) * 16) * st.lengthScale * dpr))
        : static_cast<int>(200 * st.lengthScale * dpr);
    const int barCross = static_cast<int>(12 * st.thicknessScale * dpr);
    const int labelGap = static_cast<int>(3 * dpr);
    const int minGap = static_cast<int>(2 * dpr);

    auto advanceOf = [&](const std::string& s, float px) {
        return static_cast<int>(std::lround(m_text.measure(s, px).width));
    };

    // Annotation line ("[Scalar]") sits above the field name line.
    const bool hasAnnotation = st.showAnnotation && !bar.subtitle.empty();
    const int annotationH = hasAnnotation ? titleH : 0;
    const int annW = hasAnnotation ? advanceOf(annotationOf(bar), titlePx) : 0;

    int lwMax = 0;
    for (const std::string& lbl : bar.tickLabels)
        lwMax = std::max(lwMax, advanceOf(lbl, tickPx));

    if (st.orientation == ColorbarStyle::Vertical) {
        const int barX = pad;
        const int barY = pad;
        const int titleW = advanceOf(displayNameOf(bar), titlePx);
        const int contentW = barCross + tickLen + labelGap + lwMax;
        const int titleImgW = titleH + 4;
        const int titleImgH = titleW + 4;
        const int annImgW = titleH + 4;
        const int annImgH = annW + 4;
        int textBlockH = titleImgH;
        if (hasAnnotation) textBlockH += annImgH + gap;
        const int textX = barX + contentW + gap;
        const int totalW = pad + contentW + gap + titleImgW + pad;
        const int totalH = pad + std::max(barMain, textBlockH) + pad;
        lay.size = Vec2I{totalW, totalH};
        lay.panel = RectI{0, 0, totalW, totalH};
        lay.bar = RectI{barX, barY, barCross, barMain};
        const int barCenterY = barY + barMain / 2;
        int textBlockStartY = barCenterY - textBlockH / 2;
        textBlockStartY = std::max(barY, std::min(textBlockStartY, barY + barMain - textBlockH));
        if (hasAnnotation) {
            lay.annotation = RectI{textX, textBlockStartY, annImgW, annImgH};
            lay.title = RectI{textX, textBlockStartY + annImgH + gap, titleImgW, titleImgH};
        } else {
            lay.title = RectI{textX, textBlockStartY, titleImgW, titleImgH};
            lay.annotation = RectI{};
        }
        const int barTop = barY;
        const int barBottom = barY + barMain;
        const int tickX = barX + barCross;
        lay.ticks.reserve(n);
        for (int i = 0; i < n; ++i) {
            // Names read top→bottom; the gradient's numeric ticks read bottom→top.
            const float frac = categorical
                ? (n > 1 ? 1.0f - static_cast<float>(i) / static_cast<float>(n - 1) : 1.0f)
                : (n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.0f);
            const int ty = barBottom - static_cast<int>(frac * barMain);
            TickItem item;
            item.index = i;
            item.markFrom = glm::vec2(static_cast<float>(tickX), static_cast<float>(ty));
            item.markTo = glm::vec2(static_cast<float>(tickX + tickLen), static_cast<float>(ty));
            const int lw = advanceOf(bar.tickLabels[i], tickPx);
            RectI lblRect{tickX + tickLen + labelGap, ty - tickH / 2, lw, tickH};
            if (!categorical) {
                if (i == 0) lblRect.y = barBottom - lblRect.h + 1; // moveBottom(barBottom)
                else if (i == n - 1) lblRect.y = barTop;          // moveTop(barTop)
            }
            item.label = lblRect;
            lay.ticks.push_back(item);
        }
        if (!categorical) selectTickLabels(lay.ticks, bar.tickLabels, minGap, true);
        return lay;
    }

    // Horizontal layout.
    const int barX = pad;
    const int barY = pad + annotationH + titleH + gap;
    lay.size = Vec2I{barX + barMain + pad, barY + barCross + tickLen + tickH + pad};
    lay.panel = RectI{0, 0, lay.size.x, lay.size.y};
    lay.annotation = hasAnnotation ? RectI{barX, pad, barMain, titleH} : RectI{};
    lay.title = RectI{barX, pad + annotationH, barMain, titleH};
    lay.bar = RectI{barX, barY, barMain, barCross};

    // Tick marks at full density; labels thinned so neighbors never overlap.
    const int tickY = barY + barCross;
    lay.ticks.reserve(n);
    for (int i = 0; i < n; ++i) {
        const float frac = n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 0.0f;
        const int tx = barX + static_cast<int>(frac * barMain);
        TickItem item;
        item.index = i;
        item.markFrom = glm::vec2(static_cast<float>(tx), static_cast<float>(tickY));
        item.markTo = glm::vec2(static_cast<float>(tx), static_cast<float>(tickY + tickLen));
        const int lw = advanceOf(bar.tickLabels[i], tickPx);
        RectI lblRect{tx - lw / 2, tickY + tickLen, lw, tickH};
        if (!categorical) {
            if (i == 0) lblRect.x = barX;                            // moveLeft(barX)
            else if (i == n - 1) lblRect.x = barX + barMain - lw + 1; // moveRight(barX+barMain)
        }
        item.label = lblRect;
        lay.ticks.push_back(item);
    }
    if (!categorical) selectTickLabels(lay.ticks, bar.tickLabels, minGap, false);
    return lay;
}

namespace {

std::string elideText(const TextRaster& text, const std::string& s, float maxWidth, float px) {
    if (maxWidth <= 0.0f) return {};
    if (text.measure(s, px).width <= maxWidth) return s;
    const std::string ellipsis = "\xE2\x80\xA6"; // …
    std::string t = s;
    while (!t.empty() && text.measure(t + ellipsis, px).width > maxWidth)
        t = dropLastCodepoint(t);
    if (t.empty()) return {};
    return t + ellipsis;
}

static Color shadowFor(Color text) {
    // Dark halo lifts light text; light halo lifts dark text.
    const float lum = 0.2126f * text.r + 0.7152f * text.g + 0.0722f * text.b;
    const float s = (lum > 0.45f) ? 0.0f : 1.0f;
    return Color{s, s, s, 0.35f};
}

static void drawTextShadowed(PixelBuffer& img, const TextRaster& text,
                             float x, float baselineY, const std::string& s,
                             float px, Color color) {
    const Color sh = shadowFor(color);
    text.drawText(img, x + 1.0f, baselineY,     s, px, sh);
    text.drawText(img, x - 1.0f, baselineY,     s, px, sh);
    text.drawText(img, x,       baselineY + 1.0f, s, px, sh);
    text.drawText(img, x,       baselineY - 1.0f, s, px, sh);
    text.drawText(img, x,       baselineY,        s, px, color);
}

void drawCenteredText(PixelBuffer& img, const TextRaster& text, const RectI& rect,
                      const std::string& s, float px, Color color) {
    const auto ext = text.measure(s, px);
    const float x = rect.x + (rect.w - ext.width) * 0.5f;
    const float baseline = rect.y + (rect.h - (ext.ascent + ext.descent)) * 0.5f + ext.ascent;
    drawTextShadowed(img, text, x, baseline, s, px, color);
}

void drawTopLeftText(PixelBuffer& img, const TextRaster& text, const RectI& rect,
                     const std::string& s, float px, Color color) {
    const auto ext = text.measure(s, px);
    drawTextShadowed(img, text, static_cast<float>(rect.x), rect.y + ext.ascent, s, px, color);
}

// Rotated -90° text (reads bottom-to-top), centred on rect — the old
// QPainter path rendered to a temp image, rotated it, and blitted.
void drawRotatedText(PixelBuffer& img, const TextRaster& text, const RectI& rect,
                     const std::string& s, float px, Color color) {
    const auto ext = text.measure(s, px);
    const int pad = 2;
    const int tw = static_cast<int>(std::ceil(ext.width)) + 2 * pad;
    const int th = static_cast<int>(std::ceil(ext.ascent + ext.descent)) + 2 * pad;
    if (tw <= 0 || th <= 0) return;
    PixelBuffer tmp;
    tmp.width = tw;
    tmp.height = th;
    tmp.channels = 4;
    tmp.pixels.assign(static_cast<std::size_t>(tw) * th * 4, 0);
    drawTextShadowed(tmp, text, static_cast<float>(pad), pad + ext.ascent, s, px, color);

    const float cx = rect.x + rect.w * 0.5f;
    const float cy = rect.y + rect.h * 0.5f;
    for (int sy = 0; sy < th; ++sy) {
        for (int sx = 0; sx < tw; ++sx) {
            const std::size_t o = (static_cast<std::size_t>(sy) * tw + sx) * 4;
            const uint8_t a = tmp.pixels[o + 3];
            if (a == 0) continue;
            const int dx = static_cast<int>(std::lround(cx + (sy - th * 0.5f)));
            const int dy = static_cast<int>(std::lround(cy - (sx - tw * 0.5f)));
            raster2d::blendPixel(img, dx, dy,
                                 Color{tmp.pixels[o] / 255.0f, tmp.pixels[o + 1] / 255.0f,
                                       tmp.pixels[o + 2] / 255.0f, a / 255.0f});
        }
    }
}

} // namespace

PixelBuffer ColorbarOverlay::buildBarImage(float dpr, const ColorbarData& bar) const {
    const Layout lay = computeLayout(dpr, bar);
    PixelBuffer img;
    img.width = std::max(0, lay.size.x);
    img.height = std::max(0, lay.size.y);
    img.channels = 4;
    img.pixels.assign(static_cast<std::size_t>(img.width) * img.height * 4, 0);

    const ColorbarStyle& st = bar.style;

    // Background panel
    if (st.panelEnabled) {
        Color panel = st.panelColor;
        panel.a = std::clamp(st.panelOpacity, 0.0f, 1.0f);
        const float radius = static_cast<float>(static_cast<int>(4 * dpr));
        raster2d::fillRoundedRect(img, RectF{static_cast<float>(lay.panel.x), static_cast<float>(lay.panel.y),
                                             static_cast<float>(lay.panel.w), static_cast<float>(lay.panel.h)},
                                  radius, panel);
    }

    const float titlePx = fontPixelSize(st, FontKind::Title, dpr);
    const float tickPx = fontPixelSize(st, FontKind::Tick, dpr);
    const bool vertical = st.orientation == ColorbarStyle::Vertical;

    // Annotation line above the field name line
    if (!rectIsEmpty(lay.annotation)) {
        const std::string ann = annotationOf(bar);
        const float annMaxWidth = vertical ? static_cast<float>(lay.annotation.h)
                                           : static_cast<float>(lay.annotation.w);
        const std::string annElided = elideText(m_text, ann, annMaxWidth, titlePx);
        if (vertical) drawRotatedText(img, m_text, lay.annotation, annElided, titlePx, bar.textColor);
        else drawCenteredText(img, m_text, lay.annotation, annElided, titlePx, bar.textColor);
    }

    // Field name line with optional unit suffix
    const std::string displayTitle = displayNameOf(bar);
    const float titleMaxWidth = vertical ? static_cast<float>(lay.title.h)
                                         : static_cast<float>(lay.title.w);
    const std::string elided = elideText(m_text, displayTitle, titleMaxWidth, titlePx);
    if (vertical) drawRotatedText(img, m_text, lay.title, elided, titlePx, bar.textColor);
    else drawCenteredText(img, m_text, lay.title, elided, titlePx, bar.textColor);

    if (bar.categorical) {
        // Swatches instead of a gradient: one solid color per named category.
        const int swatchH = std::max(4, static_cast<int>(6 * dpr * st.tickFontScale));
        for (const TickItem& item : lay.ticks) {
            if (item.index >= static_cast<int>(bar.categoryColors.size())) continue;
            const Color col = bar.categoryColors[item.index];
            if (col.a <= 0.0f) continue; // the "+N more" summary row
            float x0 = std::min(item.markFrom.x, item.markTo.x);
            float x1 = std::max(item.markFrom.x, item.markTo.x);
            float y0 = std::min(item.markFrom.y, item.markTo.y);
            float y1 = std::max(item.markFrom.y, item.markTo.y);
            if (x1 - x0 < 1.0f) { x0 -= swatchH; x1 += swatchH; }
            if (y1 - y0 < 1.0f) { y0 -= swatchH; y1 += swatchH; }
            raster2d::fillRect(img, RectF{x0, y0, x1 - x0, y1 - y0}, col);
        }
    } else {
        // Gradient bar (vertical bars read bottom→min, top→max)
        const int bands = bar.bandCount > 1 ? bar.bandCount : 0;
        if (bands > 1) {
            // Discrete bands: draw N rectangles, each filled with the quantized color.
            for (int b = 0; b < bands; ++b) {
                float t0 = static_cast<float>(b) / static_cast<float>(bands);
                float t1 = static_cast<float>(b + 1) / static_cast<float>(bands);
                float tc = (static_cast<float>(b) + 0.5f) / static_cast<float>(bands);
                if (vertical) tc = 1.0f - tc;
                const Color col = sampleGradient(bar.stops, tc);
                RectI bandRect;
                if (vertical) {
                    const int y0 = lay.bar.y + static_cast<int>(t0 * lay.bar.h);
                    const int y1 = lay.bar.y + static_cast<int>(t1 * lay.bar.h);
                    bandRect = RectI{lay.bar.x, y0, lay.bar.w, y1 - y0};
                } else {
                    const int x0 = lay.bar.x + static_cast<int>(t0 * lay.bar.w);
                    const int x1 = lay.bar.x + static_cast<int>(t1 * lay.bar.w);
                    bandRect = RectI{x0, lay.bar.y, x1 - x0, lay.bar.h};
                }
                raster2d::fillRect(img, RectF{static_cast<float>(bandRect.x), static_cast<float>(bandRect.y),
                                              static_cast<float>(bandRect.w), static_cast<float>(bandRect.h)}, col);
            }
        } else if (!bar.stops.empty()) {
            if (vertical) {
                const int span = std::max(1, lay.bar.h - 1);
                for (int y = 0; y < lay.bar.h; ++y) {
                    const float frac = static_cast<float>(y) / static_cast<float>(span);
                    raster2d::fillRect(img, RectF{static_cast<float>(lay.bar.x), static_cast<float>(lay.bar.y + y),
                                                  static_cast<float>(lay.bar.w), 1.0f},
                                       sampleGradient(bar.stops, 1.0f - frac));
                }
            } else {
                const int span = std::max(1, lay.bar.w - 1);
                for (int x = 0; x < lay.bar.w; ++x) {
                    const float frac = static_cast<float>(x) / static_cast<float>(span);
                    raster2d::fillRect(img, RectF{static_cast<float>(lay.bar.x + x), static_cast<float>(lay.bar.y),
                                                  1.0f, static_cast<float>(lay.bar.h)},
                                       sampleGradient(bar.stops, frac));
                }
            }
        }
    }

    // Tick marks + thinned labels
    for (const TickItem& item : lay.ticks) {
        if (!bar.categorical)
            raster2d::drawLine(img, item.markFrom.x, item.markFrom.y, item.markTo.x, item.markTo.y, bar.textColor);
        if (rectIsEmpty(item.label)) continue;
        drawTopLeftText(img, m_text, item.label, bar.tickLabels[item.index], tickPx, bar.textColor);
    }

    return img;
}

namespace {
void appendFloat(std::string& s, float v, int precision) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.*f", precision, static_cast<double>(v));
    s += buf;
}
} // namespace

std::string ColorbarOverlay::barKey(float dpr, const ColorbarData& bar) {
    // Content hash: dpr + title + subtitle + units + stops (t + rgb) + ticks + style.
    // Position intentionally excluded: it is applied via the quad transform, so
    // drags reuse the cached texture instead of forcing a re-upload per frame.
    const ColorbarStyle& st = bar.style;
    std::string k = std::to_string(dpr) + "|" + bar.title + "|" + bar.subtitle
                + "|" + bar.units
                + "|" + std::to_string(static_cast<int>(st.orientation))
                + "|" + std::to_string(bar.bandCount)
                + "|" + st.fontFamily
                + "," + (st.fontBold ? "b1" : "b0")
                + "," + (st.fontItalic ? "i1" : "i0")
                + ","; appendFloat(k, st.fontScale, 3);
    k += ","; appendFloat(k, st.tickFontScale, 3);
    k += ","; appendFloat(k, st.lengthScale, 3);
    k += ","; appendFloat(k, st.thicknessScale, 3);
    k += std::string(",") + (st.panelEnabled ? "p1" : "p0");
    k += ","; appendFloat(k, st.panelOpacity, 3);
    k += ","; appendFloat(k, st.panelColor.r, 3);
    k += ","; appendFloat(k, st.panelColor.g, 3);
    k += ","; appendFloat(k, st.panelColor.b, 3);
    k += std::string(",") + (st.showAnnotation ? "a1" : "a0");
    k += ","; appendFloat(k, bar.textColor.r, 3);
    k += ","; appendFloat(k, bar.textColor.g, 3);
    k += ","; appendFloat(k, bar.textColor.b, 3);
    k += "|";
    for (const auto& s : bar.stops) {
        appendFloat(k, s.pos, 4); k += ":";
        appendFloat(k, s.r, 4); k += ",";
        appendFloat(k, s.g, 4); k += ",";
        appendFloat(k, s.b, 4); k += ";";
    }
    k += "|";
    for (const auto& lbl : bar.tickLabels) k += lbl + ";";
    if (bar.categorical) {
        k += "|cat";
        for (const auto& c : bar.categoryColors) {
            appendFloat(k, c.r, 3); k += ",";
            appendFloat(k, c.g, 3); k += ",";
            appendFloat(k, c.b, 3); k += ";";
        }
    }
    return k;
}

void ColorbarOverlay::drawSingleBar(float dpr, int deviceW, int deviceH,
                                    const ColorbarData& bar) {
    const std::string key = barKey(dpr, bar);
    TextureCache* cache = nullptr;
    for (auto& tc : cachedTextures_) {
        if (tc.valid && tc.key == key && tc.dpr == dpr) {
            cache = &tc;
            break;
        }
    }
    if (!cache) {
        for (auto& tc : cachedTextures_) {
            if (!tc.valid) { cache = &tc; break; }
        }
        if (!cache) {
            cachedTextures_.push_back({});
            cache = &cachedTextures_.back();
        }
        cache->image = buildBarImage(dpr, bar);
        cache->key = key;
        cache->dpr = dpr;
        if (cache->texId) glDeleteTextures(1, &cache->texId);
        glCreateTextures(GL_TEXTURE_2D, 1, &cache->texId);
        glTextureParameteri(cache->texId, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTextureParameteri(cache->texId, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTextureParameteri(cache->texId, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTextureParameteri(cache->texId, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        cache->w = cache->image.width;
        cache->h = cache->image.height;
        cache->valid = true;
        // Upload flipped vertically (image row 0 is the top).
        std::vector<uint8_t> flipped(cache->image.pixels.size());
        const std::size_t rowBytes = static_cast<std::size_t>(cache->w) * 4;
        for (int y = 0; y < cache->h; ++y) {
            const uint8_t* src = cache->image.pixels.data() + static_cast<std::size_t>(cache->h - 1 - y) * rowBytes;
            std::memcpy(flipped.data() + static_cast<std::size_t>(y) * rowBytes, src, rowBytes);
        }
        glTextureStorage2D(cache->texId, 1, GL_RGBA8, cache->w, cache->h);
        glTextureSubImage2D(cache->texId, 0, 0, 0, cache->w, cache->h, GL_RGBA, GL_UNSIGNED_BYTE, flipped.data());
        glBindTextureUnit(0, cache->texId);
    } else {
        glBindTextureUnit(0, cache->texId);
    }

    // Position in clip space (fractional mapping so viewport and screenshot
    // override targets show identical relative placement).
    const glm::vec2 o = barOrigin(dpr, deviceW, deviceH, bar);
    const int px = static_cast<int>(std::lround(o.x));
    const int py = static_cast<int>(std::lround(o.y));
    const float left = (2.0f * px / deviceW) - 1.0f;
    const float right = (2.0f * (px + cache->w) / deviceW) - 1.0f;
    const float top = 1.0f - (2.0f * py / deviceH);
    const float bottom = 1.0f - (2.0f * (py + cache->h) / deviceH);

    const float verts[6][4] = {
        {left,  bottom, 0.0f, 0.0f},
        {right, bottom, 1.0f, 0.0f},
        {left,  top,    0.0f, 1.0f},
        {left,  top,    0.0f, 1.0f},
        {right, bottom, 1.0f, 0.0f},
        {right, top,    1.0f, 1.0f},
    };

    GLStateGuard guard;
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glViewport(0, 0, deviceW, deviceH);
    glUseProgram(program_);
    glUniform1i(samplerLoc_, 0);
    glBindVertexArray(vao_);
    glNamedBufferData(vbo_, sizeof(verts), verts, GL_DYNAMIC_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    glUseProgram(0);
}

void ColorbarOverlay::drawBars(float dpr, int deviceW, int deviceH,
                               const std::vector<ColorbarData>& bars) {
    if (!isInitialized() || deviceW <= 0 || deviceH <= 0) return;

    for (const auto& bar : bars) {
        if (!bar.visible || bar.title.empty()) continue;
        // Categorical legends carry no gradient stops; they render swatches.
        if (!bar.categorical && bar.stops.empty()) continue;
        drawSingleBar(dpr, deviceW, deviceH, bar);
    }
}

int ColorbarOverlay::barIndexAt(float dpr, int deviceW, int deviceH,
                                const std::vector<ColorbarData>& bars, int px, int py) const {
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        const auto& bar = bars[i];
        if (!bar.visible || bar.title.empty()) continue;
        if (!bar.categorical && bar.stops.empty()) continue;
        const RectF rect = barRectAt(dpr, deviceW, deviceH, bar);
        if (px >= rect.x && px < rect.x + rect.w && py >= rect.y && py < rect.y + rect.h) return i;
    }
    return -1;
}

RectF ColorbarOverlay::barRectAt(float dpr, int deviceW, int deviceH,
                                 const ColorbarData& bar) const {
    const Vec2I sz = computeLayout(dpr, bar).size;
    const glm::vec2 o = barOrigin(dpr, deviceW, deviceH, bar);
    return RectF{o.x, o.y, static_cast<float>(sz.x), static_cast<float>(sz.y)};
}
