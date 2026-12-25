#pragma once
// GPU-composited colorbar overlay. Each colorbar is drawn independently at its
// own draggable position so users can move any colorbar anywhere on the viewport.
//
// Rasterization is software (PixelBuffer via TextRaster/Raster2d); the
// result is uploaded as a texture and composited as a quad.

#include "render/foundation/TextRaster.h"
#include "render/foundation/gl_raii.h"
#include "render/foundation/host_services.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Visual styling for one colorbar. Defaults reproduce the legacy look.
// NOTE: fontFamily/fontBold/fontItalic are accepted no-ops (single bundled
// face) — see the Qt-free design spec. Values still round-trip.
struct ColorbarStyle {
    enum Orientation { Horizontal = 0, Vertical = 1 };
    Orientation orientation = Horizontal;
    std::string fontFamily;
    bool fontBold = false;
    bool fontItalic = false;
    float fontScale = 1.0f;      // title/annotation font size
    float tickFontScale = 1.0f;  // tick label font size (independent of title)
    float lengthScale = 1.0f;    // bar size along its main axis
    float thicknessScale = 1.0f; // bar cross-axis thickness
    bool panelEnabled = false;   // background scrim behind the whole bar
    float panelOpacity = 0.55f;  // 0..1, used when panelEnabled
    Color panelColor{0.21f, 0.21f, 0.21f, 1.0f}; // host theme color; core default
    bool showAnnotation = true;  // "[Scalar]"-type line above the field name
};

struct GradientStop {
    float pos = 0.0f;
    float r = 1.0f, g = 1.0f, b = 1.0f;
};

struct ColorbarData {
    std::string title;
    std::string subtitle;
    std::string units; // optional unit suffix rendered as "(unit)" after the title
    std::vector<GradientStop> stops;
    std::vector<std::string> tickLabels;
    bool visible = false;
    float fracX = 1.0f; // 0 = left, 1 = right
    float fracY = 1.0f; // 0 = top, 1 = bottom
    int bandCount = 0; // 0 = continuous gradient, >1 = discrete bands
    // Categorical legend: tickLabels hold category names and categoryColors
    // holds one swatch color per label (alpha 0 = no swatch, summary row).
    // No gradient, ticks or numeric range.
    bool categorical = false;
    std::vector<Color> categoryColors;
    Color textColor{1, 1, 1, 1};
    ColorbarStyle style;
};

class ColorbarOverlay {
public:
    ColorbarOverlay() = default;
    ~ColorbarOverlay() { shutdown(); }

    bool init(std::span<const uint8_t> fontBytes);
    bool init() { return init({}); }
    // Font-only init (no GL): layout/rasterization work without a context.
    void setFontBytes(std::span<const uint8_t> fontBytes) { m_text.init(fontBytes); }
    void shutdown();
    bool isInitialized() const { return program_.has(); }

    void drawBars(float dpr, int deviceW, int deviceH,
                  const std::vector<ColorbarData>& bars);

    // Returns the index of the bar at pixel (px,py), or -1 if none
    int barIndexAt(float dpr, int deviceW, int deviceH,
                   const std::vector<ColorbarData>& bars, int px, int py) const;

    RectF barRectAt(float dpr, int deviceW, int deviceH,
                    const ColorbarData& bar) const;

    // Canonical placement helpers shared by paint, hit-test and drag: fraction
    // is clamped to finite [0,1]; bar is pinned inside the device rect so an
    // off-screen persisted state can never make a bar unreachable.
    static float sanitizeFrac(float v, float fallback = 1.0f) {
        if (!std::isfinite(v)) return fallback;
        return std::clamp(v, 0.0f, 1.0f);
    }
    glm::vec2 barOrigin(float dpr, int deviceW, int deviceH,
                        const ColorbarData& bar) const;

    void markDirty();

    // Layout + rasterization, public for tests (golden capture) and reuse.
    // All layout values are device pixels; the layout is the single source
    // of truth so painted and hit-tested rects can never desync.
    struct TickItem {
        int index = 0;
        glm::vec2 markFrom{0, 0};
        glm::vec2 markTo{0, 0};
        RectI label; // empty (w/h 0) when the label is thinned out
    };
    struct Layout {
        Vec2I size;
        RectI panel;
        RectI annotation; // empty when the annotation line is hidden
        RectI title;      // field name line
        RectI bar;
        std::vector<TickItem> ticks;
    };
    Layout computeLayout(float dpr, const ColorbarData& bar) const;
    PixelBuffer buildBarImage(float dpr, const ColorbarData& bar) const;

private:
    void drawSingleBar(float dpr, int deviceW, int deviceH,
                       const ColorbarData& bar);

    static void selectTickLabels(std::vector<TickItem>& ticks,
                                 const std::vector<std::string>& labels, int minGap, bool vertical);

    GlProgram program_;
    GlVao vao_;
    GlBuffer vbo_;
    GLint samplerLoc_ = -1;

    bool buildProgram();
    TextRaster m_text;

    // Per-texture cache keyed by full bar content
    // (title+subtitle+units+stops+ticks+style+dpr); position is applied at quad
    // level so dragging never re-uploads textures.
    struct TextureCache {
        PixelBuffer image;
        GLuint texId = 0;
        int w = 0, h = 0;
        bool valid = false;
        std::string key;
        float dpr = 0.f;
    };
    std::vector<TextureCache> cachedTextures_;
    static std::string barKey(float dpr, const ColorbarData& bar);
};
