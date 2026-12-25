#pragma once

// Flow direction used by the mesher and CFD boundary naming.

namespace meshgen {

enum class FlowDir { PosX, NegX, PosY, NegY, PosZ, NegZ };

namespace detail {

inline int flowAxisOf(FlowDir flow) {
    switch (flow) {
        case FlowDir::PosX: case FlowDir::NegX: return 0;
        case FlowDir::PosY: case FlowDir::NegY: return 1;
        case FlowDir::PosZ: case FlowDir::NegZ: return 2;
    }
    return 0;
}

inline bool flowPositive(FlowDir flow) {
    return flow == FlowDir::PosX || flow == FlowDir::PosY || flow == FlowDir::PosZ;
}

} // namespace detail

} // namespace meshgen
