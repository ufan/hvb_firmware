# 07 — Instrumental Calibration

The instrumental calibration REPL and factory CLI (`psb-factory`, with `psb_factory_tui` and `psb_demo_cli` compatibility symlinks/copies) live in [`host/factory/`](../../../host/factory/). The legacy Qt Quick `psb_factory_gui` and `host/apps/psb_factory_tool/` directory have been retired.

## Build & Run

From the repository root:

```bash
cmake --preset linux-desktop -S host
cmake --build host/build/linux-desktop --target psb-factory -j
./host/bin/psb-factory -p /dev/ttyUSB0
```

Invoking `./host/bin/psb_factory_tui -p /dev/ttyUSB0` (or `psb-factory repl -p /dev/ttyUSB0`) enters the interactive calibration REPL directly; `./host/bin/psb_demo_cli ...` (or `psb-factory cli ...`) runs one-shot CLI verbs.
