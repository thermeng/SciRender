#pragma once

// Pure tick math for the bounding-box cage overlay. Header-only and free
// of GL/Qt so the tick choice and label formatting stay unit-testable.

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace bbox_detail {

// Step multiples inside [lo, hi], step chosen as 1/2/5 x 10^n targeting
// ~5 intervals. hi == lo yields the single tick {lo}; hi < lo yields {}.
inline std::vector<double> niceTicks(double lo, double hi) {
    if (hi < lo) return {};
    if (hi == lo) return {lo};

    const double rawStep = (hi - lo) / 5.0;
    const double magnitude = std::pow(10.0, std::floor(std::log10(rawStep)));
    const double normalized = rawStep / magnitude;
    const double factor = normalized <= 1.5 ? 1.0
                        : normalized <= 3.5 ? 2.0
                        : normalized <= 7.5 ? 5.0
                                            : 10.0;
    const double step = factor * magnitude;

    std::vector<double> ticks;
    const long long first = static_cast<long long>(std::ceil(lo / step));
    const long long last = static_cast<long long>(std::floor(hi / step));
    for (long long k = first; k <= last; ++k)
        ticks.push_back(static_cast<double>(k) * step);
    return ticks;
}

// Fixed-notation label: up to 6 decimals, trailing zeros stripped, no
// exponent in the common range, `-0` shown as `0`.
inline std::string formatTickValue(double v) {
    if (v == 0.0) return "0";

    char buf[64];
    if (std::abs(v) >= 1e-4 && std::abs(v) < 1e7) {
        std::snprintf(buf, sizeof(buf), "%.6f", v);
        std::string s(buf);
        if (s.find('.') != std::string::npos) {
            while (!s.empty() && s.back() == '0') s.pop_back();
            if (!s.empty() && s.back() == '.') s.pop_back();
        }
        if (s != "0" && s != "-0" && !s.empty()) return s;
        if (s == "-0") return "0";
    }
    std::snprintf(buf, sizeof(buf), "%.6g", v);
    return buf;
}

} // namespace bbox_detail
