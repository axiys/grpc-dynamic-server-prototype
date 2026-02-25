#!/usr/bin/env bash
# bootstrap.sh - Build the Rocky Linux dev container image
# Works on: Linux, Mac, WSL
#
# NOTE: First build takes ~15 min (gRPC compiled from source).
#       Subsequent builds are cached by Docker.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

IMAGE_NAME="rocky-cpp-dev"

echo "==> Building Docker image '${IMAGE_NAME}' from Rocky Linux 9..."
echo "    (first build compiles gRPC from source — ~15 min, cached thereafter)"
echo ""
docker build \
    -t "${IMAGE_NAME}" \
    -f "${PROJECT_DIR}/.devcontainer/Dockerfile" \
    "${PROJECT_DIR}"

echo ""
echo "==> Done. Image '${IMAGE_NAME}' is ready."
echo ""
echo "Next steps:"
echo "  ./scripts/run-container.sh   # Launch the container"
echo "  ./scripts/build.sh           # Build & run inside the container"
