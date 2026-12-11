# Board / Hardware Compatibility Matrix

Which firmware a board variant needs, and why. This is a current-state
reference table, not a history — for the release timeline see
[`../../CHANGELOG.md`](../../CHANGELOG.md). For how board variant/revision
identity works, see
[`version-management-guide.md`](version-management-guide.md) §3.

*(中文版本: none yet.)*

**Keep this table current**: add a row (or extend an existing one) every
time a new board variant or a real `board.yml` hardware revision is added
— see `version-management-guide.md` §3 for the mechanism. A stale
compatibility table is worse than none, since it actively misleads whoever
checks it next.

| Board variant | `VARIANT_ID` | HW revision | Min. protocol | Min. firmware tag | Notes |
|---|---|---|---|---|---|
| `jw_hvb` | 1 | rev A (`0`, `-b jw_hvb@A`) | 3.0+ | `firmware-v0.92.0` (first tagged release; untagged commits back to protocol 3.0 also work) | Original variant. 2-channel by default; 1-channel BOM population via `jw_hvb_1ch.overlay` (`version-management-guide.md` §3, [ADR 005](../adr/005-version-management-and-board-identity.md) §5) |
| `jw_hvb` | 1 | rev B (`1`, `-b jw_hvb@B`, default) | 3.4+ for external BME280 (`EXT_ENV_*`); HV channels remain 3.0+ compatible | `firmware-v0.93.0` | Adds `J7` (`I2C3` `PA8`/`PC9`) optional external BME280 sensor (`lib/env_monitor/`, `SYS_CAP_EXT_ENV_SENSOR = 0x0008`, `EXT_ENV_*` at FC04 `17–20`, `EXT_ENV_POLL_INTERVAL` at FC03/06 `4`) |
| `jw_lvb` | 2 | rev A (`0`) | **3.2+** — a client that only knows protocol ≤3.1 has no way to read `CURRENT_UNIT_EXP` and will misinterpret `MEASURED_CURRENT`/`CURRENT_LIMIT_THRESHOLD` by ~9 orders of magnitude (jw_lvb's amp-scale load currents vs. the pre-3.2 universal 0.1 nA/LSB assumption) — see [`modbus-reference.md`](modbus-reference.md) §3, §6 | `firmware-v0.92.0` (first tagged release) | 10-channel, fixed-voltage (no DAC), no heartbeat LED or onboard env sensor |

## Additive Minor-Version Compatibility (`v3.0` → `v3.4`)

Within Protocol `v3.x`, every minor bump is strictly additive (new registers only occupy previously-reserved offsets; existing offsets and semantics never change). Higher-minor host tools (`Psb::Core` in `host/libs/psb_core/`) accept **any** `v3.x` firmware (`major == 3 && minor >= 0`) and degrade optional features cleanly via `protocolAtLeast()` + capability flags:

| Minor | Additive Wire Registers | Host Fallback on Older `v3.x` Firmware |
|---|---|---|
| `3.0` | Baseline v3 layout (`FC04` sys `0–14`, `FC03/06` sys `0–3, 39`, ch `0–17, 20–25, 30–33`) | — |
| `3.1` | `CH_*_CAL_K_EXP` (ch holding `26–28`) | On `v3.0`, host preserves fixed legacy divisors (`-4` output, `-6` V/I) and rejects `*_CAL_K_EXP` writes |
| `3.2` | `SYS_CURRENT_UNIT_EXP` (sys input `15`) | On `≤3.1`, host defaults `currentUnitExp = -10` (`0.1 nA/LSB`) |
| `3.3` | `SYS_BOARD_HW_REVISION` (sys input `16`) | On `≤3.2`, host defaults `boardHwRevision = 0` (`rev A`) |
| `3.4` | `SYS_CAP_EXT_ENV_SENSOR` (`0x0008`), `EXT_ENV_*` (sys input `17–20`), `EXT_ENV_POLL_INTERVAL` (sys holding `4`) | On `≤3.3`, host leaves `EXT_ENV` unsupported (invalid sentinels) and rejects `EXT_ENV_POLL_INTERVAL` writes |
