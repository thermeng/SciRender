#include "meshgen/octree.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <unordered_set>

namespace meshgen {
namespace {

// A level fits in 4 bits and each coordinate in 20: 4 + 3*20 = 64.
constexpr int kMaxLevel = 15;
constexpr std::uint32_t kMaxCoord = 1u << 20;

bool validCoord(std::uint32_t x, std::uint32_t y, std::uint32_t z, int level) {
    if (level < 0 || level > kMaxLevel) return false;
    const std::uint32_t n = 1u << level;
    return x < n && y < n && z < n;
}

} // namespace

Octree::Octree(const OctreeBox& box, int maxLevel) : box_(box), maxLevel_(maxLevel) {
    assert(maxLevel_ >= 0 && maxLevel_ <= kMaxLevel);
    leaves_.push_back(Leaf{0, 0, 0, 0});
    slot_.emplace(key(0, 0, 0, 0), 0);
}

std::uint64_t Octree::key(int level, std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (static_cast<std::uint64_t>(level) << 60) |
           (static_cast<std::uint64_t>(x) << 40) |
           (static_cast<std::uint64_t>(y) << 20) | static_cast<std::uint64_t>(z);
}

std::array<double, 3> Octree::cellSize(int level) const {
    const double f = std::ldexp(1.0, -level);
    const auto e = box_.extent();
    return {e[0] * f, e[1] * f, e[2] * f};
}

std::array<double, 3> Octree::cellMin(const Leaf& l) const {
    const auto size = cellSize(l.level);
    return {box_.mn[0] + size[0] * l.x, box_.mn[1] + size[1] * l.y,
            box_.mn[2] + size[2] * l.z};
}

std::array<double, 3> Octree::cellMax(const Leaf& l) const {
    const auto size = cellSize(l.level);
    return {box_.mn[0] + size[0] * (l.x + 1), box_.mn[1] + size[1] * (l.y + 1),
            box_.mn[2] + size[2] * (l.z + 1)};
}

std::array<double, 3> Octree::cellCenter(const Leaf& l) const {
    const auto mn = cellMin(l);
    const auto mx = cellMax(l);
    return {0.5 * (mn[0] + mx[0]), 0.5 * (mn[1] + mx[1]), 0.5 * (mn[2] + mx[2])};
}

const Octree::Leaf* Octree::find(std::uint32_t x, std::uint32_t y, std::uint32_t z,
                                 int level) const {
    if (!validCoord(x, y, z, level)) return nullptr;
    const auto it = slot_.find(key(level, x, y, z));
    return it == slot_.end() ? nullptr : &leaves_[it->second];
}

bool Octree::refine(std::uint32_t x, std::uint32_t y, std::uint32_t z, int level) {
    if (level >= maxLevel_) return false;
    const auto it = slot_.find(key(level, x, y, z));
    if (it == slot_.end()) return false;
    // Remove the parent (swap-erase keeps the flat list dense).
    const std::uint32_t removed = it->second;
    slot_.erase(it);
    const std::uint32_t moved = static_cast<std::uint32_t>(leaves_.size() - 1);
    if (removed != moved) {
        leaves_[removed] = leaves_[moved];
        slot_[key(leaves_[removed].level, leaves_[removed].x, leaves_[removed].y,
                  leaves_[removed].z)] = removed;
    }
    leaves_.pop_back();
    // Insert the eight children.
    for (std::uint32_t dx = 0; dx < 2; ++dx)
        for (std::uint32_t dy = 0; dy < 2; ++dy)
            for (std::uint32_t dz = 0; dz < 2; ++dz) {
                const auto slot = static_cast<std::uint32_t>(leaves_.size());
                leaves_.push_back(Leaf{2 * x + dx, 2 * y + dy, 2 * z + dz, level + 1});
                slot_.emplace(key(level + 1, leaves_.back().x, leaves_.back().y,
                                  leaves_.back().z),
                              slot);
            }
    return true;
}

void Octree::balance() {
    // Worklist instead of repeated full snapshots. Refining one leaf only
    // changes the balance condition of its same-level face-neighbors and the
    // new children/their neighbors, so those are the only entries to revisit.
    std::vector<Leaf> queue;
    std::unordered_set<std::uint64_t> scheduled;
    auto enqueue = [&](const Leaf& l) {
        if (l.level < 0 || l.level > maxLevel_) return;
        const auto k = key(l.level, l.x, l.y, l.z);
        if (scheduled.insert(k).second) queue.push_back(l);
    };
    for (const auto& l : leaves_) enqueue(l);

    while (!queue.empty()) {
        const Leaf l = queue.back();
        queue.pop_back();
        scheduled.erase(key(l.level, l.x, l.y, l.z));
        if (!find(l.x, l.y, l.z, l.level)) continue; // refined/removed
        if (l.level >= maxLevel_) continue;

        bool tooFine = false;
        for (int axis = 0; axis < 3 && !tooFine; ++axis) {
            for (int sign = -1; sign <= 1 && !tooFine; sign += 2) {
                std::uint32_t n[3] = {l.x, l.y, l.z};
                if (sign < 0) {
                    if (n[axis] == 0) continue;
                    --n[axis];
                } else {
                    ++n[axis];
                    if (n[axis] >= (1u << l.level)) continue;
                }
                for (std::uint32_t du = 0; du < 2 && !tooFine; ++du)
                    for (std::uint32_t dv = 0; dv < 2 && !tooFine; ++dv) {
                        std::uint32_t c[3] = {2 * n[0], 2 * n[1], 2 * n[2]};
                        const int a1 = (axis + 1) % 3;
                        const int a2 = (axis + 2) % 3;
                        c[a1] += du;
                        c[a2] += dv;
                        std::uint32_t cx = c[0], cy = c[1], cz = c[2];
                        for (int lev = l.level + 1; lev <= maxLevel_; ++lev) {
                            if (const Leaf* f = find(cx, cy, cz, lev)) {
                                if (f->level > l.level + 1) tooFine = true;
                                break;
                            }
                            cx *= 2;
                            cy *= 2;
                            cz *= 2;
                        }
                    }
            }
        }
        if (!tooFine) continue;

        refine(l.x, l.y, l.z, l.level);

        // Re-check the old leaf's same-level face-neighbors and the new
        // children (and their same-level neighbors).
        for (int axis = 0; axis < 3; ++axis) {
            for (int sign = -1; sign <= 1; sign += 2) {
                std::uint32_t n[3] = {l.x, l.y, l.z};
                if (sign < 0) {
                    if (n[axis] == 0) continue;
                    --n[axis];
                } else {
                    ++n[axis];
                    if (n[axis] >= (1u << l.level)) continue;
                }
                enqueue(Leaf{n[0], n[1], n[2], l.level});
            }
        }
        for (std::uint32_t dx = 0; dx < 2; ++dx)
            for (std::uint32_t dy = 0; dy < 2; ++dy)
                for (std::uint32_t dz = 0; dz < 2; ++dz) {
                    const Leaf child{2 * l.x + dx, 2 * l.y + dy, 2 * l.z + dz, l.level + 1};
                    enqueue(child);
                    for (int axis = 0; axis < 3; ++axis) {
                        for (int sign = -1; sign <= 1; sign += 2) {
                            std::uint32_t n[3] = {child.x, child.y, child.z};
                            if (sign < 0) {
                                if (n[axis] == 0) continue;
                                --n[axis];
                            } else {
                                ++n[axis];
                                if (n[axis] >= (1u << child.level)) continue;
                            }
                            enqueue(Leaf{n[0], n[1], n[2], child.level});
                        }
                    }
                }
    }
}

void Octree::widenTransitions(int layers) {
    for (int it = 0; it < layers; ++it) {
        // One layer: every leaf touching a strictly finer face neighbour is
        // refined, which widens each intermediate level band by one ring.
        const std::vector<Leaf> snapshot = leaves_;
        for (const auto& l : snapshot) {
            if (find(l.x, l.y, l.z, l.level) == nullptr) continue;
            if (l.level >= maxLevel_) continue;
            bool finer = false;
            for (int axis = 0; axis < 3 && !finer; ++axis)
                for (int sign = -1; sign <= 1 && !finer; sign += 2) {
                    std::uint32_t n[3] = {l.x, l.y, l.z};
                    if (sign < 0) {
                        if (n[axis] == 0) continue;
                        --n[axis];
                    } else {
                        ++n[axis];
                        if (n[axis] >= (1u << l.level)) continue;
                    }
                    const std::uint32_t c[3] = {2 * n[0], 2 * n[1], 2 * n[2]};
                    if (find(c[0], c[1], c[2], l.level + 1) != nullptr) finer = true;
                }
            if (finer) refine(l.x, l.y, l.z, l.level);
        }
        balance();
    }
}

const std::vector<Octree::Leaf>& Octree::sortedLeaves() {
    std::sort(leaves_.begin(), leaves_.end(), [](const Leaf& a, const Leaf& b) {
        if (a.level != b.level) return a.level < b.level;
        if (a.x != b.x) return a.x < b.x;
        if (a.y != b.y) return a.y < b.y;
        return a.z < b.z;
    });
    slot_.clear(); // the sorted order is final; the lookup table is stale now
    for (std::uint32_t i = 0; i < leaves_.size(); ++i)
        slot_.emplace(key(leaves_[i].level, leaves_[i].x, leaves_[i].y, leaves_[i].z), i);
    return leaves_;
}

} // namespace meshgen
