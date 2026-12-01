# Test Documentation

## Test Layers

| Layer | Runner / Tool | Target | Speed | Hardware Needed? |
| --- | --- | --- | --- | --- |
| **Architecture guard** | `./tests/architecture/controller_split.sh` | Source tree | `< 0.2s` | No |
| **Host & service unit tests** | `ctest` (6 Catch2 suites) | Linux x86_64/arm64 | `~0.5s` | No |
| **Firmware unit & seam tests** | `west twister` (`ztest`) | `native_posix` / `native_sim` | `~15s` | No |
| **Board feature test** | `tools/factory/03_feature_test/board_test.sh` | `jw_hvb` / `jw_lvb` over RS-485 | `~15s` | Yes |
| **RS-485 stress test** | `tools/factory/04_stress_test/stress_test.py` | `jw_hvb` / `jw_lvb` over RS-485 | `~45s` (`--mode ci`) | Yes |
| **DAC sweep test** | `tools/factory/05_sweep_test/dac_sweep_test.sh` | `jw_hvb` over RS-485 | `~60s` | Yes (`jw_hvb`) |

---

## Two-Speed Local Verification (`./check.sh`)

From the repository root:

```sh
# Fast loop during prototyping / small edits (< 2s: arch guard + host CTest)
./check.sh --quick

# Full pre-push gate (~25s: arch guard + host CTest + Twister + jw_hvb/jw_lvb builds)
./check.sh
```

---

## Running Individual Suites

### 1. Firmware Unit Tests (`tests/`)

Always invoke `west` from the parent workspace virtualenv (`../.venv/bin/west`):

```sh
# Run all voltage-control suites (native_posix) + ADS1232 driver suite (native_sim)
../.venv/bin/west twister -p native_posix -p native_sim \
    -T tests/voltage_control -T tests/drivers/ads1232 -O build/twister

# Run a single suite during focused development (e.g. reg_store or shell)
../.venv/bin/west twister -p native_posix -T tests/voltage_control/reg_store -O build/twister
../.venv/bin/west twister -p native_posix -T tests/voltage_control/shell -O build/twister
```

Firmware suites under `tests/voltage_control/` share the mock channel provider at `tests/voltage_control/common/vc_channel_stub.c`:
- `reg_store` — Semantic Register IDs, static catalog uniqueness, 16-channel composition, and Modbus v3 wire-offset invariants
- `vc` — Public `vc_init()` / `vc_ctx_start()` + `reg_store` read/write seam
- `modbus_adapter` — Protocol v3.3 register mapping, exceptions, and `CONFIG_SETTINGS` persistence
- `shell` — Consolidated embedded shell tests (`vc`, `mb`, `ss`, and `cal_verify`)
- `vc_channel_state`, `vc_controller`, `domain` — Protection, ramping, calibration gain/exponent, capability gating, and fault-recovery state machine

### 2. Host & Service Unit Tests (`tools/`)

```sh
cmake --preset linux-service -S tools
cmake --build tools/build/linux-service -j
ctest --test-dir tools/build/linux-service --output-on-failure

# Run a single Catch2 suite
ctest --test-dir tools/build/linux-service -R psb_gateway_tests --output-on-failure
```

### 3. Hardware Integration & Stress Tests (Requires Connected Board)

```sh
# End-to-end Protocol v3.3 CLI & register feature verification (leaves HV outputs disabled by default)
tools/factory/03_feature_test/board_test.sh --port /dev/ttyACM2 --slave 3

# RS-485 bus & register stress test (CI profile)
../.venv/bin/python3 tools/factory/04_stress_test/stress_test.py --mode ci --port /dev/ttyACM2 --slave 3
```

---

## Testing Guidelines (Avoiding Test Bloat)

1. **Protect high-consequence seams**: Always cover HV safety/fault transitions, wire register layouts (`reg_store` / `modbus_adapter`), and host write-lease/policy rules (`psb_service_core`).
2. **Test public seams, not private internals**: Write new firmware tests against the `Register Catalog` (`reg_read`/`reg_write`) or protocol adapter rather than adding parallel internal `vc_controller_*` suites, and reuse `tests/voltage_control/common/vc_channel_stub.c`.
3. **Keep prototyping lightweight**: Skip ceremony during exploratory spikes or board bring-up; add focused seam tests once behavior stabilizes, and run `./check.sh` once before pushing to `main`.
