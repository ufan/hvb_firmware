# Parameter Reference — Jianwei Voltage-Control Firmware

This document covers every tunable parameter in the firmware: what it controls,
its unit, its factory default, and its Kconfig symbol. It is intended for four
audiences:

- **End users** — understand what the numbers mean and how the system behaves
- **Firmware writers** — understand internal representation and signal flow
- **Calibration technicians** — understand the coefficient math and how to set values
- **Maintainers** — quick lookup of defaults, ranges, and Kconfig symbols

---

## Quick-Reference Table

| Parameter | Kconfig symbol | Generic Default | Unit | Range |
|-----------|---------------|-----------------|------|-------|
| Default operating mode | `CONFIG_VC_DEFAULT_OPERATING_MODE` | 0 (`NORMAL`) | enum | 0–2 |
| Board variant ID | `CONFIG_VC_VARIANT_ID` | 1 (`jw_hvb`) | id | 1–255 |
| Board HW revision index | `CONFIG_VC_BOARD_HW_REVISION` | 0 (`revA`) | index | 0–65535 |
| Voltage register unit exponent | `CONFIG_VC_VOLTAGE_UNIT_EXP` | -3 (`1 mV/LSB`) | decimal exponent | -9..0 |
| Current register unit exponent | `CONFIG_VC_CURRENT_UNIT_EXP` | -12 (`1 pA/LSB`) | decimal exponent | -15..0 |
| Max target voltage (validation bound) | `CONFIG_VC_MAX_TARGET_VOLTAGE` | 2000000 (`2000.000 V`) | `10^VOLTAGE_UNIT_EXP V` | 1–2147483647 |
| Default fixed-ch output enabled | `CONFIG_VC_DEFAULT_OUTPUT_ENABLED` | `n` (`false`) | bool | `y`/`n` |
| Cal DAC ceiling (build-time) | `CONFIG_VC_CAL_MAX_RAW_DAC` | 65535 | raw DAC count | 1–65535 |
| Cal sample freshness timeout | `CONFIG_VC_CAL_SAMPLE_TIMEOUT_MS` | 1000 | ms | 1–60000 |
| Output cal gain mantissa | `CONFIG_VC_DEFAULT_OUTPUT_CAL_K` | 32768000 | 9-digit mantissa | 1–999999999 |
| Output cal gain exponent | `CONFIG_VC_DEFAULT_OUTPUT_CAL_K_EXP` | -9 | decimal exponent | -12..4 |
| Voltage measurement cal gain mantissa | `CONFIG_VC_DEFAULT_MEASURED_V_CAL_K` | 1 | 9-digit mantissa | 1–999999999 |
| Voltage measurement cal gain exponent | `CONFIG_VC_DEFAULT_MEASURED_V_CAL_K_EXP` | -9 | decimal exponent | -12..4 |
| Current measurement cal gain mantissa | `CONFIG_VC_DEFAULT_MEASURED_I_CAL_K` | 1 | 9-digit mantissa | 1–999999999 |
| Current measurement cal gain exponent | `CONFIG_VC_DEFAULT_MEASURED_I_CAL_K_EXP` | -8 | decimal exponent | -12..4 |
| Current limit threshold | `CONFIG_VC_DEFAULT_CURRENT_LIMIT` | 1000000 | `10^CURRENT_UNIT_EXP A` | 1–2147483647 |
| Ramp step | `CONFIG_VC_DEFAULT_RAMP_STEP` | 15000 (`15.000 V`) | `10^VOLTAGE_UNIT_EXP V` | 1–2147483647 |
| Ramp interval | — (hardcoded) | 1 | seconds | 0–65535 |
| Current safe-band | `CONFIG_VC_DEFAULT_CURRENT_SAFE_BAND_PCT` | 10 | % | 0–100 |
| Max retry history ceiling | `CONFIG_VC_MAX_RETRY_HISTORY` | 8 | attempts | 1–32 |
| Cal watchdog timeout | `CONFIG_VC_CAL_WATCHDOG_TIMEOUT_S` | 300 | seconds | 1–3600 |

### Board-Specific Overrides (`boards/jianwei/*/Kconfig.defconfig` & DTS)

| Symbol / Property | `jw_hvb` (2ch HV DAC) | `jw_lvb` (10ch 12 V Fixed) |
|---|---|---|
| `CONFIG_VC_VARIANT_ID` | `1` | `2` |
| `CONFIG_VC_DEFAULT_OPERATING_MODE` | `0` (`NORMAL`) | `1` (`AUTOMATIC`) |
| `CONFIG_VC_DEFAULT_OUTPUT_ENABLED` | `n` *(unused on DAC ch)* | `y` *(CH1–CH9 start ON; CH0 locked always-on)* |
| `CONFIG_VC_VOLTAGE_UNIT_EXP` | `-3` (`1 mV/LSB`) | `-3` (`1 mV/LSB`) |
| `CONFIG_VC_CURRENT_UNIT_EXP` | `-12` (`1 pA/LSB`) | `-6` (`1 µA/LSB`) |
| `CONFIG_VC_DEFAULT_CURRENT_LIMIT` | `1000000` (`1.000 µA`) | `6000000` (`6.000 A`) |
| `CONFIG_VC_DEFAULT_MEASURED_V_CAL_K` / `_EXP` | `238700000` / `-9` | `45177000` / `-7` |
| `CONFIG_VC_DEFAULT_MEASURED_I_CAL_K` / `_EXP` | `149011612` / `-8` | `161134000` / `-4` |
| Calibration `b` offsets | `0` (set during factory calibration) | `v_cal_b = 0`; `i_cal_b` seeded per-channel (`µA`) from `jw_lvb.dts` `calib-current-b`, superseded by NVS calibration |

---

## Unit Conventions

In Protocol v4.0+, voltage quantities use a configurable decimal scale of
**`10^CONFIG_VC_VOLTAGE_UNIT_EXP` volts per LSB** (reported in System Input
offset 21, `VOLTAGE_UNIT_EXP`), defaulting to **`-3` = `1 mV/LSB`**:

| Value (`1 mV/LSB`) | Encoding | Physical meaning |
|-------|----------|-----------------|
| `10000` | `int32` | `10.000 V` |
| `100000` | `int32` | `100.000 V` |
| `2000000` | `int32` | `2000.000 V` |

Current values (`measured_current`, `current_limit_threshold`, and `i_cal_b`)
use a board-specific 32-bit decimal scale of **`10^CONFIG_VC_CURRENT_UNIT_EXP`
amperes per LSB** (reported over Modbus in System Input offset 15, `CURRENT_UNIT_EXP`):
- **`jw_hvb`**: `CONFIG_VC_CURRENT_UNIT_EXP = -12` → **`1 pA/LSB`** (`1000000` = `1.000 µA`).
- **`jw_lvb`**: `CONFIG_VC_CURRENT_UNIT_EXP = -6` → **`1 µA/LSB`** (`6000000` = `6.000 A`).

Calibration gain is a decimal floating-point value, `gain = k × 10^k_exp` —
a 9-digit `uint32_t` mantissa (`k`, `1–999,999,999`) paired with an `int16_t`
decimal exponent (`k_exp`, range `-12..4`). Upgrading `k` from Protocol v3's
`uint16_t` (`1–65535`) to 9-digit `uint32_t` eliminates gain quantization error
(`< 0.01 ppm`) while preserving arbitrary scaling across attenuating and
amplifying front-ends:

- **Output** (`output_calib_k` / `output_calib_k_exp`) defaults to `k = 32768000`,
  `k_exp = -9` (`0.032768` DAC counts per `mV`). At `target = 2000000` (`2000.000 V`),
  `raw_dac = 2000000 × 32768000 × 10^-9 = 65536 ≈ 65535`.
- **Measurement** (`measured_voltage_calib_k`/`_k_exp`, `measured_current_calib_k`/`_k_exp`)
  defaults to `k_exp = -9` (voltage) / `-8` (current) on `jw_hvb` and `-7` / `-4` on
  `jw_lvb`.

Offset (`b`) terms are signed `int32_t` integers (`±2,147,483,647`) — output axis
in raw DAC counts, measurement axes in `10^CONFIG_VC_VOLTAGE_UNIT_EXP V/LSB` (`1 mV`)
and `10^CONFIG_VC_CURRENT_UNIT_EXP A/LSB` (`1 pA` / `1 µA`).

---

## Signal Chain

```
Operator sets target voltage (int32, 1 mV/LSB)
        │
        ▼
  [ramp controller]  applies step/interval limits to reach target gradually
        │
        ▼
  operational_target_voltage  (int32, 1 mV/LSB)
        │
        ▼
  output_calib formula:  raw_dac = target × out_cal_k × 10^out_cal_k_exp + out_cal_b
        │
        ▼
  16-bit DAC code (0–65535)
        │
        ▼
  [hardware DAC → HV amplifier → high-voltage output]
        │
        ▼  (measurement feedback path)
  [ADC raw readings: raw_adc_voltage, raw_adc_current]
        │
        ▼
  voltage_calib formula:  measured_voltage = raw_v × v_cal_k × 10^v_cal_k_exp + v_cal_b
  current_calib formula:  measured_current = raw_i × i_cal_k × 10^i_cal_k_exp + i_cal_b
        │
        ▼
  [current protection, snapshots, Modbus reporting (32-bit int32)]
```

All arithmetic is performed in `int64_t` with tie-away-from-zero rounding before
clamping to `int32_t` (or `[0, 65535]` DAC counts on output).

---

## Output Calibration

### DAC Drive Formula

```
raw_dac = round_i64_pow10(target_voltage × out_cal_k, out_cal_k_exp) + out_cal_b
```

Result is clamped to `[0, 65535]` before being sent to the DAC driver.

| Field | Type | Default | Notes |
|-------|------|---------|------|
| `out_cal_k` | `uint32_t` | 32768000 | 9-digit mantissa |
| `out_cal_k_exp` | `int16_t` | -9 | decimal exponent |
| `out_cal_b` | `int32_t` | 0 | raw DAC counts |

**Why k = 32768000, k_exp = -9 by default:** at the HVB design point of 2000 V
full scale (`target = 2000000` mV) with a 16-bit DAC:

```
raw = 2000000 × 32768000 × 10^-9 = 65536 ≈ 65535  (full DAC range)
```

This maps the 0–2000.000 V target range linearly across the 16-bit DAC without
calibration. After factory calibration, `k` and `b` remove hardware gain and
zero-offset error.

### Cal Mode DAC Ceiling

`CONFIG_VC_CAL_MAX_RAW_DAC` (default 65535) is a **build-time** hard limit on
the raw DAC code accepted during calibration mode (`vc cal <ch> dac <code>`).
It is not adjustable at runtime. Set it lower in the project Kconfig if the
calibration fixture imposes a voltage safety ceiling lower than the hardware
maximum.

---

## Measurement Calibration

Both voltage and current measurement use the same linear formula with 9-digit
mantissas (`uint32_t`, `< 0.01 ppm` gain step) and decimal exponents (`k_exp = -9`
/ `-8` on `jw_hvb`, `-7` / `-4` on `jw_lvb`):

```
measured = round_i64_pow10(raw_adc × cal_k, cal_k_exp) + cal_b
```

Protocol v4.0's native 32-bit units (`1 mV/LSB` voltage; `1 pA/LSB` on `jw_hvb`,
`1 µA/LSB` on `jw_lvb`) preserve the full 24-bit `ADS1232` resolution in
firmware without overflow or host-side reconstruction.

### Voltage Measurement

| Field | Type | Generic Default | Board Nominal Overrides | Notes |
|-------|------|-----------------|-------------------------|------|
| `v_cal_k` | `uint32_t` | 1 | `238700000` (`jw_hvb`), `45177000` (`jw_lvb`) | 9-digit mantissa |
| `v_cal_k_exp` | `int16_t` | -9 | `-9` (`jw_hvb`), `-7` (`jw_lvb`) | decimal exponent |
| `v_cal_b` | `int32_t` | 0 | 0 | `10^CONFIG_VC_VOLTAGE_UNIT_EXP V/LSB` (`1 mV`) |

Factory calibration derives k and b from a DAC sweep against a reference
voltmeter (see `tools/factory/05_sweep_test/`), accounting for the ADC input divider
ratio and offset.

### Current Measurement

| Field | Type | Generic Default | Board Nominal Overrides | Notes |
|-------|------|-----------------|-------------------------|------|
| `i_cal_k` | `uint32_t` | 1 | `149011612` (`jw_hvb`), `161134000` (`jw_lvb`) | 9-digit mantissa |
| `i_cal_k_exp` | `int16_t` | -8 | `-8` (`jw_hvb`), `-4` (`jw_lvb`) | decimal exponent |
| `i_cal_b` | `int32_t` | 0 | `0` (`jw_hvb`), per-ch DTS `calib-current-b` (`jw_lvb`) | `10^CONFIG_VC_CURRENT_UNIT_EXP A/LSB` |

Factory calibration adjusts `k` and `b` to match the sense network and ADC
scaling. The physical unit of `measured_current` (and therefore
`current_limit_threshold` and `i_cal_b`) is **`10^CONFIG_VC_CURRENT_UNIT_EXP`
amperes per LSB** (`1 pA/LSB` on `jw_hvb`, `1 µA/LSB` on `jw_lvb`). Board
`Kconfig.defconfig` and DTS provide schematic-nominal defaults so uncalibrated
boards report plausible ballpark telemetry, superseded once per-unit factory
calibration is committed to `vc/chN/cal`.

---

## Current Protection

The trip condition itself has no hysteresis: the firmware compares
`measured_current` directly against `current_limit_threshold`.

```
if (measured_current > current_limit_threshold) { /* fault fires */ }
```

`current_safe_band_pct` is not part of the trip condition — it only gates
*clearing* an already-active current fault, so the channel can't be
re-enabled while still hovering right at the limit:

```
safe_to_clear = measured_current <= current_limit_threshold × (100 − current_safe_band_pct) / 100
```

Protection is re-evaluated only on fresh current samples
(`vc_channel_consume_current()`), never synchronously on a config write —
so writing mode/action/threshold as separate register writes always lands
as a complete, consistent set before the next evaluation.

| Parameter | Kconfig | Default | Unit | Notes |
|-----------|---------|---------|------|-------|
| `current_limit_threshold` | `CONFIG_VC_DEFAULT_CURRENT_LIMIT` | `1000000` (`jw_hvb`), `6000000` (`jw_lvb`) | `10^CONFIG_VC_CURRENT_UNIT_EXP A/LSB` | `1.000 µA` on `jw_hvb`; `6.000 A` on `jw_lvb` |
| `current_safe_band_pct` | `CONFIG_VC_DEFAULT_CURRENT_SAFE_BAND_PCT` | 10 | % | Hysteresis band below limit, for re-clearing only |
| `current_protection_mode` | — | `DISABLED` | enum | Set to `FLAG_ONLY` or `APPLY_OUTPUT_ACTION` to activate |
| `current_protection_output_action` | — | `DISABLE_IMMEDIATE` | enum | Action taken when protection fires |

**Default behavior:** `current_protection_mode` defaults to `DISABLED`. Set
`current_protection_mode` to `FLAG_ONLY` or `APPLY_OUTPUT_ACTION` via Modbus or
shell to activate protection at `current_limit_threshold` (`1.000 µA` default on
`jw_hvb`, `6.000 A` default on `jw_lvb`).

---

## Automatic Recovery

`recovery_policy_mode` only has an effect in **Automatic operating mode** — in
Normal mode every fault always latches and requires an explicit manual clear,
regardless of this setting. This matches the "explicit user action always
wins" behavior of manual host commands.

| Policy | Behavior |
|---|---|
| `MANUAL_LATCH` (default) | Fault always latches; manual clear required. |
| `NEVER_RETRY` | Same as `MANUAL_LATCH` in this implementation. |
| `AUTO_RETRY` | After `auto_retry_delay` seconds and once `measured_current` is back within the current safe band, clears the fault and re-enables (ramping back to `configured_target_voltage` on DAC channels). |
| `AUTO_DERATE_RETRY` | Same as `AUTO_RETRY` (`RAW_OUTPUT_DRIVE + VOLTAGE_MEASUREMENT` channels only), but each retry targets `configured_target_voltage - (attempt_number × auto_derate_step)`. If that would reach zero or below, the channel exhausts immediately instead of retrying at an invalid target. |

Only `VC_FAULT_CURRENT` is auto-recoverable — hardware, interlock, measurement,
and stale-data faults always require a manual clear, because this codebase
only has a "safe now?" check (the current safe-band) for current faults.

Retry attempts are counted in a fixed-size sliding window (`CONFIG_VC_MAX_RETRY_HISTORY`,
default `8` — writes to `auto_retry_max_count` above this ceiling are rejected
with `REG_INVALID_VALUE`): attempts older than `auto_retry_window` seconds age
out and don't count against `auto_retry_max_count`. Exceeding the max count
(or, for derate retry, derating to zero or below) latches the channel with
`VC_FAULT_RETRY_EXHAUST` in addition to the original fault cause — that
combination means "auto-retry gave up," not "still faulted, waiting for a retry."

**Mode-transition fault gate:** Switching from `Normal → Automatic` is
**rejected with `VC_ERR_UNSAFE_STATE`** if any channel on the board currently
has a non-zero `active_fault_cause` (`vc_controller_set_operating_mode()`),
ensuring a fault latched in Normal mode can never silently become eligible for
Automatic recovery. Conversely, `Automatic → Normal` is always permitted
regardless of fault state so operators can always retreat to supervised mode.

---

## Ramp Control

The ramp controller steps `operational_target_voltage` toward
`configured_target_voltage` on DAC channels (`CH_CAP_RAW_OUTPUT_DRIVE`).

| Parameter | Kconfig | Default | Unit | Notes |
|-----------|---------|---------|------|-------|
| `ramp_up_step` | `CONFIG_VC_DEFAULT_RAMP_STEP` | 15000 | `10^VOLTAGE_UNIT_EXP V` | `15.000 V` per interval |
| `ramp_up_interval` | — (hardcoded) | 1 | seconds | Whole seconds (`1 s/LSB`) |
| `ramp_down_step` | `CONFIG_VC_DEFAULT_RAMP_STEP` | 15000 | `10^VOLTAGE_UNIT_EXP V` | `15.000 V` per interval |
| `ramp_down_interval` | — (hardcoded) | 1 | seconds | Whole seconds (`1 s/LSB`) |

**Default behavior:** `ramp_up_step` and `ramp_down_step` default to **`15000`
(`15.000 V`)** per **`1 s`** interval (`15.0 V/s`), so ramping from `0 V` to the
`2000 V` HVB full-scale ceiling takes `~134 seconds`. Adjust `ramp_*_step` and
`ramp_*_interval` to tune slew rate — for example, `ramp_up_step = 20000` (`20.000 V`)
with `ramp_up_interval = 1` (`1 s`) ramps from `0` to `2000 V` in `100 seconds`,
while setting `step = 0` or `interval = 0` bypasses ramping and jumps directly
to target.

The policy tick interval is `CONFIG_VC_RUNTIME_TICK_INTERVAL_MS` (default
100 ms). Ramp intervals are in whole seconds regardless of tick rate.

---

## Target Voltage Validation

`CONFIG_VC_MAX_TARGET_VOLTAGE` (default `2000000`, `1 mV/LSB` = `2000.000 V`) is the
firmware's upper bound check on `configured_target_voltage` writes in normal
and automatic mode. A write exceeding this value is rejected with
`REG_INVALID_VALUE`. The lower bound is always 0 (no negative targets).

Calibration mode bypasses this check; the DAC code is bounded instead by
`CONFIG_VC_CAL_MAX_RAW_DAC`.

---

## Calibration Technician Reference

### Reading Current Values

```
vc cal <ch> config       # print all cal coefficients for channel <ch>
vc ch <ch> status        # print measured voltage and current
```

### Setting Coefficients

```
vc cal <ch> set out_cal_k <value>       # output gain mantissa
vc cal <ch> set out_cal_k_exp <value>   # output gain decimal exponent (-12..4)
vc cal <ch> set out_cal_b <value>       # output offset (DAC counts)
vc cal <ch> set v_cal_k <value>         # voltage measurement gain mantissa
vc cal <ch> set v_cal_k_exp <value>     # voltage measurement decimal exponent (-12..4)
vc cal <ch> set v_cal_b <value>         # voltage measurement offset
vc cal <ch> set i_cal_k <value>         # current measurement gain mantissa
vc cal <ch> set i_cal_k_exp <value>     # current measurement decimal exponent (-12..4)
vc cal <ch> set i_cal_b <value>         # current measurement offset
```

Leave `*_k_exp` at its axis default unless fitted `k` falls outside
`1..999,999,999` (`[-12..4]` exponent range).

Then commit and exit:

```
vc cal <ch> commit
vc cal exit
```

### Computing Coefficients

Given two calibration points (raw₁, ref₁) and (raw₂, ref₂) measured with a
reference instrument, the linear fit is:

```
k = (ref₂ − ref₁) × D / (raw₂ − raw₁)
b = ref₁ − (raw₁ × k) / D
```

where `D = 10^(-k_exp)`, using the channel's *current* `k_exp` (e.g. `-9` for
`jw_hvb` output & voltage, `-8` for `jw_hvb` current; `-7` / `-4` on `jw_lvb`).
`k` is stored as a 9-digit `uint32_t` (`1–999,999,999`), and `b` as a signed
`int32_t` (`±2,147,483,647`). For output calibration, ref is the raw DAC code
and raw is target voltage in `10^CONFIG_VC_VOLTAGE_UNIT_EXP V/LSB` (`1 mV`);
for measurement calibration, ref is in `10^CONFIG_VC_VOLTAGE_UNIT_EXP V/LSB`
(`1 mV`) or `10^CONFIG_VC_CURRENT_UNIT_EXP A/LSB` (`1 pA` on `jw_hvb`, `1 µA`
on `jw_lvb`), and raw is the signed 32-bit ADC code.

---

## Firmware Writer Notes

- All cal coefficients live in `struct vc_channel_cal_config`
  (`include/voltage_control/vc_types.h`).
- All operational parameters live in `struct vc_channel_config`.
- Default values are applied in `vc_channel_default_config()` and
  `default_cal_config()` in `lib/voltage_control/vc_channel.c`, followed by
  optional per-channel devicetree overrides via `api->get_dt_defaults()`.
- The `b`-offsets default to `0` unless a channel driver overrides them from
  devicetree (`jw_lvb` seeds `measured_current_calib_b` in `µA` from
  `calib-current-b` in `jw_lvb.dts`); only `k` mantissas and `k_exp` exponents
  have Kconfig options.
- `CONFIG_VC_CAL_MAX_RAW_DAC` is enforced in `vc_channel_cal_set_raw_dac()`
  and is not a runtime field — there is no register for it.
- In Protocol v4.0+, internal and wire voltage integers are both signed 32-bit
  counts scaled by `10^CONFIG_VC_VOLTAGE_UNIT_EXP V/LSB` (`1 mV/LSB` default),
  and current integers are signed 32-bit counts scaled by
  `10^CONFIG_VC_CURRENT_UNIT_EXP A/LSB` (`1 pA/LSB` on `jw_hvb`, `1 µA/LSB`
  on `jw_lvb`).
