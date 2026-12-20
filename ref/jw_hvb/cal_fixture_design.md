# `jw_hvb` Dedicated Production Calibration Fixture Specification (`JW_HVB_CAL_FIXTURE`)

**Status:** Draft Hardware Specification (for fixture PCB revision replacing `H_DEBUG_1V1` in batch production)  
**Date:** 2026-12-17  
**Companion Software:** `psb-calib` (Tier 1 FTXUI production calibration wizard) & `tools/factory/07_instrumental_cal/jw_hvb_cal.py`

---

## 1. Purpose & Design Motivation

During `jw_hvb` (`0–2000 V DC`, 2 galvanically isolated channels) instrumental calibration with the lab's fixed **Hantek `HDM3065-2000V-50A`** (`25.12 MΩ` input impedance on the `2000 V` DC jack):

1. **DMM `LO` MUST reference isolated `GND1`, NEVER `TP6 (Vout-)`:**
   - `TP6 (Vout-)` returns to `GND1` through the `200 kΩ` (`0.1%`) current-sense shunt `R26` in parallel with `3.3 V` TVS diode `D1` (`UDD32C03L01`).
   - Returning `8–72 µA` (`200–1800 V / 25.12 MΩ`) through `TP6` drives `R26` to `1.6–14.3 V`, turning on `D1` (`~3.3–5.5 V` nonlinear offset) and saturating the current ADC.
   - Because `jw_hvb`'s external HV output connector only exposes `Vout+ (TP4)` and `Vout- (TP6)`, **the dedicated calibration fixture must bring out each channel's isolated `GND1` via spring pogo-pins or dedicated test headers/leads** so factory operators never hold probes on live main-board SMD pads.
2. **Three Distinct Electrical States Required Per Channel:**
   - **State A — Step 1 (`meas-v`):** HDM3065 plugged into `CHn` (`HI → TP4`, `LO → GND1`), HV load resistor **OPEN (OFF)**.
   - **State B — Step 2 (Unloaded `out` + `i_cal_b`):** HDM3065 **UNPLUGGED** and HV load resistor **OPEN (OFF)** so `TP4` & `TP6` are completely unloaded (eliminating `-1.57%` / `-28.2 V` @ `1800 V` DMM droop across `R12–R15 = 400 kΩ` and zeroing load current for `i_cal_b`).
   - **State C — Closed-Loop Self-Test (Normal-mode Load Verify):** HDM3065 **UNPLUGGED**, HV load resistor **CLOSED (ON)** across `TP4`–`TP6` (`1 GΩ` on `CH0`, `2 GΩ` on `CH1`) to verify output voltage and current linearity (`0.1–1.8 µA`).

---

## 2. Electrical Schematic (Per Channel `n ∈ {0, 1}`)

```text
  From jw_hvb Channel n (Galvanically Isolated Domain n)
  ──────────────────────────────────────────────────────────────────────
  TP4_n (Vout+) ●──────────────┬──────────────────────────► [ J_HIn ]  4mm Shrouded 2kV+ Banana Jack (Red)
                               │
                          [ SW_LOADn ]  HV Jumper Plug / ≥3 kV Toggle Switch
                               │
                          [ R_LOADn ]   RI80 2W HV Glass-Glaze Resistor (≥5 kV rated)
                               │        (CH0: 1 GΩ ±5% "2W 1GJ"; CH1: 2 GΩ ±5% "2W 2GJ")
                               │
  TP6_n (Vout-) ●──────────────┘

  GND1_n (HGND) ●───(Pogo-pin / flying lead to M1 pin 2 HGND or R23/R29 GND1)──► [ J_GNDn ] 4mm Shrouded Banana Jack (Black)
```

> **CRITICAL ISOLATION RULE:** `CH0` (`HV1`), `CH1` (`HV2`), and MCU digital `GND` are **three separate galvanic domains**. **NEVER** tie `GND1_0`, `GND1_1`, `TP6_0`, `TP6_1`, or digital `GND` together on the fixture PCB! Maintain **≥ 8–10 mm creepage** (with milled air slots) between `CH0` and `CH1` and around all `TP4_n` / `SW_LOADn` high-voltage nodes.

---

## 3. Standardized Front-Panel Components & Silkscreen Labels

`psb-calib` guides operators by exact silkscreen designators. Use the standard silkscreen names below on the fixture top overlay (if customized, override in `cal_station.toml`):

| Silkscreen Label | Bilingual Legend on PCB | Component Requirement | Function |
| --- | --- | --- | --- |
| **`J_HI0`** | `CH0 高压+ (DMM 2000V HI)` | 4 mm shrouded safety banana jack, **Red**, rated `≥ 2000–3000 V DC` | Connects to `CH0 TP4 (Vout+)` for HDM3065 `2000 V HI` plug |
| **`J_GND0`** | `CH0 校准地 (DMM LO)` | 4 mm shrouded safety banana jack, **Black**, rated `≥ 1000 V` | Connects to `CH0` isolated `GND1` (via pogo-pin/test pin) — **NOT `TP6`!** |
| **`SW_LOAD0`** | `CH0 1GΩ 负载 [断开/接入]` | Shrouded 4 mm HV shorting bridge plug **or** HV reed/toggle switch rated `≥ 3.5 kV DC` open-contact standoff | Connects `1 GΩ` (`RI80 2W 1GJ ±5%`) across `CH0 TP4`–`TP6` |
| **`J_HI1`** | `CH1 高压+ (DMM 2000V HI)` | 4 mm shrouded safety banana jack, **Red**, rated `≥ 2000–3000 V DC` | Connects to `CH1 TP4 (Vout+)` for HDM3065 `2000 V HI` plug |
| **`J_GND1`** | `CH1 校准地 (DMM LO)` | 4 mm shrouded safety banana jack, **Black**, rated `≥ 1000 V` | Connects to `CH1` isolated `GND1` (via pogo-pin/test pin) — **NOT `TP6`!** |
| **`SW_LOAD1`** | `CH1 2GΩ 负载 [断开/接入]` | Shrouded 4 mm HV shorting bridge plug **or** HV switch rated `≥ 3.5 kV DC` open-contact standoff | Connects `2 GΩ` (`RI80 2W 2GJ ±5%`) across `CH1 TP4`–`TP6` |
| **`FIXTURE_ID`** | `工装编号 + 二维码` | Silkscreen + QR sticker (e.g. `FIX-HVB-01`) | Scanned or configured once in `psb-calib` for certificate traceability |

### Note on `SW_LOADn` Voltage Rating
Standard low-voltage toggle switches (`250 V`) **will arc internally or leak nanoamps across flux/phenolic bodies at `1800 V`** (corrupting unloaded `i_cal_b` in Step 2!). Prefer **two 4 mm shrouded HV banana jacks spaced 19 mm apart with an insulated 4 mm shorting plug** (or a PTFE/ceramic HV switch / `≥ 3.5 kV` HV reed relay): when the shorting plug is pulled out (`断开`), open-air + PCB slot isolation guarantees **`< 0.05 nA` leakage at `2000 V`**, zero cost, and unmistakable visual state for the operator.

---

## 4. Mechanical & Safety Ergonomics

1. **Hands-Free Mounting:** Brass standoffs / guide pins align the fixture onto `jw_hvb`, compressing spring pogo-pins onto `CH0 GND1` and `CH1 GND1` pads (or mating with a dedicated calibration header on future `jw_hvb` PCB revisions) while plugging into the HV output terminal blocks.
2. **Acrylic Touch Shield:** Clear acrylic cover over the `RI80` resistor bodies and pogo-pin area, exposing only the shrouded 4 mm jacks (`J_HI0/1`, `J_GND0/1`) and shrouded load bridge plugs (`SW_LOAD0/1`) so operators can never contact exposed `1800 V` metal even while HV is active.
3. **PCB Hygiene:** Clean ultrasonic/IPA flux removal around HV pads and milled slots so surface leakage at `1800 V` stays well below `0.5 nA`.
