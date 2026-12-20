#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# check.sh — Two-speed local verification gate for Jianwei Power Supply System.
#
# Usage:
#   ./check.sh --quick   # <2s: architecture guard + host CTest (for rapid iteration)
#   ./check.sh           # ~25s full pre-push gate: arch guard + host CTest +
#                        #      Zephyr Twister suites + jw_hvb & jw_lvb build checks
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")" && pwd -P)"
# Resolve the main repo and parent Zephyr T2 workspace even when invoked inside
# an isolated git worktree (`git worktree` / Antigravity `Workspace: "share"`).
# Use `pwd -P` everywhere so symlinked parent paths (e.g. ~/src -> ~/backup/src)
# never mix logical and physical paths in Zephyr CMake relative linker includes.
if COMMON_GIT_DIR="$(git -C "$REPO_ROOT" rev-parse --git-common-dir 2>/dev/null)"; then
    COMMON_GIT_ABS="$(cd "$REPO_ROOT" && cd "$COMMON_GIT_DIR" && pwd -P)"
    MAIN_REPO_ROOT="$(dirname "$COMMON_GIT_ABS")"
else
    MAIN_REPO_ROOT="$REPO_ROOT"
fi
WKSPC_ROOT="$(cd "${MAIN_REPO_ROOT}/.." && pwd -P)"
MODE="full"

usage() {
    cat <<EOF
Usage: $(basename "$0") [--quick | --full]
  --quick   Fast iteration check (<2s): controller_split.sh + host CTest
  --full    Full pre-push gate (~25s, default): --quick + Zephyr Twister +
            jw_hvb & jw_lvb firmware build verification
  -h, --help  Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --quick|-q) MODE="quick" ;;
        --full|-f)  MODE="full" ;;
        -h|--help)  usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

echo "== [1] Architecture boundary check =="
"${REPO_ROOT}/tests/architecture/controller_split.sh"
echo "   PASS: controller_split.sh"

if command -v python3 >/dev/null 2>&1 && [[ -f "${REPO_ROOT}/host/web/pack_assets.py" ]]; then
    echo ""
    echo "== [1b] Web frontend asset sync, typecheck & unit tests =="
    python3 "${REPO_ROOT}/host/web/pack_assets.py" --check-sources
    if [[ -x "${REPO_ROOT}/host/web/node_modules/.bin/tsc" && -f "${REPO_ROOT}/host/web/tsconfig.check.json" ]]; then
        (cd "${REPO_ROOT}/host/web" && ./node_modules/.bin/tsc -p tsconfig.check.json --noEmit)
    fi
fi

if command -v node >/dev/null 2>&1 && [[ -d "${REPO_ROOT}/host/web/tests" ]]; then
    (cd "${REPO_ROOT}/host/web" && node --test tests/*.test.ts)
fi

echo ""
echo "== [2] Host & service CTest suites =="
HOST_BUILD_DIR=""
for candidate in \
    "${REPO_ROOT}/host/build/linux-service" \
    "${REPO_ROOT}/host/build/linux-release"; do
    if [[ -f "${candidate}/CTestTestfile.cmake" ]]; then
        HOST_BUILD_DIR="$candidate"
        break
    fi
done

if [[ -z "$HOST_BUILD_DIR" ]]; then
    echo "   Configuring & building host tests (linux-service preset)..."
    HOST_BUILD_DIR="${REPO_ROOT}/host/build/linux-service"
    cmake --preset linux-service -S "${REPO_ROOT}/host"
fi
cmake --build "$HOST_BUILD_DIR" \
    --target psb_sdk_tests psb_core_tests psb_store_tests psb_calibration_tests psb_ui_api_tests \
    -j"$(nproc)" >/dev/null
if grep -q '^BUILD_FACTORY:BOOL=ON' "${HOST_BUILD_DIR}/CMakeCache.txt" 2>/dev/null; then
    cmake --build "$HOST_BUILD_DIR" --target psb-factory psb_factory_tests -j"$(nproc)" >/dev/null
fi
if grep -q '^BUILD_FACTORY_TUI:BOOL=ON' "${HOST_BUILD_DIR}/CMakeCache.txt" 2>/dev/null; then
    cmake --build "$HOST_BUILD_DIR" --target psb-calib psb_calib_tests -j"$(nproc)" >/dev/null
fi
if grep -q '^BUILD_DESKTOP_TUI:BOOL=ON' "${HOST_BUILD_DIR}/CMakeCache.txt" 2>/dev/null; then
    cmake --build "$HOST_BUILD_DIR" --target psb-tui psb_tui_tests -j"$(nproc)" >/dev/null
fi
if grep -q '^BUILD_DESKTOP_GUI:BOOL=ON' "${HOST_BUILD_DIR}/CMakeCache.txt" 2>/dev/null; then
    cmake --build "$HOST_BUILD_DIR" --target psb-desktop -j"$(nproc)" >/dev/null
fi
if grep -q '^BUILD_SERVICE:BOOL=ON' "${HOST_BUILD_DIR}/CMakeCache.txt" 2>/dev/null; then
    cmake --build "$HOST_BUILD_DIR" \
        --target psb-svc psb-gateway psbctl psb_service_grpc_tests psbctl_tests psb_gateway_tests psb_daemon_lifecycle_tests \
        -j"$(nproc)" >/dev/null
fi
ctest --test-dir "$HOST_BUILD_DIR" --output-on-failure

if command -v python3 >/dev/null 2>&1 && [[ -d "${REPO_ROOT}/tools/factory/07_instrumental_cal/tests" ]]; then
    echo ""
    echo "== [2b] Factory calibration wrapper unit tests =="
    python3 -m unittest discover -s "${REPO_ROOT}/tools/factory/07_instrumental_cal/tests" -v
fi

if [[ -x "${REPO_ROOT}/host/tests/test_package_release.sh" ]]; then
    echo ""
    echo "== [2c] Release packager hermetic tests =="
    "${REPO_ROOT}/host/tests/test_package_release.sh"
fi

if [[ "$MODE" == "quick" ]]; then
    echo ""
    echo "== Quick check PASSED =="
    exit 0
fi

WEST_BIN="${WKSPC_ROOT}/.venv/bin/west"
if [[ -x "$WEST_BIN" ]]; then
    WEST_ENV_DIR="$(cd "$(dirname "$WEST_BIN")" && pwd)"
    export PATH="${WEST_ENV_DIR}:${PATH}"
    export VIRTUAL_ENV="$(cd "${WEST_ENV_DIR}/.." && pwd)"
elif command -v west >/dev/null 2>&1; then
    WEST_BIN="$(command -v west)"
else
    echo "ERROR: 'west' not found at ${WKSPC_ROOT}/.venv/bin/west or on PATH" >&2
    exit 1
fi

if [[ -d "${WKSPC_ROOT}/zephyr" ]]; then
    export ZEPHYR_BASE="${WKSPC_ROOT}/zephyr"
fi
# Ensure Zephyr/Twister resolves `hvb-firmware` (Kconfig, CMake, boards, DTS)
# to THIS checkout/worktree rather than the main west manifest checkout.
export ZEPHYR_EXTRA_MODULES="${REPO_ROOT}"

echo ""
echo "== [3] Firmware unit tests (Zephyr Twister) =="
"$WEST_BIN" twister \
    --clobber-output \
    --board-root "${REPO_ROOT}" \
    -p native_sim \
    -T "${REPO_ROOT}/tests/voltage_control" \
    -T "${REPO_ROOT}/tests/drivers/ads1232" \
    -O "${REPO_ROOT}/build/twister"

echo ""
echo "== [4] Firmware board compile checks (jw_hvb@A, jw_hvb@B & jw_lvb) =="
"$WEST_BIN" build -p auto -b jw_hvb@A -d "${REPO_ROOT}/build/check_jw_hvb_A" \
    "${REPO_ROOT}/applications/psb_controller" \
    -- -DBOARD_ROOT="${REPO_ROOT}" -DDTS_ROOT="${REPO_ROOT}" -DZEPHYR_EXTRA_MODULES="${REPO_ROOT}" >/dev/null
echo "   PASS: jw_hvb@A build"
"$WEST_BIN" build -p auto -b jw_hvb@B -d "${REPO_ROOT}/build/check_jw_hvb_B" \
    "${REPO_ROOT}/applications/psb_controller" \
    -- -DBOARD_ROOT="${REPO_ROOT}" -DDTS_ROOT="${REPO_ROOT}" -DZEPHYR_EXTRA_MODULES="${REPO_ROOT}" >/dev/null
echo "   PASS: jw_hvb@B build"
"$WEST_BIN" build -p auto -b jw_lvb -d "${REPO_ROOT}/build/check_jw_lvb" \
    "${REPO_ROOT}/applications/psb_controller" \
    -- -DBOARD_ROOT="${REPO_ROOT}" -DDTS_ROOT="${REPO_ROOT}" -DZEPHYR_EXTRA_MODULES="${REPO_ROOT}" >/dev/null
echo "   PASS: jw_lvb build"

echo ""
echo "== Full pre-push check PASSED =="
