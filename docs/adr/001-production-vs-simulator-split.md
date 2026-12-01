# ADR 001: Production Controller vs. Modbus Simulator Split

Date: 2026-06-17
Status: Accepted (Implemented)

## Problem

`psb_controller` (originally `hvb_controller`) used simulated voltage/current telemetry to exercise the Modbus interface before hardware runtime integration. That behavior remains useful for host-tool development and new-board RS-485 bring-up, but it must not live inside the production controller app once real hardware components are brought up.

## Decision

The Modbus register adapter is shared library code under `lib/modbus_adapter/` with its public header under `include/modbus_adapter/`, composed over `reg_store` and `lib/voltage_control/`. Both the production app and simulator app use the same register catalog, adapter, and domain APIs, so the Modbus register map remains identical.

`applications/psb_controller` is the production app. It initializes the hardware-backed domain and Modbus server, updates uptime and environmental sensors, and keeps the heartbeat LED alive. It never links or invokes randomized telemetry simulation.

`demos/modbus_sim` is the explicit Modbus simulator. It uses RS-485 and the normal Modbus adapter, starts the voltage-control runtime (`vc_init()` / `vc_ctx_start()`), and publishes synthetic noisy telemetry samples into each channel's `vc_channel_buffer` via `vc_channel_buffer_publish_voltage()` and `vc_channel_buffer_publish_current()`. Host tools can use it as a real-wire simulator without polluting production firmware.

## Verification

`tests/architecture/controller_split.sh` (invoked by `./check.sh`) guards the boundary: production firmware must not contain random/noise simulation support, and the simulator app must own the simulated tick path. Build verification covers both `applications/psb_controller` and `demos/modbus_sim`.
