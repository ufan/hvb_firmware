#!/usr/bin/env bash
# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0
#
# package_release.sh — Unified release packager for PSB Tier 1/2/3 deliverables.
#
# Outputs under host/deploy/:
#   1. psb-desktop-<ver>-linux-x86_64.tar.gz
#   2. psb-desktop-<ver>-windows-x86_64.zip
#   3. psb-service-<ver>-linux-x86_64.tar.gz
#
# Usage:
#   ./host/package_release.sh [--platform linux|windows|all] [--version <tag>] [--no-build]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
HOST_DIR="$SCRIPT_DIR"
REPO_ROOT="$(cd "$HOST_DIR/.." && pwd)"
BIN_DIR="${HOST_DIR}/bin"
DEPLOY_DIR="${HOST_DIR}/deploy"

PLATFORM="all"
VERSION=""
NO_BUILD=0

usage() {
    cat <<EOF
Usage: $(basename "$0") [options]
  --platform <linux|windows|all>  Target platform(s) to package (default: all)
  --version <tag>                 Release version string (default: git describe)
  --no-build                      Skip CMake configure/build and package existing binaries
  -h, --help                      Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --platform)
            [[ $# -ge 2 ]] || { echo "ERROR: --platform requires an argument" >&2; exit 2; }
            PLATFORM="$2"
            shift 2
            ;;
        --version)
            [[ $# -ge 2 ]] || { echo "ERROR: --version requires an argument" >&2; exit 2; }
            VERSION="$2"
            shift 2
            ;;
        --no-build)
            NO_BUILD=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

case "$PLATFORM" in
    linux|windows|all) ;;
    *)
        echo "ERROR: Invalid --platform '$PLATFORM' (expected linux|windows|all)" >&2
        exit 2
        ;;
esac

if [[ -z "$VERSION" ]]; then
    VERSION="$(git -C "$REPO_ROOT" describe --tags --always --dirty 2>/dev/null || echo "dev")"
fi

require_file() {
    local path="$1"
    if [[ ! -f "$path" ]]; then
        echo "ERROR: Required file missing: $path" >&2
        exit 1
    fi
}

require_symlink_and_target() {
    local path="$1"
    if [[ ! -L "$path" && ! -f "$path" ]]; then
        echo "ERROR: Required binary/symlink missing: $path" >&2
        exit 1
    fi
    if [[ ! -e "$path" ]]; then
        echo "ERROR: Broken symlink: $path" >&2
        exit 1
    fi
}

verify_windows_dlls() {
    local exe="$1"
    local dll_list
    dll_list="$(x86_64-w64-mingw32-objdump -p "$exe" | grep "DLL Name:" || true)"
    if echo "$dll_list" | grep -iqE "libstdc\+\+|libgcc|libwinpthread"; then
        echo "ERROR: $exe dynamically links non-stock MinGW DLLs:" >&2
        echo "$dll_list" >&2
        exit 1
    fi
}

echo "=== PSB Unified Release Packager ==="
echo "    Version  : $VERSION"
echo "    Platform : $PLATFORM"
echo "    Output   : $DEPLOY_DIR"
echo ""

mkdir -p "$DEPLOY_DIR"
# Clean any leftover staging directories under host/deploy/
find "$DEPLOY_DIR" -mindepth 1 -maxdepth 1 -type d -exec rm -rf {} +

USER_GUIDE="${REPO_ROOT}/docs/USER_GUIDE.md"
TOPOLOGY_EXAMPLE="${HOST_DIR}/services/psb_svc/topology.example.toml"
SVC_EXAMPLE="${HOST_DIR}/services/psb_svc/psb-svc.example.toml"
GW_EXAMPLE="${HOST_DIR}/services/psb_gateway/psb-gateway.example.toml"
SVC_UNIT="${HOST_DIR}/services/psb_svc/psb-svc.service"
SVC_TMPL_UNIT="${HOST_DIR}/services/psb_svc/psb-svc@.service"
GW_UNIT="${HOST_DIR}/services/psb_gateway/psb-gateway.service"

require_file "$USER_GUIDE"
require_file "$TOPOLOGY_EXAMPLE"

package_linux() {
    local linux_build="${HOST_DIR}/build/linux-service"
    if (( ! NO_BUILD )); then
        echo "[Linux] Configuring & building Tier 1/2/3 targets (linux-service)..."
        cmake --preset linux-service -S "$HOST_DIR"
        cmake --build "$linux_build" \
            --target psb-desktop psb-tui psb-factory psb-calib psb-svc psb-gateway psbctl \
            -j"$(nproc)"
    fi

    # 1. Desktop Linux tarball
    local desktop_pkg="psb-desktop-${VERSION}-linux-x86_64"
    local desktop_stage="${DEPLOY_DIR}/${desktop_pkg}"
    local desktop_tar="${DEPLOY_DIR}/${desktop_pkg}.tar.gz"

    require_file "${BIN_DIR}/psb-desktop"
    require_file "${BIN_DIR}/psb-tui"
    require_file "${BIN_DIR}/psb-factory"
    require_file "${BIN_DIR}/psb-calib"

    rm -rf "$desktop_stage" "$desktop_tar"
    mkdir -p "${desktop_stage}/bin" "${desktop_stage}/config" "${desktop_stage}/docs"
    cp -a "${BIN_DIR}/psb-desktop" "${desktop_stage}/bin/"
    cp -a "${BIN_DIR}/psb-tui" "${desktop_stage}/bin/"
    cp -a "${BIN_DIR}/psb-factory" "${desktop_stage}/bin/"
    cp -a "${BIN_DIR}/psb-calib" "${desktop_stage}/bin/"
    if [[ -f "${BIN_DIR}/fonts/NotoSansSC-Regular.otf" ]]; then
        cp -a "${BIN_DIR}/fonts" "${desktop_stage}/bin/"
    else
        echo "NOTE: Bundled CJK fonts not staged in ${BIN_DIR}/fonts; psb-calib will use OS CJK font discovery."
    fi
    cp "${TOPOLOGY_EXAMPLE}" "${desktop_stage}/config/topology.example.toml"
    cp "${USER_GUIDE}" "${desktop_stage}/docs/USER_GUIDE.md"

    tar -czf "$desktop_tar" -C "$DEPLOY_DIR" "$desktop_pkg"
    rm -rf "$desktop_stage"
    echo "Created: $desktop_tar"

    # 2. Service Linux tarball
    local service_pkg="psb-service-${VERSION}-linux-x86_64"
    local service_stage="${DEPLOY_DIR}/${service_pkg}"
    local service_tar="${DEPLOY_DIR}/${service_pkg}.tar.gz"

    require_file "${BIN_DIR}/psb-svc"
    require_file "${BIN_DIR}/psb-gateway"
    require_file "${BIN_DIR}/psbctl"
    require_file "$SVC_EXAMPLE"
    require_file "$GW_EXAMPLE"
    require_file "$SVC_UNIT"
    require_file "$SVC_TMPL_UNIT"
    require_file "$GW_UNIT"

    rm -rf "$service_stage" "$service_tar"
    mkdir -p "${service_stage}/bin" "${service_stage}/config" "${service_stage}/systemd" "${service_stage}/docs"
    cp -a "${BIN_DIR}/psb-svc" "${service_stage}/bin/"
    cp -a "${BIN_DIR}/psb-gateway" "${service_stage}/bin/"
    cp -a "${BIN_DIR}/psbctl" "${service_stage}/bin/"
    cp -a "${BIN_DIR}/psb-factory" "${service_stage}/bin/"
    cp "$SVC_EXAMPLE" "${service_stage}/config/psb-svc.example.toml"
    cp "$GW_EXAMPLE" "${service_stage}/config/psb-gateway.example.toml"
    cp "$TOPOLOGY_EXAMPLE" "${service_stage}/config/topology.example.toml"
    cp "$SVC_UNIT" "${service_stage}/systemd/psb-svc.service"
    cp "$SVC_TMPL_UNIT" "${service_stage}/systemd/psb-svc@.service"
    cp "$GW_UNIT" "${service_stage}/systemd/psb-gateway.service"
    cp "$USER_GUIDE" "${service_stage}/docs/USER_GUIDE.md"

    tar -czf "$service_tar" -C "$DEPLOY_DIR" "$service_pkg"
    rm -rf "$service_stage"
    echo "Created: $service_tar"
}

package_windows() {
    for tool in x86_64-w64-mingw32-objdump zip; do
        if ! command -v "$tool" &>/dev/null; then
            echo "ERROR: Required tool '$tool' not found." >&2
            exit 1
        fi
    done

    local mingw_build="${HOST_DIR}/build/mingw-release"
    if (( ! NO_BUILD )); then
        echo "[Windows] Cross-compiling Tier 1/2 targets (mingw-release)..."
        cmake --preset mingw-release -S "$HOST_DIR"
        cmake --build "$mingw_build" --target psb-desktop psb-tui psb-factory psb-calib -j"$(nproc)"
    fi

    local win_pkg="psb-desktop-${VERSION}-windows-x86_64"
    local win_stage="${DEPLOY_DIR}/${win_pkg}"
    local win_zip="${DEPLOY_DIR}/${win_pkg}.zip"

    for exe in psb-desktop.exe psb-tui.exe psb-factory.exe psb-calib.exe; do
        require_file "${BIN_DIR}/${exe}"
        verify_windows_dlls "${BIN_DIR}/${exe}"
    done

    rm -rf "$win_stage" "$win_zip"
    mkdir -p "${win_stage}/config"
    cp "${BIN_DIR}/psb-desktop.exe" "${win_stage}/"
    cp "${BIN_DIR}/psb-tui.exe" "${win_stage}/"
    cp "${BIN_DIR}/psb-factory.exe" "${win_stage}/"
    cp "${BIN_DIR}/psb-calib.exe" "${win_stage}/"
    if [[ -f "${BIN_DIR}/fonts/NotoSansSC-Regular.otf" ]]; then
        cp -r "${BIN_DIR}/fonts" "${win_stage}/fonts"
    else
        echo "NOTE: Bundled CJK fonts not staged in ${BIN_DIR}/fonts; psb-calib.exe will use Windows system fonts."
    fi
    cp "${TOPOLOGY_EXAMPLE}" "${win_stage}/config/topology.example.toml"
    cp "${USER_GUIDE}" "${win_stage}/USER_GUIDE.md"

    (cd "$win_stage" && zip -qr "$win_zip" .)
    rm -rf "$win_stage"
    echo "Created: $win_zip"
}

if [[ "$PLATFORM" == "linux" || "$PLATFORM" == "all" ]]; then
    package_linux
fi
if [[ "$PLATFORM" == "windows" || "$PLATFORM" == "all" ]]; then
    package_windows
fi

echo ""
echo "=== Release packaging complete ==="
