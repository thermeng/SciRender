#pragma once

#include "app/cli_options.h"

namespace cli {

// Runs one prepared case to completion on the calling thread's event loop.
// A QCoreApplication must already exist. Returns the process exit code.
int runHeadlessCase(const Options& options);

// Meshes an STL headlessly and prints the volume-mesh report + patch counts.
int runHeadlessMesh(const Options& options);

} // namespace cli
