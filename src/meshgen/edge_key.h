#pragma once

// Shared undirected edge key (min endpoint in the high 32 bits) and the
// container aliases the remesher uses for edge sets/maps.

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace meshgen {
namespace geom {

inline std::uint64_t edgeKey(std::uint32_t a, std::uint32_t b) {
    const std::uint32_t lo = std::min(a, b), hi = std::max(a, b);
    return (static_cast<std::uint64_t>(lo) << 32) | hi;
}

using EdgeSet = std::unordered_set<std::uint64_t>;

} // namespace geom
} // namespace meshgen
