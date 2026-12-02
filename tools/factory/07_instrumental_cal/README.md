# 07 — Instrumental Calibration

The instrumental calibration tool (`psb_factory_tool`: `psb_factory_tui` and `psb_factory_gui`) now lives in [`host/apps/psb_factory_tool/`](../../../host/apps/psb_factory_tool/).

## Build & Run

From the repository root:

```bash
cmake --preset linux-release -S host
cmake --build host/build/linux-release --target psb_factory_tui
./host/bin/psb_factory_tui
```

When configured with `-DBUILD_GUI=ON` (e.g., `cmake --preset linux-gui -S host`), the Qt Quick GUI builds into `host/bin/psb_factory_gui`.
