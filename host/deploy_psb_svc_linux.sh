#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
HOST_DIR="$SCRIPT_DIR"
BUILD_DIR="${HOST_DIR}/build/linux-service-only"
BIN_DIR="${HOST_DIR}/bin"
DEPLOY_DIR="${HOST_DIR}/deploy"
ARCH="linux-$(uname -m)"

resolve_version() {
    git -C "$SCRIPT_DIR" describe --tags --match "psb-svc-v*" --always --dirty 2>/dev/null || echo "dev"
}

VERSION="$(resolve_version)"
PKG="psb-svc-${VERSION}-${ARCH}"
STAGE="${DEPLOY_DIR}/${PKG}"
TARBALL="${DEPLOY_DIR}/${PKG}.tar.gz"

echo "=== psb-svc Linux package ==="
echo "    Version : $VERSION"
echo "    Build   : $BUILD_DIR"
echo "    Output  : $TARBALL"

cmake --preset linux-service-only -S "$HOST_DIR"
cmake --build "$BUILD_DIR" --target psb-svc psbctl psb-gateway

rm -rf "$STAGE"
mkdir -p "$STAGE/bin" \
         "$STAGE/share/psb/proto" \
         "$STAGE/share/psb/gateway/static" \
         "$STAGE/share/psb/examples" \
         "$STAGE/etc/psb" \
         "$STAGE/systemd"
cp "$BIN_DIR/psb-svc" "$STAGE/bin/"
cp "$BIN_DIR/psbctl" "$STAGE/bin/"
cp "$BIN_DIR/psb-gateway" "$STAGE/bin/"
cp "$HOST_DIR/libs/psb_service_grpc/proto/psb_service.proto" "$STAGE/share/psb/proto/"
cp "$HOST_DIR/services/psb_gateway/static/index.html" "$STAGE/share/psb/gateway/static/"
cp "$HOST_DIR/services/psb_svc/psb-svc.example.toml" "$STAGE/etc/psb/"
cp "$HOST_DIR/services/psb_svc/topology.example.toml" "$STAGE/etc/psb/"
cp "$HOST_DIR/services/psb_gateway/psb-gateway.example.toml" "$STAGE/etc/psb/"
cp "$HOST_DIR/services/psb_svc/psb-svc.service" "$STAGE/systemd/"
cp "$HOST_DIR/services/psb_svc/psb-svc@.service" "$STAGE/systemd/"
cp "$HOST_DIR/services/psb_gateway/psb-gateway.service" "$STAGE/systemd/"
cp "$HOST_DIR/services/psb_svc/README.md" "$STAGE/"

tar -czf "$TARBALL" -C "$DEPLOY_DIR" "$PKG"
echo "Created: $TARBALL"
tar -tzf "$TARBALL" | sed 's/^/  /'
