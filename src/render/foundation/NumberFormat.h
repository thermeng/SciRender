#pragma once

#include <algorithm>
#include <charconv>
#include <string>

// Adaptive number formatting for colorbar tick labels.
//
// Replaces fixed-precision formatting (which always emits trailing
// zeros, e.g. "1024.000") with compact general notation:
//   1024  instead of 1024.000
//   0.001 instead of 0.001
//   1.5e6 for large magnitudes
// Shorter labels = less visual noise over the colorbar.
inline std::string formatLabel(double value, int sigDigits = 6) {
    if (value == 0.0) return "0";
    // General format with sigDigits significant digits. std::to_chars is
    // locale-independent ('.' decimal separator), matching the C-locale
    // behaviour this replaced.
    const int prec = std::clamp(sigDigits, 1, 15);
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof(buf), value, std::chars_format::general, prec);
    std::string s(buf, res.ptr);
    // Compact scientific notation: to_chars emits "1.5e+06"; drop the '+'
    // and any leading zeros in the exponent so it reads "1.5e6" / "1.5e-6".
    const std::size_t e = s.find('e');
    if (e != std::string::npos) {
        const std::string mant = s.substr(0, e);
        std::string exp = s.substr(e + 1);
        bool neg = false;
        std::size_t i = 0;
        if (i < exp.size() && exp[i] == '+') { ++i; }
        else if (i < exp.size() && exp[i] == '-') { neg = true; ++i; }
        while (i < exp.size() && exp[i] == '0') ++i;
        if (i >= exp.size()) exp = "0";
        else exp = exp.substr(i);
        s = mant + "e" + (neg ? "-" : "") + exp;
    }
    return s;
}
