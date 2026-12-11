# Public Headers (`include/`)

Public module-qualified headers shared across firmware libraries, drivers, and the host `Psb::Core` SDK:

- `dt-bindings/` — Shared devicetree constants (including `voltage_control/capabilities.h` `CH_CAP_*` flags)
- `reg_store/` — Portable register catalog schema, X-macro `.def` tables, and Modbus v3.4 wire offsets (`reg_map.h`)
- `voltage_control/` — Voltage-control facade (`vc.h`), channel provider API (`vc_channel_api.h`), and domain types
- `modbus_adapter/` — Modbus RTU server lifecycle and config API
- `sys_status/` — System status and software reset API
- `env_monitor/` — External environment monitor API and sentinel constants
