#pragma once

#include <cstdio>
#include <iomanip>
#include <ostream>
#include <string>
#include <vector>

namespace fvm {

// One console block per linear solve, in the same spirit as the Fluent
// multigrid report: equation name, source-normalized tolerance, residual after
// every AMG cycle / fine relaxation, and the level sizes.
inline void printSolveReport(std::ostream& os,
                             const std::string& name,
                             double tolerance,
                             const std::vector<double>& history,
                             const std::vector<int>& levels) {
    os << "  " << name << " equation:\n";
    char buf[128];
    std::snprintf(buf, sizeof(buf), "    tol.   %.4e\n", tolerance);
    os << buf;
    for (std::size_t i = 0; i < history.size(); ++i) {
        std::snprintf(buf, sizeof(buf), "    %4zu %.4e\n", i, history[i]);
        os << buf;
    }
    if (levels.empty()) return;
    os << "  multigrid levels:\n"
       << " level      min      max     mean    total\n";
    for (std::size_t l = 0; l < levels.size(); ++l) {
        const int n = levels[l];
        std::snprintf(buf, sizeof(buf), "%6zu %8d %8d %8d %8d\n", l, n, n, n, n);
        os << buf;
    }
}

} // namespace fvm
