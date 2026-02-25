#!/usr/bin/env bash
# run-container.sh - Launch the Rocky Linux dev container interactively
# Works on: Linux, Mac, WSL
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

IMAGE_NAME="rocky-cpp-dev"
CONTAINER_NAME="rocky-cpp-dev-session"

# Stop existing container if running
if docker ps -q --filter "name=${CONTAINER_NAME}" | grep -q .; then
    echo "==> Stopping existing container '${CONTAINER_NAME}'..."
    docker stop "${CONTAINER_NAME}" > /dev/null 2>&1 || true
    docker rm "${CONTAINER_NAME}" > /dev/null 2>&1 || true
fi

echo "==> Launching Rocky Linux dev container..."
echo "    Workspace mounted at /workspace"
echo ""

docker run -it --rm \
    --name "${CONTAINER_NAME}" \
    -v "${PROJECT_DIR}:/workspace" \
    -w /workspace \
    "${IMAGE_NAME}" \
    /bin/bash
