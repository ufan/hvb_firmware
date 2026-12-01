# Documentation Layout

| Directory | Lifecycle | Purpose |
| --- | --- | --- |
| `guide/` | **Living** (edit in place) | Canonical behavioral, protocol, calibration, shell, and hardware integration guides |
| `adr/` | **Enduring contracts** | Numbered Architecture Decision Records (`001..009`) governing module boundaries and trade-offs |
| `architecture/` | **Living** | As-built firmware and host/TUI PlantUML (`*.puml`) and rendered (`*.png`) diagrams |
| `plans/` | **Active only** (empty when idle) | Unstarted or paused multi-session implementation plans; move to `archive/plans/` when done |
| `archive/specs/` | **Frozen history** | Superseded point-in-time feature specs and historical diagrams |
| `archive/plans/` | **Frozen history** | Completed historical implementation plans |
