# Modbus Register Reference — Jianwei Voltage-Control Board

This is the authoritative wire-protocol reference for the Jianwei
voltage-control board: transport, register map, encoding, and enumerations.
It's written for **third-party developers implementing their own host
tooling** (not reusing `Psb::Core` in `host/libs/psb_core/`) — no familiarity with this
repo's C++ code is assumed. If you *are* working in this repo, the register
offsets below are generated from `include/reg_store/reg_map.h` and
`include/reg_store/modbus_view.def`, which remain the single source of
truth; this document should never drift from them.

*(中文版本: [zh/modbus-reference.zh.md](zh/modbus-reference.zh.md))*

Related documents, once you have a working connection:
[`psb-cal-guide.md`](psb-cal-guide.md) / [`calibration-theory.md`](calibration-theory.md) /
[`psb-factory-reference.md`](psb-factory-reference.md) (factory calibration),
[`operating-mode-guide.md`](operating-mode-guide.md) (Normal vs.
Automatic mode, protection/recovery semantics),
[`parameter-reference.md`](parameter-reference.md) (field-by-field defaults
and derivations), [`version-management-guide.md`](version-management-guide.md)
(what `Protocol`/`FW Version`/`Variant ID`/`Board HW Revision` mean, how to
check compatibility, how releases are tagged). This document does not
repeat product *behavior* — only the wire format needed to talk to it.

---

## 1. Protocol overview

| | |
|---|---|
| Protocol version | **3.4** (`Protocol Major`=3, `Protocol Minor`=4 — read and check before interpreting anything else) |
| Transport | Modbus RTU |
| Physical layer | RS-485 half-duplex (current variants) |
| Serial format | 8N1 |
| Baud rate | 115200 default, 9600/19200/38400 alternates (runtime-selectable, see §5) |
| Slave address | 1 default, runtime-selectable 1–247; 0 is the broadcast address |
| Function codes | 0x03 (Read Holding), 0x04 (Read Input), 0x06 (Write Single Holding) — that's all; no FC10, no coils/discrete inputs |

**A major version mismatch means incompatible registers — do not proceed.**
Protocol 3 is a breaking change from protocol 2 (different offsets, removed
and added registers throughout); a client built against this document must
refuse to talk to a board reporting `Protocol Major` ≠ 3. A minor-version
bump is additive only (new registers in previously-reserved space); it's
safe to ignore fields you don't recognize.

**v3.1** (additive): added the three calibration decimal-exponent registers
at channel holding offsets 26–28 (§10) — a client that only knows v3.0 can
keep working unmodified, since every pre-3.1 register kept its offset, width,
and meaning, and each axis's exponent defaults to reproducing the old
fixed-divisor formula exactly.

**v3.2** (additive): added Current Unit Exp at system input offset 15 (§6) —
declares the decimal exponent for MEASURED_CURRENT/CURRENT_LIMIT_THRESHOLD,
since different board variants need genuinely different scales (jw_hvb's
nA-scale sense currents vs. jw_lvb's amp-scale load currents can't both fit
a fixed unit in an int16). A client that only knows v3.1 has no way to read
this register and must assume the pre-v3.2 universal -10 (0.1 nA/LSB) —
correct by construction for every board that predates this register.

**v3.3** (additive): added Board HW Revision at system input offset 16
(§6) — reports the Zephyr `board.yml` hardware-revision index within a
board variant (0 = default/revA), distinct from Variant ID (board type).
See `docs/guide/version-management-guide.md` for the full board
family/variant/revision model. Also: `FW Version` (offset 10–11) changed
meaning from an ad hoc HI/LO split to a real packed SemVer value — see
§6's updated row below. Both changes are additive/reinterpretive of
previously-reserved-or-unused space; no existing register moved or was
removed.

**v3.4** (additive): added `SYS_CAP_EXT_ENV_SENSOR` (`0x0008`) to System
Capability Flags (§12.1), external environment sensor telemetry at System
Input offsets 17–20 (`EXT_ENV_TEMPERATURE`, `EXT_ENV_HUMIDITY`,
`EXT_ENV_PRESSURE`, `EXT_ENV_STATUS`, §6 & §13.3), and the external
environment sensor poll interval at System Holding offset 4
(`EXT_ENV_POLL_INTERVAL`, `0` = paused, `1..3600 s`, §7). Boards built
without `CONFIG_ENV_MONITOR` (`jw_hvb@A`, `jw_lvb`) report
`SYS_CAP_EXT_ENV_SENSOR = 0`, read `0` on offsets 17–20 and Holding 4,
and reject writes to Holding 4 with exception `0x02`.

---

## 2. Transport framing

Standard Modbus RTU framing applies — nothing board-specific here, but
spelled out for implementers who haven't built an RTU client before:

- Frame: `[slave addr: 1B] [function code: 1B] [data: N bytes] [CRC16: 2B]`
- CRC16 is the standard Modbus CRC (poly `0xA001`, init `0xFFFF`, LSB-first
  in the frame — i.e. CRC low byte transmitted before CRC high byte). Any
  standard Modbus CRC16 implementation works; it is not board-specific.
- Register values are big-endian on the wire (high byte first), standard
  Modbus convention.
- A frame boundary is a silence of ≥3.5 character times on the wire — the
  usual RTU inter-frame gap. If you're using an off-the-shelf RTU
  master library (e.g. `libmodbus`, `pymodbus`, ModbusLib), it already
  handles this; you only need the register map below.
- **RS-485 half-duplex**: the board's driver-enable timing is handled
  firmware-side: don't add your own extra inter-request delay beyond normal
  RTU turnaround unless your USB-RS485 adapter needs it.
- **Broadcast** (slave address 0): write-only, no response is sent. Reads
  addressed to 0 are not meaningful and should not be sent.

Everything below describes the **PDU** (data field) contents — register
addresses, encoding, and semantics — which is transport-agnostic.

---

## 3. Data conventions

- **All registers are single 16-bit words** (`UINT16` or `INT16`,
  two's-complement for signed). There is no register wider than 16 bits at
  the wire level.
- **32-bit values** (uptime, firmware version, fault timestamp, raw ADC
  codes) are split across two consecutive registers, `_HI` then `_LO`, at
  addresses `N` and `N+1`: `value = (HI << 16) | LO`. Raw ADC values are
  signed 32-bit (sign-extend after combining).
- **Voltage**: raw register value × **0.1 V/LSB** (i.e. ×100 mV). Raw 5000
  = 500.0 V. This applies uniformly to every voltage-flavored register
  (configured target, operational target, measured voltage, ramp steps).
- **Current**: raw register value × **10^Current Unit Exp amperes/LSB**
  (§6 offset 15, v3.2+) — **board-specific**, not a fixed scale. Default/pre-v3.2
  assumption is 0.1 nA/LSB (raw 10000 = 1000.0 nA); e.g. jw_lvb instead uses
  1 mA/LSB (raw 10000 = 10.0 A). Applies to current threshold and
  measured-current registers alike.
- **Time intervals and delays**: whole seconds (**1 s/LSB**) across all
  timing registers (`Ramp Up Interval`, `Ramp Down Interval`, `Auto Retry
  Delay`, `Auto Retry Window`, `Auto Cooldown Remaining`, `Uptime`, `Last
  Fault Timestamp`). Raw `1` = `1 second`.
- **Percentages**: plain `UINT16`, e.g. 10 = 10%. Not scaled.
- **Calibration coefficients**: see §10's dedicated formula — gain is
  mantissa × decimal exponent, not the simple ×0.1 pattern used elsewhere.
- **Reserved registers**: always read as `0`, always reject writes with
  exception `0x02`. Never assume a meaning for a reserved offset, even if
  it happens to read back a non-zero value on some firmware build — that
  would be a firmware bug, not a documented behavior to depend on.

---

## 4. Address space

```
0      System block            input + holding, 40 registers
40     Channel 0 block         input + holding, 40 registers
80     Channel 1 block         input + holding, 40 registers
120    Channel 2 block         input + holding, 40 registers  (reserved on 2-channel variants)
...
640    Channel 15 block        input + holding, 40 registers  (protocol max; reserved unless present)
680    Extension block         holding only, 80 registers
```

```
CH_BASE(ch) = 40 + ch × 40
EXT_BASE    = 40 + 16 × 40 = 680
```

The protocol always reserves address space for 16 channels regardless of
what any particular board variant actually populates. **Read `Supported
Channels` and `Active Channel Mask` (§6) before assuming any channel beyond
0 exists** — accessing an unsupported channel's block returns exception
`0x02` for every register in it, not zeroed/dummy data.

**Block layout invariant (contiguous front-slice discovery):** Within every
System and active Channel block, unconditional discovery and core status
fields are placed in a contiguous front slice, while optional
capability-gated fields are placed in tail slices. This guarantees that a
client can read the discovery prefix in a single multi-register FC04/FC03
transaction without tripping `0x02` on an unpopulated capability mid-read.

---

## 5. Getting started — recommended bring-up sequence

A minimal client implementation should, in order:

1. Connect at 115200 8N1, slave address 1 (the universal defaults — override
   only if you already know the board was reconfigured).
2. **FC04 read System Input offsets 0–1** (`Protocol Major`/`Minor`).
   Refuse to continue if `Major` ≠ 3.
3. **FC04 read System Input offsets 2–5** (`Variant ID`, `System Capability
   Flags`, `Supported Channels`, `Active Channel Mask`). Use these to decide
   which channel blocks and which system-level features (Automatic mode,
   environment sensor, Calibration mode) are meaningful for this board —
   don't hardcode channel counts (`jw_hvb` populates 2 channels; `jw_lvb`
   populates 10 channels).
4. **Per active channel, FC04 read Channel Input offset 9** (`Capability
   Flags`) before touching any capability-gated register (§10) on that
   channel. A register whose guard capability is absent returns exception
   `0x02` for both read and write — this is not a soft "returns zero"
   fallback.
5. From here, poll or write as needed. Use the **poll category** noted per
   register (§6/§9/§10) to decide polling cadence: `REALTIME` fields change
   continuously and are safe to poll fast (~100 ms+); `CONFIG` fields only
   change when you or another client writes them — poll slowly or read
   on-demand; `FIXED` fields never change after boot — read once; `COMMAND`
   registers are write-only triggers — never poll them.

### Self-clearing commands are synchronous

Command registers (Output Action, Fault Command, Param Action, the
calibration session commands) execute **before the FC06 write response is
sent** — the board's command dispatch blocks the write until the underlying
action completes. A command register always reads back `0` immediately
after a successful write; you do not need to poll-wait for it to clear.
If a write to a command register returns a Modbus exception, the command
was rejected outright and had no effect.

---

## 6. System Input Block (FC04, offsets 0–39)

| Offset | Register | Type | Poll | Description |
|---:|---|---|---|---|
| 0 | Protocol Major | UINT16 | FIXED | Always check this first — see §1 |
| 1 | Protocol Minor | UINT16 | FIXED | Additive-only within a major version |
| 2 | Variant ID | UINT16 | FIXED | Board/product variant identifier (§14) |
| 3 | Capability Flags | UINT16 | FIXED | `0x0001`=Automatic mode, `0x0002`=board env sensor, `0x0004`=Calibration mode, `0x0008`=external env sensor — see §12.1 |
| 4 | Supported Channels | UINT16 | FIXED | Number of channels this variant addresses |
| 5 | Active Channel Mask | UINT16 | REALTIME | Bit N set ⇒ channel N addressable right now |
| 6 | Board Temperature | INT16 | REALTIME | ×0.1 °C. When `SYS_CAP_ENV_SENSOR` (`0x0002`) is set (`CONFIG_SYS_STATUS_BOARD_ENV=y`, e.g. `jw_hvb`), returns **`0x8000` (`INT16_MIN`)** if the onboard sensor (`board-env-sensor` DT alias) is missing, unplugged, or faulted; when `CONFIG_SYS_STATUS_BOARD_ENV=n` (e.g. `jw_lvb`), reads as `0` |
| 7 | Board Humidity | UINT16 | REALTIME | ×0.1 %RH. When `SYS_CAP_ENV_SENSOR` (`0x0002`) is set (`CONFIG_SYS_STATUS_BOARD_ENV=y`), returns **`0xFFFF`** if the onboard sensor is missing, unplugged, or faulted; when `CONFIG_SYS_STATUS_BOARD_ENV=n`, reads as `0` |
| 8–9 | Uptime HI/LO | UINT32 | REALTIME | Seconds since boot |
| 10–11 | FW Version HI/LO | UINT32 | FIXED | Packed SemVer (added v3.3): bits 31–24 = major, 23–16 = minor, 15–0 = patch. Sourced from the `firmware-vX.Y.Z` git tag at build time; reads `0.0.0` on an untagged build or a pre-v3.3 firmware (see `docs/guide/version-management-guide.md`) |
| 12 | Active Operating Mode | UINT16 | REALTIME | See §11.1 |
| 13 | System Status | UINT16 | REALTIME | Global status bitmask (product-reserved; no bits currently defined) |
| 14 | Fault Cause | UINT16 | REALTIME | Global fault summary, same bit layout as channel fault cause (§13) |
| 15 | Current Unit Exp | INT16 | FIXED | Decimal exponent: MEASURED_CURRENT / CURRENT_LIMIT_THRESHOLD registers are in units of 10^exp amperes/LSB, board-specific (added v3.2). Default -10 (0.1 nA/LSB, jw_hvb); jw_lvb reports -3 (1 mA/LSB) — its real load currents are amp-scale, which the old universal 0.1nA/LSB convention couldn't represent at all in an int16 (max ±3.2768 uA). **A client that only knows v3.1 has no way to read this and must assume -10** — that assumption is correct for every board that predates this register, by construction. Voltage has no equivalent; every variant uses a fixed 0.1 V/LSB. |
| 16 | Board HW Revision | UINT16 | FIXED | Zephyr `board.yml` hardware-revision index within this board variant (0 = revA, 1 = revB), added v3.3. Distinct from Variant ID — see `docs/guide/version-management-guide.md` |
| 17 | Ext Env Temperature | INT16 | REALTIME | ×0.1 °C (added v3.4). Valid when `SYS_CAP_EXT_ENV_SENSOR` (`0x0008`) is set (`CONFIG_ENV_MONITOR=y`, e.g. `jw_hvb@B`). Returns **`0x8000` (`INT16_MIN`)** when absent/faulted; reads `0` when `CONFIG_ENV_MONITOR=n` |
| 18 | Ext Env Humidity | UINT16 | REALTIME | ×0.1 %RH (added v3.4). Returns **`0xFFFF`** when absent/faulted; reads `0` when `CONFIG_ENV_MONITOR=n` |
| 19 | Ext Env Pressure | UINT16 | REALTIME | ×0.1 hPa (`10 Pa/LSB`, added v3.4; e.g. `10132` = `1013.2 hPa`). Returns **`0xFFFF`** when absent/faulted; reads `0` when `CONFIG_ENV_MONITOR=n` |
| 20 | Ext Env Status | UINT16 | REALTIME | External environment sensor status bitmask (added v3.4) — see §13.3 (`PRESENT`, `VALID`, `STALE`, `FAULT`, `PAUSED`); reads `0` when `CONFIG_ENV_MONITOR=n` |
| 21–39 | Reserved | — | — | Read as 0, reject writes |

---

## 7. System Holding Block (FC03/FC06, offsets 0–39)

| Offset | Register | Access | Poll | Description |
|---:|---|---|---|---|
| 0 | Operating Mode | RW | CONFIG | 0=Normal, 1=Automatic, 2=Calibration — see §11.1. Entering Calibration requires the unlock sequence (§8) first |
| 1 | Startup Channel Policy | RW | CONFIG | 0=load channel config from NVS at boot, 1=apply factory-default op-config at boot |
| 2 | Slave Address | RW | CONFIG | 1–247. Writing this does **not** apply immediately — see procedure below |
| 3 | Baud Rate Code | RW | CONFIG | 0=115200, 1=9600, 2=19200, 3=38400. Same apply-on-reset caveat as Slave Address |
| 4 | Ext Env Poll Interval | RW | CONFIG | Added v3.4 (`CONFIG_ENV_MONITOR=y` / `SYS_CAP_EXT_ENV_SENSOR`). Whole seconds (`1 s/LSB`): `0` = paused, `1..3600 s` = active cadence (default `5 s`). Takes effect immediately in RAM; persisted to NVS (`env/poll_s`) on System `Param Action = Save (1)` via `VC_SYS_PARAM_HOOK_DEFINE`. Returns `0x02` on writes when `CONFIG_ENV_MONITOR=n`, and `0x03` for values `> 3600` |
| 5–38 | Reserved | — | — | Read as 0, reject writes |
| 39 | Param Action | RW | COMMAND | 1=Save, 2=Load, 3=Factory Reset, 255=Software Reset — see §11.4 |

### Changing slave address or baud rate

```
1. FC06 write new value to offset 2 (Slave Address) and/or offset 3 (Baud Rate Code)
2. Each valid FC06 write is persisted immediately to NVS ("mb/cfg") as the
   Next-Boot Modbus Configuration (`boot_cfg`), and FC03 readback immediately
   returns `boot_cfg` so the client can verify what will apply after reboot.
   The live Modbus server (`active_cfg`) keeps running at the OLD address/baud
   until the next reset or power cycle.
3. Reset (Param Action = 255, or power-cycle), then reconnect using the NEW
   address/baud.
```

> **Note on `Param Action` interaction (ADR 002):** System `Param Action =
> Save (1)` saves **`vc/sys` only** (per-channel `vc/chN/cfg` requires Channel
> `Param Action = Save (1)` at channel holding offset 2) and is a **no-op**
> for `"mb/cfg"` because valid FC06 writes to offsets 2/3 already persist
> immediately. Conversely, System `Param Action = Load (2)` reloads `"mb/cfg"`
> into `boot_cfg` (alongside `vc/sys`), and System `Param Action = Factory
> Reset (3)` resets `"mb/cfg"` (`boot_cfg`) to compiled Kconfig defaults
> without altering the live connection until reboot — **and** erases all `vc/*`
> NVS keys including calibration (see §11.4). (By contrast, technician shell
> `mb set` changes modify `active_cfg` immediately and remain volatile until
> `mb save`.)

---

## 8. Extension Holding Block (FC03/FC06, offsets 680–759)

| Offset | Abs | Register | Access | Description |
|---:|---:|---|---|---|
| 0 | 680 | Calibration Unlock | RW | Two-step unlock — see below. Always reads back 0 |
| 1 | 681 | Calibration Exit | RW | Write 1 to exit Calibration mode and restore the operating mode that was active before entry |
| 2–79 | 682–759 | Reserved | R | Read as 0, reject writes |

**Calibration Unlock sequence** (a volatile guard, not cryptographic
authentication — it exists to prevent a stray/accidental write from putting
a board into Calibration mode):

```
1. FC06 write 0xCA1B to offset 680
2. FC06 write 0xA11B to offset 680
3. FC06 write 2 (Calibration) to System Holding offset 0 (Operating Mode)
```

Any wrong value at step 1 or 2 resets unlock progress to zero — you must
restart from step 1. Successfully entering Calibration mode (step 3) also
resets unlock progress, so re-entering after an exit requires unlocking
again. Calibration mode itself is volatile: it is never the mode restored
on the next boot, regardless of what was active when the board was
power-cycled while calibrating.

---

## 9. Channel Input Block (FC04, base `CH_BASE(ch)`, offsets 0–39)

| Offset | Register | Type | Poll | Guard | Description |
|---:|---|---|---|---|---|
| 0 | Status Bits | UINT16 | REALTIME | — | See §13.1 |
| 1 | Active Fault Cause | UINT16 | REALTIME | — | Fault bits currently blocking operation; see §13.2 |
| 2 | Fault History Cause | UINT16 | REALTIME | — | Fault bits observed since the last history clear |
| 3 | Last Protection Output Action | UINT16 | REALTIME | — | See §11.2 |
| 4 | Auto Retry Count | UINT16 | REALTIME | — | Retries counted inside the current sliding retry window |
| 5 | Auto Cooldown Remaining | UINT16 | REALTIME | — | Seconds until a retry is next allowed, 0 if not cooling down |
| 6–7 | Last Fault Timestamp HI/LO | UINT32 | REALTIME | — | Board uptime (seconds) when the last fault was recorded |
| 8 | Operational Target Voltage | INT16 | REALTIME | — | Live target, ramps toward Configured Target Voltage; ×0.1 V |
| 9 | Capability Flags | UINT16 | FIXED | — | Read this before touching any guarded register on this channel — see §12.2 |
| 10 | Measured Voltage | INT16 | REALTIME | VOLTAGE_MEASUREMENT | Calibrated, ×0.1 V |
| 11 | Measured Current | INT16 | REALTIME | CURRENT_MEASUREMENT | Calibrated; unit is board-specific — see Current Unit Exp (§6 offset 15) |
| 12–13 | Raw ADC Voltage HI/LO | INT32 | REALTIME | VOLTAGE_MEASUREMENT | Uncalibrated 24-bit/32-bit signed ADC code; readable in all operating modes (Normal, Automatic, Calibration) when `VOLTAGE_MEASUREMENT` is set |
| 14–15 | Raw ADC Current HI/LO | INT32 | REALTIME | CURRENT_MEASUREMENT | Uncalibrated 24-bit/32-bit signed ADC code; readable in all operating modes (Normal, Automatic, Calibration) when `CURRENT_MEASUREMENT` is set |
| 16–39 | Reserved | — | — | — | Read as 0, reject writes |

## 10. Channel Holding Block (FC03/FC06, base `CH_BASE(ch)`, offsets 0–39)

### Commands (offsets 0–2)

| Offset | Register | Poll | Description |
|---:|---|---|---|
| 0 | Output Action | COMMAND | See §11.2 for valid values and host/protection context rules |
| 1 | Fault Command | COMMAND | 1=Clear Active Fault Block, 2=Clear Fault History — see §11.3 |
| 2 | Param Action | COMMAND | 1=Save, 2=Load, 3=Factory Reset for this channel only — see §11.4. **255 (Software Reset) is invalid here** — that's a system-block-only value; sending it at the channel level returns exception `0x03` |

### Operational configuration (offsets 3–17)

| Offset | Register | Guard | Description |
|---:|---|---|---|
| 3 | Configured Target Voltage | RAW_OUTPUT_DRIVE | ×0.1 V (`0..CONFIG_VC_MAX_TARGET_VOLTAGE`, default max 20000 = 2000.0 V). What the channel ramps toward when enabled |
| 4 | Ramp Up Step | RAW_OUTPUT_DRIVE | ×0.1 V per interval (default 150 = 15.0 V) |
| 5 | Ramp Up Interval | RAW_OUTPUT_DRIVE | Whole seconds per step (`1 s/LSB`, default 1) |
| 6 | Ramp Down Step | RAW_OUTPUT_DRIVE | ×0.1 V per interval (default 150 = 15.0 V) |
| 7 | Ramp Down Interval | RAW_OUTPUT_DRIVE | Whole seconds per step (`1 s/LSB`, default 1) |
| 8 | Recovery Policy Mode | — | 0=ManualLatch, 1=AutoRetry, 2=AutoDerateRetry, 3=NeverRetry — see §11.5 |
| 9 | Auto Retry Delay | — | Whole seconds (`1 s/LSB`), cooldown before a retry attempt |
| 10 | Auto Retry Max Count | — | Max retries allowed inside the sliding window (`0..CONFIG_VC_MAX_RETRY_HISTORY`, default ceiling 8) before latching `RETRY_EXHAUST` |
| 11 | Auto Retry Window | — | Whole seconds (`1 s/LSB`), sliding-window width for counting retries |
| 12 | Current Safe Band % | — | `UINT16` percent. Firmware does not range-clamp this field; 0–50 is the conventional/documented range (see `parameter-reference.md`) and values above 100 make the clear-eligibility formula (`threshold × (100−pct)/100`) go negative |
| 13 | Current Protection Mode | CURRENT_MEASUREMENT | 0=Disabled, 1=FlagOnly, 2=ApplyOutputAction — see §11.6 |
| 14 | Current Protection Output Action | CURRENT_MEASUREMENT | Same enum as offset 0, evaluated in **Protection** context (§11.2) |
| 15 | Current Limit Threshold | CURRENT_MEASUREMENT | Same board-specific unit as Measured Current (§6 offset 15), compared directly against it |
| 16 | Auto Derate Step | RAW_OUTPUT_DRIVE + VOLTAGE_MEASUREMENT | ×0.1 V subtracted from target per retry attempt under AutoDerateRetry |
| 17 | Configured Output Enabled | `!RAW_OUTPUT_DRIVE` + `OUTPUT_ENABLE` | `UINT16` (`0`=off, `1`=on). Desired startup / Automatic-mode output state for switchable fixed-voltage channels (e.g. `jw_lvb` CH1–CH9). Returns `0x02` on DAC channels (`RAW_OUTPUT_DRIVE`) and on locked always-on channels lacking `OUTPUT_ENABLE` (`jw_lvb` CH0) |
| 18–19 | Reserved | — | Read as 0, reject writes |

### Calibration coefficients (offsets 20–28)

Readable in any mode. **Writable only in Calibration mode** — a write
attempt outside Calibration mode returns exception `0x03`.

| Offset | Register | Guard | Description |
|---:|---|---|---|
| 20 | Output Cal K | RAW_OUTPUT_DRIVE | `UINT16` mantissa — see §10 formula. Default 32768 |
| 21 | Output Cal B | RAW_OUTPUT_DRIVE | `INT16`, raw offset in DAC-code units. Default 0 |
| 22 | Measured Voltage Cal K | VOLTAGE_MEASUREMENT | `UINT16` mantissa — see §10 formula |
| 23 | Measured Voltage Cal B | VOLTAGE_MEASUREMENT | `INT16`, raw offset in ×0.1 V units |
| 24 | Measured Current Cal K | CURRENT_MEASUREMENT | `UINT16` mantissa — see §10 formula |
| 25 | Measured Current Cal B | CURRENT_MEASUREMENT | `INT16`, raw offset in the same board-specific current unit (§6 offset 15) |
| 26 | Output Cal K Exp | RAW_OUTPUT_DRIVE | `INT16` decimal exponent, valid range -9..4. Default -4 (added v3.1) |
| 27 | Measured Voltage Cal K Exp | VOLTAGE_MEASUREMENT | `INT16` decimal exponent, valid range -9..4. Default -6 (added v3.1) |
| 28 | Measured Current Cal K Exp | CURRENT_MEASUREMENT | `INT16` decimal exponent, valid range -9..4. Default -6 (added v3.1) |
| 29 | Reserved | — | Read as 0, reject writes |

**Calibration formula:** `calibrated = raw × K × 10^K_EXP + B`, where `raw` is
the uncalibrated ADC code (measurement axes) or the target value being
converted to a DAC code (output axis). This is a decimal floating-point
representation (mantissa `K` × decimal exponent `K_EXP`), not a fixed divisor
— added in protocol v3.1, purely additive (registers 20–25 keep their
pre-v3.1 offsets, widths, and meaning; each axis's default `K_EXP` reproduces
the old fixed-divisor formula exactly, so pre-v3.1 calibration values compute
identically once `K_EXP` is at its default). The measurement axes default to
a large negative exponent because they typically scale down a small,
attenuated raw ADC gain, but `K_EXP` can go positive for a front-end that
amplifies instead — see [`parameter-reference.md`](parameter-reference.md)
for the full derivation. Full calibration walkthrough & principles:
[`calibration-theory.md`](calibration-theory.md) & [`psb-factory-reference.md`](psb-factory-reference.md).

### Calibration session (offsets 30–33)

**Writable only in Calibration mode.**

| Offset | Register | Guard | Description |
|---:|---|---|---|
| 30 | Cal Output Enable | RAW_OUTPUT_DRIVE | 1=on, 0=off. Firmware allows only one channel board-wide to have this set at a time — enabling a second channel while another is still enabled is rejected |
| 31 | Cal DAC Code | RAW_OUTPUT_DRIVE | Raw DAC code, 0–65535 (or lower if a build-time ceiling is configured — that ceiling is **not** a Modbus register; it's compiled into firmware and isn't discoverable over the wire) |
| 32 | Cal Sample Command | VOLTAGE_MEASUREMENT or CURRENT_MEASUREMENT | Write 1 to trigger a fresh ADC sample on every measurement path this channel supports; reads back 0 once complete (synchronous, see §5) |
| 33 | Cal Commit Command | any cal-capable | Write 1 to persist this channel's calibration coefficients (offsets 20–28) to NVS |
| 34–39 | Reserved | — | Read as 0, reject writes — **note:** an earlier protocol draft placed a "Cal Max Raw DAC Limit" register at offset 34; it was never shipped as a Modbus register (the DAC ceiling is firmware-internal session state only) |

---

## 11. Command and mode enumerations

### 11.1 Operating Mode

| Value | Name |
|---:|---|
| 0 | Normal |
| 1 | Automatic |
| 2 | Calibration |

Behavioral differences between Normal and Automatic are in
[`operating-mode-guide.md`](operating-mode-guide.md); Calibration is
covered in [`psb-cal-guide.md`](psb-cal-guide.md) and [`psb-factory-reference.md`](psb-factory-reference.md).

### 11.2 Output Action

| Value | Name | Valid as Host command (channel offset 0) | Valid as Protection action (channel offset 14) |
|---:|---|:---:|:---:|
| 0 | None | yes | yes |
| 1 | Enable | yes | **no** |
| 2 | Disable Graceful | yes | yes |
| 3 | Disable Immediate | yes | yes |
| 4 | Disable Force (`Force Output Zero`) | yes | yes |

Firmware accepts values `0..4` as a Host command at channel holding offset `0`
(`VC_OUTPUT_ACTION_*` in `vc_channel.c`): on DAC channels, `Disable Graceful (2)`
ramps `Operational Target Voltage` down to `0 V` and then de-energizes `HV_EN`
(`DisabledSafe`); `Disable Immediate (3)` sets DAC to `0` immediately while
leaving `HV_EN` asserted (`DisabledHvOn`); and `Disable Force (4)` immediately
sets DAC to `0` **and** de-energizes `HV_EN` (`DisabledSafe`). On fixed-voltage
channels (`!RAW_OUTPUT_DRIVE`), all three disable actions collapse to `Disable
Force` (and are rejected on locked always-on channels lacking `OUTPUT_ENABLE`).

At Protection action offset `14`, writing `1` (`Enable`) is rejected with
exception `0x03`. *(Note: the in-repo `Psb::Core` (`host/libs/psb_core/`) C++ client library
additionally restricts its host `sendOutputAction()` helper to `0..3`
client-side, even though firmware accepts `4` at offset `0`.)*

### 11.3 Channel Fault Command

| Value | Name |
|---:|---|
| 0 | None (readback value after execution) |
| 1 | Clear Active Fault Block |
| 2 | Clear Fault History |

Clearing an Active Fault Block that's still unsafe (e.g. current still
above the safe band) is rejected with exception `0x03` rather than
silently no-oping.

### 11.4 Param Action

| Value | Name | System Holding offset 39 (`SYS_PARAM_ACTION`) | Channel Holding offset 2 (`CH_PARAM_ACTION`) |
|---:|---|---|---|
| 0 | None | No-op (readback value) | No-op (readback value) |
| 1 | Save | Saves **`vc/sys` only** (`operating_mode`, `startup_channel_policy`). Does **not** save `vc/chN/cfg` or `vc/chN/cal`; no-op for `"mb/cfg"` | Saves **this channel's `vc/chN/cfg` only** (never writes `vc/chN/cal` — use `Cal Commit Command` at offset 33) |
| 2 | Load | Reloads `vc/sys` and `"mb/cfg"` (`boot_cfg`) from NVS | Reloads this channel's `vc/chN/cfg` and `vc/chN/cal` from NVS |
| 3 | Factory Reset | **Erases `vc/sys`, ALL `vc/chN/cfg`, and ALL `vc/chN/cal`** in NVS (`erase_all()`), resets RAM `sys_cfg` to defaults (`Normal` mode), and resets `"mb/cfg"` (`boot_cfg`) to Kconfig defaults | Resets **only this channel's RAM operational config** (`vc_channel_config`) to firmware defaults and reloads `vc/chN/cal` from NVS — **preserves NVS `vc/chN/cal`** (and does not erase `vc/chN/cfg` in NVS) |
| 255 | Software Reset | Acknowledges FC06 write, then reboots the MCU | **Invalid** — returns exception `0x03` |

> [!WARNING]
> **System `Factory Reset (3)` wipes factory calibration!** Writing `3` to
> System Holding offset `39` deletes every channel's `vc/chN/cal` NVS key,
> reverting calibration coefficients to uncalibrated Kconfig/DTS nominals on
> next load or reboot. To reset a channel's operational parameters without
> touching its calibration, write `3` (`Factory Reset`) to **Channel Holding
> offset `2`** instead (followed by `1` (`Save`) at Channel Holding offset `2`
> if you want the default op-config persisted to `vc/chN/cfg`).

### 11.5 Recovery Policy Mode

| Value | Name |
|---:|---|
| 0 | Manual Latch |
| 1 | Auto Retry |
| 2 | Auto Derate Retry |
| 3 | Never Retry |

Only meaningful in Automatic operating mode; see
[`operating-mode-guide.md`](operating-mode-guide.md) §4.

### 11.6 Protection Mode

| Value | Name |
|---:|---|
| 0 | Disabled |
| 1 | Flag Only (records fault history, output untouched) |
| 2 | Apply Output Action (records fault history **and** disables output per offset 14) |

---

## 12. Capability flags

This section covers the wire-level effect of each flag (which registers
return exception `0x02`). For the underlying firmware behavioral contract —
what each bit actually turns on or off, and the non-obvious rules around
output-action commands and the Automatic-mode auto-enable invariant — see
[`channel-capability-model.md`](channel-capability-model.md).

### 12.1 System Capability Flags (System Input offset 3)

| Bit | Mask | Meaning |
|---:|---:|---|
| 0 | 0x0001 | Automatic operating mode supported |
| 1 | 0x0002 | Onboard environment sensor present (`CONFIG_SYS_STATUS_BOARD_ENV=y`; Board Temperature/Humidity meaningful) |
| 2 | 0x0004 | Calibration mode supported |
| 3 | 0x0008 | External environment sensor monitor present (`CONFIG_ENV_MONITOR=y`; `EXT_ENV_*` at FC04 17–20 and `EXT_ENV_POLL_INTERVAL` at FC03/06 4 supported, added v3.4) |

### 12.2 Channel Capability Flags (Channel Input offset 9)

| Bit | Mask | Meaning |
|---:|---:|---|
| 0 | 0x0001 | Output Enable control present |
| 1 | 0x0002 | Raw output drive present (`RAW_OUTPUT_DRIVE` guard used above) |
| 2 | 0x0004 | Voltage measurement present (`VOLTAGE_MEASUREMENT` guard) |
| 3 | 0x0008 | Current measurement present (`CURRENT_MEASUREMENT` guard) |
| 4 | 0x0010 | Hardware status/fault evidence present |

**Any register tagged with a guard above returns exception `0x02` for both
reads and writes if the channel lacks that capability bit** — this is not a
"reads zero" fallback; treat it exactly like accessing an unsupported
channel. Always check capability flags once at connect time (per channel)
and cache the result rather than re-deriving it from exception codes at
runtime.

---

## 13. Status and fault bit fields

### 13.1 Channel Status Bits (Channel Input offset 0)

| Bit | Mask | Meaning |
|---:|---:|---|
| 0 | 0x0001 | Output drive level is nonzero |
| 1 | 0x0002 | Output enable is active |
| 2 | 0x0004 | Ramping is in progress |
| 3 | 0x0008 | Active Fault Block present (output may be forcibly disabled, depending on protection mode) |
| 4 | 0x0010 | Fault History present |
| 5 | 0x0020 | Automatic-mode retry cooldown active |
| 6 | 0x0040 | Measurement stale (no fresh sample within `CONFIG_VC_MEASUREMENT_STALE_TIMEOUT_MS`, default `3000 ms`) |

`MEASUREMENT_STALE` (`0x0040`) is capability-aware: voltage freshness is checked only when `CH_CAP_VOLTAGE_MEASUREMENT` is set, and current freshness only when `CH_CAP_CURRENT_MEASUREMENT` is set (channels without either capability are never stale). After boot, a startup grace window equal to `CONFIG_VC_MEASUREMENT_STALE_TIMEOUT_MS` applies before a channel with zero received samples asserts `0x0040`. The bit is refreshed on every runtime tick (including in Calibration mode) and clears automatically once fresh samples arrive for all supported measurement kinds.

### 13.2 Fault Cause Bits (Channel Input offset 1/2, System Input offset 14)

| Bit | Mask | Meaning |
|---:|---:|---|
| 1 | 0x0002 | Current limit exceeded |
| 2 | 0x0004 | Measurement invalid |
| 3 | 0x0008 | Output hardware fault |
| 4 | 0x0010 | Variant safety interlock |
| 5 | 0x0020 | Automatic retry budget exhausted |
| 6 | 0x0040 | Configuration invalid for automatic start |
| 7 | 0x0080 | Measurement data stale |

Bit 0 (`0x0001`) is not currently assigned — earlier protocol drafts used it
for a voltage-limit fault; only current protection ships today. Multiple
bits can be set simultaneously (e.g. `0x0022` = current fault + retries
exhausted, the signature of an auto-retry policy giving up).

### 13.3 External Environment Status Bits (System Input offset 20, v3.4+)

| Bit | Mask | Name | Meaning |
|---:|---:|---|---|
| 0 | 0x0001 | `EXT_ENV_STATUS_PRESENT` | Sensor probe (`device_init`) succeeded and sensor is currently detected on the bus |
| 1 | 0x0002 | `EXT_ENV_STATUS_VALID` | At least one valid T/RH/P sample is currently held in offsets 17–19 |
| 2 | 0x0004 | `EXT_ENV_STATUS_STALE` | Recent fetch failed; offsets 17–19 still hold the last-known reading while retries/recovery are in progress |
| 3 | 0x0008 | `EXT_ENV_STATUS_FAULT` | Consecutive fetch failures exceeded threshold; bus recovery attempted and offsets 17–19 reverted to invalid sentinels (`0x8000` / `0xFFFF`) |
| 4 | 0x0010 | `EXT_ENV_STATUS_PAUSED` | Polling is paused (`EXT_ENV_POLL_INTERVAL == 0`); no I2C traffic is emitted until resumed |

---

## 14. Variant profiles

### 14.1 HVB (`jw_hvb`, Variant ID = 1)

| Field | Value |
|---|---|
| Variant ID | `1` |
| Supported channels | `2` default (`1` with `jw_hvb_1ch.overlay`) |
| Channel capabilities | `0x000F` (`OUTPUT_ENABLE \| RAW_OUTPUT_DRIVE \| VOLTAGE_MEASUREMENT \| CURRENT_MEASUREMENT`) |
| System capabilities | `jw_hvb@A` (rev `0`): `0x0007` (`AUTOMATIC_MODE \| ENV_SENSOR \| CALIBRATION_MODE`); `jw_hvb@B` (rev `1`, default): `0x000F` (adds `EXT_ENV_SENSOR` via `I2C3 @ 0x76`) |
| Voltage scale | `0.1 V/LSB` (`100 mV/LSB`, max target `20000` = `2000.0 V`) |
| Current scale | `0.1 nA/LSB` (`Current Unit Exp = -10`, default limit `10000` = `1000.0 nA`) |
| Default ramp | Step `150` (`15.0 V`) per `1 s` interval |
| Default operating mode | `Normal` (`0`) |
| Default recovery / safe band | `Manual Latch` (`0`) / `10%` |
| Default calibration nominals | Output `K=32768, K_EXP=-4, B=0`; Voltage `K=2387, K_EXP=-6, B=0`; Current `K=14901, K_EXP=-6, B=0` (superseded by per-board NVS calibration — see [`calibration-theory.md`](calibration-theory.md)) |

### 14.2 LVB (`jw_lvb`, Variant ID = 2)

| Field | Value |
|---|---|
| Variant ID | `2` |
| Supported channels | `10` (fixed `12 V` isolated outputs, no DAC) |
| Channel capabilities | CH0: `0x000C` (`VOLTAGE_MEASUREMENT \| CURRENT_MEASUREMENT` — locked always-on); CH1–CH9: `0x000D` (`OUTPUT_ENABLE \| VOLTAGE_MEASUREMENT \| CURRENT_MEASUREMENT` — switchable) |
| System capabilities | `0x0005` (`AUTOMATIC_MODE \| CALIBRATION_MODE`; no onboard env sensor) |
| Voltage scale | `0.1 V/LSB` (`100 mV/LSB`) |
| Current scale | `1 mA/LSB` (`Current Unit Exp = -3`, default limit `6000` = `6.000 A`) |
| Default operating mode | `Automatic` (`1`), with `Configured Output Enabled = 1` on CH1–CH9 so all 10 channels power up active at boot |
| Default recovery / safe band | `Manual Latch` (`0`) / `10%` |
| Default calibration nominals | Voltage `K=45177, K_EXP=-6, B=0`; Current `K=16113, K_EXP=-3` with per-channel DTS `B` zero-offsets (`~-27000..-27950`, superseded by per-board NVS calibration — see [`calibration-theory.md`](calibration-theory.md)) |

Never hardcode channel count, current scale, or capability assumptions from
these tables; always derive them dynamically from `Supported Channels`,
`Active Channel Mask`, `Current Unit Exp`, and `Capability Flags` at connect
time (§5).

---

## 15. Exception codes

| Code | Name | Returned when |
|---:|---|---|
| 0x01 | Illegal Function | Function code other than 0x03/0x04/0x06 |
| 0x02 | Illegal Data Address | Address outside valid block range, unsupported channel, capability-guarded register on a channel lacking that capability, calibration-only session register (`Cal Session` FC06 `30–33`) accessed outside Calibration mode, or read-only/write-only access violation (`REG_NOT_FOUND`, `REG_UNSUPPORTED`, `REG_READ_ONLY`, `REG_WRITE_ONLY`, `VC_ERR_UNSUPPORTED_CHANNEL`, `VC_ERR_UNSUPPORTED_CAPABILITY`) |
| 0x03 | Illegal Data Value | Write to reserved holding offset, out-of-range value, invalid enum, wrong-context Output Action (`Enable` at protection offset 14), unsafe fault clear or `Normal → Automatic` switch while faulted, calibration coefficient write (`20–28`) outside Calibration mode, or channel-level Software Reset (`REG_INVALID_VALUE`, `REG_INVALID_ARGUMENT`, `VC_ERR_INVALID_VALUE`, `VC_ERR_INVALID_COMMAND`, `VC_ERR_UNSAFE_STATE`) |
| 0x04 | Slave Device Failure | Internal runtime/storage failure — e.g. NVS read/write failure or catalog busy (`REG_IO_ERROR`, `REG_BUSY`, `VC_ERR_STORAGE`) |

---

## 16. Worked byte-level examples

Slave address 1 throughout. CRC bytes shown are correct for the exact frame
given — recompute if you change any byte.

**Read the first 15 System Input registers (protocol version through fault
cause), FC04, start address 0, count 15:**

```
Request : 01 04 00 00 00 0F B0 0E
Response: 01 04 1E 00 03 00 00 00 01 00 07 00 02 00 03 00 F5 01 C2
          00 00 02 58 00 00 01 02 00 00 00 00 00 00 2B 7C
```
(Byte count `0x1E` = 30 = 15 registers × 2 bytes. Decoding a few: Protocol
Major=3, Minor=0, Variant ID=1, Capability Flags=0x0007, Supported
Channels=2, Active Channel Mask=0x0003, Board Temp=0x00F5=24.5°C, Board
Humidity=0x01C2=45.0%RH, Uptime=0x00000258=600s, FW Version=0x00000102.)

**Write System Holding offset 0 (Operating Mode) = 1 (Automatic), FC06:**

```
Request : 01 06 00 00 00 01 48 0A
Response: 01 06 00 00 00 01 48 0A   (FC06 echoes the request verbatim on success)
```

**Write Channel 0 Configured Target Voltage (holding offset 3, absolute
address 40+3=43=0x002B) to raw 5000 (= 500.0 V), FC06:**

```
Request : 01 06 00 2B 13 88 F4 94
Response: 01 06 00 2B 13 88 F4 94
```

**Attempted write to an unsupported / reserved register (System Holding
offset 4 on a board without `SYS_CAP_EXT_ENV_SENSOR`, or any reserved offset
5–38) — rejected:**

```
Request : 01 06 00 04 00 01 09 CB
Response: 01 86 02 C3 A1
```
(Function code `0x86` = `0x06 | 0x80` marks an exception response; `0x02`
is the exception code, Illegal Data Address.)

---

## 17. Building your own client — checklist

- [ ] Verify `Protocol Major` = 3 before trusting any offset in this
      document.
- [ ] Read `Supported Channels`/`Active Channel Mask` before assuming any
      channel exists; read each channel's `Capability Flags` before
      touching a guarded register on it.
- [ ] Treat exception `0x02` on a guarded register as "not supported here,"
      not as an error to retry — and check `Capability Flags` (`VOLTAGE_MEASUREMENT`
      / `CURRENT_MEASUREMENT`) before reading measured or Raw ADC offsets `10–15`
      (older pre-Option-C firmware also returned `0x02` on `12–15` outside Calibration
      mode, so fall back to `10–11` if `0x02` is returned) (§9).
- [ ] Don't poll `COMMAND`-category registers — they're write-only triggers
      and read back 0 immediately after a successful write (§5).
- [ ] Apply the correct scale per field: 0.1 V/LSB for voltage (universal),
      10^Current Unit Exp amperes/LSB for current (§6 offset 15, v3.2+ —
      **board-specific, read it rather than assuming 0.1 nA/LSB**), 1 s/LSB
      (whole seconds) for ramp intervals and retry delays/windows, the
      calibration-specific mantissa/exponent for Cal K (§10), plain integer
      percent for safe band — don't assume one universal scale.
- [ ] Respect the Output Action host/protection context split (§11.2) —
      `Enable (1)` is valid at channel offset `0` only and rejected at
      protection offset `14`.
- [ ] Remember FC06 Slave Address / Baud Rate writes persist immediately to
      next-boot config (`boot_cfg`), keep the live bus unchanged, and take
      effect only after a reset (`Param Action = 255` or power cycle) (§7).
