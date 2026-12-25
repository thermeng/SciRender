#include "render/foundation/host_services.h"

#include <cstdio>
#include <mutex>
#include <utility>

namespace {

void defaultSink(LogLevel level, const std::string& message) {
    const char* tag = level == LogLevel::Fatal   ? "fatal"
                      : level == LogLevel::Warning ? "warning"
                                                   : "debug";
    std::fprintf(stderr, "[scirender:%s] %s\n", tag, message.c_str());
}

std::mutex& sinkMutex() {
    static std::mutex m;
    return m;
}

LogFn& sinkSlot() {
    static LogFn fn = &defaultSink;
    return fn;
}

} // namespace

std::filesystem::path utf8Path(const std::string& utf8) {
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

void setLogSink(LogFn fn) {
    std::lock_guard<std::mutex> lock(sinkMutex());
    sinkSlot() = fn ? std::move(fn) : LogFn(&defaultSink);
}

bool ISettingsStore::getStringList(const std::string& key, std::vector<std::string>& values) const {
    values.clear();
    int count = 0;
    if (!getInt(key + "/count", count)) return false;
    for (int i = 0; i < count; ++i) {
        std::string v;
        if (getString(key + "/" + std::to_string(i), v)) values.push_back(v);
    }
    return true;
}

void ISettingsStore::setStringList(const std::string& key, const std::vector<std::string>& values) {
    const std::string countKey = key + "/count";
    int oldCount = 0;
    if (getInt(countKey, oldCount)) {
        for (int i = static_cast<int>(values.size()); i < oldCount; ++i)
            remove(key + "/" + std::to_string(i));
    }
    setInt(countKey, static_cast<int>(values.size()));
    for (std::size_t i = 0; i < values.size(); ++i)
        setString(key + "/" + std::to_string(i), values[i]);
}

void logMsg(LogLevel level, const std::string& message) {
    LogFn fn;
    {
        std::lock_guard<std::mutex> lock(sinkMutex());
        fn = sinkSlot();
    }
    if (fn) fn(level, message);
}
