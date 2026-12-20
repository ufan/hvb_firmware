# Version & Release Management Guide — Jianwei Voltage-Control Boards

This is the practical, day-to-day companion to
[`docs/adr/005-version-management-and-board-identity.md`](../adr/005-version-management-and-board-identity.md)
(the design doc — read that for the *why*; this doc is the *how*). It's for
anyone who needs to answer "what version is this board/tool running?", cut
a release tag, or add a new board variant to the lookup table.

*(中文版本: none yet.)*

Related: [`modbus-reference.md`](modbus-reference.md) §1/§6 (the
`Protocol`/`FW Version`/`Variant ID`/`Board HW Revision` wire registers
this doc explains the meaning of), [`channel-capability-model.md`](channel-capability-model.md)
(capability flags — a related but distinct concept from board identity),
[`compatibility-matrix.md`](compatibility-matrix.md) (which board variant
needs which minimum firmware/protocol), [`../../CHANGELOG.md`](../../CHANGELOG.md)
(every tagged release, newest first). This doc stays deliberately compact
— those two are reference tables that grow over time, kept separate so
this guide doesn't.

---

## 1. The five dimensions, at a glance

| Dimension | Scheme | Where it lives | Tagged in git? |
|---|---|---|---|
| Board family | Label only (`jw_*` naming) | Documentation/naming convention | No |
| Board variant | Zephyr board name | `boards/jianwei/<name>/` | No |
| Hardware revision | Zephyr `board.yml` `revisions:` | `board.yml`, `BOARD_HW_REVISION` register | No |
| Firmware | SemVer `MAJOR.MINOR.PATCH` | `FW_VERSION` register, embedded via git tag at build time | **Yes** — `firmware-vX.Y.Z` |
| Protocol | `MAJOR.MINOR` | `VC_PROTOCOL_MAJOR/MINOR` in `include/reg_store/reg_map.h` | No (embedded in firmware, versioned via firmware's own history) |
| Host tools | SemVer per tool | Each tool's own build | **Yes** — `<tool-name>-vX.Y.Z` |

Only **firmware** and **host tools** get git tags. Board identity (family/
variant/revision) and protocol version are reported facts, not release
artifacts — see §3.

---

## 2. Checking what's currently running

**On a connected board** (illustrative — CLI's `info` command, TUI's menu
bar/status bar, and the factory REPL's `info` command each show the same
facts with slightly different labels/layout):

```
Tool:        psb-factory v1.0.0
Protocol:    3.4
Variant:     jw_hvb (HVB family, rev B)
FW Version:  v0.93.0
```

The first line is the host tool's **own** version, not the board's —
every tool embeds it at build time from its own `<tool-name>-vX.Y.Z` git
tag (`host/cmake/tool_version.cmake`, the same mechanism as
`cmake/fw_version.cmake` but per tool), so a running binary can always
report what it is without needing a board connected. The remaining three
come from four system input registers (`modbus-reference.md` §6, offsets
0/1/2/10-11/16), decoded host-side by `host/libs/psb_core/board_catalog.h`
(`variantName`, `variantFamily`, `hwRevisionLabel`) and `register_map.h`'s
`formatFwVersion`. The wire protocol itself stays numeric-only — the
human-readable names are a host-tool-side lookup, not something the
firmware sends as a string.

**In the repo, for the currently checked-out commit:**

```sh
# Firmware version this commit would build
git describe --tags --match "firmware-v*" --always --dirty

# A specific host deliverable's version this commit would build
git describe --tags --match "psb-desktop-v*" --always --dirty
git describe --tags --match "psb-tui-v*" --always --dirty
git describe --tags --match "psb-factory-v*" --always --dirty
git describe --tags --match "psb-svc-v*" --always --dirty
git describe --tags --match "psb-gateway-v*" --always --dirty
git describe --tags --match "psbctl-v*" --always --dirty
```

Each resolves independently — cutting a tag for one tool doesn't move the
others. If no matching tag is reachable, you get an abbreviated commit hash
(firmware) or `dev` (deploy scripts) as the fallback — never a build
failure.

**All tags in the repo, with their release notes:**

```sh
git tag -l -n99 | sort -V
```

---

## 3. Board identity: family, variant, revision

Three levels — full rationale and the mechanical test for classifying a
hardware change lives in the design doc §3; the short version:

| Level | Example | Mechanism | Sequential or parallel? |
|---|---|---|---|
| Family | "HVB family" | Naming convention only | N/A |
| Variant | `jw_hvb` (`VARIANT_ID=1`), `jw_lvb` (`VARIANT_ID=2`) | Distinct Zephyr board name | Parallel — siblings, neither supersedes the other |
| Hardware revision | `rev A` (`0`), `rev B` (`1`) | `board.yml` `revisions:` → `BOARD_HW_REVISION` register | Sequential — default is always the latest |

**Adding a new board variant**: update `host/libs/psb_core/board_catalog.h`'s
`variantName()`/`variantFamily()` switch statements — that's the one place
host tools need to learn the new name. The firmware-side `VC_VARIANT_ID`
Kconfig (documented in `lib/voltage_control/Kconfig`) is the numeric source
of truth; `board_catalog.h` must stay in sync with it (same discipline as
`channel-capability-model.md`'s capability-flag table).

**Adding a real hardware revision**: declare `revision:` entries in
`boards/jianwei/<board>/board.yml` (as `jw_hvb` does for `A` = `0` and
`B` = `1`, with `<board>_<rev>_defconfig` setting `CONFIG_VC_BOARD_HW_REVISION`
and optional `<board>_<rev>.overlay`). Extend `board_catalog.h`'s
`hwRevisionLabel()` if the generic `0=rev A, 1=rev B, ...` scheme isn't
descriptive enough for that variant.

**Channel count is not part of this hierarchy** — it's a devicetree build
parameter (e.g. `jw_hvb_1ch.overlay`), not a board variant or revision. See
design doc §5.

**Which board needs which minimum firmware/protocol**: see
[`compatibility-matrix.md`](compatibility-matrix.md) — kept as a separate,
independently-maintained reference table rather than inline here.

---

## 4. Host-tool compatibility behavior

Every direct-Modbus host tool and service connects through the shared
compatibility check in `host/libs/psb_core` (`Psb::Core`) — single-board tools via
`PsbModbusClient::connect()`, and multi-board `psb-tui` / `psb-desktop` / `psb-svc`
sessions via `PsbBoardSession::verifyProtocol()` (both delegating to
`register_map.h::protocolCompatible()`), which enforces:

- **Protocol major must match exactly.** A firmware reporting a different
  major version speaks an incompatible wire format — the tool refuses to
  connect, it does not attempt to proceed with a warning.
- **Protocol minor must be `>=`** what the tool was built against. A newer
  firmware may expose registers the tool doesn't know about, which is
  harmless; an older firmware might be missing something the tool needs.

Example refusal message (firmware protocol 3.1, tool built against 3.3):

```
firmware protocol v3.1 is incompatible with this tool (requires v3.3 or newer, same major version)
```

**Firmware version and hardware revision never gate this check** — they're
read and displayed for diagnostics only (§2). This is deliberate: a tool
shouldn't refuse to talk to a board just because it's running an older
*firmware release* that still speaks the same *protocol*.

---

## 5. Cutting a release tag

### Firmware

```sh
git tag -a firmware-vX.Y.Z -m "$(cat <<'EOF'
firmware-vX.Y.Z

Highlights since <previous tag>:
- ...

This tag marks a firmware release point, independent of host-tools
and board-variant releases.
EOF
)"
```

One firmware tag covers every board variant/revision buildable from that
commit — there's no per-variant firmware version (design doc §6). Bump
**MAJOR** for a breaking behavior/protocol change, **MINOR** for
backward-compatible additions, **PATCH** for fixes.

### A host deliverable

```sh
git tag -a psb-desktop-vX.Y.Z -m "psb-desktop-vX.Y.Z — <one-line summary>"
```

Repeat per executable deliverable (`psb-desktop`, `psb-tui`, `psb-factory`,
`psb-svc`, `psb-gateway`, `psbctl`) — each is tagged independently, on its own
release cadence. Internal libraries (`psb_calibration`, `psb_ui_api`,
`psb_service_grpc`, `psb_gateway_core`) are **not** tagged separately; the Tier
0 SDK package (`find_package(Psb)`) versions its CMake package config
(`PsbConfigVersion.cmake`) alongside major host releases.

### After tagging

Tags are local until pushed:

```sh
git push origin firmware-vX.Y.Z psb-desktop-vX.Y.Z psb-tui-vX.Y.Z psb-factory-vX.Y.Z psb-svc-vX.Y.Z psb-gateway-vX.Y.Z psbctl-vX.Y.Z
```

`host/package_release.sh` resolves per-component tags (`--match 'psb-desktop-v*'`
and `--match 'psb-svc-v*'`) and Linux architecture (`uname -m` → `x86_64` / `aarch64`)
automatically (or accepts `--version <tag>`, `--bundle desktop|service|all`, and
`--output-dir <dir>`) when building `psb-desktop-<ver>-{linux-<arch>.tar.gz,windows-x86_64.zip}`
(rooted under its top-level `<pkg>/` directory) and
`psb-service-<ver>-linux-<arch>.tar.gz`, while each binary embeds its own
`<tool>-v*` tag via `host/cmake/tool_version.cmake` — no script changes needed
after tagging.

**Record it**: add a row to [`../../CHANGELOG.md`](../../CHANGELOG.md) in
the same commit/PR as the tag.

---

## 6. Where the mechanism lives (file map)

| Concern | File(s) |
|---|---|
| Firmware version generation | `cmake/fw_version.cmake`, `cmake/fw_version.h.in` |
| Firmware version register | `lib/sys_status/sys_uptime.c` (`FW_VERSION`), `lib/sys_status/sys_status_shell.c` (shell display) |
| Board HW revision register | `lib/voltage_control/Kconfig` (`CONFIG_VC_BOARD_HW_REVISION`), `include/reg_store/vc_global_regs.def`, `include/reg_store/modbus_view.def`, `lib/voltage_control/vc_runtime.c` |
| Protocol version constants | `include/reg_store/reg_map.h` (`VC_PROTOCOL_MAJOR/MINOR`) |
| Channel-count build overlays | `boards/jianwei/jw_hvb/jw_hvb_1ch.overlay`, documented in `README.md` |
| Host-tool release packaging | `host/package_release.sh` (`--platform linux\|windows\|all`, `--bundle desktop\|service\|all`, `--version <tag>`, `--output-dir <dir>`) |
| Host-tool version resolution (embedded in binary) | `host/cmake/tool_version.cmake`, `host/cmake/tool_version.h.in` — call `tool_version(<target>)` in a tool's `CMakeLists.txt`; use `TOOL_VERSION_STRING` in its C++ |
| Host-tool compat-check | `host/libs/psb_core/psb_board_session.cpp` (`verifyProtocol()`), `host/libs/psb_core/psb_modbus_client.cpp` (`connect()`), `register_map.h` (`protocolCompatible()`) |
| Board/variant/revision lookup table | `host/libs/psb_core/board_catalog.h` |
| Firmware version formatting | `host/libs/psb_core/register_map.h` (`formatFwVersion()`) |
| Release history | [`../../CHANGELOG.md`](../../CHANGELOG.md) |
| Board/hardware compatibility | [`compatibility-matrix.md`](compatibility-matrix.md) |
