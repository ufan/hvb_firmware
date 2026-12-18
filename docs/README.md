# Documentation Layout

| Directory | Lifecycle | Purpose |
| --- | --- | --- |
| [`guide/`](guide/README.md) | **Living** (edit in place) | Canonical behavioral, protocol, calibration, shell, and hardware integration guides (indexed by reader role) |
| [`adr/`](adr/README.md) | **Enduring contracts** | Numbered Architecture Decision Records (`001..010`) governing module boundaries and trade-offs |
| [`architecture/`](architecture/README.md) | **Living** | As-built firmware and host/TUI PlantUML (`*.puml`) and rendered (`*.png`) diagrams |
| `plans/` | **Active only** (empty when idle) | Unstarted or paused multi-session implementation plans; move to `archive/plans/` when done |
| [`USER_GUIDE.md`](USER_GUIDE.md) | **Living** | Packaged quick-start user guide shipped inside Linux/Windows desktop and service release bundles |
| [`ENGINEERING_ROADMAP.md`](ENGINEERING_ROADMAP.md) | **Living** | System diagnosis scorecard and prioritized engineering roadmap |
| [`reports/`](reports/README.md) | **Frozen baselines** | Curated hardware/metrology baseline characterization reports (`*.md`, high-DPI figures, `*.json` metrics, and archived SQLite dataset manifests) |
| `archive/specs/` | **Frozen history** | Superseded point-in-time feature specs and historical diagrams |
| `archive/plans/` | **Frozen history** | Completed historical implementation plans |
