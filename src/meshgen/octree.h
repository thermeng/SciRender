#pragma once

// Linear octree over an axis-aligned box with 2:1 face balancing.
//
// A level-L cell is 1/2^L of the box on each axis, so the tree works for
// non-cubic boxes too. Leaves are kept in a flat list plus a hash map from
// (level, x, y, z) to leaf slot; refining replaces one leaf by its eight
// children. The volume mesher builds its background field with this and then
// assembles the conforming polyhedral mesh from the leaves.

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace meshgen {

struct OctreeBox {
    std::array<double, 3> mn{0.0, 0.0, 0.0};
    std::array<double, 3> mx{1.0, 1.0, 1.0};
    std::array<double, 3> extent() const {
        return {mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]};
    }
};

class Octree {
  public:
    struct Leaf {
        std::uint32_t x = 0, y = 0, z = 0;
        int level = 0;
    };

    Octree() = default;
    Octree(const OctreeBox& box, int maxLevel);

    const OctreeBox& box() const { return box_; }
    int maxLevel() const { return maxLevel_; }
    std::size_t leafCount() const { return leaves_.size(); }

    std::array<double, 3> cellSize(int level) const;
    std::array<double, 3> cellMin(const Leaf& l) const;
    std::array<double, 3> cellMax(const Leaf& l) const;
    std::array<double, 3> cellCenter(const Leaf& l) const;

    // The leaf exactly at (level,x,y,z), or null.
    const Leaf* find(std::uint32_t x, std::uint32_t y, std::uint32_t z, int level) const;

    // Replace one leaf by its eight children. False when absent or already at
    // maxLevel.
    bool refine(std::uint32_t x, std::uint32_t y, std::uint32_t z, int level);

    // Refine every leaf for which `pred` is true, until none is. `pred` must
    // depend only on the leaf (its position/level), not on the tree state.
    template <class Pred>
    void refineWhere(Pred pred) {
        for (;;) {
            std::vector<Leaf> todo;
            for (const auto& l : leaves_)
                if (l.level < maxLevel_ && pred(l)) todo.push_back(l);
            if (todo.empty()) return;
            for (const auto& l : todo) refine(l.x, l.y, l.z, l.level);
        }
    }

    // Enforce the 2:1 face balance: no face neighbour more than one level
    // finer. Idempotent.
    void balance();

    // Widen the transition around fine regions: each layer refines every leaf
    // that touches a strictly finer neighbour, then re-balances. A layer count
    // of 0 is a no-op; the cell count grows with the layers (the reference
    // mesher's "cells between levels").
    void widenTransitions(int layers);

    // Leaves sorted by (level, x, y, z) for deterministic downstream output.
    const std::vector<Leaf>& sortedLeaves();
    const std::vector<Leaf>& leaves() const { return leaves_; }

  private:
    static std::uint64_t key(int level, std::uint32_t x, std::uint32_t y, std::uint32_t z);
    OctreeBox box_{};
    int maxLevel_ = 0;
    std::unordered_map<std::uint64_t, std::uint32_t> slot_;
    std::vector<Leaf> leaves_;
};

} // namespace meshgen
