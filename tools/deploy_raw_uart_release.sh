#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# deploy_raw_uart_release.sh — Build and package a self-contained release bundle
# for the jw_hvb RS-485 simple-protocol maintenance branch (raw_uart).
#
# Outputs:
#   tools/deploy/jw_hvb_raw_uart-<version>/
#   tools/deploy/jw_hvb_raw_uart-<version>.zip
#
# Usage:
#   ./tools/deploy_raw_uart_release.sh               # clean build + package
#   ./tools/deploy_raw_uart_release.sh --skip-build  # reuse existing build dirs
#   ./tools/deploy_raw_uart_release.sh --1ch         # also build/bundle 1-ch SKU
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
DEPLOY_DIR="${SCRIPT_DIR}/deploy"

BUILD_RS485="${REPO_ROOT}/build/release_raw_uart_rs485_simple"
BUILD_RS485_1CH="${REPO_ROOT}/build/release_raw_uart_rs485_simple_1ch"
BUILD_MODBUS="${REPO_ROOT}/build/release_raw_uart_modbus"

SKIP_BUILD=false
INCLUDE_1CH=false
WEST_BIN=""

usage() {
    cat <<EOF
Usage: $(basename "$0") [options]
  --skip-build    Reuse existing build/release_raw_uart_* directories
  --1ch           Also build and include jw_hvb 1-channel SKU overlay
  -h, --help      Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --skip-build) SKIP_BUILD=true ;;
        --1ch) INCLUDE_1CH=true ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

find_west() {
    # Prefer the west workspace's own Zephyr venv (which has pyelftools, etc.)
    # before falling back to a global west on PATH.
    local candidate="${REPO_ROOT}/../.venv/bin/west"
    if [[ -x "$candidate" ]]; then
        echo "$candidate"
        return
    fi
    if command -v west >/dev/null 2>&1; then
        command -v west
        return
    fi
    echo "ERROR: 'west' not found at ${candidate} or on PATH" >&2
    exit 1
}

WEST_BIN="$(find_west)"
WEST_ENV_DIR="$(dirname "$WEST_BIN")"
export PATH="${WEST_ENV_DIR}:${PATH}"
if [[ -f "${WEST_ENV_DIR}/activate" ]]; then
    export VIRTUAL_ENV="$(cd "${WEST_ENV_DIR}/.." && pwd)"
fi

GIT_TAG="$(git -C "$REPO_ROOT" describe --tags --match "firmware-v*" --always --dirty 2>/dev/null || echo "dev")"
GIT_SHA="$(git -C "$REPO_ROOT" rev-parse HEAD)"
GIT_BRANCH="$(git -C "$REPO_ROOT" rev-parse --abbrev-ref HEAD)"
BUILD_DATE_UTC="$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
ZEPHYR_REV="$(sed -n 's/^[[:space:]]*revision:[[:space:]]*//p' "${REPO_ROOT}/west.yml" | head -n 1)"

BUNDLE_NAME="jw_hvb_raw_uart-${GIT_TAG}"
STAGE_DIR="${DEPLOY_DIR}/${BUNDLE_NAME}"
ZIP_PATH="${DEPLOY_DIR}/${BUNDLE_NAME}.zip"

echo "=== jw_hvb raw_uart Self-Contained Release Packager ==="
echo "  Tag / Version : ${GIT_TAG}"
echo "  Commit        : ${GIT_SHA} (${GIT_BRANCH})"
echo "  Zephyr rev    : ${ZEPHYR_REV:-unknown}"
echo "  West          : ${WEST_BIN}"
echo "  Include 1ch   : ${INCLUDE_1CH}"
echo "  Output zip    : ${ZIP_PATH}"
echo ""

if ! $SKIP_BUILD; then
    echo "[1/5] Building jw_hvb RS485-simple firmware (2-channel default)..."
    "$WEST_BIN" build -p always -b jw_hvb -d "$BUILD_RS485" \
        "${REPO_ROOT}/applications/psb_controller" \
        -- -DEXTRA_CONF_FILE=rs485_simple.conf

    if $INCLUDE_1CH; then
        echo ""
        echo "[1b/5] Building jw_hvb RS485-simple firmware (1-channel SKU overlay)..."
        "$WEST_BIN" build -p always -b jw_hvb -d "$BUILD_RS485_1CH" \
            "${REPO_ROOT}/applications/psb_controller" \
            -- -DEXTRA_CONF_FILE=rs485_simple.conf \
               -DEXTRA_DTC_OVERLAY_FILE="${REPO_ROOT}/boards/jianwei/jw_hvb/jw_hvb_1ch.overlay"
    fi

    echo ""
    echo "[2/5] Building companion jw_hvb Modbus firmware (for initial/RMA calibration)..."
    "$WEST_BIN" build -p always -b jw_hvb -d "$BUILD_MODBUS" \
        "${REPO_ROOT}/applications/psb_controller"
else
    echo "[1-2/5] Skipping builds (--skip-build)"
fi

for dir in "$BUILD_RS485" "$BUILD_MODBUS"; do
    for ext in hex bin elf; do
        if [[ ! -f "${dir}/zephyr/zephyr.${ext}" ]]; then
            echo "ERROR: Missing build artifact: ${dir}/zephyr/zephyr.${ext}" >&2
            exit 1
        fi
    done
done

FW_VER_HEADER="${BUILD_RS485}/include/generated/fw_version.h"
FW_MAJOR="$(sed -n 's/^#define FW_VERSION_MAJOR[[:space:]]*//p' "$FW_VER_HEADER")"
FW_MINOR="$(sed -n 's/^#define FW_VERSION_MINOR[[:space:]]*//p' "$FW_VER_HEADER")"
FW_PATCH="$(sed -n 's/^#define FW_VERSION_PATCH[[:space:]]*//p' "$FW_VER_HEADER")"
FW_SEMVER="${FW_MAJOR}.${FW_MINOR}.${FW_PATCH}"
echo ""
echo "Verified embedded FW_VERSION: v${FW_SEMVER}"

echo ""
echo "[3/5] Staging release bundle at ${STAGE_DIR}..."
rm -rf "$STAGE_DIR"
mkdir -p \
    "${STAGE_DIR}/firmware" \
    "${STAGE_DIR}/firmware_calibration" \
    "${STAGE_DIR}/cli/rs485_simple_cli" \
    "${STAGE_DIR}/cli/wheels" \
    "${STAGE_DIR}/docs"

# Primary RS-485 simple firmware (2-channel)
cp "${BUILD_RS485}/zephyr/zephyr.hex" "${STAGE_DIR}/firmware/jw_hvb_rs485_simple.hex"
cp "${BUILD_RS485}/zephyr/zephyr.bin" "${STAGE_DIR}/firmware/jw_hvb_rs485_simple.bin"
cp "${BUILD_RS485}/zephyr/zephyr.elf" "${STAGE_DIR}/firmware/jw_hvb_rs485_simple.elf"
cp "${BUILD_RS485}/zephyr/.config"    "${STAGE_DIR}/firmware/jw_hvb_rs485_simple.config"

# Optional 1-channel SKU
if $INCLUDE_1CH && [[ -f "${BUILD_RS485_1CH}/zephyr/zephyr.hex" ]]; then
    cp "${BUILD_RS485_1CH}/zephyr/zephyr.hex" "${STAGE_DIR}/firmware/jw_hvb_1ch_rs485_simple.hex"
    cp "${BUILD_RS485_1CH}/zephyr/zephyr.bin" "${STAGE_DIR}/firmware/jw_hvb_1ch_rs485_simple.bin"
    cp "${BUILD_RS485_1CH}/zephyr/zephyr.elf" "${STAGE_DIR}/firmware/jw_hvb_1ch_rs485_simple.elf"
    cp "${BUILD_RS485_1CH}/zephyr/.config"    "${STAGE_DIR}/firmware/jw_hvb_1ch_rs485_simple.config"
fi

# Companion Modbus firmware (for board calibration / RMA)
cp "${BUILD_MODBUS}/zephyr/zephyr.hex" "${STAGE_DIR}/firmware_calibration/jw_hvb_modbus.hex"
cp "${BUILD_MODBUS}/zephyr/zephyr.bin" "${STAGE_DIR}/firmware_calibration/jw_hvb_modbus.bin"
cp "${BUILD_MODBUS}/zephyr/zephyr.elf" "${STAGE_DIR}/firmware_calibration/jw_hvb_modbus.elf"
cp "${BUILD_MODBUS}/zephyr/.config"    "${STAGE_DIR}/firmware_calibration/jw_hvb_modbus.config"

# OpenOCD board config (for CMSIS-DAP probes)
cp "${REPO_ROOT}/boards/jianwei/jw_hvb/support/openocd.cfg" \
   "${STAGE_DIR}/firmware/openocd_jw_hvb.cfg"

# Python CLI source (excluding any local venv or pycache)
tar -C "${REPO_ROOT}/tools/rs485_simple_cli" \
    --exclude='.venv' --exclude='__pycache__' --exclude='*.pyc' --exclude='.pytest_cache' \
    -cf - . | tar -C "${STAGE_DIR}/cli/rs485_simple_cli" -xf -

# Offline wheels for pyserial + rs485-simple-adapter-cli (pure Python, works on Linux/macOS/Windows)
WHEELS_BUNDLED="no"
if "${WEST_ENV_DIR}/python3" -m pip download --only-binary=:all: --no-deps \
    -d "${STAGE_DIR}/cli/wheels" "pyserial>=3.5" >/dev/null 2>&1 \
   || python3 -m pip download --only-binary=:all: --no-deps \
    -d "${STAGE_DIR}/cli/wheels" "pyserial>=3.5" >/dev/null 2>&1; then
    WHEELS_BUNDLED="yes"
fi
if command -v uv >/dev/null 2>&1; then
    uv build --wheel --out-dir "${STAGE_DIR}/cli/wheels" "${REPO_ROOT}/tools/rs485_simple_cli" >/dev/null 2>&1 || true
fi
if [[ "$WHEELS_BUNDLED" == "yes" ]]; then
    echo "  + Bundled offline wheels: $(ls "${STAGE_DIR}/cli/wheels/" | tr '\n' ' ')"
else
    echo "  ! Note: could not download pyserial wheel (offline environment); cli/wheels may be incomplete"
    rmdir "${STAGE_DIR}/cli/wheels" 2>/dev/null || true
fi

# Documentation
cp "${REPO_ROOT}/docs/guide/rs485-simple-adapter-guide.md"     "${STAGE_DIR}/docs/"
cp "${REPO_ROOT}/docs/guide/rs485-simple-adapter-guide.zh.md"  "${STAGE_DIR}/docs/"
cp "${REPO_ROOT}/docs/guide/rs485-simple-adapter-guide.zh.pdf" "${STAGE_DIR}/docs/"

# ---- Standalone Linux/macOS flash script (NO west, NO full-chip erase) ----
cat <<'FLASH_SH' > "${STAGE_DIR}/firmware/flash.sh"
#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Self-contained firmware flasher for jw_hvb (STM32F429BI).
# Works directly from the extracted release bundle — no Zephyr SDK or `west` needed.
#
# IMPORTANT: Never performs a full-chip erase. Only application sectors in Flash
# Bank 1 (0x08000000) covered by the .hex image are erased and programmed, so
# board calibration data in Flash Bank 2 NVS (0x08100000, 48 KiB) is preserved.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUNDLE_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

TARGET="rs485_simple"
RUNNER="jlink"
VERIFY_SHA=true
DRY_RUN=false
OPENOCD_CFG="${SCRIPT_DIR}/openocd_jw_hvb.cfg"

usage() {
    cat <<EOF
Usage: $(basename "$0") [options]

Options:
  --target NAME   Firmware image to flash:
                    rs485_simple     2-ch RS485-simple FPGA firmware (default)
                    rs485_simple_1ch 1-ch SKU RS485-simple firmware (if bundled)
                    modbus           Companion Modbus firmware (for calibration/RMA)
  --runner NAME   Debug probe runner:
                    jlink            SEGGER J-Link via JLinkExe (default)
                    openocd          CMSIS-DAP probe (e.g. RPi Debug Probe) via openocd
  --no-verify     Skip SHA256SUMS integrity check before flashing
  --dry-run       Print exact probe command without flashing hardware
  -h, --help      Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --target) TARGET="${2:?missing value for --target}"; shift 2 ;;
        --runner) RUNNER="${2:?missing value for --runner}"; shift 2 ;;
        --no-verify) VERIFY_SHA=false; shift ;;
        --dry-run) DRY_RUN=true; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

case "$TARGET" in
    rs485_simple)
        HEX_REL="firmware/jw_hvb_rs485_simple.hex"
        ;;
    rs485_simple_1ch)
        HEX_REL="firmware/jw_hvb_1ch_rs485_simple.hex"
        ;;
    modbus)
        HEX_REL="firmware_calibration/jw_hvb_modbus.hex"
        ;;
    *)
        echo "ERROR: Invalid --target '${TARGET}' (expected rs485_simple, rs485_simple_1ch, or modbus)" >&2
        exit 2
        ;;
esac

HEX_PATH="${BUNDLE_ROOT}/${HEX_REL}"
if [[ ! -f "$HEX_PATH" ]]; then
    echo "ERROR: Firmware image not found in bundle: ${HEX_PATH}" >&2
    exit 1
fi

if $VERIFY_SHA && [[ -f "${BUNDLE_ROOT}/SHA256SUMS" ]]; then
    if command -v sha256sum >/dev/null 2>&1; then
        echo "== Verifying SHA-256 of ${HEX_REL} =="
        (cd "$BUNDLE_ROOT" && grep "  ${HEX_REL}\$" SHA256SUMS | sha256sum -c -)
    else
        echo "Warning: sha256sum not found; skipping checksum check."
    fi
fi

echo "== Flashing jw_hvb (${TARGET}) via ${RUNNER} =="
echo "   Image : ${HEX_PATH}"
echo "   Note  : Sector-erase only (Bank 2 NVS calibration at 0x08100000 preserved)"

case "$RUNNER" in
    jlink)
        JLINK_CMD="$(mktemp)"
        trap 'rm -f "$JLINK_CMD"' EXIT
        cat <<EOF > "$JLINK_CMD"
si SWD
speed 4000
r
h
loadfile ${HEX_PATH}
r
g
q
EOF
        if $DRY_RUN; then
            echo "[dry-run] JLinkExe -device STM32F429BI -if SWD -speed 4000 -autoconnect 1 -ExitOnError 1 -CommanderScript <tmp>"
            echo "[dry-run] CommanderScript contents:"
            sed 's/^/  /' "$JLINK_CMD"
            exit 0
        fi
        if ! command -v JLinkExe >/dev/null 2>&1; then
            echo "ERROR: 'JLinkExe' not found on PATH. Install SEGGER J-Link Software Pack." >&2
            exit 1
        fi
        JLinkExe -device STM32F429BI -if SWD -speed 4000 -autoconnect 1 -ExitOnError 1 -CommanderScript "$JLINK_CMD"
        ;;
    openocd)
        if $DRY_RUN; then
            echo "[dry-run] openocd -f \"${OPENOCD_CFG}\" -c \"program ${HEX_PATH} verify reset exit\""
            exit 0
        fi
        if ! command -v openocd >/dev/null 2>&1; then
            echo "ERROR: 'openocd' not found on PATH. Install openocd (with CMSIS-DAP support)." >&2
            exit 1
        fi
        openocd -f "$OPENOCD_CFG" -c "program ${HEX_PATH} verify reset exit"
        ;;
    *)
        echo "ERROR: Invalid --runner '${RUNNER}' (expected jlink or openocd)" >&2
        exit 2
        ;;
esac

echo "== Flash complete (${TARGET}) =="
FLASH_SH
chmod +x "${STAGE_DIR}/firmware/flash.sh"

# ---- Standalone Windows J-Link batch flasher (NO full-chip erase) ----
cat <<'FLASH_BAT' > "${STAGE_DIR}/firmware/flash_jlink.bat"
@echo off
setlocal
REM Self-contained Windows J-Link flasher for jw_hvb (STM32F429BI).
REM Preserves NVS calibration in Flash Bank 2 (0x08100000) — NO full-chip erase.
REM
REM Usage:
REM   flash_jlink.bat              (flashes jw_hvb_rs485_simple.hex)
REM   flash_jlink.bat modbus       (flashes companion jw_hvb_modbus.hex for calibration)

set "SCRIPT_DIR=%~dp0"
set "HEX_FILE=%SCRIPT_DIR%jw_hvb_rs485_simple.hex"
if /I "%~1"=="modbus" set "HEX_FILE=%SCRIPT_DIR%..\firmware_calibration\jw_hvb_modbus.hex"
if /I "%~1"=="1ch"    set "HEX_FILE=%SCRIPT_DIR%jw_hvb_1ch_rs485_simple.hex"

if not exist "%HEX_FILE%" (
    echo ERROR: Firmware file not found: %HEX_FILE%
    exit /b 1
)

set "JLINK_EXE=JLink.exe"
where %JLINK_EXE% >nul 2>&1
if errorlevel 1 (
    if exist "C:\Program Files\SEGGER\JLink\JLink.exe" set "JLINK_EXE=C:\Program Files\SEGGER\JLink\JLink.exe"
)

set "CMD_FILE=%TEMP%\jw_hvb_flash_%RANDOM%.jlink"
(
    echo si SWD
    echo speed 4000
    echo r
    echo h
    echo loadfile "%HEX_FILE%"
    echo r
    echo g
    echo q
) > "%CMD_FILE%"

echo Flashing %HEX_FILE% to STM32F429BI (sector-erase only, NVS preserved)...
"%JLINK_EXE%" -device STM32F429BI -if SWD -speed 4000 -autoconnect 1 -ExitOnError 1 -CommanderScript "%CMD_FILE%"
set "RC=%ERRORLEVEL%"
del /q "%CMD_FILE%" >nul 2>&1
exit /b %RC%
FLASH_BAT

# ---- Release Manifest ----
cat <<EOF > "${STAGE_DIR}/RELEASE_MANIFEST.txt"
Product        : Jianwei jw_hvb (RS-485 Simple FPGA Prototype Protocol)
Release Tag    : ${GIT_TAG}
FW_VERSION     : v${FW_SEMVER}
Git Branch     : ${GIT_BRANCH}
Git Commit     : ${GIT_SHA}
Build Time UTC : ${BUILD_DATE_UTC}
Zephyr Version : ${ZEPHYR_REV:-unknown}
Board          : jw_hvb (STM32F429BIT6, SWD 4000 kHz)
Flash Layout   : App Bank 1 @ 0x08000000; NVS Calibration Bank 2 @ 0x08100000 (48 KiB)
Offline Wheels : ${WHEELS_BUNDLED}

Exact Source Build Commands:
  # Primary RS485-simple firmware (2-channel):
  west build -p always -b jw_hvb applications/psb_controller -- -DEXTRA_CONF_FILE=rs485_simple.conf

  # Companion Modbus firmware (for initial/RMA calibration):
  west build -p always -b jw_hvb applications/psb_controller
EOF

# ---- Self-Contained Release Guide (README.md) ----
cat <<EOF > "${STAGE_DIR}/README.md"
# jw_hvb RS-485 Simple Firmware — Release Bundle (\`${GIT_TAG}\`)

Self-contained maintenance bundle for shipped \`jw_hvb\` prototype units using the
minimal 4-byte fixed-frame RS-485 protocol (\`raw_uart\` branch, embedded
\`FW_VERSION = v${FW_SEMVER}\`).

No Zephyr SDK, \`west\` workspace, or source checkout is required to flash or
bench-test boards from this archive.

---

## 1. Bundle Contents

| Path | Purpose |
| --- | --- |
| \`RELEASE_MANIFEST.txt\` | Exact git tag/commit, embedded \`FW_VERSION\`, Zephyr version, flash layout |
| \`SHA256SUMS\` | SHA-256 checksums for every artifact in this bundle |
| \`firmware/jw_hvb_rs485_simple.{hex,bin,elf,config}\` | Primary RS-485 simple firmware (2-ch \`jw_hvb\`) + debug symbols & Kconfig |
| \`firmware/flash.sh\` | Standalone Linux/macOS flasher (J-Link & OpenOCD/CMSIS-DAP; preserves NVS) |
| \`firmware/flash_jlink.bat\` | Standalone Windows J-Link flasher (preserves NVS) |
| \`firmware/openocd_jw_hvb.cfg\` | OpenOCD config for CMSIS-DAP probes (e.g. Raspberry Pi Debug Probe) |
| \`firmware_calibration/jw_hvb_modbus.{hex,bin,elf,config}\` | Companion Modbus firmware from the same commit for new-board / RMA calibration |
| \`cli/rs485_simple_cli/\` | Portable Python CLI bench tool standing in for the FPGA host |
| \`cli/wheels/\` | Offline \`pyserial\` wheel (when bundled) for air-gapped lab PCs |
| \`docs/\` | Full FPGA protocol integration guide (English + Chinese Markdown & PDF) |

---

## 2. Verify Integrity (Optional)

\`\`\`bash
sha256sum -c SHA256SUMS
\`\`\`

---

## 3. Flashing Firmware (Preserves NVS Calibration)

> **CRITICAL:** Never run a full-chip erase! Board calibration coefficients live
> in Flash Bank 2 NVS (\`0x08100000\`, 48 KiB), separate from the application
> code in Bank 1 (\`0x08000000\`). The scripts below erase only application
> sectors covered by the \`.hex\` file.

### Linux / macOS — SEGGER J-Link (default)

Requires SEGGER J-Link Software Pack (\`JLinkExe\` on \`PATH\`):

\`\`\`bash
./firmware/flash.sh
\`\`\`

### Linux / macOS — CMSIS-DAP / Raspberry Pi Debug Probe (OpenOCD)

Requires \`openocd\` on \`PATH\`:

\`\`\`bash
./firmware/flash.sh --runner openocd
\`\`\`

### Preview command without touching hardware

\`\`\`bash
./firmware/flash.sh --dry-run
./firmware/flash.sh --runner openocd --dry-run
\`\`\`

### Windows — SEGGER J-Link

Double-click or run from Command Prompt:

\`\`\`bat
firmware\\flash_jlink.bat
\`\`\`

### Windows / Cross-Platform GUI (STM32CubeProgrammer / J-Flash Lite)

1. Connect SWD to target \`STM32F429BI\` (4000 kHz).
2. Select \`firmware/jw_hvb_rs485_simple.hex\`.
3. Program with **Sector Erase only** (do **NOT** click Full Chip Erase).
4. Reset and run.

---

## 4. Bench Testing with \`rs485_simple_cli\`

Connect the board's RS-485 port to your PC via a USB-RS485 adapter (e.g.
\`/dev/ttyACM4\` on Linux or \`COM3\` on Windows). Default UART settings are
**115200 8N1**.

### Option A: Using \`uv\` (fastest; zero global install)

\`\`\`bash
cd cli/rs485_simple_cli

# Online (downloads pyserial into local .venv on first run):
uv run rs485 read 0 --port /dev/ttyACM4 -v

# Air-gapped / offline (uses bundled wheel in ../wheels):
uv run --offline --find-links ../wheels rs485 read 0 --port /dev/ttyACM4 -v
\`\`\`

### Option B: Standard Python 3 \`venv\` (no \`uv\` required, works offline)

\`\`\`bash
cd cli/rs485_simple_cli
python3 -m venv .venv
.venv/bin/pip install --no-index --find-links ../wheels rs485-simple-adapter-cli
.venv/bin/rs485 read 0 --port /dev/ttyACM4 -v
\`\`\`

*(On Windows replace \`.venv/bin/rs485\` with \`.venv\\Scripts\\rs485.exe\` and \`--port COM3\`.)*

### Quick Bench Verification Sequence

> **Safety:** Ensure HV outputs are safely terminated/isolated before sending
> non-zero target voltages.

\`\`\`bash
# 1. Read CH0 & CH1 measured voltages (-v dumps raw 4-byte hex frames)
rs485 read 0 --port /dev/ttyACM4 -v
rs485 read 1 --port /dev/ttyACM4 -v

# 2. Command CH0 target voltage (RAM-only, whole-volt units, e.g. 50 V)
rs485 write 0 50 --port /dev/ttyACM4 -v

# 3. Verify measured voltage ramps up and tracks target
rs485 monitor --port /dev/ttyACM4 --interval 1.0

# 4. Return target to 0 V when done (or persist desired boot voltage to NVS)
rs485 write 0 0 --port /dev/ttyACM4 -v
# Optional: persist current RAM target voltage so it survives power-cycle:
# rs485 persist 0 --port /dev/ttyACM4 -v
\`\`\`

See \`docs/rs485-simple-adapter-guide.md\` (or \`.zh.pdf\`) for the complete
4-byte frame specification (\`SOF=0xAA\` / \`0x55\`, REG \`0\`–\`5\`), timing,
timeout/retry expectations, and persistence behavior.

---

## 5. Brand-New or RMA Board Calibration Workflow

Because the RS-485 simple protocol has **no calibration interface**, a fresh or
recalibrated board uses a two-step flash procedure:

1. **Flash companion Modbus firmware** (same commit, compatible NVS layout):
   \`\`\`bash
   ./firmware/flash.sh --target modbus
   # Windows: firmware\\flash_jlink.bat modbus
   \`\`\`
2. **Calibrate the board** using your standard Modbus factory tools
   (\`psb_factory_tui\` / \`jw_hvb_selfcal.py\`) and commit calibration to NVS.
3. **Flash back the RS-485 simple firmware** (preserves NVS calibration):
   \`\`\`bash
   ./firmware/flash.sh --target rs485_simple
   # Windows: firmware\\flash_jlink.bat
   \`\`\`
4. **Verify** with \`rs485 monitor --port <PORT>\`.

---

## 6. Troubleshooting

- **No response at all to \`rs485 read 0\`:**
  - Confirm the board is flashed with \`jw_hvb_rs485_simple.hex\` (not the Modbus image).
  - Verify USB-RS485 A/B polarity and 115200 8N1 baud rate.
  - Remember: malformed frames or failed operations intentionally produce **no response** (silent drop); run with \`-v\` to inspect raw frames.
- **Target voltage resets after power-cycle:**
  - \`rs485 write\` updates RAM only; send \`rs485 persist <ch>\` (REG 4/5) to save to NVS.
- **Checking embedded firmware version on a board:**
  - The 4-byte RS-485 protocol has no version register. Attach to the board's debug console / Zephyr shell (\`sys_status\`) to inspect \`FW_VERSION = v${FW_SEMVER}\`.
EOF

echo ""
echo "[4/5] Generating SHA256SUMS..."
(
    cd "$STAGE_DIR"
    find . -type f ! -name 'SHA256SUMS' | sed 's|^\./||' | sort | xargs sha256sum > SHA256SUMS
)

echo ""
echo "[5/5] Creating release archive ${ZIP_PATH}..."
rm -f "$ZIP_PATH"
(
    cd "$DEPLOY_DIR"
    zip -r -q "$(basename "$ZIP_PATH")" "$(basename "$STAGE_DIR")"
)

echo ""
echo "Done!"
echo "  Staged dir : ${STAGE_DIR}"
echo "  Archive    : ${ZIP_PATH} ($(du -h "$ZIP_PATH" | cut -f1))"
echo ""
echo "Archive contents:"
if command -v unzip >/dev/null 2>&1; then
    unzip -l "$ZIP_PATH"
else
    python3 -m zipfile -l "$ZIP_PATH"
fi
