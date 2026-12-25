#include "render/overlays/AviMjpegWriter.h"

#include <algorithm>

namespace {
constexpr uint32_t kAvifHasIndex = 0x10;
constexpr uint32_t kIdxKeyframe = 0x10;
} // namespace

void AviMjpegWriter::writeRaw(const char* data, std::size_t size) {
    m_file.write(data, static_cast<std::streamsize>(size));
}

void AviMjpegWriter::writeU32(uint32_t v) {
    const char b[4] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
                       static_cast<char>((v >> 16) & 0xFF), static_cast<char>((v >> 24) & 0xFF)};
    writeRaw(b, 4);
}

void AviMjpegWriter::writeU16(uint16_t v) {
    const char b[2] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF)};
    writeRaw(b, 2);
}

std::int64_t AviMjpegWriter::pos() {
    return static_cast<std::int64_t>(m_file.tellp());
}

bool AviMjpegWriter::open(const std::string& path, int width, int height, double fps) {
    close();
    m_path = path;
    m_file.open(utf8Path(path), std::ios::binary | std::ios::trunc);
    if (!m_file.is_open()) {
        m_error = "Cannot open " + path + " for writing";
        return false;
    }

    m_width = width;
    m_height = height;
    m_fps = fps > 0 ? fps : 1.0;
    m_frameCount = 0;
    m_maxChunk = 0;
    m_moviDataSize = 0;
    m_failed = false;
    m_error.clear();
    m_frameSizes.clear();
    m_frameOffsets.clear();

    // ---- RIFF 'AVI ' ----
    writeRaw("RIFF", 4);
    writeU32(0); // patched in finalize()
    writeRaw("AVI ", 4);

    // ---- LIST 'hdrl' ----
    writeRaw("LIST", 4);
    writeU32(192);
    writeRaw("hdrl", 4);

    // 'avih' MainAVIHeader (56 bytes)
    writeRaw("avih", 4);
    writeU32(56);
    const uint32_t usecPerFrame = uint32_t(1.0e6 / m_fps);
    writeU32(usecPerFrame);
    writeU32(0);
    writeU32(0);
    writeU32(kAvifHasIndex);
    m_avihFramesPos = pos();
    writeU32(0); // dwTotalFrames (patched)
    writeU32(0);
    writeU32(1);
    m_avihSuggestedPos = pos();
    writeU32(0); // dwSuggestedBufferSize (patched)
    writeU32(uint32_t(width));
    writeU32(uint32_t(height));
    writeU32(0); writeU32(0); writeU32(0); writeU32(0);

    // ---- LIST 'strl' ----
    writeRaw("LIST", 4);
    writeU32(116);
    writeRaw("strl", 4);

    // 'strh' AVIStreamHeader (56 bytes)
    writeRaw("strh", 4);
    writeU32(56);
    writeRaw("vids", 4);
    writeRaw("MJPG", 4);
    writeU32(0);
    writeU16(0);
    writeU16(0);
    writeU32(0);
    writeU32(1);
    writeU32(uint32_t(m_fps + 0.5));
    writeU32(0);
    m_strhLengthPos = pos();
    writeU32(0); // dwLength (patched)
    m_strhSuggestedPos = pos();
    writeU32(0); // dwSuggestedBufferSize (patched)
    writeU32(0xFFFFFFFF);
    writeU32(0);
    writeU16(0); writeU16(0);
    writeU16(uint16_t(width)); writeU16(uint16_t(height));

    // 'strf' BITMAPINFOHEADER (40 bytes)
    writeRaw("strf", 4);
    writeU32(40);
    writeU32(40);
    writeU32(uint32_t(width));
    writeU32(uint32_t(height));
    writeU16(1);
    writeU16(24);
    writeRaw("MJPG", 4);
    writeU32(uint32_t(width) * uint32_t(height) * 3);
    writeU32(0); writeU32(0);
    writeU32(0); writeU32(0);

    // ---- LIST 'movi' ----
    writeRaw("LIST", 4);
    m_moviSizePos = pos();
    writeU32(0); // patched in finalize()
    writeRaw("movi", 4);

    return true;
}

bool AviMjpegWriter::addJpegFrame(const std::vector<uint8_t>& jpeg) {
    if (!m_file.is_open() || m_failed) return false;
    if (jpeg.empty()) {
        m_error = "Empty frame data";
        m_failed = true;
        return false;
    }
    const uint32_t size = uint32_t(jpeg.size());
    const uint32_t padded = (size + 1) & ~uint32_t(1);

    m_frameOffsets.push_back(4 + m_moviDataSize);
    m_frameSizes.push_back(size);
    writeRaw("00dc", 4);
    writeU32(size);
    writeRaw(reinterpret_cast<const char*>(jpeg.data()), jpeg.size());
    if (padded != size) m_file.put('\0');

    m_moviDataSize += 8 + padded;
    m_maxChunk = std::max(m_maxChunk, padded);
    ++m_frameCount;

    if (!m_file) {
        m_error = "write failed";
        m_failed = true;
        return false;
    }
    return true;
}

bool AviMjpegWriter::finalize() {
    if (!m_file.is_open() || m_failed) return false;

    // ---- 'idx1' index ----
    writeRaw("idx1", 4);
    writeU32(uint32_t(m_frameCount) * 16);
    for (int i = 0; i < m_frameCount; ++i) {
        writeRaw("00dc", 4);
        writeU32(kIdxKeyframe);
        writeU32(m_frameOffsets[i]);
        writeU32(m_frameSizes[i]);
    }

    // ---- Patch headers ----
    m_file.seekp(0, std::ios::end);
    const std::int64_t fileSize = pos();
    m_file.seekp(4);
    writeU32(uint32_t(fileSize - 8)); // RIFF size

    m_file.seekp(m_moviSizePos);
    writeU32(4 + m_moviDataSize);

    m_file.seekp(m_avihFramesPos);
    writeU32(uint32_t(m_frameCount));
    m_file.seekp(m_avihSuggestedPos);
    writeU32(m_maxChunk);

    m_file.seekp(m_strhLengthPos);
    writeU32(uint32_t(m_frameCount));
    m_file.seekp(m_strhSuggestedPos);
    writeU32(m_maxChunk);

    m_file.flush();
    if (!m_file) {
        m_error = "write failed";
        m_failed = true;
        return false;
    }
    close();
    return true;
}

void AviMjpegWriter::close() {
    if (m_file.is_open()) m_file.close();
}
