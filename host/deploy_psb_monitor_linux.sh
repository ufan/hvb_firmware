#!/usr/bin/env bash
# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
HOST_DIR="$SCRIPT_DIR"
REPO_ROOT="$(cd "$HOST_DIR/.." && pwd)"
BUILD_DIR="${HOST_DIR}/build/linux-service-only"
BIN_DIR="${HOST_DIR}/bin"
DEPLOY_DIR="${HOST_DIR}/deploy"
ARCH="linux-$(uname -m)"

resolve_version() {
    local v
    if v="$(git -C "$SCRIPT_DIR" describe --tags --match "psb_monitor-v*" --dirty 2>/dev/null)"; then
        echo "$v"
    elif v="$(git -C "$SCRIPT_DIR" describe --tags --match "psb-monitor-v*" --dirty 2>/dev/null)"; then
        echo "$v"
    else
        git -C "$SCRIPT_DIR" describe --tags --match "psb_monitor-v*" --always --dirty 2>/dev/null || echo "dev"
    fi
}

VERSION="$(resolve_version)"
PKG="psb-monitor-${VERSION}-${ARCH}"
STAGE="${DEPLOY_DIR}/${PKG}"
TARBALL="${DEPLOY_DIR}/${PKG}.tar.gz"

echo "=== psb-monitor Linux package ==="
echo "    Version : $VERSION"
echo "    Build   : $BUILD_DIR"
echo "    Output  : $TARBALL"

cmake --preset linux-service-only -S "$HOST_DIR"
cmake --build "$BUILD_DIR" --target psb-monitor -j

BIN="${BIN_DIR}/psb-monitor"
echo "=== Verifying zero gRPC/Protobuf dynamic dependencies ==="
if ldd "$BIN" | grep -E "libgrpc\+\+|libprotobuf"; then
    echo "ERROR: psb-monitor unexpectedly links against libgrpc++ or libprotobuf!" >&2
    exit 1
fi
ldd "$BIN" | sed 's/^/  /'

rm -rf "$STAGE"
mkdir -p "$STAGE/bin"
cp "$BIN" "$STAGE/bin/"
cp "$HOST_DIR/services/psb_monitor/README.md" "$STAGE/"
if [ -f "$REPO_ROOT/docs/guide/psb-monitor-guide.md" ]; then
    cp "$REPO_ROOT/docs/guide/psb-monitor-guide.md" "$STAGE/"
fi
if [ -f "$HOST_DIR/services/psb_monitor/psb-monitor.toml.example" ]; then
    cp "$HOST_DIR/services/psb_monitor/psb-monitor.toml.example" "$STAGE/"
fi

mkdir -p "$DEPLOY_DIR"
tar -czf "$TARBALL" -C "$DEPLOY_DIR" "$PKG"
echo "Created: $TARBALL"
tar -tzf "$TARBALL" | sed 's/^/  /'
