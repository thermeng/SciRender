#pragma once
// Minimal MJPEG-in-AVI muxer (hand-written RIFF; no external dependencies).
// Frames are baseline JPEG images; the container plays in WMP/VLC/PowerPoint.
// Headers are written as placeholders and patched in finalize(), so an
// aborted export still yields a playable file.

#include "render/foundation/host_services.h"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

class AviMjpegWriter {
public:
    AviMjpegWriter() = default;
    ~AviMjpegWriter() { close(); }

    AviMjpegWriter(const AviMjpegWriter&) = delete;
    AviMjpegWriter& operator=(const AviMjpegWriter&) = delete;

    bool open(const std::string& path, int width, int height, double fps);
    bool addJpegFrame(const std::vector<uint8_t>& jpeg);
    // Writes idx1 + patches header sizes/counts. Safe after partial exports.
    bool finalize();
    void close();

    int frameCount() const { return m_frameCount; }
    std::string errorString() const { return m_error; }

private:
    void writeU32(uint32_t v);
    void writeU16(uint16_t v);
    void writeRaw(const char* data, std::size_t size);
    std::int64_t pos();

    std::string m_path;
    std::string m_error;
    std::ofstream m_file;

    int m_width = 0;
    int m_height = 0;
    double m_fps = 0.0;
    int m_frameCount = 0;
    uint32_t m_maxChunk = 0;
    uint32_t m_moviDataSize = 0;
    std::int64_t m_moviSizePos = 0;
    std::int64_t m_avihFramesPos = 0;
    std::int64_t m_avihSuggestedPos = 0;
    std::int64_t m_strhLengthPos = 0;
    std::int64_t m_strhSuggestedPos = 0;
    std::vector<uint32_t> m_frameSizes;
    std::vector<uint32_t> m_frameOffsets;
    bool m_failed = false;
};
