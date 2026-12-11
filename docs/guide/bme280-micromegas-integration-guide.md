# BME280 Stamp Module on Micromegas Detector (`jw_hvb` `1v1_rev_b`) — Mutual Evaluation, Design & Implementation Guide

> [!IMPORTANT]
> **Implementation Status:** **Implemented (Protocol v3.4, `firmware-v0.93.0`).** **Sections 1–3** (and the hardware checks in **Section 5**) provide active hardware, grounding, creepage, and inline-protection engineering guidance for deploying `jw_bme280_breakout_v2` with `jw_hvb`. **Section 4** documents the **as-built** Zephyr firmware (`jw_hvb@A`/`jw_hvb@B`, `&i2c3` `bme280@76` with `zephyr,deferred-init` and `CONFIG_BME280_MODE_FORCED=y`, standalone `lib/env_monitor/` separate from `lib/sys_status/`), **Protocol v3.4** (`EXT_ENV_*` at FC04 offsets `17–20` + `EXT_ENV_POLL_INTERVAL` at FC03/06 offset `4`, `SYS_CAP_EXT_ENV_SENSOR = 0x0008`), and full Four-Tier C++17 host & service stack support (`Psb::Core`, `Psb::Store`, `psb-factory`/`psb_demo_cli`, `psb-tui`, `psb-desktop`, `psb-svc`, `psb-gateway`, `psbctl`; see [`modbus-reference.md`](modbus-reference.md)).

## 1. Scope & Physical Deployment Topology

This guide documents the physics/electrical mutual-coupling evaluation, hardware protection rules, grounding architecture, and Zephyr firmware implementation plan for integrating the **`jw_bme280_breakout_v2`** castellated stamp PCB (`ref/jw_hvb/bme280_breakout_design.md`) with **`jw_hvb` `1v1_rev_b`** (`ref/jw_hvb/schematic_1v1_rev_b.pdf`) inside a **Micromegas gaseous particle detector**.

### Reference Deployment Geometry & Grounding Loop
- **Sensor module**: `jw_bme280_breakout_v2` stamp PCB (`R8 = NC` → address `0x76`; `R7 = 0 Ω` → `CSB` tied hard to `3V3`), surface-soldered onto the **Micromegas anode PCB** inside (or ported to) the detector gas volume to monitor internal pressure ($P$), temperature ($T$), and relative humidity ($RH$) for gas-gain ($G(P,T,RH)$) stabilization.
- **HV proximity**: Stamp `3.3V` and `GND` castellations sit **`~1 cm` (`10 mm`)** away from the **Micromegas mesh HV pad/pin** operating at **`~900 V`**.
- **System grounding topology**:
  1. **Stamp `GND` on the anode PCB** is **not** directly poured into the local `Anode_GND` copper plane ("locally isolated/floating" on the anode PCB); it routes to the anode motherboard's 4-pin sensor header and back over the `J7` cable to `jw_hvb` (`MCU_GND`).
  2. **`Anode_GND`** is bonded to the **aluminum detector chamber enclosure**.
  3. **`jw_hvb`** is mechanically/electrically mounted on the **same aluminum chamber enclosure** (and supplies the isolated `HV1`/`HV2` rail whose HV return also references the detector/chamber ground).
  4. Consequently, **all grounds share a common DC potential via the aluminum enclosure**, forming a **macroscopic chassis-cable loop** rather than a truly isolated floating island when `J7` is connected — **and** becoming a **completely unreferenced floating island** inside the chamber whenever `J7` is unplugged.

```mermaid
flowchart LR
    subgraph CHAMBER["Aluminum Detector Chamber Enclosure (Chassis GND)"]
        subgraph ANODE["Micromegas Anode PCB"]
            MESH["Mesh HV Pad (~900 V)"]
            STRIPS["Readout Strips & Front-End Electronics"]
            STAMP["BME280 Stamp PCB (3.3V, SCL, SDA, Stamp_GND)"]
            CONN["4-Pin Carrier Header"]
            MESH -.-|"~1 cm surface/gas gap"| STAMP
            STAMP --- CONN
        end
        HVB["jw_hvb 1v1_rev_b (Mounted on Aluminum Case)"]
    end

    STRIPS ===|"Direct bond"| CHAMBER
    HVB ===|"Chassis mount / HV return"| CHAMBER
    CONN <==>|"4-wire J7 cable (3V3, PA8 SCL, PC9 SDA, MCU_GND)"| HVB
```

---

## 2. Mutual Physics & Electrical Evaluation

### 2.1 How the Grounding Topology Behaves (Connected vs. Unplugged)

| Operating State | Electrical Behavior | Primary Consequence |
| --- | --- | --- |
| **`J7` Connected (Normal Operation)** | `Stamp_GND` connects to `MCU_GND` via the `J7` cable, which meets `Anode_GND` at the **aluminum chamber case**. DC potential of `Stamp_GND` = `0 V` (same as `Anode_GND`), **without** routing 100 kHz digital I2C return currents directly through the sensitive readout-strip copper. | **Good at DC / kHz** (avoids DC/low-frequency `I·R` drop across anode readout ground). **Bad at MHz–GHz (nanosecond sparks)**: `Stamp_GND → J7 cable (~0.5–1 µH) → jw_hvb → Aluminum Case → Anode_GND` forms a large inductive loop! During a mesh spark ($dI/dt \sim 10^9\text{–}10^{10}\ \text{A/s}$), `Anode_GND` and `Stamp_GND` transiently separate by **tens to hundreds of volts**. |
| **`J7` Unplugged ("Optional Sensor" Disconnected)** | Because `Stamp_GND` is not tied to `Anode_GND` on the anode PCB, unplugging `J7` leaves the **entire stamp PCB (`GND` metal lid, `3.3V`, `SCL`, `SDA`, and 4-pin header) 100% electrically floating** `1 cm` from `900 V`! | **CRITICAL HAZARD**: Surface leakage (fA–pA) and gas ions from the `900 V` pad charge the floating stamp island up to **hundreds of volts** until it **periodically micro-discharges** to nearby anode traces (causing continuous fake detector triggers) and stores an **ESD charge** on the 4-pin header that can zap `PA8`/`PC9` when `J7` is next plugged in! |

---

### 2.2 Effect of the BME280 Module on the Micromegas Detector

1. **Gas Breakdown & Corona Across `1 cm` in Argon Mixtures (High Risk if Bare)**
   - While dry air withstands `~30 kV/cm`, standard Micromegas gases ($\text{Ar:CO}_2$ 93:7 / 70:30, $\text{Ar:iC}_4\text{H}_{10}$) break down at only **`4–8 kV/cm` at 1 bar**, with a Paschen minimum around **`150–250 V`** at reduced pressure.
   - Across `10 mm` at `900 V`, average field is `900 V/cm`, **but geometric field enhancement ($\beta \approx 3\text{–}10$) at sharp castellation corners, solder tips, and the `0.93 mm`-tall grounded BME280 metal lid rim reaches `3–9 kV/cm`** — right at the onset of Argon corona and FR-4 surface creepage.
   - Even pA-level dark corona emits **UV photons and free electrons** into the drift volume, elevating background hit rates or triggering mesh streamers.
2. **Drift-Field Distortion (Localized Edge Effect Only)**
   - Provided the stamp PCB sits in the **inactive perimeter outside the micromesh**, the amplification gap (`50–150 µm`, `35–70 kV/cm`) beneath the mesh is electrostatically shielded by the mesh.
   - Above the mesh (`E_drift ≈ 200–600 V/cm`), the `0 V` metal lid + castellations bend drift field lines laterally within **~1–2× the drift-gap height (`~5–15 mm`)** of the mesh boundary. Active fiducial volume deeper inside the chamber is unaffected.
3. **Front-End Readout Pickup (Capacitive + Chassis Loop)**
   - Locally separating `Stamp_GND` from `Anode_GND` prevents conductive ground-return noise on the anode PCB, **but** fast `3.3 V` I2C edges (`tr/tf ~ 10–30 ns`) on unshielded traces near anode strips still inject charge capacitively ($Q = C_{\text{stray}} \Delta V$; `0.05 pF × 3.3 V ≈ 165 fC ≈ 10⁶ e⁻`, large compared to APV25/VMM/AGET `~0.1–1 fC` noise floors).
4. **Self-Heating & Gas Purity**
   - With `R8` depopulated (`NC`), `BME280` at `1 Hz` consumes `~3.6 µA` (`~12 µW`, `< 0.02 °C` self-heating) — zero thermal bias on $P/T$ gain stabilization.
   - Trapped no-clean rosin flux beneath a flush-soldered castellated module outgasses organic vapors into the chamber; ultrasonic IPA cleaning + bake-out is required if mounted inside the gas volume.

---

### 2.3 Effect of the `900 V` Micromegas on BME280 & `jw_hvb`

1. **Static `900 V` Electric Field — Negligible (When Referenced)**
   - The BME280's MEMS pressure diaphragm and capacitive humidity polymer sit inside a **metal package lid tied to `Stamp_GND`** (Faraday cage). Static `900 V` 1 cm away causes zero DC offset in $P$, $T$, or $RH$.
2. **Micromegas Mesh Sparks (`2–12 mJ` Stored Energy — Severe Transient Risk)**
   - A `10 × 10 cm²` Micromegas mesh (`~50–300 pF/cm²`, `5–30 nF` total at `900 V`) stores **`2–12 mJ`** and discharges in **nanoseconds** during routine sparks.
   - **Direct surface flashover** across the `1 cm` gap into `3.3V`/`Stamp_GND` — or **inductive chassis-loop bounce** (`Stamp_GND` vs. `Anode_GND`) during normal mesh-to-anode sparks — easily exceeds BME280's `4.25 V` abs max, triggers destructive CMOS latch-up on the un-limited `U28` `3.3 V` rail, and propagates down `J7` directly into unprotected `STM32F429` pins `PA8`/`PC9`.

---

## 3. Hardware Design & Protection Guidelines

![Micromegas Anode PCB Layout, Milling, Bleed/RF-Clamp, and Shielded J7 Grounding](assets/bme280-micromegas-pcb-layout.png)

### 3.1 Anode PCB & Mechanical Layout Rules

1. **Solve the "Unplugged Floating Island" + "Spark Bounce" Without Creating a DC Ground Loop**
   - Connect `Stamp_GND` to `Anode_GND` (or directly to the aluminum chassis bulkhead right at the 4-pin feedthrough!) via a **parallel bleed + RF-clamp network** right on the anode PCB:
     - **`R_bleed = 1 MΩ` (0805/1206, `≥ 200 V` rated)** in parallel with **`C_rf = 1 nF – 10 nF` (`≥ 250 V` X7R/C0G)**.
   - **Why this works across all frequencies**:
     - **Unplugged (`J7` open)**: `1 MΩ` bleeds off all ion/surface-leakage charge so the stamp PCB stays safely at `0 V` (`Anode_GND`) instead of charging up to hundreds of volts and sparking!
     - **DC / 50 Hz / 100 kHz I2C**: High impedance (`1 MΩ` at DC, `~1.6 kΩ` at 100 kHz for `1 nF`) forces 99.9% of I2C digital return current to stay inside the `J7` cable rather than polluting the anode readout plane.
     - **Nanosecond HV Mesh Sparks (`>100 MHz`)**: `1–10 nF` acts as a low-impedance (`<1 Ω`) local bypass, clamping `Stamp_GND` to `Anode_GND` locally during sparks so tens of volts don't appear across the stamp module!
2. **High-Voltage Creepage & Corona Suppression Across the `1 cm` Gap**
   - **Mill a `1.5–2.0 mm` through-PCB slot** in the FR-4 between the `900 V` mesh pad/trace and the BME280 stamp pads.
   - Place a smooth, rounded **`Anode_GND` guard ring/trace** on the stamp side of the milled slot to intercept any surface leakage before it reaches the stamp.
   - Encapsulate the `900 V` mesh solder pad/pin with smooth, bubble-free **low-outgassing HV epoxy** (e.g. Araldite 2011; no sharp solder icicles).
   - **Operational rule**: Never energize the `900 V` mesh while vacuum-pumping or purging below `~0.8 bar` absolute pressure.
   - *(Preferred alternative for future anode PCB revisions)*: Mount the stamp PCB on the **outer (readout/air) side** of the anode PCB over a `1.5–2 mm` plated-`GND` gas port hole sealed around the stamp perimeter with Araldite 2011, `≥ 25 mm` from the HV feedthrough.

### 3.2 Carrier Header & `J7` Cable Protection Circuit

Because `jw_hvb` `1v1_rev_b` (`schematic_1v1_rev_b.pdf` p. 8) connects `J7` directly to `U27` (`PA8`/`PC9`) and `VCC_+3V3` with **zero series impedance or TVS protection**, include the following on the **anode motherboard header** (or on a tiny inline `J7` protection/isolation dongle):

| Signal | Inline Protection Component | Purpose |
| --- | --- | --- |
| `VCC_+3V3` (Pin 1) | **`22–47 Ω` series resistor** (0603 pulse-withstanding) + `100 nF` local bypass | Limits fault current to `< 150 mA`, preventing destructive CMOS latch-up of `BME280` and protecting `jw_hvb`'s `3.3 V` rail |
| `I2C3_SCL` (Pin 2) | **`100–220 Ω` series resistor** | Limits surge current into `STM32F429` `PA8` (`I_inj` < 5 mA) and damps cable `dV/dt` edges (reduces capacitive pickup into anode strips by ~5–10×!) |
| `I2C3_SDA` (Pin 3) | **`100–220 Ω` series resistor** | Same for `PC9`; (`100–220 Ω` easily meets I2C `V_OL < 0.4 V` with `4.7 kΩ` pull-ups: `V_OL_shift ≈ 0.15 V`) |
| `3V3, SCL, SDA → Stamp_GND` | **Low-capacitance `3.3 V` TVS array** (e.g. `PESD3V3L4UG` or `USBLC6-2SC6`, `< 3 pF`) | Clamps nanosecond spark transients at the bulkhead to `< 7 V` before the `100–220 Ω` series resistors |
| **Cable** | **Shielded 4-conductor cable**, shield bonded **360° to the aluminum chamber case** | Prevents external RF pickup and keeps `J7` loop area minimal (route `J7` cable flush along the aluminum chamber wall to `jw_hvb`) |

> **Optional Upgrade (Full Galvanic Isolation Dongle)**: If ultra-low-noise front-end electronics still observe 50 Hz / buck-switching ground-loop pickup through the `J7 ↔ MCU_GND ↔ Aluminum Case` loop, insert an inline **`ISO1640` (bidirectional I2C isolator) + `B0303S-1WR3` (isolated 3.3 V DC/DC)** module on `J7`, bonding the detector-side isolated ground cleanly at a single star point on the chamber bulkhead.

---

## 4. As-Built Firmware, Protocol v3.4 & Host Stack Architecture (`jw_hvb@B`)

### 4.1 Zephyr Board & Devicetree Architecture (`jw_hvb@A` / `jw_hvb@B`)

`jw_hvb` keeps a single board variant (`VARIANT_ID = 1`) and uses Zephyr HWMv2 `board.yml` revisions (`A` = rev `0`, `B` = rev `1`, default `B`):

1. **`boards/jianwei/jw_hvb/board.yml`** declares revisions `A` and `B` (default `"B"`).
2. **Revision Kconfig defconfigs**:
   - `boards/jianwei/jw_hvb/jw_hvb_A_defconfig`: `CONFIG_VC_BOARD_HW_REVISION=0` (no external I2C3 BME280; `SYS_CAP_EXT_ENV_SENSOR = 0`).
   - `boards/jianwei/jw_hvb/jw_hvb_B_defconfig`:
     ```kconfig
     CONFIG_VC_BOARD_HW_REVISION=1
     CONFIG_BME280=y
     CONFIG_BME280_MODE_FORCED=y
     CONFIG_I2C_STM32_BUS_RECOVERY=y
     CONFIG_ENV_MONITOR=y
     ```
     - `CONFIG_BME280_MODE_FORCED=y` triggers one-shot conversions on demand instead of free-running internal sampling, minimizing power/self-heating and keeping I2C activity strictly bounded by `EXT_ENV_POLL_INTERVAL`.
     - `CONFIG_I2C_STM32_BUS_RECOVERY=y` enables `i2c_recover_bus()` to clock out a stuck-LOW `SDA` line if a Micromegas mesh spark glitches an in-flight byte.
3. **Revision Devicetree Overlay (`boards/jianwei/jw_hvb/jw_hvb_B.overlay`)**:
   - Binds the sensor-agnostic alias `ext-env-sensor = &bme280_ext;` so `lib/env_monitor/` works with any Zephyr sensor driver exposing `TEMPERATURE` / `HUMIDITY` / `PRESS` (and uses `board-env-sensor` in base `jw_hvb.dts` for onboard SHT3x).
   - Enables `&i2c3` on `PA8`/`PC9` at `100 kHz` (`I2C_BITRATE_STANDARD`) with internal `bias-pull-up` and `scl-gpios` / `sda-gpios` for hardware bus recovery.
   - Marks `bme280@76` with **`zephyr,deferred-init;`** so booting with `J7` unplugged never fails kernel init and allows runtime hot-plug / brownout re-probing via `device_init()`.

---

### 4.2 Standalone `lib/env_monitor/` & Refactored `lib/sys_status/`

External environment monitoring lives in its own standalone module **`lib/env_monitor/`** (`REG_MODULE_ENV_MONITOR = 4`), strictly decoupled from **`lib/sys_status/`** (which was refactored into independently configurable `CONFIG_SYS_STATUS_HEARTBEAT` and sensor-agnostic `CONFIG_SYS_STATUS_BOARD_ENV`):

1. **Dedicated Low-Priority Workqueue**: `lib/env_monitor/` runs all I2C probing, forced-mode fetches, and `i2c_recover_bus()` calls on its own low-priority workqueue so external cable faults or bus recovery can never stall the voltage-control runtime or Modbus RTU server.
2. **Hot-Plug & Brownout Re-Probe (`zephyr,deferred-init`)**:
   - When `J7` is unplugged at boot or momentarily browns out, `env_monitor` retries `device_init()` on its poll cadence without error spam, keeping `EXT_ENV_STATUS_PRESENT = 0` and telemetry at invalid sentinels (`INT16_MIN` / `0xFFFF`).
   - Once `J7` is connected, `device_init()` succeeds, `EXT_ENV_STATUS_PRESENT` asserts, and valid forced-mode readings populate offsets `17–19` with `EXT_ENV_STATUS_VALID`.
3. **Spark Resilience & Slow Polling**:
   - Default poll cadence is **`5 s`** (`CONFIG_ENV_MONITOR_DEFAULT_POLL_INTERVAL_S=5`), runtime-configurable from `1..3600 s` or **`0` = paused** (`EXT_ENV_STATUS_PAUSED`, emitting zero I2C traffic during ultra-quiet physics runs).
   - On transient `-EIO`: asserts `EXT_ENV_STATUS_STALE` while retaining the last-known reading; after consecutive failures reach threshold, runs `i2c_recover_bus()`, asserts `EXT_ENV_STATUS_FAULT`, clears `VALID`, and reverts offsets `17–19` to invalid sentinels.
4. **NVS Persistence & Shell**:
   - `EXT_ENV_POLL_INTERVAL` persists to NVS key `env/poll_s` via the ROM iterable hook **`VC_SYS_PARAM_HOOK_DEFINE`** (`include/voltage_control/vc_param_hook.h`) on System `Param Action = Save / Load / Factory Reset` — zero compile-time coupling inside `lib/voltage_control/`.
   - Interactive technician shell: `env status`, `env interval [0..3600]`, `env probe`.

---

### 4.3 Semantic Registers & Modbus Protocol v3.4 Extension

Because `jw_hvb@B` populates **both** onboard `U30` (`SHT31A` on `I2C1 @ 0x44`, `board-env-sensor`) **and** optional external `BME280` (`I2C3 @ 0x76`, `ext-env-sensor`), both remain distinct in **Protocol v3.4** (`SYS_CAP_ENV_SENSOR = 0x0002` vs. `SYS_CAP_EXT_ENV_SENSOR = 0x0008`):

| Register Name | Bank & Offset | Type | Scale / Unit | Invalid Sentinel | Notes |
| --- | --- | --- | --- | --- | --- |
| `BOARD_TEMPERATURE` *(existing)* | FC04 Input `6` | `S16` | `0.1 °C / LSB` | `0x8000` (`INT16_MIN`) | Onboard `board-env-sensor` (`CONFIG_SYS_STATUS_BOARD_ENV=y`) |
| `BOARD_HUMIDITY` *(existing)* | FC04 Input `7` | `U16` | `0.1 %RH / LSB` | `0xFFFF` | Onboard `board-env-sensor` (`CONFIG_SYS_STATUS_BOARD_ENV=y`) |
| `EXT_ENV_TEMPERATURE` *(v3.4)* | FC04 Input `17` | `S16` | `0.1 °C / LSB` | `0x8000` (`INT16_MIN`) | External `ext-env-sensor` (`CONFIG_ENV_MONITOR=y`) |
| `EXT_ENV_HUMIDITY` *(v3.4)* | FC04 Input `18` | `U16` | `0.1 %RH / LSB` | `0xFFFF` | External `ext-env-sensor` (`CONFIG_ENV_MONITOR=y`) |
| `EXT_ENV_PRESSURE` *(v3.4)* | FC04 Input `19` | `U16` | **`0.1 hPa / LSB`** (`10 Pa`) | `0xFFFF` | `300.0..1100.0 hPa` → `3000..11000` (`1013.2 hPa` = `10132`); Zephyr `SENSOR_CHAN_PRESS` (kPa) converts as `val1 * 100 + val2 / 10000` |
| `EXT_ENV_STATUS` *(v3.4)* | FC04 Input `20` | `U16` | Bitmask | `0` (absent) | `0x0001` `PRESENT`, `0x0002` `VALID`, `0x0004` `STALE`, `0x0008` `FAULT`, `0x0010` `PAUSED` |
| `EXT_ENV_POLL_INTERVAL` *(v3.4)* | FC03/06 Holding `4` | `U16` | `1 s / LSB` | — | `0` = paused, `1..3600 s` active (default `5 s`); writes return `0x02` when `CONFIG_ENV_MONITOR=n`, `0x03` if `> 3600` |

### 4.4 Host & Service Stack Support

All C++17 host tools and production services gate external environment features on `SYS_CAP_EXT_ENV_SENSOR` (`hasExtEnvSensor()`) so `jw_lvb` and `jw_hvb@A` operate without regression:

- **`Psb::Core` (`host/libs/psb_core/`)**: Decodes `EXT_ENV_*` in `readSystemInfo()` and contiguous realtime `readSystemStatus()` (`offsets 6..20`), exposes `SystemInfo::extEnvTempC()` / `extEnvHumidityPct()` / `extEnvPressureHpa()` / `formatExtEnvStatus()`, and provides `setExtEnvPollInterval(uint16_t)`.
- **`psb-factory` (`psb_demo_cli`) & `psb-tui`**: Displays external T/RH/P + status/interval in `info`/`status` and TUI dashboard bar (color-coded for `STALE`/`PAUSED`/`FAULT`/`ABSENT`), plus `psb_demo_cli system ext-env-interval [0..3600]`.
- **`psb-desktop` & `psb-svc` (`Psb::Core` + `Psb::Store` + `Psb::ServiceGrpc`)**: Persists external environment telemetry in SQLite/InfluxDB v2, exposes `ext_env_*` fields on `BoardSnapshot`, and serves the write-leased/audited `SetExtEnvPollInterval` RPC.
- **`psb-gateway` & `psbctl`**: Exposes `ext_env` (raw + scaled values, JSON `null` on invalid sentinels) on `GET /api/snapshot`, `/api/live/stream`, and `psbctl --json status`, `POST /api/boards/{board_id}/ext-env/poll-interval` (`{"interval_sec": 0..3600}`), and `psbctl ext-env-interval <board> <0..3600>`.

---

## 5. Pre-Power-On & Commissioning Checklist

- [ ] **Stamp BOM check**: Confirm `R8` is unpopulated (`NC`), `R9 = 4.7 kΩ` (`0x76`), and `R7 = 0 Ω` (`CSB → 3V3`).
- [ ] **Anode PCB bleed/clamp check**: Confirm `Stamp_GND` has a `1 MΩ || 1–10 nF (≥250 V)` tie to `Anode_GND`/case so unplugging `J7` never leaves a floating metal conductor `1 cm` from `900 V`.
- [ ] **Creepage & potting check**: Verify milled slot / guard ring between `900 V` mesh pad and stamp pads, smooth HV epoxy over the `900 V` joint, and ultrasonic flux removal before sealing the chamber.
- [ ] **Harness & inline protection check**: Verify `1=3V3, 2=SCL, 3=SDA, 4=GND` pin-to-pin continuity (no 1↔4 mirror swap) and `22–47 Ω` (`3V3`) + `100–220 Ω` (`SCL`/`SDA`) + `3.3 V` TVS protection at the carrier header.
- [ ] **Bench test at `0 V` HV**: Boot `jw_hvb` with `J7` unplugged (confirm clean boot & `0xFFFF` sentinels), then power off, plug in `J7`, boot, and verify plausible chamber `T`, `RH`, and `~1013 hPa` pressure.
- [ ] **Ramp HV in operating gas at `1 bar`**: Ramp mesh slowly to `900 V` while watching `jw_hvb` current telemetry (`0.1 nA/LSB`!) — verify **zero increase in dark current (`< 1 nA`)** relative to without the stamp module, and verify `BME280` readings survive 5s polling without I2C lockups or preamp noise spikes.
