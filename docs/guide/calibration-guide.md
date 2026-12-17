# Factory Calibration Guide — `psb-factory` (`psb_factory_tui`)

Quick-start reference for calibrating a Jianwei voltage-control board using
the Tier 1 **factory tool** (`psb-factory`, also invoked via its
`psb_factory_tui` compatibility symlink/copy), built on `Psb::Core` +
`Psb::Calibration` for production/technician use. Calibration mode is
deliberately excluded from `psb-desktop`, `psb-tui`, `psb-svc`, and
`psb-gateway` (see [ADR 010](../adr/010-four-tier-host-architecture-and-sdk.md)).

*(中文版本: [zh/calibration-guide.zh.md](zh/calibration-guide.zh.md))*

---

## 1. What calibration does

Each channel converts raw hardware codes to physical units through a linear
coefficient triple, `y = x × k × 10^exp + b`, on three independent axes:

| Axis | Coefficient fields | Meaning |
|---|---|---|
| Output | `out_cal_k` / `out_cal_k_exp` / `out_cal_b` | `raw_dac = target × k × 10^exp + b` |
| Voltage measurement | `v_cal_k` / `v_cal_k_exp` / `v_cal_b` | `measured_v = raw_adc_v × k × 10^exp + b` |
| Current measurement | `i_cal_k` / `i_cal_k_exp` / `i_cal_b` | `measured_i = raw_adc_i × k × 10^exp + b` |

`k` is a `uint16_t` mantissa (1–65535); `exp` is an `int16_t` decimal exponent
in the range **-9 to 4**; `b` is an `int16_t` offset, unchanged from before.
Gain is `k × 10^exp` — this is a decimal floating-point representation, not a
fixed divisor, so the same field can express both a sub-unity attenuating
front-end (jw_hvb's measurement axes, gain ≈ 0.001–0.015) and a super-unity
amplifying one (a board with no divider ahead of the ADC, or a low-voltage-max
output stage needing more DAC-code resolution per volt than a 2000V board
does). See `docs/guide/parameter-reference.md` for the full derivation,
including why `exp` exists (a fixed single divisor per axis couldn't cover
both directions in a `uint16_t`).

Each axis's default `exp` reproduces the pre-v3.1 fixed-divisor formula
exactly: `-4` for output (was `/10000`), `-6` for both measurement axes (was
`/1000000`). If you're calibrating a board whose default `exp` values were
never touched, you can ignore `exp` entirely and follow this guide exactly as
you would have before — nothing about the two-point-fit workflow in §5-§6
changes unless a channel's gain falls outside what the legacy divisor could
reach.

**Factory (pre-calibration) defaults** — the board ships with these; your job
is to replace them with real per-unit numbers:

| Field | Generic Kconfig default | `jw_hvb` default | `jw_lvb` default | Note |
|---|---|---|---|---|
| `out_cal_k` / `out_cal_k_exp` / `out_cal_b` | `32768 / -4 / 0` | `32768 / -4 / 0` | *(unused — no DAC)* | Nominal ~1:1 DAC gain, uncalibrated |
| `v_cal_k` / `v_cal_k_exp` / `v_cal_b` | `1 / -6 / 0` | `2387 / -6 / 0` | `45177 / -6 / 0` | Schematic-nominal divider gain until calibrated |
| `i_cal_k` / `i_cal_k_exp` / `i_cal_b` | `1 / -6 / 0` | `14901 / -6 / 0` | `16113 / -3 / per-ch DTS` | `jw_lvb` uses `1 mA/LSB` (`Current Unit Exp = -3`) and per-channel `calib-current-b` in `jw_lvb.dts` — see §7 |

---

## 2. What you need

- Board powered and connected via USB-serial Modbus RTU adapter (e.g.
  `/dev/ttyUSB0`, 115200 8N1, slave id 1 — all defaults).
- `psb_factory_tui` built and available (see §3).
- A calibrated external reference: a DMM for the voltage axis, a reference
  current source or precision load for the current axis. The board's own
  ADC readings are what you're calibrating — don't use them as ground truth.
- Calibrate one channel at a time; the firmware only allows one channel's
  calibration output active at once.

---

## 3. Build and launch

```bash
cmake --preset linux-desktop -S host       # BUILD_FACTORY is ON by default
cmake --build host/build/linux-desktop --target psb-factory -j
host/bin/psb-factory -p /dev/ttyUSB0       # or compatibility alias: host/bin/psb_factory_tui -p /dev/ttyUSB0
```

```
Usage: psb_factory_tui -p <port> [-b <baud>] [-i <slaveId>]
  -p, --port   Serial port to connect to (required, e.g. /dev/ttyUSB0)
  -b, --baud   Baud rate (default 115200)
  -i, --id     Modbus slave id (default 1)
```

The connection is established once at startup. There's no `connect` command
inside the tool — if the port or wiring is wrong, fix it and relaunch. To
leave the session, type `exit` (or `quit`); there's no `disconnect` either,
since a dropped session can't reconnect from inside the REPL.

---

## 4. Command reference

Commands are used at the `factory>` prompt after launch.

### Root-level (works in any operating mode)

| Command | Effect |
|---|---|
| `info` | Protocol/firmware/variant/mode/uptime summary |
| `ch <n>` | Select the active channel (shared by all per-channel commands below) |
| `target <V>` | Set configured target voltage on the active channel (`CH_CAP_RAW_OUTPUT_DRIVE` DAC channels only) |
| `enable-cfg <0\|1>` | Set startup / Automatic-mode desired on/off state (`CFG_OUTPUT_ENABLED`) on the active channel (switchable fixed-voltage channels such as `jw_lvb` CH1–CH9 only) |
| `output on\|off\|immed\|zero` | Enable / graceful-disable / immediate-disable (`zero` maps to `ForceOutputZero`, which `PsbBoardSession` rejects in host context; use `off` or `immed`) |
| `fault clear\|clear-history` | Clear active fault block / clear fault history |
| `measure` | Read Vmeas, Imeas, target, status on the active channel |
| `sys status` | Mode + per-channel one-line overview |
| `sys mode normal\|auto` | Set operating mode |
| `sys save` / `sys load` | Save / load **system** configuration (`vc/sys` only) to/from NVS — **never** writes `vc/chN/cfg` or `vc/chN/cal` (see §9) |
| `sys factory-reset` | **WARNING:** Erases ALL NVS keys (`erase_all()`), **wiping every channel's `vc/chN/cal` calibration coefficients** and resetting system config to defaults |
| `sys reset` | Software reset the board, then disconnect |

### Calibration submenu (`cal ...`, requires unlock)

| Command | Effect |
|---|---|
| `cal unlock` | Two-step unlock + enter Calibration Mode (atomic) |
| `cal ch <n>` | Select active channel (same selector as root `ch`) |
| `cal enable` / `cal disable` | Enable calibration output / disable + zero DAC |
| `cal dac <code>` | Write raw DAC code (0–65535, or lower if fixture-limited) |
| `cal sample` | Trigger a fresh sample, print `dac` / `adc_v` / `adc_i` |
| `cal read` | Print the last snapshot without triggering a new sample |
| `cal coeff out\|meas-v\|meas-i <k> <b>` | Write a coefficient pair, leaving `exp` untouched |
| `cal coeff out\|meas-v\|meas-i <k> <b> <exp>` | Write `k`, `b`, and the decimal exponent together |
| `cal coeff show` | Print current coefficients for the active channel |
| `cal commit` | Persist the active channel's coefficients to NVS |
| `cal status` | Mode + per-channel output/dac/adc overview |
| `cal safe` | Disable calibration output and zero DAC on **all** channels |
| `cal watch adc\|measure\|status\|all [interval]` | Live-updating monitor; any key stops it |
| `cal exit-cal` | Exit Calibration Mode, restore the previous operating mode |

---

## 5. Calibration session walkthrough

![Calibration session](assets/calibration-session-en.png)

1. **Unlock**: `cal unlock` — two-step unlock and entry happen as one atomic
   command; the tool prints a short in-session command summary on success.
2. **Per channel**, repeat:
   - `cal ch <n>` to select it, then `cal enable` to energize the output.
   - For at least two DAC codes (more points give a better fit): `cal dac
     <code>`, then `cal sample` to trigger and print the raw readings. Record
     the external reference meter's reading alongside each sample.
   - Compute `k` (and `exp`, if the fitted gain doesn't fit under the
     channel's current `exp`) and `b` per axis offline (spreadsheet, script —
     see §6).
   - Write them back: `cal coeff out <k> <b>`, `cal coeff meas-v <k> <b>`,
     `cal coeff meas-i <k> <b>` (leaves `exp` at its current value), or
     `cal coeff out <k> <b> <exp>` etc. if `exp` also needs to change.
     Confirm with `cal coeff show`.
   - `cal disable` (required before commit — commit is rejected while output
     is enabled or the DAC code is non-zero), then `cal commit`.
3. **Exit**: `cal exit-cal` returns to the operating mode that was active
   before you entered calibration.

### Standard Reference Instrument: Hantek `HDM3065-2000V-50A`

The lab's fixed HV calibration instrument for `jw_hvb` is the **Hantek `HDM3065-2000V-50A`** (6½-digit bench DMM; local LAN IP recorded in gitignored `tests/bench.local.md`):

- **DCV (`2000 V` terminal):** Dedicated `2000 V` HI jack with **`25.12 MΩ` measured input impedance** (`-1.57%` droop across `jw_hvb`'s `400 kΩ` `R12–R15`). Use **`2000 V`-rated leads** only; never float `LO > 500 Vpk` above earth. Low ranges (`≤ 10 V`) support **`> 10 GΩ`** Auto Hi-Z.
- **Resistance & DCI limits:** Max `Ω` range is `100 MΩ` (cannot measure `1 GΩ`/`2 GΩ` RI80 loads; can measure `1 MΩ` to `~0.015%`). On the `2000V-50A` variant, DCI is locked to **`50 A`** (`SENS:CURR:DC:RANG? MIN/MAX = +50`), so `µA`/`nA` calibration uses the board's `0.1%` `R26` shunt (`i_cal_k = 14901 × 10⁻⁶`).
- **LAN SCPI usage (port `5025`):** Pass `--dmm scpi://<dmm-ip>:5025` to `jw_hvb_cal.py`. Key SCPI sequence: `*CLS` → `CONF:VOLT:DC 2000` → `VOLT:DC:NPLC 10` (~425 ms/sample) → verify `+2.000000E+03` via **`SENS:VOLT:DC:RANG?`** *(firmware quirk: `CONF?` reports `+1.000000E+03` even in `2000 V` range)* → `READ?` / `SYST:ERR?`.

### `jw_hvb` HV DMM Wiring Caveat (`LO → GND1`, NOT `TP6`)

**Automated tool (recommended for `jw_hvb`):** `tools/factory/07_instrumental_cal/jw_hvb_cal.py`
automates the 2-step voltage procedure below (`HDM3065-2000V-50A` SCPI or manual
DMM), unloaded `i_cal_b` derivation, optional Normal-mode current linearity
verification (`--verify-current` / `--verify-current-only`), and JSON +
Markdown + SVG calibration certificate generation — see
`tools/factory/07_instrumental_cal/README.md`.

On `jw_hvb` (`HV1_HV_MOD` / `HV2_HV_MOD`, see `ref/jw_hvb/schematic_1v1_rev_b.pdf`), the HV return terminal `TP6 (Vout-)` is **not** at `GND1` — it sits behind the `200 kΩ` current-sense shunt `R26`, clamped by the `3.3 V` TVS diode `D1` (`UDD32C03L01`):

```text
  DW-P202 (M1)        R12–R15 (400 kΩ)         TP4 (Vout+)  ◄── DMM HI
  [ HV Out ] ─────────/\/\/\/\/\─────────┬───────●
                                         │
                                  R16+R17+R20
                                  (400 MΩ HV divider → Board Voltage ADC)
                                         │
  [ Pin 2: HGND ] ───────────────────────┴───────● GND1     ◄── DMM LO (CORRECT)
                                         │
                                    ┌────┴────┐
                              R26 (200 kΩ)   D1 (3.3 V TVS)
                                    └────┬────┘
                                         ● TP6 (Vout-)      ◄── DO NOT CONNECT LO HERE
```

- **Connect `DMM HI → TP4 (Vout+)` and `DMM LO → GND1`** (`M1` pin 2 `HGND`, or the `GND1` pad of `R23`/`R29` on the active channel's isolated side).
- **Never connect `DMM LO` to `TP6 (Vout-)`:** an HV DMM (`10–25 MΩ` input impedance; `HDM3065-2000V` measures **`25.12 MΩ`** on its dedicated `2000 V` jack) draws `8–180 µA` across `200–1800 V`, which drives `R26 (200 kΩ)` to `1.6–36 V` and clamps `D1` at **`~3.3–5.5 V` above `GND1`**. Because the board's `400 MΩ` divider is referenced to `GND1`, connecting `LO → TP6` makes the DMM read `3.3–5.5 V` too low (nonlinearly) at every point and saturates the current-sense ADC.
- **Galvanic isolation:** `CH0` (`HV1`) and `CH1` (`HV2`) are galvanically isolated from each other and from MCU digital `GND`. Always connect `DMM LO` to the **`GND1` of the channel currently being calibrated** — never digital `GND` and never the other channel's `GND1`.
- **Two-step voltage calibration (`10–25 MΩ` droop):** `R12–R15 (400 kΩ)` causes `-1.57%` (`-31 V` @ `2000 V` for `25.12 MΩ`) to `-3.85%` (`-77 V` @ `2000 V` for `10 MΩ`) droop at `TP4` while the DMM is attached.
  1. **Step A (`meas-v`):** With DMM connected (`HI → TP4`, `LO → GND1`), both DMM and board divider tap `TP4` directly (droop cancels 100%) → fit and commit `v_cal_*`.
  2. **Step B (`out`):** **Disconnect the DMM** (and any `1 GΩ`/`2 GΩ` test load) so `TP4` is unloaded (`400 MΩ` divider only) → sweep DAC codes and fit `out_cal_*` against the newly DMM-calibrated `meas-v`, and derive unloaded `i_cal_b`.

### `jw_hvb` Current Calibration (`i_cal_k` vs. `i_cal_b` & Load Resistor Selection)

`jw_hvb`'s current-sense front-end (`R26 = 200 kΩ 0.1%` → unity `AD8220` → `ADS1232` with `ADR4550BRZ 0.02%` reference, `0.1 nA/LSB`, `int16_t` max `3.27 µA`) is already **`~0.15–0.2%` accurate by design** at factory default `i_cal_k = 14901 × 10⁻⁶`. Any `i_cal_k` calibration method must beat `~0.1%` to improve on the factory gain:

| Method | Accuracy | Hardware Needed | Notes |
| --- | --- | --- | --- |
| **1. Keep factory `i_cal_k = 14901 × 10⁻⁶` + unloaded `i_cal_b` *(Recommended default)*** | `~0.15–0.2%` gain; `< 1 nA` offset | Unloaded channel + RI80 `2 W` `1 GΩ`/`2 GΩ` `±5%` (`1GJ`/`2GJ`) for verify-only | RI80 `2 W` glass-glaze resistors are HV-safe (`5–10 kV`, `2–4 mW` @ `2000 V`) and ideal for `0.1–1.8 µA` linearity verification, but **`±5%` must never overwrite `i_cal_k`**. Disconnect load before calibrating unloaded `i_cal_b`. |
| **2. Low-voltage `1 MΩ` injection into `TP6`–`GND1` *(Best `< 0.1%` `i_cal_k` method with 6½-digit DMM)*** | `~0.02–0.05%` | Low-TCR `1 MΩ` thin-film/foil resistor (`$1–$15`, no HV rating needed) + `0.5–3.6 V` bench PSU + 6½-digit DMM (`1 MΩ` Ω-range & `> 10 GΩ` Hi-Z `1 V` DCV) | **HV OFF (`dac = 0`)**: `PSU(+) → R_ref (1 MΩ) → TP6 → R26 (200 kΩ) → GND1 ← PSU(-)`. Measure `R_ref` directly on DMM (`~0.015%`), sweep `V_PSU = 0.5–3.6 V` (`0.42–3.00 µA`, `V_TP6 < 0.6 V` well below `D1`), compute `I_true = (V_PSU − V_TP6) / R_ref`. |
| **3. Precision HV `1 GΩ` resistor (HV ON)** | `0.1%–1%` (nominal) | Caddock `MG`/`TG`, Ohmite `Super-MOX` (`MOX920`/`930`), or Vishay `HPS`/`FHV` (`$15–$60+`; `0.1%` factory-order) | Cannot be verified on a `100 MΩ`-max DMM; humidity, flux leakage, and VCR easily add `0.1–0.5%` drift at `1 GΩ`. |
| **4. Picoammeter / SMU** | `0.05%–0.2%` | Keithley `6485`/`6514` (low-side in series with RI80 `1 GΩ` at `TP6`) or `6220`/`2450` SMU into `TP6`–`GND1` | Gold standard if already in the lab (`$2k–$8k`); resistor tolerance drops out completely. |

---

## 6. Worked example: computing k, exp, and b

All three axes use the same two-point linear fit. Given two `(x, y)` pairs,
where `x` is what the tool reports and `y` is your reference measurement,
converted to the register's raw units, and letting `D = 10^(-exp)` (the
channel's *current* `exp` — normally its factory default, `-4` for output and
`-6` for both measurement axes, unless you've deliberately changed it):

```
k = D × (y2 − y1) / (x2 − x1)
b = y1 − x1 × k / D
```

This is exactly the pre-v3.1 formula, with `D` now derived from `exp` instead
of hardcoded — if you're using each axis's default `exp`, the arithmetic and
the resulting `k`/`b` values are identical to before.

**If the fitted `k` doesn't land in `1..65535`** (out of `uint16_t` range),
`exp` needs to change: pick a new `exp` so `k` lands roughly in `10000..65535`
(a few significant digits of precision), i.e. `exp_new ≈ exp_old +
floor(log10(k_old / 60000))`, then recompute `k = D_new × (y2 − y1) / (x2 −
x1)` with `D_new = 10^(-exp_new)`. This is the case that motivated `exp`
existing at all — a board whose gain the legacy fixed divisor couldn't reach
(e.g. a super-unity measurement front-end, or an output stage needing much
more DAC-code resolution per volt than a 2000V board does).

Round `k`, `exp`, and `b` to integers before writing them back (`k` is
`uint16_t`, `exp` is `int16_t` in range -9..4, `b` is `int16_t`).

**Output axis worked example** (`x` = commanded DAC code, `y` = DMM-measured
output voltage, converted to raw target units at 0.1 V/LSB):

| Point | DAC code (x) | DMM reading | y (raw, ×0.1 V) |
|---|---|---|---|
| 1 | 32768 | 995.0 V | 9950 |
| 2 | 49152 | 1490.0 V | 14900 |

```
k = 10000 × (49152 − 32768) / (14900 − 9950) = 10000 × 16384 / 4950 ≈ 33108
b = 32768 − 9950 × 33108 / 10000 ≈ −174
```

`k` fits comfortably in `uint16_t` at the output axis's default `exp = -4`
(`D = 10000`), so there's nothing to adjust — write it with the 3-arg form:

→ `cal coeff out 33108 -174`

**Voltage-measurement axis worked example** (`x` = `adc_v` from `cal sample`,
`y` = the same DMM readings as above, in raw units):

| Point | adc_v (x) | y (raw, ×0.1 V) |
|---|---|---|
| 1 | 4,140,000 | 9950 |
| 2 | 6,205,000 | 14900 |

```
k = 1000000 × (14900 − 9950) / (6205000 − 4140000) ≈ 2397
b = 9950 − 4140000 × 2397 / 1000000 ≈ 26
```

Fits at the measurement axes' default `exp = -6` (`D = 1000000`) — 3-arg form:

→ `cal coeff meas-v 2397 26`

If this channel instead had a super-unity front-end (no attenuating divider)
and the fit came out to, say, `k ≈ 2,397,000` (out of range at `exp = -6`),
you'd raise `exp` to `-3` and recompute with `D = 1000` instead, landing `k`
back in range — then write both together: `cal coeff meas-v <k> <b> -3`.

**Current-measurement axis worked example** (`x` = `adc_i` from `cal sample`,
`y` = reference current source reading, in raw units at 0.1 nA/LSB — this
example is jw_hvb-specific; check the board's `Current Unit Exp` register
(`modbus-reference.md` §6, offset 15) before assuming 0.1 nA/LSB on any other
variant. jw_lvb, for instance, uses 1 mA/LSB, so `y` there is in milliamps,
not nanoamps, and the reference readings/units in this worked example would
need to be redone in milliamps to match):

| Point | adc_i (x) | Reference | y (raw, ×0.1 nA) |
|---|---|---|---|
| 1 | 335,000 | 500.0 nA | 5000 |
| 2 | 1,342,000 | 2000.0 nA | 20000 |

```
k = 1000000 × (20000 − 5000) / (1342000 − 335000) ≈ 14896
b = 5000 − 335000 × 14896 / 1000000 ≈ 10
```

Fits at the default `exp = -6` — 3-arg form:

→ `cal coeff meas-i 14896 10`

**The numbers above are illustrative** — substitute your fixture's actual
`cal sample` output and reference-meter readings. Note how close the fitted
`k` values land to the jw_hvb board's factory defaults (2387, 14901) —
that's expected; a healthy board needs only a small correction, not a wildly
different gain. A board with a different front-end topology (no attenuating
divider ahead of the ADC) would fit a `k` far outside that range and need a
different `exp`, per the note above.

---

## 7. jw_lvb quick calibration (current zero-offset only, no sweep)

jw_lvb has no DAC (`CH_CAP_RAW_OUTPUT_DRIVE`) — its 10 channels are fixed-voltage,
switchable on/off only. There's no output axis to calibrate, and the voltage
axis is a fixed resistor divider whose factory-nominal gain
(`docs/guide/parameter-reference.md` / `ref/jw_lvb/board-design.md`) is
normally accurate enough to leave alone. The one axis worth calibrating
per-unit is **current**, because the ACS712 Hall sensor's zero-current
quiescent output (`Vout(Q)`) has real chip-to-chip and board-to-board
tolerance — well beyond what a single factory-nominal offset can capture —
while its sensitivity (gain) is comparatively tight and rarely needs
correction. This is why the procedure is a **single zero-offset measurement
per channel**, not a two-point sweep: no reference ammeter, precision load,
or DAC codes needed at all.

**Automated tool (recommended):** `tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py`
— see `tools/factory/06_self_cal/jw_lvb/README.md`. jw_lvb-only; jw_hvb needs external
reference instruments and a DAC sweep, so it isn't automatable the same
way. Run with `--dry-run` first.

```bash
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port /dev/ttyUSB0 --dry-run
python3 tools/factory/06_self_cal/jw_lvb/jw_lvb_calibrate.py --port /dev/ttyUSB0
```

**Why the channel must be ON (relay closed), not forced off:** an earlier
version of this procedure took the zero-current reference from Calibration
Mode's forced-off state (entering Calibration Mode disables every
channel's output — existing, intentional firmware behavior, see §10 — and
jw_lvb has no way to re-energize a channel while inside Calibration Mode,
since that path is gated on `CH_CAP_RAW_OUTPUT_DRIVE`). That turned out to
be wrong: measured on real hardware, the ACS712's true zero-current bias
differs between the relay open and relay closed states — self-heating and
EMI from the live 12V rail shift it. **The zero-offset must be measured
with the channel truly on and unloaded**, matching real operating
condition, not with the relay open.

Since Calibration Mode can't energize a jw_lvb channel, this means the
*measurement* has to happen outside Calibration Mode entirely, using the
already-calibrated `Measured Current` register (not raw ADC counts) while
the channel is genuinely on:

1. Confirm the channel is enabled (`ch <n>` → `measure` → check `Status`)
   and has **no external load connected**.
2. Take several `measure` readings a second or so apart and average
   `Imeas` (a single sample is noisy — the automated tool averages 12 by
   default). Read the channel's current `b` (`cal coeff show`, after
   unlocking) — call it `b_old`.
3. Compute the new offset directly — no `k`/`k_exp`/raw ADC needed, since
   this is just shifting the same gain's operating point to read zero:
   ```
   b_new = b_old − Imeas_avg
   ```
4. Only now enter Calibration Mode to persist it: `cal unlock` → `cal ch
   <n>` → `cal coeff meas-i <k> <b_new>` (same `k`, 3-arg form) → `cal
   commit`. Repeat for every channel, then `cal exit-cal` — this restores
   the board's prior operating mode and, with it, every channel that's
   configured to want output, not just the one(s) you calibrated. Worth a
   `sys status` check afterward regardless, since Calibration Mode forces
   every channel off for the duration of this step.

**Real-load hazard:** a channel with a genuine external load connected
will show a stable, low-noise nonzero `Imeas` — computing `b_new` from
that reading bakes in a permanent under-reporting bias equal to the load
current, not a real zero-offset correction. The automated tool detects
this pattern (large mean, low noise relative to the mean) and refuses to
calibrate that channel by default. Doing this by hand, double-check every
channel is truly unloaded before averaging its reading.

Verify with `ch <n>` → `output on` → `measure`: `Imeas` should read close
to zero with no load connected. Compare against a real load if you have
one — it won't be exact (that's the gain axis, not what this procedure
calibrates), but should track reasonably.

**Optional gain check.** If a verification load shows a consistent
*scale* error (not just offset) — e.g. every reading is high by roughly
the same percentage across different load currents — the gain (`k`) may
need correcting too. With the channel on and a known reference current
flowing, read the already-calibrated `Imeas` register, back-solve the raw
ADC count algebraically using the *currently active* `k`/`b`/`k_exp`
(`x = (Imeas − b_old) / (k_old × 10^k_exp)`), then fit `k_new` from that
recovered `x` and your reference reading the same way as the worked
example in §6. This is expected to be needed rarely, if ever.

**On the factory-default `calib-current-b` values** (`jw_lvb.dts`,
per-channel `calib-current-b` property): these come from live zero-load
measurements on one reference board (see `ref/jw_lvb/board-design.md`),
so they're a reasonable factory default — much better than a pure
schematic-nominal guess — but they are **not** a substitute for running
this procedure on each new unit. Per-part ACS712 offset variance is real
and, at this board's 16.113 mA/LSB gain, even a few millivolts of
difference between boards is tens of mA of avoidable, uncorrected bias.
Since this procedure needs no reference equipment, there's no real cost
to running it on every board before it ships.

---

## 8. Post-calibration verification

After committing and exiting calibration mode, verify the result using the
root-level commands (no unlock needed):

![Post-calibration verification](assets/calibration-verify-en.png)

```
factory> ch 0
factory> target 500.0
factory> output on
factory> measure
CH0:
  Vmeas:  499.8 V  (raw=4998)
  Imeas:  0.012 uA  (raw=120)
  Target: 500.0 V
  Status: 0x0003 [ON]
factory> output off
```

Compare `Vmeas`/`Imeas` against your reference meter at a few points across
the operating range — not just the two points used for the fit — to confirm
the correction holds across the full span, not only at the calibration
points.

---

## 9. Persistence

`psb_factory_tui` exposes `cal commit` and `sys save|load|factory-reset`. Note
that per-channel `CH_PARAM_ACTION` (`Save`/`Load`/`Factory Reset` at channel
holding offset 2) is a protocol/TUI/CLI action (`psb_demo_tui` `CHn` panel or
`psb_demo_cli`), **not** a `psb_factory_tui` REPL command (`ch <n>` in
`psb_factory_tui` only selects the active channel):

| Action / Command | Where Exposed | Scope | Effect |
|---|---|---|---|
| `cal commit` | `psb_factory_tui` | `vc/chN/cal` (active channel) | **Sole NVS write path for `vc/chN/cal`** — persists that channel's calibration coefficients to NVS |
| `sys save` (`SYS_PARAM_ACTION = SAVE`) | `psb_factory_tui`, Modbus/TUI | `vc/sys` only | Saves system config (`vc/sys`) only — **never** writes `vc/chN/cfg` or `vc/chN/cal` |
| `sys load` (`SYS_PARAM_ACTION = LOAD`) | `psb_factory_tui`, Modbus/TUI | `vc/sys` (+ `mb/cfg`) | Reloads saved system config from NVS |
| Channel `Save` (`CH_PARAM_ACTION = SAVE`) | Modbus / `psb_demo_tui` / `psb_demo_cli` | `vc/chN/cfg` (one channel) | Saves that channel's operational config only — **never** writes `vc/chN/cal` |
| Channel `Load` (`CH_PARAM_ACTION = LOAD`) | Modbus / `psb_demo_tui` / `psb_demo_cli` | `vc/chN/cfg` + `vc/chN/cal` | Reloads that channel's saved op-config and saved `vc/chN/cal` from NVS |
| Channel `Factory Reset` (`CH_PARAM_ACTION = FACTORY_RESET`) | Modbus / `psb_demo_tui` / `psb_demo_cli` | One channel's RAM op-config | Resets RAM op-config to defaults and reloads saved `vc/chN/cal`; **preserves `vc/chN/cal` in NVS** |
| `sys factory-reset` (`SYS_PARAM_ACTION = FACTORY_RESET`) | `psb_factory_tui`, Modbus/TUI | **Entire NVS (`storage->erase_all()`)** | **WARNING: Wipes ALL NVS keys — including every channel's `vc/chN/cal` calibration coefficients — and reverts system config to defaults!** |

- **`cal commit` is the ONLY command that saves calibration coefficients to NVS.** `Param Action = Save` (whether system-level or channel-level) never persists `vc/chN/cal`.
- **Trial-coefficient session behavior:** If you edit `k`/`b`/`k_exp` in Calibration Mode and exit Calibration Mode *without* running `cal commit`, those edited coefficients remain active in RAM for the current power cycle (allowing live Normal-mode verification before committing), but will revert to the last `cal commit`ted NVS values on channel `Load` or reboot.

---

## 10. Safety rules (enforced by firmware, not by the tool)

- Calibration Mode requires the two-step unlock (`cal unlock` does both
  steps for you).
- **Fault gating & fault history on Calibration entry:** Entering Calibration
  Mode is **rejected** if any channel has an active hardware or interlock
  fault (`VC_FAULT_HARDWARE` / `VC_FAULT_INTERLOCK`). Soft overcurrent latches
  are cleared as channels are forced to safe 0 output on entry, while
  `fault_history_cause` is preserved across Calibration entry and exit.
- Only one channel may have calibration output enabled at a time — `cal
  enable` on a second channel fails while another is still active.
- A non-zero DAC code requires calibration output already enabled.
- `cal commit` is rejected while output is enabled or the DAC code is
  non-zero — always `cal disable` first.
- Hardware/interlock faults block any non-zero calibration output,
  regardless of mode.
- An inactivity watchdog (default 300 s, `CONFIG_VC_CAL_WATCHDOG_TIMEOUT_S`)
  auto-exits Calibration Mode if no **calibration write** is received — only
  mutating calibration commands (`cal enable`/`cal disable`, `cal dac`, `cal
  sample`, `cal coeff <type> ...`, `cal commit`) reset the firmware timer.
  Read-only inspection commands (`cal watch`, `cal read`, `cal status`, `cal
  coeff show`) issue only FC03/FC04 reads and **do not** reset the watchdog, so
  leaving `cal watch` running unattended for >300 s will auto-exit Calibration
  Mode.
- Calibration Mode is volatile and never persists across a reboot; you
  always start Normal or Automatic mode on power-up.

---

## 11. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `Error: not connected` | The tool failed its startup connection. Check `-p`/`-b`/`-i` and relaunch — there's no in-session reconnect. |
| `Error: no active channel (use 'cal ch <n>')` | Run `ch <n>` (or `cal ch <n>`) before any per-channel command. |
| `cal enable` fails | Another channel still has calibration output active — `cal disable` it, or run `cal safe` to clear all channels. |
| `cal commit` fails | Output still enabled or DAC code non-zero — run `cal disable` first. |
| Calibration Mode exited on its own | Inactivity watchdog fired (default 300 s with no calibration writes — note `cal watch`/`cal read`/`cal status` are read-only and don't reset it) — run `cal unlock` again. |
| `cal dac <code>` rejected above some value | The build's `CONFIG_VC_CAL_MAX_RAW_DAC` ceiling (project/fixture safety limit) — check with your firmware build config, not adjustable at runtime. |

---

## Quick reference

```
host/bin/psb_factory_tui -p /dev/ttyUSB0

cal unlock
  cal ch <n>
  cal enable
    cal dac <code>
    cal sample                       # repeat for >= 2 points
  cal coeff out     <k> <b>
  cal coeff meas-v   <k> <b>
  cal coeff meas-i   <k> <b>
  cal coeff show
  cal disable
  cal commit
cal exit-cal

ch <n>
target <V>
output on
measure
output off
```
