#pragma once

// Generalized STL exporter: writes any indexed triangle surface as ASCII or
// binary STL. Qt-free and independent of the app's mesh types (positions are
// double triples, triangles are 32-bit indices), so the renderer, the surface
// remesher and the CFD tools can all share one implementation.
//
// STL has no shared vertices: the writer emits each triangle's three corner
// positions, so the index buffer is only used to look positions up.

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace io {

enum class StlFormat { Ascii, Binary };

// Writes `triangles` over `positions` to `path`, overwriting an existing file.
// Returns false and fills `error` (when given) if the path cannot be opened,
// the mesh is empty, an index is out of range, or a coordinate is not finite.
bool writeStl(const std::string& path,
              std::span<const std::array<double, 3>> positions,
              std::span<const std::array<std::uint32_t, 3>> triangles,
              StlFormat format,
              std::string* error = nullptr);

} // namespace io
