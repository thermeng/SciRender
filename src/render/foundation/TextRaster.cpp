#include "render/foundation/TextRaster.h"

#include "render/foundation/Raster2d.h"

#include <stb_truetype.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

// Minimal UTF-8 decode; invalid bytes pass through as their own codepoint.
struct Utf8Decoder {
    const uint8_t* data;
    std::size_t size;
    std::size_t pos = 0;

    bool next(int& codepoint) {
        if (pos >= size) return false;
        const uint8_t c = data[pos++];
        if (c < 0x80) { codepoint = c; return true; }
        int cp = 0;
        int extra = 0;
        if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { codepoint = c; return true; }
        for (int i = 0; i < extra; ++i) {
            if (pos >= size || (data[pos] & 0xC0) != 0x80) { codepoint = c; return true; }
            cp = (cp << 6) | (data[pos++] & 0x3F);
        }
        codepoint = cp;
        return true;
    }
};

} // namespace

TextRaster::TextRaster() : m_font(std::make_unique<stbtt_fontinfo>()) {}

TextRaster::~TextRaster() = default;

bool TextRaster::init(std::span<const uint8_t> ttfBytes) {
    m_ready = false;
    if (ttfBytes.empty()) return false;
    m_bytes.assign(ttfBytes.begin(), ttfBytes.end());
    const int ok = stbtt_InitFont(m_font.get(), m_bytes.data(), 0);
    m_ready = ok != 0;
    return m_ready;
}

TextRaster::Extent TextRaster::measure(std::string_view text, float pixelSize) const {
    Extent ext;
    if (!m_ready || pixelSize <= 0.0f) return ext;
    const float scale = stbtt_ScaleForPixelHeight(m_font.get(), pixelSize);
    int ascent = 0, descent = 0, lineGap = 0;
    stbtt_GetFontVMetrics(m_font.get(), &ascent, &descent, &lineGap);
    ext.ascent = ascent * scale;
    ext.descent = -descent * scale;

    Utf8Decoder dec{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
    int cp = 0;
    int prevGlyph = 0;
    while (dec.next(cp)) {
        const int glyph = stbtt_FindGlyphIndex(m_font.get(), cp);
        if (prevGlyph) ext.width += stbtt_GetGlyphKernAdvance(m_font.get(), prevGlyph, glyph) * scale;
        int advance = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(m_font.get(), glyph, &advance, &lsb);
        ext.width += advance * scale;
        prevGlyph = glyph;
    }
    return ext;
}

void TextRaster::drawText(PixelBuffer& img, float x, float baselineY, std::string_view text,
                          float pixelSize, Color color) const {
    if (!m_ready || pixelSize <= 0.0f || img.channels < 4) return;
    const float scale = stbtt_ScaleForPixelHeight(m_font.get(), pixelSize);
    // 3x oversample for crisper small text (colorbar labels/ticks).
    const int os = 3;
    const float osScale = scale * os;

    Utf8Decoder dec{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
    float penX = x;
    int cp = 0;
    int prevGlyph = 0;
    while (dec.next(cp)) {
        const int glyph = stbtt_FindGlyphIndex(m_font.get(), cp);
        if (prevGlyph) penX += stbtt_GetGlyphKernAdvance(m_font.get(), prevGlyph, glyph) * scale;
        int advance = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(m_font.get(), glyph, &advance, &lsb);
        if (glyph != 0) {
            int w = 0, h = 0, xoff = 0, yoff = 0;
            unsigned char* bitmap = stbtt_GetGlyphBitmap(m_font.get(), osScale, osScale, glyph, &w, &h, &xoff, &yoff);
            if (bitmap) {
                const int dstX = static_cast<int>(std::floor(penX + xoff / static_cast<float>(os)));
                const int dstY = static_cast<int>(std::floor(baselineY + yoff / static_cast<float>(os)));
                const int dw = (w + os - 1) / os;
                const int dh = (h + os - 1) / os;
                for (int row = 0; row < dh; ++row) {
                    for (int col = 0; col < dw; ++col) {
                        float cov = 0.0f;
                        int samples = 0;
                        for (int sy = 0; sy < os; ++sy) {
                            const int srcY = row * os + sy;
                            if (srcY >= h) continue;
                            for (int sx = 0; sx < os; ++sx) {
                                const int srcX = col * os + sx;
                                if (srcX >= w) continue;
                                cov += bitmap[srcY * w + srcX] / 255.0f;
                                ++samples;
                            }
                        }
                        if (samples == 0) continue;
                        cov = cov / static_cast<float>(samples);
                        // slight gamma lift to keep small text from looking washed out
                        cov = std::pow(cov, 1.0f / 1.1f);
                        if (cov <= 0.003f) continue;
                        Color c = color;
                        c.a *= std::min(1.0f, cov);
                        raster2d::blendPixel(img, dstX + col, dstY + row, c);
                    }
                }
                stbtt_FreeBitmap(bitmap, nullptr);
            }
        }
        penX += advance * scale;
        prevGlyph = glyph;
    }
}
