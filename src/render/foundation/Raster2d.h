#pragma once

// Minimal software 2D rasterizer over PixelBuffer: the operations the
// colorbar/gizmo QPainter code actually used (solid fills, rounded-rect
// panel, 1px lines). Straight-alpha source-over blending.

#include "render/foundation/host_services.h"

#include <algorithm>
#include <cmath>

namespace raster2d {

inline void blendPixel(PixelBuffer& img, int x, int y, Color c) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height || img.channels < 4) return;
    const std::size_t o = (static_cast<std::size_t>(y) * img.width + x) * 4;
    const float sa = std::clamp(c.a, 0.0f, 1.0f);
    const float ia = 1.0f - sa;
    img.pixels[o + 0] = static_cast<uint8_t>(std::lround(c.r * 255.0f * sa + img.pixels[o + 0] * ia));
    img.pixels[o + 1] = static_cast<uint8_t>(std::lround(c.g * 255.0f * sa + img.pixels[o + 1] * ia));
    img.pixels[o + 2] = static_cast<uint8_t>(std::lround(c.b * 255.0f * sa + img.pixels[o + 2] * ia));
    img.pixels[o + 3] = static_cast<uint8_t>(std::lround(255.0f * sa + img.pixels[o + 3] * ia));
}

inline void fillRect(PixelBuffer& img, RectF r, Color c) {
    const int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
    const int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
    const int x1 = std::min(img.width, static_cast<int>(std::ceil(r.x + r.w)));
    const int y1 = std::min(img.height, static_cast<int>(std::ceil(r.y + r.h)));
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            blendPixel(img, x, y, c);
}

inline void fillRoundedRect(PixelBuffer& img, RectF r, float radius, Color c) {
    const float rad = std::max(0.0f, std::min(radius, std::min(r.w, r.h) * 0.5f));
    const int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
    const int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
    const int x1 = std::min(img.width, static_cast<int>(std::ceil(r.x + r.w)));
    const int y1 = std::min(img.height, static_cast<int>(std::ceil(r.y + r.h)));
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            if (rad <= 0.0f) { blendPixel(img, x, y, c); continue; }
            const float cx = std::clamp(px, r.x + rad, r.x + r.w - rad);
            const float cy = std::clamp(py, r.y + rad, r.y + r.h - rad);
            const float dx = px - cx, dy = py - cy;
            if (dx * dx + dy * dy <= rad * rad) blendPixel(img, x, y, c);
        }
    }
}

inline void drawLine(PixelBuffer& img, float x0f, float y0f, float x1f, float y1f, Color c) {
    int x0 = static_cast<int>(std::lround(x0f)), y0 = static_cast<int>(std::lround(y0f));
    const int x1 = static_cast<int>(std::lround(x1f)), y1 = static_cast<int>(std::lround(y1f));
    const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0);
    const int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        blendPixel(img, x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

} // namespace raster2d
