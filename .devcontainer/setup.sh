#!/bin/bash
# Runs once when the dev container is first created (devcontainer.json's
# postCreateCommand). Builds SPDK (skipped if already configured, so
# reopening the container after the first time is fast), then builds this
# project and regenerates compile_commands.json for IntelliSense.
set -euo pipefail

WORKSPACE_DIR="$PWD"

echo "==> Building SPDK (first-time setup takes a few minutes)..."
cd /workspace/spdk
[ -f mk/config.mk ] || ./configure --prefix=/workspace/spdk_package --disable-tests --disable-unit-tests
make -j"$(nproc)"
make install

echo "==> Building spdk-app-example..."
cd "$WORKSPACE_DIR/src"
bear -- make
