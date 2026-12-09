#!/usr/bin/env bash
# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0
#
# deploy_psb_monitor_windows.sh — Cross-compile and package psb-monitor.exe
# for Windows x86_64 using MinGW-w64 on Linux.
#
# Prerequisites (Ubuntu/Debian):
#   sudo apt install g++-mingw-w64-x86-64 ninja-build zip
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
HOST_DIR="$SCRIPT_DIR"
REPO_ROOT="$(cd "$HOST_DIR/.." && pwd)"
BUILD_DIR="${HOST_DIR}/build/mingw-monitor"
BIN_DIR="${HOST_DIR}/bin"
DEPLOY_DIR="${HOST_DIR}/deploy"
ARCH="win-x86_64"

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

for tool in x86_64-w64-mingw32-g++ x86_64-w64-mingw32-objdump zip; do
    if ! command -v "$tool" &>/dev/null; then
        echo "ERROR: required tool '$tool' not found." >&2
        echo "Install: sudo apt install g++-mingw-w64-x86-64 ninja-build zip" >&2
        exit 1
    fi
done

VERSION="$(resolve_version)"
PKG="psb-monitor-${VERSION}-${ARCH}"
STAGE="${DEPLOY_DIR}/${PKG}"
ZIPFILE="${DEPLOY_DIR}/${PKG}.zip"

echo "=== psb-monitor Windows package ==="
echo "    Version : $VERSION"
echo "    Build   : $BUILD_DIR"
echo "    Output  : $ZIPFILE"

cmake --preset mingw-monitor -S "$HOST_DIR"
cmake --build "$BUILD_DIR" --target psb-monitor -j"$(nproc)"

BIN="${BIN_DIR}/psb-monitor.exe"
if [ ! -f "$BIN" ]; then
    echo "ERROR: $BIN not found after build" >&2
    exit 1
fi

echo "=== Verifying zero non-stock MinGW DLL dependencies ==="
DLL_LIST="$(x86_64-w64-mingw32-objdump -p "$BIN" | grep "DLL Name:" || true)"
if echo "$DLL_LIST" | grep -iE "libstdc\+\+|libgcc|libwinpthread"; then
    echo "ERROR: psb-monitor.exe dynamically links against non-stock MinGW DLLs!" >&2
    echo "$DLL_LIST" >&2
    exit 1
fi
echo "$DLL_LIST" | sed 's/^/  /'

rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$BIN" "$STAGE/"
cp "$HOST_DIR/services/psb_monitor/README.md" "$STAGE/"
if [ -f "$REPO_ROOT/docs/guide/psb-monitor-guide.md" ]; then
    cp "$REPO_ROOT/docs/guide/psb-monitor-guide.md" "$STAGE/"
fi
if [ -f "$HOST_DIR/services/psb_monitor/psb-monitor.toml.example" ]; then
    cp "$HOST_DIR/services/psb_monitor/psb-monitor.toml.example" "$STAGE/"
fi

cat <<'EOF' > "$STAGE/start_psb_monitor.bat"
@echo off
setlocal
cd /d "%~dp0"
echo Starting PSB Monitor...
echo Open in browser: http://127.0.0.1:8080
echo Press Ctrl+C to stop.
echo.
"%~dp0psb-monitor.exe" --listen 127.0.0.1:8080 --db psb_monitor.sqlite %*
endlocal
EOF

mkdir -p "$DEPLOY_DIR"
rm -f "$ZIPFILE"
(cd "$DEPLOY_DIR" && zip -r "$ZIPFILE" "$PKG")
echo "Created: $ZIPFILE"
unzip -l "$ZIPFILE" | sed 's/^/  /'
