# ADR 005: Version Management and Board Identity Contract

**Date:** 2026-07-19
**Status:** Accepted (Implemented in `firmware-v0.92.0` / Protocol `v3.3`, extended to Protocol `v3.4` in `firmware-v0.93.0`; host tool tags and packaging unified by [ADR 010](010-four-tier-host-architecture-and-sdk.md)). See `docs/guide/version-management-guide.md` for operational release procedures.

## 1. Problem

Before this contract, this project had no coherent versioning story:

- Firmware version (`SYS_STATUS_FW_VERSION_HIGH/LOW` in `lib/sys_status/sys_uptime.c`)
  was a hardcoded stub (`0.1`), disconnected from git history.
- Board identity (`VC_VARIANT_ID`) was a single flat enum (1=HVB, 2=LVB) with
  no way to express a hardware revision, and no way to express "same
  architecture, different channel count" without conflating it with a real
  hardware change.
- Protocol version (`VC_PROTOCOL_MAJOR/MINOR`, `3.2` at the time of design, bumped to `3.3` when `BOARD_HW_REVISION` landed) was the one
  dimension that already worked — deliberately evolved, additive-only rules
  documented inline in `include/reg_store/modbus_view.def`.
- Host tools piggybacked on the *whole repo's* git tag
  (`git describe --tags` in `host/deploy_linux.sh`) — so one tag conflated
  firmware, protocol, board definitions, and every host tool into a single number.

The root cause: firmware (a shared framework), board variants (physical
products built from that framework), the wire protocol (the contract
between firmware and host tools), and host tools (independently released
clients) are four things with genuinely different release cadences and
compatibility rules, currently sharing one undifferentiated version concept.

## 2. The five dimensions

| Dimension | What it identifies | Scheme | Source of truth | Bumped when |
|---|---|---|---|---|
| Board family | Organizational grouping ("HVB family" vs "LVB family") | Naming convention (`jw_*` prefix) — not a technical mechanism | Documentation / naming only | Never bumped — it's a label, not a version |
| Board variant | A distinct board architecture: driver set, bus protocol, which peripheral parts exist | Zephyr **board name** under `boards/jianwei/` | The board directory itself; reported via `VARIANT_ID` (existing register, reinterpreted — see §4) | A change that requires different DTS compatible-strings or Kconfig-selected drivers to compile |
| Hardware revision | A hardware iteration within one board variant that firmware/DTS topology can't see | Zephyr's native `board.yml` `revisions:` mechanism | `board.yml`, selected via `-b jw_hvb@B`; reported via new `BOARD_HW_REVISION` register (§4) | A change that only needs different revision-scoped `defconfig`/DTS values, with the identical compiled driver set |
| Firmware | The shared framework's own release, decoupled from which board(s) it's built for | SemVer `MAJOR.MINOR.PATCH` | git tag `firmware-vX.Y.Z`; embedded into `FW_VERSION` register at build time (§4, §6) | Any firmware code change reaches a release point |
| Protocol | The Modbus wire contract between firmware and host tools | `MAJOR.MINOR` (no patch — a wire contract has no bugfix tier) | `VC_PROTOCOL_MAJOR/MINOR` in `include/reg_store/reg_map.h` (already exists, unchanged) | MAJOR: breaking register/semantic change. MINOR: additive-only (new register in a previously-reserved slot) |
| Host tools | Each host-side deliverable, released on its own schedule | SemVer per tool/package | git tag `<tool-name>-vX.Y.Z` per deployable (§6) | That tool's own release point |

Two things are deliberately **not** version dimensions:

- **Channel count and capability flags** (`SUPPORTED_CHANNELS`,
  `CAPABILITY_FLAGS`, per-channel `CH_CAP_*`) are DTS-derived build data,
  already correctly modeled in `docs/guide/channel-capability-model.md`.
  They vary automatically and correctly whenever board variant or hardware
  revision changes (or, for channel count specifically, via a devicetree
  overlay within one variant — see §5). Giving them their own version
  number would be a duplicate, driftable source of truth.
- **On-device NVS config/calibration schema version** is a real, separate
  concern, scoped as Tier 2 of
  `docs/archive/plans/2026-07-16-board-lifecycle-state-management.md`
  (deferred). It's a persistence-format detail
  nested inside "firmware," not a peer of the five dimensions above. This
  document cross-references it and does not re-design it.

## 3. Board identity: three levels

A single "hardware revision" scalar can't represent the real design space,
because hardware changes are not always sequential — some are parallel,
coexisting siblings (e.g. one variant using SPI ADC, another using I2C ADC,
both shipped, neither superseding the other), while others are strictly
linear iterations of one fixed design. Three levels, with a mechanical test
for which one a given hardware change belongs to:

**The test:** *Does this change require different DTS compatible-strings or
Kconfig-selected drivers to compile? → new board variant. Does it only
require different revision-scoped `defconfig`/DTS values with the identical
compiled driver set? → hardware revision. Does it only change a channel
count or capability flag with identical peripheral architecture? → neither;
it's build-time DTS data (§5), not an identity dimension.*

Worked examples:

1. **More channels, same architecture** (e.g. jw_hvb shipped as 1ch/2ch/4ch
   SKUs, identical DAC/ADC/MCU) — neither variant nor revision. A devicetree
   overlay selects how many identical channel nodes are enabled. See §5.
2. **A connected component changes** — DAC part, ADC part, the MCU itself,
   or any other peripheral wired to the MCU — **new board variant** (new
   board name). It changes which driver/Kconfig symbols must compile, so it
   needs its own DTS and defconfig, released independently, parallel to
   sibling variants.
3. **The analog measurement path changes, but the DAC/ADC parts themselves
   don't** (e.g. a divider network or isolation amplifier swap that only
   shifts a calibration-nominal constant) — **hardware revision** within the
   same variant. Firmware compiles identically; only revision-scoped
   `defconfig` values change (e.g. a new `VC_DEFAULT_MEASURED_V_CAL_K`).
4. **The bus protocol to a channel peripheral changes** (SPI→I2C→UART) —
   **new board variant**. Different compatible-string, different driver,
   firmware code path differs.

**Terminology note:** Zephyr's own build CLI has a *different*, narrower
`variant` qualifier (`board@revision/soc/variant`, e.g. `native_sim/native/64`)
used for build flavors of identical hardware. This document's "board
variant" is realized as a distinct Zephyr **board name** (what `jw_hvb` and
`jw_lvb` already are), not that CLI slot — don't confuse the two. "Board
variant" here matches `UBIQUITOUS_LANGUAGE.md`'s existing "Variant Profile"
term: *"a board-specific description of channel count, ranges, precision,
safety capabilities, and hardware bindings."*

Sequential vs. parallel is the key distinguishing property: board variants
are **parallel** (siblings coexist, none supersedes another — exactly what
Zephyr board names already support, no new mechanism needed). Hardware
revisions are **sequential** within one variant (default = latest — exactly
what `board.yml`'s `revisions:` mechanism is designed for).

## 4. Wire-level introspection registers

For host tools to auto-recognize what they're connected to without a
lookup step outside the protocol itself, the system input register block
(`include/reg_store/modbus_view.def`, offsets 0-15 used, 16-39 reserved)
needs one addition and one semantic correction:

| Register | Offset | Change |
|---|---|---|
| `PROTOCOL_MAJOR` / `PROTOCOL_MINOR` | 0, 1 | unchanged |
| `VARIANT_ID` | 2 | **semantic note only, no wire change**: this is the board *variant* (board name) identifier under this model — 1=jw_hvb, 2=jw_lvb. Board *family* stays wire-invisible (§2) |
| `FW_VERSION` | 10-11 | **repack**: carries the real firmware SemVer extracted by `cmake/fw_version.cmake` (`(major << 24) | (minor << 16) | patch`, high word = `(major << 8) | minor`, low word = `patch`) |
| `BOARD_HW_REVISION` | 16 | **new register** (added in Protocol `v3.3`): integer index of the `board.yml` revision this image was built for (`0` = default/rev A, `1` = `1v1_rev_b`, …) |

Adding `BOARD_HW_REVISION` to a currently-reserved offset is a protocol
**MINOR** bump under the existing additive-only rule already documented at
the top of `modbus_view.def` — an ordinary application of the existing
protocol-versioning rule, not a special case.

Board variant *name* strings ("jw_hvb", human-readable hardware-revision
labels like "rev B") are **not** put on the wire. Register budget stays
numeric-only, consistent with how capability flags already work. Instead,
host tools carry their own small `variant_id → name` / `hw_revision → label`
lookup table, versioned and released alongside the host tools themselves
(§6) — extended whenever a new board variant or revision ships. A host tool
can then render, e.g.:

```
Connected: jw_hvb rev B  (HVB family)
Firmware:  v1.2.0        Protocol: v3.3
```

## 5. Channel count as a build parameter, not an identity dimension

`boards/jianwei/jw_hvb/jw_hvb.dts` declares 2 channel nodes (HV1, HV2),
each backed by real, documented hardware (`ref/jw_hvb/pin_map.md`,
`ref/jw_hvb/board_design.md`): a dedicated SPI bus + AD5541 DAC and a
dedicated 7-GPIO ADS1232 bit-bang ADC per channel. `VC_MAX_CHANNELS` is
`DT_CHILD_NUM_STATUS_OKAY(vc_controller)` — a direct count of enabled
channel nodes at build time. The base DTS stays the 2-channel (fully
populated) description; a 1-channel BOM population is expressed as an
overlay that disables HV2's DAC/ADC/logical channel:

```
boards/jianwei/jw_hvb/
    jw_hvb.dts              # base: HV1 + HV2, both status="okay" (today's
                             # 2ch board, fully populated)
    jw_hvb_1ch.overlay       # disables ads1232_hv2, dac_hv2, vc_ch1
```

Build — only the DTC overlay flag changes:

```sh
../.venv/bin/west build -b jw_hvb -d build/jw_hvb applications/psb_controller
../.venv/bin/west build -b jw_hvb -d build/jw_hvb applications/psb_controller \
  -- -DEXTRA_DTC_OVERLAY_FILE=boards/jianwei/jw_hvb/jw_hvb_1ch.overlay
```

Flashing (`../.venv/bin/west flash -d build/jw_hvb`) is identical in both cases
— only the build step differs. This is why channel count isn't part of the
identity hierarchy in §3: it's an ordinary, additive, non-sequential DTS build
parameter, the same idiomatic mechanism Zephyr uses for any
optional-hardware-population case.

Only `2ch` (base `jw_hvb.dts`) and `1ch` (`jw_hvb_1ch.overlay`) configurations
exist until HV3/HV4 schematics exist: although `ref/jw_hvb/board_design.md` §10
documents a `SYS_MOD0`/`SYS_MOD1` DIP-switch entry for 4-channel mode, no
HV3/HV4 SPI bus, ADS1232 GPIO mapping, or isolator part assignments exist in
the hardware documentation, so a `4ch` overlay is omitted rather than
fabricating pin mappings.

## 6. Compatibility rules

**Host tool ↔ firmware, at connect time:** a host tool checks
`PROTOCOL_MAJOR == <the major it was built against>` and `PROTOCOL_MINOR >= 0`,
refusing to operate (not just warn) on a major-version mismatch. Within the
same major protocol series, every minor bump is **strictly additive**: new
registers only occupy previously-reserved slots, existing offsets and semantics
never change, and reserved slots read back `0` and reject writes. Consequently,
compatibility within a major series is **symmetric**:

- **Higher-minor host ↔ lower-minor firmware** (e.g. a `v3.4` tool talking to a
  `v3.0–v3.3` board on a mixed RS-485 bus): always supported. The host tool
  records the board's reported `PROTOCOL_MINOR` and gates each additive feature
  via `protocolAtLeast()` + capability flags (e.g. falling back to legacy
  `/10000` & `/1000000` calibration divisors on `v3.0`, defaulting
  `CURRENT_UNIT_EXP = -10` on `≤v3.1`, defaulting `BOARD_HW_REVISION = 0` on
  `≤v3.2`, and treating `EXT_ENV_*` as absent on `≤v3.3`).
- **Lower-minor host ↔ higher-minor firmware** (e.g. a `v3.3` tool talking to a
  `v3.4` board): supported whenever the board does not require a newer minor
  register to interpret existing fields safely (see
  `docs/guide/compatibility-matrix.md` for variant-specific minimum host
  protocols such as `jw_lvb` requiring `3.2+` for `CURRENT_UNIT_EXP`).

**Firmware version and hardware revision are read and displayed for
diagnostics only — they never gate host-tool behavior.** This is the direct
consequence of decoupling "firmware release" from "protocol contract":
tools depend on the contract, not on which framework release happens to be
running.

**Firmware ↔ board variant/revision:** one firmware version covers every
board variant and revision buildable from that source tree — there is no
per-variant firmware version. A `firmware-vX.Y.Z` tag identifies an exact
source commit; any board variant/revision can be built from it, and the
embedded `FW_VERSION` register is the same value regardless of which board
it was built for.

**Protocol ↔ firmware:** protocol version is not independently tagged (§7)
— it's a firmware-embedded constant, so its history is the firmware's
commit history. A firmware release may or may not bump the protocol version;
most won't.

## 7. Git tag conventions

Two tag families only. Board variants/revisions are permanent tree
artifacts (like Zephyr board ports) — never independently tagged. Protocol
version is not separately tagged (§6).

```
firmware-vX.Y.Z            # whole framework tree at a release point;
                            # covers every board variant/revision buildable
                            # from that commit
<tool-name>-vX.Y.Z          # one per host-tools deliverable:
psb_demo_tui-vX.Y.Z
psb_demo_cli-vX.Y.Z
psb_demo_gui-vX.Y.Z
psb_factory_tui-vX.Y.Z
psb_factory_gui-vX.Y.Z
psb-svc-vX.Y.Z
psbctl-vX.Y.Z
psb-gateway-vX.Y.Z
```
(`psb_modbus_core` and `psb_service_core` are internal libraries and are not tagged standalone; `psb_service_core` carries source-level `PSB_SERVICE_API_VERSION` constants.)

Tags are annotated (`git tag -a`); a root `CHANGELOG.md` summarizes user-visible changes alongside annotated tag messages.

Each packaging script (`host/deploy_linux.sh`, `host/deploy_windows.sh`, `host/deploy_psb_svc_linux.sh`) resolves its own component version via `git describe --tags --match '<component>-v*'`.

The legacy `v0.90`/`v0.91` tags predate this scheme and are kept as historical markers without retagging.

## 8. Non-goals

- NVS/config schema versioning is not designed here — see
  `docs/archive/plans/2026-07-16-board-lifecycle-state-management.md`
  Tier 2.
- Persisted per-unit provisioning/lifecycle state (unprovisioned →
  calibrated → production-locked) is not designed here — see the same
  archived spec's Tier 3 sketch. That's a question of *where a physical unit is in
  its life*, orthogonal to which version of firmware/protocol/board it runs.
