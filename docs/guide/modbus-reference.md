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
[`psb-calib-guide.md`](psb-calib-guide.md) / [`calibration-theory.md`](calibration-theory.md) /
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
| Protocol version | **4.0** (`Protocol Major`=4, `Protocol Minor`=0 — read and check before interpreting anything else) |
| Transport | Modbus RTU |
| Physical layer | RS-485 half-duplex (current variants) |
| Serial format | 8N1 |
| Baud rate | 115200 default, 9600/19200/38400 alternates (runtime-selectable, see §5) |
| Slave address | 1 default, runtime-selectable 1–247; 0 is the broadcast address |
| Function codes | 0x03 (Read Holding), 0x04 (Read Input), 0x06 (Write Single Holding), 0x10 / FC16 (Write Multiple Holding — required or recommended for 32-bit `HI/LO` holding pairs); no coils/discrete inputs |

**A major version mismatch means incompatible registers — do not proceed.**
Protocol 4 is a breaking change from protocol 3 (channel stride widened
`40 → 64`, extension block moved `680 → 1064`, native 32-bit `HI/LO`
voltage/current/ramp/threshold/derate/calibration triples, `VOLTAGE_UNIT_EXP`
added at System Input offset `21`, `RAW_ADC_*` exposed in Normal mode at offsets
`14–19`); a client built against this document must refuse to talk to a board
reporting `Protocol Major` ≠ 4. A minor-version bump is additive only (new
registers in previously-reserved space); it's safe to ignore fields you don't
recognize.

*(Historical v3.0–v3.4 series: v3.1 added 16-bit `*_CAL_K_EXP`; v3.2 added `CURRENT_UNIT_EXP`; v3.3 added `BOARD_HW_REVISION` and packed SemVer `FW_VERSION`; v3.4 added `SYS_CAP_EXT_ENV_SENSOR` (`0x0008`), `EXT_ENV_*` (System Input 17–20), and `EXT_ENV_POLL_INTERVAL` (System Holding 4). Protocol v4.0 retains every v3.4 feature while upgrading all measurement, setpoint, and calibration paths to 32-bit precision.)*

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

- **Every physical register on the wire is a 16-bit word** (`UINT16` or `INT16`,
  two's-complement for signed).
- **32-bit values** (`INT32` / `UINT32`: uptime, firmware version, fault
  timestamp, voltages, currents, ramp steps, derate steps, raw ADC codes,
  calibration `K` mantissas, and calibration `B` offsets) span two consecutive
  registers, `_HI` then `_LO`, at addresses `N` and `N+1`: `value = (HI << 16)
  | LO` (sign-extended after combining for `INT32`). When writing a 32-bit
  holding register, use **FC16 (`0x10`)** across `[HI, LO]` (or two sequential
  FC06 writes strictly `HI` then `LO` within `100 ms` with no intervening reads or 16-bit writes, using the firmware write latch).
- **Voltage**: raw 32-bit integer value × **10^Voltage Unit Exp volts/LSB**
  (§6 offset 21, `v4.0+`) — default `-3` (**1 mV/LSB**: raw `800000` =
  `800.000 V`). Applies uniformly to all voltage-flavored registers
  (`Configured Target Voltage`, `Operational Target Voltage`, `Measured Voltage`,
  `Ramp Up/Down Step`, `Auto Derate Step`, and `Measured Voltage Cal B`).
- **Current**: raw 32-bit integer value × **10^Current Unit Exp amperes/LSB**
  (§6 offset 15) — **board-specific**, not a fixed scale: `jw_hvb` reports `-12`
  (**1 pA/LSB**, raw `1000000` = `1.000 µA`); `jw_lvb` reports `-6` (**1 µA/LSB**,
  raw `6000000` = `6.000 A`). Applies uniformly to `Measured Current`,
  `Current Limit Threshold`, and `Measured Current Cal B`.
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
40     Channel 0 block         input + holding, 64 registers
104    Channel 1 block         input + holding, 64 registers
168    Channel 2 block         input + holding, 64 registers  (reserved on 2-channel variants)
...
1000   Channel 15 block        input + holding, 64 registers  (protocol max; reserved unless present)
1064   Extension block         holding only, 80 registers
```

```
CH_BASE(ch) = 40 + ch × 64
EXT_BASE    = 40 + 16 × 64 = 1064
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
   Refuse to continue if `Major` ≠ 4.
3. **FC04 read System Input offsets 0–21** (`22` registers) to discover
   `Variant ID`, `System Capability Flags`, `Supported Channels`, `Active Channel Mask`,
   `Current Unit Exp` (offset 15), `Board HW Revision` (offset 16), `EXT_ENV_*`
   (offsets 17–20), and `Voltage Unit Exp` (offset 21). Don't hardcode channel
   counts or unit exponents (`jw_hvb` has 2 channels, `1 mV/LSB`, `1 pA/LSB`;
   `jw_lvb` has 10 channels, `1 mV/LSB`, `1 µA/LSB`).
4. **Per active channel, FC04 read Channel Input offset 10** (`Capability
   Flags`) before touching any capability-gated register (§9–§10) on that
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
| 15 | Current Unit Exp | INT16 | FIXED | Decimal exponent: `MEASURED_CURRENT` / `CURRENT_LIMIT_THRESHOLD` / `MEASURED_I_CAL_B` are in units of `10^exp A/LSB`, board-specific (`-12` = `1 pA/LSB` on `jw_hvb`; `-6` = `1 µA/LSB` on `jw_lvb` in Protocol v4.0) |
| 16 | Board HW Revision | UINT16 | FIXED | Zephyr `board.yml` hardware-revision index within this board variant (`0` = revA, `1` = revB). Distinct from Variant ID — see `docs/guide/version-management-guide.md` |
| 17 | Ext Env Temperature | INT16 | REALTIME | ×0.1 °C (`SYS_CAP_EXT_ENV_SENSOR` / `CONFIG_ENV_MONITOR=y`, e.g. `jw_hvb@B`). Returns **`0x8000` (`INT16_MIN`)** when absent/faulted; reads `0` when `CONFIG_ENV_MONITOR=n` |
| 18 | Ext Env Humidity | UINT16 | REALTIME | ×0.1 %RH. Returns **`0xFFFF`** when absent/faulted; reads `0` when `CONFIG_ENV_MONITOR=n` |
| 19 | Ext Env Pressure | UINT16 | REALTIME | ×0.1 hPa (`10 Pa/LSB`, e.g. `10132` = `1013.2 hPa`). Returns **`0xFFFF`** when absent/faulted; reads `0` when `CONFIG_ENV_MONITOR=n` |
| 20 | Ext Env Status | UINT16 | REALTIME | External environment sensor status bitmask — see §13.3 (`PRESENT`, `VALID`, `STALE`, `FAULT`, `PAUSED`); reads `0` when `CONFIG_ENV_MONITOR=n` |
| 21 | Voltage Unit Exp | INT16 | FIXED | Decimal exponent (added v4.0): voltage setpoints, ramps, derate step, `OPER_TARGET_VOLTAGE`, `MEASURED_VOLTAGE`, and `MEASURED_V_CAL_B` are in units of `10^exp V/LSB` (`-3` = `1 mV/LSB` default across current `jw_hvb`/`jw_lvb` firmware) |
| 22–39 | Reserved | — | — | Read as 0, reject writes |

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

## 8. Extension Holding Block (FC03/FC06, offsets 1064–1143)

| Offset | Abs | Register | Access | Description |
|---:|---:|---|---|---|
| 0 | 1064 | Calibration Unlock | RW | Two-step unlock — see below. Always reads back 0 |
| 1 | 1065 | Calibration Exit | RW | Write 1 to exit Calibration mode and restore the operating mode that was active before entry |
| 2–79 | 1066–1143 | Reserved | R | Read as 0, reject writes |

**Calibration Unlock sequence** (a volatile guard, not cryptographic
authentication — it exists to prevent a stray/accidental write from putting
a board into Calibration mode):

```
1. FC06 write 0xCA1B to offset 1064
2. FC06 write 0xA11B to offset 1064
3. FC06 write 2 (Calibration) to System Holding offset 0 (Operating Mode)
```

Any wrong value at step 1 or 2 resets unlock progress to zero — you must
restart from step 1. Successfully entering Calibration mode (step 3) also
resets unlock progress, so re-entering after an exit requires unlocking
again. Calibration mode itself is volatile: it is never the mode restored
on the next boot, regardless of what was active when the board was
power-cycled while calibrating.

---

## 9. Channel Input Block (FC04, base `CH_BASE(ch)`, offsets 0–63)

| Offset | Register | Type | Poll | Guard | Description |
|---:|---|---|---|---|---|
| 0 | Status Bits | UINT16 | REALTIME | — | See §13.1 |
| 1 | Active Fault Cause | UINT16 | REALTIME | — | Fault bits currently blocking operation; see §13.2 |
| 2 | Fault History Cause | UINT16 | REALTIME | — | Fault bits observed since the last history clear |
| 3 | Last Protection Output Action | UINT16 | REALTIME | — | See §11.2 |
| 4 | Auto Retry Count | UINT16 | REALTIME | — | Retries counted inside the current sliding retry window |
| 5 | Auto Cooldown Remaining | UINT16 | REALTIME | — | Seconds until a retry is next allowed, 0 if not cooling down |
| 6–7 | Last Fault Timestamp HI/LO | UINT32 | REALTIME | — | Board uptime (seconds) when the last fault was recorded |
| 8–9 | Operational Target Voltage HI/LO | INT32 | REALTIME | — | Live target, ramps toward Configured Target Voltage; `10^Voltage Unit Exp V/LSB` (`1 mV/LSB`) |
| 10 | Capability Flags | UINT16 | FIXED | — | Read this before touching any guarded register on this channel — see §12.2 |
| 11 | Reserved | — | — | — | Reads as 0, reject writes |
| 12–13 | Measured Voltage HI/LO | INT32 | REALTIME | VOLTAGE_MEASUREMENT | Calibrated, `10^Voltage Unit Exp V/LSB` (`1 mV/LSB`) |
| 14–15 | Raw ADC Voltage HI/LO | INT32 | REALTIME | VOLTAGE_MEASUREMENT | Uncalibrated 24-bit/32-bit signed ADC code; readable in all operating modes (Normal, Automatic, Calibration) when `VOLTAGE_MEASUREMENT` is set |
| 16–17 | Measured Current HI/LO | INT32 | REALTIME | CURRENT_MEASUREMENT | Calibrated; unit is board-specific — see `Current Unit Exp` (§6 offset 15) |
| 18–19 | Raw ADC Current HI/LO | INT32 | REALTIME | CURRENT_MEASUREMENT | Uncalibrated 24-bit/32-bit signed ADC code; readable in all operating modes (Normal, Automatic, Calibration) when `CURRENT_MEASUREMENT` is set |
| 20–63 | Reserved | — | — | — | Read as 0, reject writes |

## 10. Channel Holding Block (FC03/FC06/FC16, base `CH_BASE(ch)`, offsets 0–63)

### Commands & fixed-output enable (offsets 0–3)

| Offset | Register | Type | Poll | Guard | Description |
|---:|---|---|---|---|---|
| 0 | Output Action | UINT16 | COMMAND | — | See §11.2 for valid values and host/protection context rules |
| 1 | Fault Command | UINT16 | COMMAND | — | 1=Clear Active Fault Block, 2=Clear Fault History — see §11.3 |
| 2 | Param Action | UINT16 | COMMAND | — | 1=Save, 2=Load, 3=Factory Reset for this channel only — see §11.4. **255 (Software Reset) is invalid here** — returns exception `0x03` |
| 3 | Configured Output Enabled | UINT16 | CONFIG | `!RAW_OUTPUT_DRIVE` + `OUTPUT_ENABLE` | `0`=off, `1`=on. Desired startup / Automatic-mode output state for switchable fixed-voltage channels (`jw_lvb` CH1–CH9). Returns `0x02` on DAC channels (`RAW_OUTPUT_DRIVE`) and on locked always-on channels (`jw_lvb` CH0) |

### Output drive config (offsets 4–11, 8 contiguous words)

| Offset | Register | Type | Guard | Description |
|---:|---|---|---|---|
| 4–5 | Configured Target Voltage HI/LO | INT32 | RAW_OUTPUT_DRIVE | `10^Voltage Unit Exp V/LSB` (`0..CONFIG_VC_MAX_TARGET_VOLTAGE`, default `1 mV/LSB`, max `2000000` = `2000.000 V`) |
| 6–7 | Ramp Up Step HI/LO | UINT32 | RAW_OUTPUT_DRIVE | Voltage step per interval in `10^Voltage Unit Exp V/LSB` (default `15000` = `15.000 V`) |
| 8 | Ramp Up Interval | UINT16 | RAW_OUTPUT_DRIVE | Whole seconds per step (`1 s/LSB`, default `1`) |
| 9 | Ramp Down Interval | UINT16 | RAW_OUTPUT_DRIVE | Whole seconds per step (`1 s/LSB`, default `1`) |
| 10–11 | Ramp Down Step HI/LO | UINT32 | RAW_OUTPUT_DRIVE | Voltage step per interval in `10^Voltage Unit Exp V/LSB` (default `15000` = `15.000 V`) |

### Recovery & current protection config (offsets 12–23)

| Offset | Register | Type | Guard | Description |
|---:|---|---|---|---|
| 12 | Recovery Policy Mode | UINT16 | — | 0=ManualLatch, 1=AutoRetry, 2=AutoDerateRetry, 3=NeverRetry — see §11.5 |
| 13 | Auto Retry Delay | UINT16 | — | Whole seconds (`1 s/LSB`), cooldown before a retry attempt |
| 14 | Auto Retry Max Count | UINT16 | — | Max retries allowed inside the sliding window (`0..CONFIG_VC_MAX_RETRY_HISTORY`, default `8`) before latching `RETRY_EXHAUST` |
| 15 | Auto Retry Window | UINT16 | — | Whole seconds (`1 s/LSB`), sliding-window width for counting retries |
| 16 | Current Safe Band % | UINT16 | — | Percent `0–50` conventional (`threshold × (100−pct)/100`) |
| 17 | Reserved | — | — | Read as 0, reject writes |
| 18 | Current Protection Mode | UINT16 | CURRENT_MEASUREMENT | 0=Disabled, 1=FlagOnly, 2=ApplyOutputAction — see §11.6 |
| 19 | Current Protection Output Action | UINT16 | CURRENT_MEASUREMENT | Same enum as offset 0, evaluated in **Protection** context (§11.2) |
| 20–21 | Current Limit Threshold HI/LO | INT32 | CURRENT_MEASUREMENT | Same board-specific unit as Measured Current (§6 offset 15) |
| 22–23 | Auto Derate Step HI/LO | UINT32 | RAW_OUTPUT_DRIVE + VOLTAGE_MEASUREMENT | Voltage subtracted per AutoDerateRetry attempt (`10^Voltage Unit Exp V/LSB`) |
| 24–29 | Reserved | — | — | Read as 0, reject writes |

### Calibration coefficients (offsets 30–46)

Readable in any mode. **Writable only in Calibration mode** — a write attempt
outside Calibration mode returns exception `0x03`. Write each 5-word axis triple
atomically via FC16 (or `HI` then `LO` when using FC06).

| Offset | Register | Type | Guard | Description |
|---:|---|---|---|---|
| 30–31 | Output Cal K HI/LO | UINT32 | RAW_OUTPUT_DRIVE | 9-digit mantissa `1..999,999,999` — default `32768000` |
| 32–33 | Output Cal B HI/LO | INT32 | RAW_OUTPUT_DRIVE | Raw offset in DAC counts — default `0` |
| 34 | Output Cal K Exp | INT16 | RAW_OUTPUT_DRIVE | Decimal exponent `-12..4` — default `-9` (`0.032768` counts/mV at default K) |
| 35 | Reserved | — | — | Read as 0, reject writes |
| 36–37 | Measured Voltage Cal K HI/LO | UINT32 | VOLTAGE_MEASUREMENT | 9-digit mantissa `1..999,999,999` |
| 38–39 | Measured Voltage Cal B HI/LO | INT32 | VOLTAGE_MEASUREMENT | Raw offset in `10^Voltage Unit Exp V/LSB` (`1 mV/LSB`) |
| 40 | Measured Voltage Cal K Exp | INT16 | VOLTAGE_MEASUREMENT | Decimal exponent `-12..4` — default `-9` (`jw_hvb`), `-7` (`jw_lvb`) |
| 41 | Reserved | — | — | Read as 0, reject writes |
| 42–43 | Measured Current Cal K HI/LO | UINT32 | CURRENT_MEASUREMENT | 9-digit mantissa `1..999,999,999` |
| 44–45 | Measured Current Cal B HI/LO | INT32 | CURRENT_MEASUREMENT | Raw offset in `10^Current Unit Exp A/LSB` (`1 pA` on `jw_hvb`, `1 µA` on `jw_lvb`) |
| 46 | Measured Current Cal K Exp | INT16 | CURRENT_MEASUREMENT | Decimal exponent `-12..4` — default `-8` (`jw_hvb`), `-4` (`jw_lvb`) |
| 47–49 | Reserved | — | — | Read as 0, reject writes |

**Calibration formula:** `calibrated = raw × K × 10^K_EXP + B`, where `raw` is
the uncalibrated `INT32` ADC code (measurement axes) or the 32-bit target voltage
converted to a 16-bit DAC code (output axis). Upgrading `K` from `UINT16` to 9-digit
`UINT32` eliminates mantissa quantization error (`~0.01%` → `< 0.01 ppm`). Full
calibration walkthrough & principles: [`calibration-theory.md`](calibration-theory.md),
[`parameter-reference.md`](parameter-reference.md), & [`psb-factory-reference.md`](psb-factory-reference.md).

### Calibration session (offsets 50–53)

**Writable only in Calibration mode.**

| Offset | Register | Guard | Description |
|---:|---|---|---|
| 50 | Cal Output Enable | RAW_OUTPUT_DRIVE | 1=on, 0=off. Firmware allows only one channel board-wide to have this set at a time — enabling a second channel while another is still enabled is rejected |
| 51 | Cal DAC Code | RAW_OUTPUT_DRIVE | Raw DAC code, 0–65535 (or lower if compiled-in `CONFIG_VC_CAL_MAX_RAW_DAC` ceiling is lower) |
| 52 | Cal Sample Command | VOLTAGE_MEASUREMENT or CURRENT_MEASUREMENT | Write 1 to trigger a fresh ADC sample on every measurement path this channel supports; reads back 0 once complete (synchronous, see §5) |
| 53 | Cal Commit Command | any cal-capable | Write 1 to persist this channel's calibration coefficients (offsets 30–46) to NVS |
| 54–63 | Reserved | — | Read as 0, reject writes |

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
covered in [`psb-calib-guide.md`](psb-calib-guide.md) and [`psb-factory-reference.md`](psb-factory-reference.md).

### 11.2 Output Action

| Value | Name | Valid as Host command (channel offset 0) | Valid as Protection action (channel offset 19) |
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

At Protection action offset `19`, writing `1` (`Enable`) is rejected with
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
| 1 | Save | Saves **`vc/sys` only** (`operating_mode`, `startup_channel_policy`). Does **not** save `vc/chN/cfg` or `vc/chN/cal`; no-op for `"mb/cfg"` | Saves **this channel's `vc/chN/cfg` only** (never writes `vc/chN/cal` — use `Cal Commit Command` at offset 53) |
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
| 2 | Apply Output Action (records fault history **and** disables output per offset 19) |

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

### 12.2 Channel Capability Flags (Channel Input offset 10)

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
| 7 | 0x0080 | Measurement data stale (`VC_FAULT_STALE` — latched with protection action if ADC goes stale while output is enabled under `APPLY_OUTPUT_ACTION`) |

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
| Voltage scale | `1 mV/LSB` (`Voltage Unit Exp = -3`, max target `2000000` = `2000.000 V`) |
| Current scale | `1 pA/LSB` (`Current Unit Exp = -12`, default limit `1000000` = `1.000 µA`) |
| Default ramp | Step `15000` (`15.000 V`) per `1 s` interval |
| Default operating mode | `Normal` (`0`) |
| Default recovery / safe band | `Manual Latch` (`0`) / `10%` |
| Default calibration nominals | Output `K=32768000, K_EXP=-9, B=0`; Voltage `K=238700000, K_EXP=-9, B=0`; Current `K=149011612, K_EXP=-8, B=0` (superseded by per-board NVS calibration — see [`calibration-theory.md`](calibration-theory.md)) |

### 14.2 LVB (`jw_lvb`, Variant ID = 2)

| Field | Value |
|---|---|
| Variant ID | `2` |
| Supported channels | `10` (fixed `12 V` isolated outputs, no DAC) |
| Channel capabilities | CH0: `0x000C` (`VOLTAGE_MEASUREMENT \| CURRENT_MEASUREMENT` — locked always-on); CH1–CH9: `0x000D` (`OUTPUT_ENABLE \| VOLTAGE_MEASUREMENT \| CURRENT_MEASUREMENT` — switchable) |
| System capabilities | `0x0005` (`AUTOMATIC_MODE \| CALIBRATION_MODE`; no onboard env sensor) |
| Voltage scale | `1 mV/LSB` (`Voltage Unit Exp = -3`) |
| Current scale | `1 µA/LSB` (`Current Unit Exp = -6`, default limit `6000000` = `6.000 A`) |
| Default operating mode | `Automatic` (`1`), with `Configured Output Enabled = 1` on CH1–CH9 so all 10 channels power up active at boot |
| Default recovery / safe band | `Manual Latch` (`0`) / `10%` |
| Default calibration nominals | Voltage `K=45177000, K_EXP=-7, B=0`; Current `K=161134000, K_EXP=-4` with per-channel DTS `B` zero-offsets (`µA`, superseded by per-board NVS calibration — see [`calibration-theory.md`](calibration-theory.md)) |

Never hardcode channel count, current scale, or capability assumptions from
these tables; always derive them dynamically from `Supported Channels`,
`Active Channel Mask`, `Current Unit Exp`, and `Capability Flags` at connect
time (§5).

---

## 15. Exception codes

| Code | Name | Returned when |
|---:|---|---|
| 0x01 | Illegal Function | Function code other than 0x03/0x04/0x06/0x10 |
| 0x02 | Illegal Data Address | Address outside valid block range, unsupported channel, capability-guarded register on a channel lacking that capability, calibration-only session register (`Cal Session` `50–53`) accessed outside Calibration mode, or read-only/write-only access violation (`REG_NOT_FOUND`, `REG_UNSUPPORTED`, `REG_READ_ONLY`, `REG_WRITE_ONLY`, `VC_ERR_UNSUPPORTED_CHANNEL`, `VC_ERR_UNSUPPORTED_CAPABILITY`) |
| 0x03 | Illegal Data Value | Write to reserved holding offset, out-of-range value, invalid enum, wrong-context Output Action (`Enable` at protection offset 19), unsafe fault clear or `Normal → Automatic` switch while faulted, calibration coefficient write (`30–46`) outside Calibration mode, or channel-level Software Reset (`REG_INVALID_VALUE`, `REG_INVALID_ARGUMENT`, `VC_ERR_INVALID_VALUE`, `VC_ERR_INVALID_COMMAND`, `VC_ERR_UNSAFE_STATE`) |
| 0x04 | Slave Device Failure | Internal runtime/storage failure — e.g. NVS read/write failure or catalog busy (`REG_IO_ERROR`, `REG_BUSY`, `VC_ERR_STORAGE`) |

---

## 16. Worked byte-level examples

Slave address 1 throughout. CRC bytes shown are correct for the exact frame
given — recompute if you change any byte.

*(Note: Protocol v4.0 wire examples below illustrate the 22-register v4 System Input block and 32-bit `FC16` target write.)*

**Read the 22 System Input registers (protocol version through voltage unit exp), FC04, start address 0, count 22 (`0x0016`):**

```
Request : 01 04 00 00 00 16 70 04
```
(Reads `PROTOCOL_MAJOR=4` at offset 0, `CURRENT_UNIT_EXP` at offset 15, and `VOLTAGE_UNIT_EXP` at offset 21.)

**Write System Holding offset 0 (Operating Mode) = 1 (Automatic), FC06:**

```
Request : 01 06 00 00 00 01 48 0A
Response: 01 06 00 00 00 01 48 0A   (FC06 echoes the request verbatim on success)
```

**Write Channel 0 Configured Target Voltage (32-bit holding offsets 4–5, absolute address 44–45=`0x002C`..`0x002D`) to raw 500000 (`0x0007A120` = 500.000 V at `1 mV/LSB`), FC16:**

```
Request : 01 10 00 2C 00 02 04 00 07 A1 20 8E 09
Response: 01 10 00 2C 00 02 80 01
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

- [ ] Verify `Protocol Major` = 4 before trusting any offset in this
      document.
- [ ] Read `Supported Channels`/`Active Channel Mask` before assuming any
      channel exists; read each channel's `Capability Flags` (offset `10`) before
      touching a guarded register on it.
- [ ] Treat exception `0x02` on a guarded register as "not supported here,"
      not as an error to retry — and check `Capability Flags` (`VOLTAGE_MEASUREMENT`
      / `CURRENT_MEASUREMENT`) before reading measured or Raw ADC offsets `12–19` (§9).
- [ ] Don't poll `COMMAND`-category registers — they're write-only triggers
      and read back 0 immediately after a successful write (§5).
- [ ] Apply the correct scale per field: `10^Voltage Unit Exp` V/LSB (§6 offset 21,
      `1 mV/LSB` default), `10^Current Unit Exp` A/LSB (§6 offset 15 — **board-specific:
      `-12` `1 pA/LSB` on `jw_hvb`, `-6` `1 µA/LSB` on `jw_lvb`**), `1 s/LSB`
      (whole seconds) for ramp intervals and retry delays/windows, the
      9-digit `uint32_t` mantissa / `int16_t` exponent for Cal K (§10), plain integer
      percent for safe band — don't assume one universal scale.
- [ ] Use FC16 (`0x10`, or sequential `HI` then `LO` FC06) when writing 32-bit
      holding registers (`CFG_TARGET_VOLTAGE`, ramps, limits, cal triples).
- [ ] Respect the Output Action host/protection context split (§11.2) —
      `Enable (1)` is valid at channel offset `0` only and rejected at
      protection offset `19`.
- [ ] Remember FC06 Slave Address / Baud Rate writes persist immediately to
      next-boot config (`boot_cfg`), keep the live bus unchanged, and take
      effect only after a reset (`Param Action = 255` or power cycle) (§7).
