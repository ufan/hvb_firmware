# As-Built Architecture Diagrams (`docs/architecture/`)

PlantUML (`*.puml`) sources and rendered (`*.png`) diagrams reflecting the current codebase structure. Re-render firmware diagrams with `/usr/bin/plantuml` whenever structural seams change.

## Firmware (`reg_store` & `voltage_control`)

- `domain-layer-separation.png` (`.puml`) — Layered separation between protocol frontends, `reg_store`, `vc_runtime`, `vc_controller`, `vc_channel`, and hardware drivers
- `data-model-contracts.png` (`.puml`) — Module-owned canonical state, ROM semantic register descriptors, and raw measurement buffers
- `event-driven-runtime.png` (`.puml`) — Single-writer `vc_runtime` worker thread, command queue, and async ADC wakeup
- `vc-static-composition.png` (`.puml`) — Build-time DTS and iterable-section composition across channels and catalog views
- `vc-static-data-structures.png` (`.puml`) — Static RAM/ROM ownership layout without dense register mirrors
- `vc-measurement-and-read-sequence.png` (`.puml`) — End-to-end sequence from ISR/workqueue ADC sampling to `reg_read()`
- `vc-object-model.png` (`.puml`) — `vc_controller`, `vc_channel`, SMF states, and vtable relationships

## Host Core & TUI (`host/`)

- `psb-core-tui-package-relationship.png` (`.puml`) — Package dependencies across `Psb::Core` (`host/libs/psb_core`), `psb-tui` (`host/desktop/psb_tui`), and `psb-factory` (`host/factory`)
- `psb-core-tui-class-diagram.png` (`.puml`) — `PsbSerialBus`, `PsbBoardSession`, `TopologyConfig`, and TUI `Runtime` classes
- `psb-core-tui-startup-sequence.png` (`.puml`) — Topology resolution, mode selection, and `BusWorker` connect sequence
- `psb-demo-tui-board-state.png` (`.puml`) — Per-board connection, initial full scan, polling, and offline state transitions
- `psb-demo-tui-group-alias-sequence.png` (`.puml`) — Operator Channel Group (`GroupConfig`) alias resolution flow

*(For the complete Four-Tier host stack including `Psb::Store`, `Psb::Calibration`, `Psb::UiApi`, `psb-desktop`, `psb-svc`, and `psb-gateway`, see [ADR 010](../adr/010-four-tier-host-architecture-and-sdk.md).)*
