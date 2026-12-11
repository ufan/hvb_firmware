# Firmware Drivers (`drivers/`)

Policy-free Zephyr chip drivers and board Virtual Channel Providers wired via `drivers/CMakeLists.txt` and `drivers/Kconfig`:

- `dac/` — DAC chip drivers (e.g., `dac80501`)
- `sensor/` — ADC and sensor chip drivers (e.g., `ads1232`)
- `voltage_control/` — Board-specific Virtual Channel Providers (`hvb_vc_channel`, `lvb_vc_channel`) implementing `vc_channel_api`
