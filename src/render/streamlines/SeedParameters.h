#pragma once

// Seed-placement parameters shared by the integrator, the render state and
// the CPU tests. One value object instead of six positional arguments.

#include <glm/vec3.hpp>

#include <cstdint>

namespace streamline {

enum class SeedMode { Volume, Surface, Plane };

struct SeedParameters {
    SeedMode mode = SeedMode::Volume;
    int count = 25;                 // Volume / Surface seeds
    int planeCountU = 10;           // Plane grid
    int planeCountV = 10;
    glm::vec3 planeOrigin{0.0f};
    glm::vec3 planeNormal{0.0f, 0.0f, 1.0f};
    float jitter = 0.0f;
    std::uint64_t rngSeed = 0x5eedULL;
};

} // namespace streamline
