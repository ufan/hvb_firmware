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
| `jw_hvb` | 1 | rev A (`0`, `-b jw_hvb@A`) | **4.0+** (`v4.0` current codebase) | *(next release after `v0.93.0`)* | Original variant. 2-channel by default; 1-channel BOM population via `jw_hvb_1ch.overlay` (`version-management-guide.md` §3, [ADR 005](../adr/005-version-management-and-board-identity.md) §5). Historical pre-4.0 builds used `3.0+` / `firmware-v0.92.0`. |
| `jw_hvb` | 1 | rev B (`1`, `-b jw_hvb@B`, default) | **4.0+** (`v4.0` current codebase) | *(next release after `v0.93.0`)* | Adds `J7` (`I2C3` `PA8`/`PC9`) optional external BME280 sensor (`lib/env_monitor/`, `SYS_CAP_EXT_ENV_SENSOR = 0x0008`, `EXT_ENV_*` at FC04 `17–20`, `EXT_ENV_POLL_INTERVAL` at FC03/06 `4`). Pre-4.0 `3.4` (`firmware-v0.93.0`) used `0.1 V`/`0.1 nA` 16-bit scaling. |
| `jw_lvb` | 2 | rev A (`0`) | **4.0+** (`v4.0` current codebase; historically `3.2+` for `CURRENT_UNIT_EXP`) | *(next release after `v0.93.0`)* | 10-channel, fixed-voltage (no DAC), `1 mV/LSB` (`VOLTAGE_UNIT_EXP = -3`), `1 µA/LSB` (`CURRENT_UNIT_EXP = -6`), no heartbeat LED or onboard env sensor |

## Protocol `v4.0` vs Historical `v3.x` Series

**Protocol `v4.0`** is a deliberate major-version wire layout break from `v3.x` (`CH_BLOCK_SIZE = 64`, `EXT_BLOCK_BASE = 1064`, `SYS_VOLTAGE_UNIT_EXP` at input offset `21`, 32-bit `HI/LO` voltage/current/ramp/threshold/derate/calibration triples with 9-digit `[1..999,999,999]` mantissas, `FC16` support, and `RAW_ADC_*` readable in Normal mode at offsets `14..19`). `Psb::Core` requires `Protocol Major == 4` and rejects `v3.x` boards cleanly.

*(Historical reference for archived `v3.0`–`v3.4` firmware builds: within `v3.x`, minor bumps were strictly additive: `v3.1` added `*_CAL_K_EXP` `26–28`; `v3.2` added `CURRENT_UNIT_EXP` at `15`; `v3.3` added `BOARD_HW_REVISION` at `16`; `v3.4` added `EXT_ENV_*` at `17–20` and Holding `4`.)*
