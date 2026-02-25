#!/usr/bin/env bash
# build.sh - Configure, build, and optionally run benchmarks
# Works on: Linux, Mac, WSL, or inside the container
#
# Usage:
#   ./scripts/build.sh              # Build all targets (Debug)
#   ./scripts/build.sh Release      # Build in Release mode
#   ./scripts/build.sh --benchmark  # Build + run Catch2 benchmarks
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

BUILD_DIR="${PROJECT_DIR}/build"
BUILD_TYPE="Debug"
RUN_BENCHMARK=false

for arg in "$@"; do
    case "$arg" in
        --benchmark) RUN_BENCHMARK=true ;;
        Release|Debug|RelWithDebInfo) BUILD_TYPE="$arg" ;;
    esac
done

echo "==> Configuring CMake (${BUILD_TYPE})..."
cmake -S "${PROJECT_DIR}" -B "${BUILD_DIR}" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE}"

echo "==> Building all targets..."
cmake --build "${BUILD_DIR}" --config "${BUILD_TYPE}"

echo ""
echo "==> Build complete. Binaries in ${BUILD_DIR}/"
echo "    pricing-server     - gRPC server (listens on :50051)"
echo "    pricing-client     - CLI client (get / subscribe)"
echo "    pricing-benchmarks - Catch2 benchmarks"
echo "    hello-world        - Hello World"

if [ "$RUN_BENCHMARK" = true ]; then
    echo ""
    echo "==> Running benchmarks..."
    echo "---"
    "${BUILD_DIR}/pricing-benchmarks" --benchmark-samples 10
    echo "---"
fi
