#pragma once

// Shared plot axis math (Qt-free so it is doctest-covered and usable by
// every canvas widget): 1-2-5 "nice" steps, linear/log tick placement,
// and view-window clamping. Bodies originally lived in
// MonitorPlotWidget; semantics are unchanged by the extraction.

#include <algorithm>
#include <cmath>
#include <vector>

namespace plotmath {

// 1-2-5 "nice" step covering span with about `count` intervals.
inline double niceStep(double span, int count) {
    if (!(span > 0.0) || count <= 0) return 1.0;
    const double raw = span / count;
    const double mag = std::pow(10.0, std::floor(std::log10(raw)));
    const double norm = raw / mag;
    const double step = norm <= 1.5 ? 1.0 : norm <= 3.0 ? 2.0 : norm <= 7.0 ? 5.0 : 10.0;
    return step * mag;
}

// Multiples of step inside [lo, hi]. Empty when the step would explode.
inline std::vector<double> linearTicks(double lo, double hi, double step) {
    std::vector<double> out;
    if (!(step > 0.0) || !(hi > lo)) return out;
    if ((hi - lo) / step > 500.0) return out;
    for (double v = std::ceil(lo / step) * step; v <= hi + step * 1e-9; v += step)
        out.push_back(v);
    return out;
}

// Major + minor tick values for a linear axis: majors on a nice 1-2-5
// step, minors subdivided minorPerMajor per major interval (majors excluded).
struct AxisTicks {
    std::vector<double> major;
    std::vector<double> minor;
};

inline AxisTicks linearAxisTicks(double lo, double hi, int majorCount = 5, int minorPerMajor = 5) {
    AxisTicks out;
    if (!(hi > lo) || majorCount < 1 || minorPerMajor < 1) return out;
    const double step = niceStep(hi - lo, majorCount);
    out.major = linearTicks(lo, hi, step);
    for (double v : linearTicks(lo, hi, step / minorPerMajor)) {
        const double q = v / step;
        if (std::abs(q - std::round(q)) < 1e-9) continue; // coincides with a major
        out.minor.push_back(v);
    }
    return out;
}

struct LogTick { double logV = 0.0; bool major = false; };

// Ticks in log10 display space: decade majors plus 2..9 minors per decade.
// Zoomed inside a decade it falls back to nice linear ticks in log space.
inline std::vector<LogTick> logTicks(double lo, double hi) {
    std::vector<LogTick> out;
    if (!(hi > lo)) return out;
    const double span = hi - lo;
    if (span >= 1.0) {
        const int decadeStep = std::max(1, int(std::ceil(span / 6.0)));
        for (int e = int(std::ceil(lo)); e <= int(std::floor(hi)); ++e) {
            if (((e % decadeStep) + decadeStep) % decadeStep != 0) continue;
            out.push_back({double(e), true});
        }
        // Minors always generated; callers decide full grid lines vs axis
        // tick marks by span (dense minors mush together over many decades).
        for (int e = int(std::floor(lo)); e <= int(std::floor(hi)); ++e) {
            for (int m = 2; m <= 9; ++m) {
                const double lv = double(e) + std::log10(double(m));
                if (lv > lo && lv < hi) out.push_back({lv, false});
            }
        }
    } else {
        const double step = niceStep(span, 4);
        for (double v : linearTicks(lo, hi, step))
            out.push_back({v, true});
    }
    return out;
}

// Keep a view window inside the data bounds: the span can never exceed
// the data span, and the window shifts back inside when it crosses an edge.
inline void clampView(double& lo, double& hi, double dataLo, double dataHi) {
    const double span = hi - lo;
    const double dataSpan = dataHi - dataLo;
    if (!(dataSpan > 0.0)) { lo = dataLo; hi = dataHi; return; } // degenerate data: collapse
    if (!(span > 0.0)) return;
    if (span >= dataSpan) { lo = dataLo; hi = dataHi; return; }
    if (lo < dataLo) { lo = dataLo; hi = lo + span; }
    if (hi > dataHi) { hi = dataHi; lo = hi - span; }
}

} // namespace plotmath
