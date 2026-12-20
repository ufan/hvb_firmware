#!/usr/bin/env bash
# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0
#
# Hermetic regression tests for host/package_release.sh:
#   1. Per-component ADR 005 git tag resolution (ignores unrelated firmware/calib tags)
#   2. Dynamic Linux arch naming (host uname -m and PSB_PACKAGE_ARCH=arm64 -> aarch64)
#   3. --bundle service works without desktop binaries in PSB_BIN_DIR
#   4. Windows .zip entries are all rooted under psb-desktop-<ver>-windows-x86_64/
#   5. --version avoids double-prefixing psb-desktop- / psb-svc- / psb-service-
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
HOST_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
PACKAGER="${HOST_DIR}/package_release.sh"

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/psb-pkg-test.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

FAKE_REPO="${TMP_DIR}/repo"
FAKE_BIN="${TMP_DIR}/bin"
OUT_DIR="${TMP_DIR}/deploy"
mkdir -p "${FAKE_REPO}/docs" "${FAKE_BIN}" "${OUT_DIR}"

echo "# Dummy User Guide" > "${FAKE_REPO}/docs/USER_GUIDE.md"

git -C "${FAKE_REPO}" init -q -b main
git -C "${FAKE_REPO}" config user.name "PSB Test"
git -C "${FAKE_REPO}" config user.email "test@example.invalid"
git -C "${FAKE_REPO}" add docs/USER_GUIDE.md
git -C "${FAKE_REPO}" commit -q -m "base"
git -C "${FAKE_REPO}" tag -a firmware-v0.99.0 -m "fw"
git -C "${FAKE_REPO}" tag -a psb-calib-v1.9.0 -m "calib"

echo "desktop" >> "${FAKE_REPO}/docs/USER_GUIDE.md"
git -C "${FAKE_REPO}" commit -qa -m "desktop release"
git -C "${FAKE_REPO}" tag -a psb-desktop-v2.1.0 -m "desktop"

echo "service" >> "${FAKE_REPO}/docs/USER_GUIDE.md"
git -C "${FAKE_REPO}" commit -qa -m "service release"
git -C "${FAKE_REPO}" tag -a psb-svc-v2.4.0 -m "svc"

# Stage stub Linux executables
for name in psb-desktop psb-tui psb-factory psb-calib psb-svc psb-gateway psbctl; do
    printf '#!/bin/sh\nexit 0\n' > "${FAKE_BIN}/${name}"
    chmod 0755 "${FAKE_BIN}/${name}"
done

normalize_arch() {
    case "$1" in
        x86_64|amd64) echo "x86_64" ;;
        aarch64|arm64) echo "aarch64" ;;
        armv7l|armhf) echo "armv7l" ;;
        *) echo "$1" ;;
    esac
}
HOST_ARCH="$(normalize_arch "$(uname -m)")"

echo "[1/4] Linux per-component ADR 005 tag resolution + host arch..."
PSB_REPO_ROOT="${FAKE_REPO}" PSB_BIN_DIR="${FAKE_BIN}" \
    "${PACKAGER}" --platform linux --output-dir "${OUT_DIR}/t1" --no-build >/dev/null

EXPECT_DESK_VER="$(git -C "${FAKE_REPO}" describe --tags --match "psb-desktop-v*" --always --dirty)"
EXPECT_DESK_VER="${EXPECT_DESK_VER#psb-desktop-}"
case "${EXPECT_DESK_VER}" in
    v2.1.0-1-g*) ;;
    *) echo "FAIL: unexpected desktop describe '${EXPECT_DESK_VER}'" >&2; exit 1 ;;
esac

DESK_TAR="${OUT_DIR}/t1/psb-desktop-${EXPECT_DESK_VER}-linux-${HOST_ARCH}.tar.gz"
SVC_TAR="${OUT_DIR}/t1/psb-service-v2.4.0-linux-${HOST_ARCH}.tar.gz"
test -f "${DESK_TAR}" || { echo "FAIL: missing ${DESK_TAR}" >&2; ls -la "${OUT_DIR}/t1" >&2; exit 1; }
test -f "${SVC_TAR}" || { echo "FAIL: missing ${SVC_TAR}" >&2; ls -la "${OUT_DIR}/t1" >&2; exit 1; }

python3 - "${DESK_TAR}" "${SVC_TAR}" "psb-desktop-${EXPECT_DESK_VER}-linux-${HOST_ARCH}/" "psb-service-v2.4.0-linux-${HOST_ARCH}/" <<'PY'
import sys, tarfile
for path, prefix in ((sys.argv[1], sys.argv[3]), (sys.argv[2], sys.argv[4])):
    with tarfile.open(path, "r:gz") as tf:
        names = tf.getnames()
    assert names, f"empty tarball: {path}"
    for n in names:
        top = prefix.rstrip("/")
        assert n == top or n.startswith(prefix), f"bad tar entry {n!r} in {path} (expected {prefix!r})"
PY
echo "   PASS"

echo "[2/4] Headless arm64 --bundle service without desktop binaries..."
SVC_ONLY_BIN="${TMP_DIR}/svc_bin"
mkdir -p "${SVC_ONLY_BIN}"
for name in psb-svc psb-gateway psbctl psb-factory; do
    cp -a "${FAKE_BIN}/${name}" "${SVC_ONLY_BIN}/"
done
PSB_REPO_ROOT="${FAKE_REPO}" PSB_BIN_DIR="${SVC_ONLY_BIN}" PSB_PACKAGE_ARCH=arm64 \
    "${PACKAGER}" --platform linux --bundle service --output-dir "${OUT_DIR}/t2" --no-build >/dev/null

ARM_TAR="${OUT_DIR}/t2/psb-service-v2.4.0-linux-aarch64.tar.gz"
test -f "${ARM_TAR}" || { echo "FAIL: missing ${ARM_TAR}" >&2; ls -la "${OUT_DIR}/t2" >&2; exit 1; }
test "$(find "${OUT_DIR}/t2" -maxdepth 1 -type f | wc -l)" -eq 1 || {
    echo "FAIL: unexpected extra archive in t2" >&2; ls -la "${OUT_DIR}/t2" >&2; exit 1;
}
echo "   PASS"

echo "[3/4] Explicit --version avoids double prefixing..."
PSB_REPO_ROOT="${FAKE_REPO}" PSB_BIN_DIR="${FAKE_BIN}" \
    "${PACKAGER}" --platform linux --version psb-desktop-v2.9.0 --output-dir "${OUT_DIR}/t3" --no-build >/dev/null
test -f "${OUT_DIR}/t3/psb-desktop-v2.9.0-linux-${HOST_ARCH}.tar.gz" || {
    echo "FAIL: --version psb-desktop-v2.9.0 did not strip prefix" >&2
    ls -la "${OUT_DIR}/t3" >&2
    exit 1
}
PSB_REPO_ROOT="${FAKE_REPO}" PSB_BIN_DIR="${FAKE_BIN}" \
    "${PACKAGER}" --platform linux --version v2.9.0 --output-dir "${OUT_DIR}/t3b" --no-build >/dev/null
test -f "${OUT_DIR}/t3b/psb-desktop-v2.9.0-linux-${HOST_ARCH}.tar.gz" || {
    echo "FAIL: --version v2.9.0 missing desktop archive" >&2
    ls -la "${OUT_DIR}/t3b" >&2
    exit 1
}
test -f "${OUT_DIR}/t3b/psb-service-v2.9.0-linux-${HOST_ARCH}.tar.gz" || {
    echo "FAIL: --version v2.9.0 missing service archive" >&2
    ls -la "${OUT_DIR}/t3b" >&2
    exit 1
}
echo "   PASS"

echo "[4/4] Windows .zip top-level directory root..."
if command -v x86_64-w64-mingw32-objdump >/dev/null 2>&1 && command -v zip >/dev/null 2>&1; then
    for exe in psb-desktop.exe psb-tui.exe psb-factory.exe psb-calib.exe; do
        if [[ -f "${HOST_DIR}/bin/${exe}" ]]; then
            cp -a "${HOST_DIR}/bin/${exe}" "${FAKE_BIN}/${exe}"
        else
            printf 'stub\n' > "${FAKE_BIN}/${exe}"
        fi
    done
    PSB_REPO_ROOT="${FAKE_REPO}" PSB_BIN_DIR="${FAKE_BIN}" \
        "${PACKAGER}" --platform windows --output-dir "${OUT_DIR}/t4" --no-build >/dev/null
    WIN_ZIP="${OUT_DIR}/t4/psb-desktop-${EXPECT_DESK_VER}-windows-x86_64.zip"
    test -f "${WIN_ZIP}" || { echo "FAIL: missing ${WIN_ZIP}" >&2; ls -la "${OUT_DIR}/t4" >&2; exit 1; }
    python3 - "${WIN_ZIP}" "psb-desktop-${EXPECT_DESK_VER}-windows-x86_64/" <<'PY'
import sys, zipfile
zip_path, prefix = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(zip_path) as zf:
    names = zf.namelist()
assert names, f"empty zip: {zip_path}"
assert all(n.startswith(prefix) for n in names), f"non-rooted entries: {names}"
assert f"{prefix}psb-desktop.exe" in names, names
assert f"{prefix}psb-calib.exe" in names, names
PY
    echo "   PASS"
else
    echo "   SKIP (x86_64-w64-mingw32-objdump or zip not installed)"
fi

# Note: invalid --bundle should exit 2
set +e
"${PACKAGER}" --bundle bogus --no-build >/dev/null 2>&1
rc=$?
set -e
test "$rc" -eq 2 || { echo "FAIL: expected exit 2 for invalid --bundle, got $rc" >&2; exit 1; }

echo "PASS: test_package_release.sh"
