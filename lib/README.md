# Firmware Libraries (`lib/`)

Repository-shared Zephyr RTOS libraries wired via `lib/CMakeLists.txt` and `lib/Kconfig`:

- `reg_store/` — Typed Canonical Register Catalog (`reg_read`/`reg_write`, ROM iterable descriptors, O(1) handles)
- `voltage_control/` — Product-policy Domain Runtime Library (`vc_runtime`, `vc_controller`, `vc_channel` SMF, NVS persistence, `vc` shell)
- `modbus_adapter/` — Policy-free Modbus RTU Protocol v3.4 frontend adapter and `mb` shell
- `sys_status/` — System uptime, `FW_VERSION`, delayed software reset, optional onboard `board-env-sensor`, and `ss` shell
- `env_monitor/` — Standalone optional external environment sensor monitor (`ext-env-sensor`, e.g. `jw_hvb@B` BME280) and `env` shell
