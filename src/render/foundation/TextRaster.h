#pragma once

// Software text rasterization over PixelBuffer via stb_truetype.
// One regular face (host supplies TTF bytes). No font -> drawText is a
// no-op and measure returns zero extents (labels degrade, never crash).

#include "render/foundation/host_services.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

struct stbtt_fontinfo;

class TextRaster {
public:
    TextRaster();
    ~TextRaster();
    TextRaster(const TextRaster&) = delete;
    TextRaster& operator=(const TextRaster&) = delete;

    bool init(std::span<const uint8_t> ttfBytes);
    bool ready() const { return m_ready; }

    struct Extent {
        float width = 0;
        float ascent = 0;
        float descent = 0;
    };
    Extent measure(std::string_view text, float pixelSize) const;

    // Draws text with its baseline at baselineY (image pixel coords,
    // origin top-left). Blends glyph coverage with the given color.
    void drawText(PixelBuffer& img, float x, float baselineY, std::string_view text,
                  float pixelSize, Color color) const;

private:
    std::vector<uint8_t> m_bytes;
    std::unique_ptr<stbtt_fontinfo> m_font;
    bool m_ready = false;
};
