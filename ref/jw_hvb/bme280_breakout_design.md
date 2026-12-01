# JW BME280 Breakout v2 — Hardware Design Note

- **Schematic**: `bme280_breakout_v2_schematic.pdf` (title block `JW-WASA-DIF`, SHA-256 `611cb0c384d6...`)
- **Sensor Datasheet**: `datasheets/BME280.pdf` (`BST-BME280-DS001-23`, Rev 1.23)
- **Host Board Mating**: `jw_hvb` `1v1_rev_b` (`schematic_1v1_rev_b.pdf`, p. 8) connector `J7` (`B4B-PH-K-S`, 4-pin JST-PH 2.0 mm)

- **Form Factor**: Castellated **stamp PCB** for direct SMD soldering onto a target carrier/motherboard (such as a detector anode PCB); the mating 4-pin cable connector resides on that carrier board rather than on the stamp module itself.

---

## 1. Electrical Interface & Mating (`J7` on `jw_hvb` `1v1_rev_b`)

Main board `J7` (`B4B-PH-K-S`) pinout (must match the carrier motherboard's 4-pin header + harness):

| `J7` Pin | Main Board Net (`1v1_rev_b`) | MCU Pin (`STM32F429BIT6`) | Breakout Net | Notes |
| --- | --- | --- | --- | --- |
| 1 | `VCC_+3V3` | — (`U28 MP1470GJ` 3.3 V rail) | `3V3` (`VDD` pin 8, `VDDIO` pin 6) | Operating range `1.71..3.6 V` (`4.25 V` abs max); **never connect to 5 V** |
| 2 | `I2C3_SCL` | `PA8` (LQFP208 pin 142, `AF4`) | `SCK/SCL` (`SCK` pin 4) | `R6 = 4.7 kΩ` pull-up to `3V3` on breakout |
| 3 | `I2C3_SDA` | `PC9` (LQFP208 pin 141, `AF4`) | `SDI/SDA` (`SDI` pin 3) | `R5 = 4.7 kΩ` pull-up to `3V3` on breakout |
| 4 | `GND` | — | `GND` (`GND_1` pin 1, `GND_2` pin 7) | Decoupled via `C31 = 100 nF` (`VDDIO`) & `C32 = 100 nF` (`VDD`) |

---

## 2. Production BOM Strapping & Carrier Routing Notes

1. **`SDO` I2C Address Strap (`R8` vs. `R9` on `U1` Pin 5)**
   - **Production assembly**: **`R8` is depopulated (`NC`)** and **`R9 = 4.7 kΩ`** pulls `SDO → GND`, fixing the I2C address to **`0x76`**. *(Note: `bme280_breakout_v2_schematic.pdf` draws both `R8` and `R9` without an `NC` label on the sheet — never populate both simultaneously.)*
2. **`CSB` Mode Strap (`R7` on `U1` Pin 2)**
   - **Production assembly**: **`R7 = 0 Ω`** ties `CSB` directly to `3V3`, matching Bosch's datasheet recommendation (§6.1) so HV switching/spark EMI cannot glitch `CSB` low and latch `U1` into SPI mode.
3. **Carrier Motherboard Connector Mapping (`J7` ↔ Carrier)**
   - Since the 4-pin connector lives on the carrier/anode motherboard, verify the carrier header + cable harness maps `1: VCC_+3V3, 2: SCL, 3: SDA, 4: GND` cleanly to `jw_hvb` `J7` without 1↔4 mirror reversal.

---

## 3. Firmware Integration Notes (Zephyr v3.7.2)

- **I2C Bus & Pull-ups**: Main board `1v1_rev_b` has no external pull-ups on `I2C3_SCL`/`I2C3_SDA`. Keep STM32 internal pull-ups enabled (`bias-pull-up` in `i2c3_scl_pa8` / `i2c3_sda_pc9`) so unplugged lines idle HIGH (`3.3 V`) rather than floating LOW, and run `&i2c3` at `I2C_BITRATE_STANDARD` (`100 kHz`).
- **Optional Runtime Attachment**: Upstream `bosch,bme280` (`bme280_chip_init`) probes `BME280_REG_ID` once at boot (`POST_KERNEL`, priority `CONFIG_SENSOR_INIT_PRIORITY = 90`). When the breakout is unplugged, `I2C3` NACKs cleanly in ~100 µs and `device_is_ready()` returns `false` with no error spam. Connect/disconnect the breakout while powered off (boot-time detection only; `J7` is un-isolated `3.3 V`).
