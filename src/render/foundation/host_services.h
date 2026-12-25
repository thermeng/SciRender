#pragma once

// Host services for the Qt-free render library: everything RenderLib
// needs from its embedding frontend, in plain C++ (no windowing/GUI/Qt
// types). See docs/superpowers/specs/2026-12-25-renderlib-qt-free-design.md.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// File paths crossing the host boundary are UTF-8 byte strings. Convert
// with utf8Path() before handing to OS APIs (critical on Windows, where
// std::ofstream/std::filesystem(std::string) would use the ANSI codepage).
std::filesystem::path utf8Path(const std::string& utf8);

struct Color {
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
};

struct RectF {
    float x = 0, y = 0, w = 0, h = 0;
};

struct RectI {
    int x = 0, y = 0, w = 0, h = 0;
};

struct Vec2I {
    int x = 0, y = 0;
};

// Row-major pixels, top row first. channels: 3 (RGB) or 4 (RGBA).
struct PixelBuffer {
    int width = 0;
    int height = 0;
    int channels = 0;
    std::vector<uint8_t> pixels;
};

// String-keyed persistence supplied by the host (e.g. QSettings adapter
// in the Qt app, a file store in a future frontend).
class ISettingsStore {
public:
    virtual ~ISettingsStore() = default;
    virtual bool getFloat(const std::string& key, double& value) const = 0;
    virtual void setFloat(const std::string& key, double value) = 0;
    virtual bool getInt(const std::string& key, int& value) const = 0;
    virtual void setInt(const std::string& key, int value) = 0;
    virtual bool getBool(const std::string& key, bool& value) const = 0;
    virtual void setBool(const std::string& key, bool value) = 0;
    virtual bool getString(const std::string& key, std::string& value) const = 0;
    virtual void setString(const std::string& key, const std::string& value) = 0;
    virtual std::vector<std::string> keysWithPrefix(const std::string& prefix) const = 0;
    virtual void remove(const std::string& key) = 0;

    // String lists. Default implementation flattens to indexed scalar keys
    // (<key>/count, <key>/0..N-1); stores with a native list format
    // (e.g. QSettings) override to preserve legacy on-disk layout.
    virtual bool getStringList(const std::string& key, std::vector<std::string>& values) const;
    virtual void setStringList(const std::string& key, const std::vector<std::string>& values);
};

enum class LogLevel { Debug, Warning, Fatal };

using LogFn = std::function<void(LogLevel, const std::string&)>;

// Installs the process-wide log sink. Empty fn restores the default
// stderr sink. Mirrors the setGlContextCheck precedent in gl_raii.h.
void setLogSink(LogFn fn);
void logMsg(LogLevel level, const std::string& message);
