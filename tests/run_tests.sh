#!/usr/bin/env bash
# Configure, build and run the SciRender regression suite using the `tests`
# preset. Extra arguments are passed to ctest.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

echo "[configure] tests preset"
cmake --preset tests -S "$ROOT"

echo "[build] test binaries"
cmake --build --preset tests -S "$ROOT"

echo "[test] ctest"
ctest --preset tests "$@"