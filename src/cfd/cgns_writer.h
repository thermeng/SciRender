#pragma once

// CGNS writing for generated 3D meshes: NGON/NFACE polyhedral sections
// plus per-patch BCs, readable back through cfd::loadMesh (the same
// bytes serve external export and `.scfd` embedding). The interface
// has no CGNS types, so callers can include this header
// unconditionally; without SCIRENDER_HAVE_CGNS both functions fail
// with the standard guidance error.

#include "mesh/Mesh.h"

#include <string>

namespace cfd {

bool writeCgnsMeshFile(const std::string& path, const fvm::Mesh<3>& mesh,
                       std::string& error);

std::string serializeGeneratedMesh3(const fvm::Mesh<3>& mesh, std::string& error);

} // namespace cfd
