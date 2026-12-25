#include "render/overlays/screenshot_capture.h"

#include "render/foundation/host_services.h"

#include <stb_image_write.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <cstring>
#include <vector>

namespace {

bool endsWithCI(const std::string& s, const char* suffix) {
    const std::size_t n = std::strlen(suffix);
    if (s.size() < n) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char a = static_cast<unsigned char>(s[s.size() - n + i]);
        const unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}

std::string hex32(unsigned int v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%x", v);
    return buf;
}

} // namespace

bool saveImageFile(const std::string& path, const PixelBuffer& img, int jpegQuality) {
    if (path.empty() || img.width <= 0 || img.height <= 0) return false;
    if (img.channels != 3 && img.channels != 4) return false;
    const std::size_t need = static_cast<std::size_t>(img.width) * img.height * img.channels;
    if (img.pixels.size() < need) return false;

    // Encode to memory, then write via a UTF-8 path (stb's filename APIs
    // are ANSI on Windows and would mangle non-ASCII names).
    struct MemWriter { std::vector<uint8_t> bytes; };
    MemWriter mw;
    auto writeFn = [](void* ctx, void* data, int size) {
        auto* m = static_cast<MemWriter*>(ctx);
        auto* b = static_cast<const uint8_t*>(data);
        m->bytes.insert(m->bytes.end(), b, b + size);
    };

    int ok = 0;
    if (endsWithCI(path, ".png")) {
        ok = stbi_write_png_to_func(writeFn, &mw, img.width, img.height, img.channels,
                                    img.pixels.data(), img.width * img.channels);
    } else if (endsWithCI(path, ".jpg") || endsWithCI(path, ".jpeg")) {
        if (img.channels == 4) {
            std::vector<uint8_t> rgb(static_cast<std::size_t>(img.width) * img.height * 3);
            for (std::size_t i = 0, o = 0; i + 3 < img.pixels.size() && o + 2 < rgb.size(); i += 4, o += 3) {
                rgb[o] = img.pixels[i];
                rgb[o + 1] = img.pixels[i + 1];
                rgb[o + 2] = img.pixels[i + 2];
            }
            ok = stbi_write_jpg_to_func(writeFn, &mw, img.width, img.height, 3, rgb.data(), jpegQuality);
        } else {
            ok = stbi_write_jpg_to_func(writeFn, &mw, img.width, img.height, 3, img.pixels.data(), jpegQuality);
        }
    } else if (endsWithCI(path, ".bmp")) {
        ok = stbi_write_bmp_to_func(writeFn, &mw, img.width, img.height, img.channels,
                                    img.pixels.data());
    } else {
        return false;
    }
    if (ok != 1 || mw.bytes.empty()) return false;

    std::ofstream out(utf8Path(path), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(mw.bytes.data()),
              static_cast<std::streamsize>(mw.bytes.size()));
    return out.good();
}

// ---------------------------------------------------------------------------
// Persistent FBO helpers
// ---------------------------------------------------------------------------
void ScreenshotCapture::ensureDisplayFbo(int w, int h, int samples) {
    if (w <= 0 || h <= 0) return;

    if (m_displayW == w && m_displayH == h && m_displaySamples == samples && m_displayFbo.has())
        return;

    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

    m_displayFbo.reset();
    m_displayColor.reset();
    m_displayDepth.reset();

    m_displayW = w;
    m_displayH = h;
    m_displaySamples = samples;

    // Use 32F depth on both display and peel so Blit depth src/dst formats
    // match (spec requires same internalFormat, otherwise INVALID_OPERATION
    // and prevDepth samples 0 → layer 0 discards everything).
    GLenum depthFormat = GLAD_GL_ARB_depth_buffer_float ? GL_DEPTH32F_STENCIL8 : GL_DEPTH24_STENCIL8;

    GLenum colorFormat = GL_SRGB8_ALPHA8; // sRGB-capable so FRAMEBUFFER_SRGB converts linear→sRGB
    glGenRenderbuffers(1, m_displayColor.ptr());
    glBindRenderbuffer(GL_RENDERBUFFER, m_displayColor);
    if (samples > 0)
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, colorFormat, w, h);
    else
        glRenderbufferStorage(GL_RENDERBUFFER, colorFormat, w, h);

    glGenRenderbuffers(1, m_displayDepth.ptr());
    glBindRenderbuffer(GL_RENDERBUFFER, m_displayDepth);
    if (samples > 0)
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, depthFormat, w, h);
    else
        glRenderbufferStorage(GL_RENDERBUFFER, depthFormat, w, h);

    glGenFramebuffers(1, m_displayFbo.ptr());
    glBindFramebuffer(GL_FRAMEBUFFER, m_displayFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_displayColor);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_displayDepth);

    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        logMsg(LogLevel::Warning, "Display FBO incomplete: " + hex32(status));
        m_displayFbo.reset();
        m_displayColor.reset();
        m_displayDepth.reset();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
}

void ScreenshotCapture::ensureScreenshotFbo(int w, int h, int samples) {
    if (w <= 0 || h <= 0) return;

    if (m_screenshotW == w && m_screenshotH == h && m_screenshotSamples == samples && m_screenshotFbo.has())
        return;

    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

    m_screenshotFbo.reset();
    m_screenshotColor.reset();
    m_screenshotDepth.reset();

    m_screenshotW = w;
    m_screenshotH = h;
    m_screenshotSamples = samples;

    GLenum depthFormat = GLAD_GL_ARB_depth_buffer_float ? GL_DEPTH32F_STENCIL8 : GL_DEPTH24_STENCIL8;
    GLenum colorFormat = GL_SRGB8_ALPHA8;

    glGenRenderbuffers(1, m_screenshotColor.ptr());
    glBindRenderbuffer(GL_RENDERBUFFER, m_screenshotColor);
    if (samples > 0)
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, colorFormat, w, h);
    else
        glRenderbufferStorage(GL_RENDERBUFFER, colorFormat, w, h);

    glGenRenderbuffers(1, m_screenshotDepth.ptr());
    glBindRenderbuffer(GL_RENDERBUFFER, m_screenshotDepth);
    if (samples > 0)
        glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, depthFormat, w, h);
    else
        glRenderbufferStorage(GL_RENDERBUFFER, depthFormat, w, h);

    glGenFramebuffers(1, m_screenshotFbo.ptr());
    glBindFramebuffer(GL_FRAMEBUFFER, m_screenshotFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_screenshotColor);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_screenshotDepth);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        logMsg(LogLevel::Warning, "Screenshot FBO incomplete: " + hex32(glCheckFramebufferStatus(GL_FRAMEBUFFER)));
        m_screenshotFbo.reset();
        m_screenshotColor.reset();
        m_screenshotDepth.reset();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
}

void ScreenshotCapture::ensureResolveFbo(int w, int h) {
    if (w <= 0 || h <= 0) return;

    if (m_resolveW == w && m_resolveH == h && m_resolveFbo.has())
        return;

    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);

    m_resolveFbo.reset();
    m_resolveColor.reset();

    m_resolveW = w;
    m_resolveH = h;

    glGenRenderbuffers(1, m_resolveColor.ptr());
    glBindRenderbuffer(GL_RENDERBUFFER, m_resolveColor);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h);

    glGenFramebuffers(1, m_resolveFbo.ptr());
    glBindFramebuffer(GL_FRAMEBUFFER, m_resolveFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_resolveColor);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        logMsg(LogLevel::Warning, "Resolve FBO incomplete: " + hex32(glCheckFramebufferStatus(GL_FRAMEBUFFER)));
        m_resolveFbo.reset();
        m_resolveColor.reset();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
}

// ---------------------------------------------------------------------------
// PBO double-buffer for async readback
// ---------------------------------------------------------------------------
void ScreenshotCapture::ensurePbos(size_t bytes) {
    if (m_pboCapacity >= bytes && m_pbo[0].has() && m_pbo[1].has())
        return;

    destroyPbos();
    m_pboCapacity = bytes;
    m_pboReady = false;

    for (int i = 0; i < 2; ++i) {
        GLuint id = 0;
        glGenBuffers(1, &id);
        m_pbo[i].reset(id);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[i]);
        glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_STREAM_READ);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}

void ScreenshotCapture::destroyPbos() {
    m_pbo[0].reset();
    m_pbo[1].reset();
    m_pboCapacity = 0;
    m_pboReady = false;
}

// ---------------------------------------------------------------------------
// GL state save/restore (complete)
// ---------------------------------------------------------------------------
ScreenshotCapture::GlState ScreenshotCapture::saveState() {
    GlState s;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &s.readFboBinding);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &s.drawFboBinding);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &s.fboBinding);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &s.activeTexture);
    glGetIntegerv(GL_READ_BUFFER, &s.readBuffer);
    glGetIntegerv(GL_PACK_ALIGNMENT, &s.packAlignment);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &s.pboBinding);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &s.textureBinding2D);
    glGetIntegerv(GL_VIEWPORT, s.viewport);
    glGetIntegerv(GL_SCISSOR_BOX, s.scissorBox);
    s.depthTest = glIsEnabled(GL_DEPTH_TEST);
    s.blend = glIsEnabled(GL_BLEND);
    s.cullFace = glIsEnabled(GL_CULL_FACE);
    s.scissorTest = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_DEPTH_FUNC, &s.depthFunc);
    glGetIntegerv(GL_DEPTH_WRITEMASK, &s.depthMask);
    glGetIntegerv(GL_BLEND_SRC, &s.blendSrc);
    glGetIntegerv(GL_BLEND_DST, &s.blendDst);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &s.blendEquationRgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &s.blendEquationAlpha);
    glGetIntegerv(GL_POLYGON_MODE, &s.polygonMode);
    glGetIntegerv(GL_CURRENT_PROGRAM, &s.currentProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &s.vertexArrayBinding);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &s.elementArrayBuffer);
    s.stencilTest = glIsEnabled(GL_STENCIL_TEST);
    s.framebufferSrgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    glGetIntegerv(GL_DEPTH_FUNC, &s.depthFunc);
    if (GLAD_GL_ARB_clip_control) {
        glGetIntegerv(GL_CLIP_ORIGIN, &s.clipControlLower);
        glGetIntegerv(GL_CLIP_DEPTH_MODE, &s.clipControlDepth);
    }
    return s;
}

void ScreenshotCapture::restoreState(const GlState& s) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, s.readFboBinding);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, s.drawFboBinding);
    glBindFramebuffer(GL_FRAMEBUFFER, s.fboBinding);
    glActiveTexture(s.activeTexture);
    glReadBuffer(s.readBuffer);
    glPixelStorei(GL_PACK_ALIGNMENT, s.packAlignment);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, s.pboBinding);
    glBindTexture(GL_TEXTURE_2D, s.textureBinding2D);
    glViewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    glScissor(s.scissorBox[0], s.scissorBox[1], s.scissorBox[2], s.scissorBox[3]);
    if (s.depthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (s.blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (s.cullFace) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (s.scissorTest) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    glDepthFunc(s.depthFunc);
    glDepthMask(static_cast<GLboolean>(s.depthMask));
    glBlendFunc(s.blendSrc, s.blendDst);
    glBlendEquationSeparate(s.blendEquationRgb, s.blendEquationAlpha);
    glPolygonMode(GL_FRONT_AND_BACK, static_cast<GLenum>(s.polygonMode));
    glUseProgram(s.currentProgram);
    glBindVertexArray(s.vertexArrayBinding);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s.elementArrayBuffer);
    if (s.stencilTest) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
    if (s.framebufferSrgb) glEnable(GL_FRAMEBUFFER_SRGB); else glDisable(GL_FRAMEBUFFER_SRGB);
    if (GLAD_GL_ARB_clip_control) glClipControl(s.clipControlLower, s.clipControlDepth);
}

// ---------------------------------------------------------------------------
// Main readback + save
// ---------------------------------------------------------------------------
PixelBuffer ScreenshotCapture::readFboToPixels(GLuint fboId, int w, int h, int samples,
                                               bool transparent) {
    PixelBuffer out;
    if (fboId == 0 || w <= 0 || h <= 0) return out;

    const bool readTransparent = transparent;
    const int channels = readTransparent ? 4 : 3;
    const GLenum format = readTransparent ? GL_RGBA : GL_RGB;

    GlState state = saveState();

    // --- MSAA resolve: blit to non-MSAA FBO if source is multisampled ---
    GLuint readFboId = fboId;
    if (samples > 0) {
        ensureResolveFbo(w, h);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fboId);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_resolveFbo);
        glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        readFboId = m_resolveFbo;
    }

    glFinish();

    // --- Readback ---
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFboId);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    const size_t rawRow = static_cast<size_t>(w) * channels;
    const size_t rawSize = rawRow * static_cast<size_t>(h);

    std::vector<unsigned char> raw(rawSize, 0);
    glReadPixels(0, 0, w, h, format, GL_UNSIGNED_BYTE, raw.data());

    // --- Restore GL state ---
    restoreState(state);

    // --- Flip vertically (GL origin is bottom-left), tightly packed ---
    out.width = w;
    out.height = h;
    out.channels = channels;
    out.pixels.assign(rawRow * static_cast<std::size_t>(h), 0);
    for (int y = 0; y < h; ++y) {
        std::memcpy(out.pixels.data() + static_cast<std::size_t>(y) * rawRow,
                    raw.data() + static_cast<std::size_t>(h - 1 - y) * rawRow, rawRow);
    }
    return out;
}

ScreenshotCapture::Result ScreenshotCapture::readFboAndSave(
    GLuint fboId, int w, int h, int samples,
    bool transparent, const std::string& path) {

    Result result;
    result.savedPath = path;

    if (fboId == 0 || path.empty() || w <= 0 || h <= 0)
        return result;

    const bool isPng  = endsWithCI(path, ".png");
    const bool isJpeg = endsWithCI(path, ".jpg") || endsWithCI(path, ".jpeg");
    const bool isBmp  = endsWithCI(path, ".bmp");
    if (!isPng && !isJpeg && !isBmp) {
        logMsg(LogLevel::Warning, "Screenshot unsupported format: " + path);
        return result;
    }

    const bool readTransparent = isPng && transparent;

    const PixelBuffer img = readFboToPixels(fboId, w, h, samples, readTransparent);
    if (img.pixels.empty()) return result;

    result.success = saveImageFile(path, img);
    if (!result.success) {
        logMsg(LogLevel::Warning, "Screenshot save failed: " + path);
    }
    return result;
}

// ---------------------------------------------------------------------------
// Cleanup
// ---------------------------------------------------------------------------
void ScreenshotCapture::destroyAll() {
    m_displayFbo.reset();
    m_displayColor.reset();
    m_displayDepth.reset();
    m_displayW = m_displayH = m_displaySamples = 0;

    m_screenshotFbo.reset();
    m_screenshotColor.reset();
    m_screenshotDepth.reset();
    m_screenshotW = m_screenshotH = m_screenshotSamples = 0;

    m_resolveFbo.reset();
    m_resolveColor.reset();
    m_resolveW = m_resolveH = 0;

    destroyPbos();
}


