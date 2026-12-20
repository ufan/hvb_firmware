#!/usr/bin/env bash
# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0
#
# package_release.sh — Unified release packager for PSB Tier 1/2/3 deliverables.
#
# Outputs under host/deploy/:
#   1. psb-desktop-<desktop-ver>-linux-<arch>.tar.gz
#   2. psb-desktop-<desktop-ver>-windows-x86_64.zip
#   3. psb-service-<service-ver>-linux-<arch>.tar.gz
#
# Usage:
#   ./host/package_release.sh [--platform linux|windows|all]
#                             [--bundle desktop|service|all]
#                             [--version <tag>] [--output-dir <dir>] [--no-build]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
HOST_DIR="$SCRIPT_DIR"
REPO_ROOT="${PSB_REPO_ROOT:-$(cd "$HOST_DIR/.." && pwd)}"
BIN_DIR="${PSB_BIN_DIR:-${HOST_DIR}/bin}"
DEPLOY_DIR="${PSB_DEPLOY_DIR:-${HOST_DIR}/deploy}"

PLATFORM="all"
BUNDLE="all"
VERSION=""
NO_BUILD=0

usage() {
    cat <<EOF
Usage: $(basename "$0") [options]
  --platform <linux|windows|all>  Target platform(s) to package (default: all)
  --bundle <desktop|service|all>  Deliverable bundle(s) to package (default: all)
  --version <tag>                 Override version string for selected bundle(s)
                                  (default: per-component ADR 005 git tags)
  --output-dir <dir>              Destination directory for archives (default: host/deploy)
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
        --bundle)
            [[ $# -ge 2 ]] || { echo "ERROR: --bundle requires an argument" >&2; exit 2; }
            BUNDLE="$2"
            shift 2
            ;;
        --version)
            [[ $# -ge 2 ]] || { echo "ERROR: --version requires an argument" >&2; exit 2; }
            VERSION="$2"
            shift 2
            ;;
        --output-dir)
            [[ $# -ge 2 ]] || { echo "ERROR: --output-dir requires an argument" >&2; exit 2; }
            DEPLOY_DIR="$2"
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

case "$BUNDLE" in
    desktop|service|all) ;;
    *)
        echo "ERROR: Invalid --bundle '$BUNDLE' (expected desktop|service|all)" >&2
        exit 2
        ;;
esac

detect_linux_arch() {
    local raw_arch="${PSB_PACKAGE_ARCH:-$(uname -m 2>/dev/null || echo "x86_64")}"
    case "$raw_arch" in
        x86_64|amd64) echo "x86_64" ;;
        aarch64|arm64) echo "aarch64" ;;
        armv7l|armhf) echo "armv7l" ;;
        *) echo "$raw_arch" ;;
    esac
}

resolve_component_version() {
    local prefix="$1"
    local raw
    raw="$(git -C "$REPO_ROOT" describe --tags --match "${prefix}-v*" --always --dirty 2>/dev/null || echo "dev")"
    echo "${raw#${prefix}-}"
}

LINUX_ARCH="$(detect_linux_arch)"

if [[ -z "$VERSION" ]]; then
    DESKTOP_VERSION="$(resolve_component_version psb-desktop)"
    SERVICE_VERSION="$(resolve_component_version psb-svc)"
else
    DESKTOP_VERSION="${VERSION#psb-desktop-}"
    SERVICE_VERSION="${VERSION#psb-service-}"
    SERVICE_VERSION="${SERVICE_VERSION#psb-svc-}"
fi

require_file() {
    local path="$1"
    if [[ ! -f "$path" ]]; then
        echo "ERROR: Required file missing: $path" >&2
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
echo "    Desktop  : $DESKTOP_VERSION"
echo "    Service  : $SERVICE_VERSION"
echo "    Platform : $PLATFORM"
echo "    Bundle   : $BUNDLE"
echo "    Arch     : $LINUX_ARCH"
echo "    Output   : $DEPLOY_DIR"
echo ""

mkdir -p "$DEPLOY_DIR"
# Clean any leftover staging directories under DEPLOY_DIR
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
    if (( ! NO_BUILD )); then
        if [[ "$BUNDLE" == "service" ]]; then
            local svc_build="${HOST_DIR}/build/linux-service-only"
            if [[ -f "${HOST_DIR}/build/linux-service/CMakeCache.txt" ]]; then
                svc_build="${HOST_DIR}/build/linux-service"
            else
                echo "[Linux] Configuring headless service preset (linux-service-only)..."
                cmake --preset linux-service-only -S "$HOST_DIR"
            fi
            echo "[Linux] Building Tier 3 service targets in $(basename "$svc_build")..."
            cmake --build "$svc_build" \
                --target psb-svc psb-gateway psbctl psb-factory \
                -j"$(nproc)"
        elif [[ "$BUNDLE" == "desktop" ]]; then
            local desktop_build="${HOST_DIR}/build/linux-desktop"
            if [[ -f "${HOST_DIR}/build/linux-service/CMakeCache.txt" ]]; then
                desktop_build="${HOST_DIR}/build/linux-service"
            else
                echo "[Linux] Configuring desktop preset (linux-desktop)..."
                cmake --preset linux-desktop -S "$HOST_DIR"
            fi
            echo "[Linux] Building Tier 1/2 desktop targets in $(basename "$desktop_build")..."
            cmake --build "$desktop_build" \
                --target psb-desktop psb-tui psb-factory psb-calib \
                -j"$(nproc)"
        else
            local linux_build="${HOST_DIR}/build/linux-service"
            echo "[Linux] Configuring & building Tier 1/2/3 targets (linux-service)..."
            cmake --preset linux-service -S "$HOST_DIR"
            cmake --build "$linux_build" \
                --target psb-desktop psb-tui psb-factory psb-calib psb-svc psb-gateway psbctl \
                -j"$(nproc)"
        fi
    fi

    # 1. Desktop Linux tarball
    if [[ "$BUNDLE" == "desktop" || "$BUNDLE" == "all" ]]; then
        local desktop_pkg="psb-desktop-${DESKTOP_VERSION}-linux-${LINUX_ARCH}"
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
    fi

    # 2. Service Linux tarball
    if [[ "$BUNDLE" == "service" || "$BUNDLE" == "all" ]]; then
        local service_pkg="psb-service-${SERVICE_VERSION}-linux-${LINUX_ARCH}"
        local service_stage="${DEPLOY_DIR}/${service_pkg}"
        local service_tar="${DEPLOY_DIR}/${service_pkg}.tar.gz"

        require_file "${BIN_DIR}/psb-svc"
        require_file "${BIN_DIR}/psb-gateway"
        require_file "${BIN_DIR}/psbctl"
        require_file "${BIN_DIR}/psb-factory"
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
    fi
}

package_windows() {
    if [[ "$BUNDLE" == "service" ]]; then
        echo "[Windows] NOTE: Skipping Windows target for --bundle service (Tier 3 services are Linux-only)."
        return 0
    fi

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

    local win_pkg="psb-desktop-${DESKTOP_VERSION}-windows-x86_64"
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

    (cd "$DEPLOY_DIR" && zip -qr "$win_zip" "$win_pkg")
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
