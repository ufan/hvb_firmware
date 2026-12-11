# Architecture Decision Records (`docs/adr/`)

Enduring architectural contracts, module boundaries, ownership models, and trade-offs that govern the Jianwei Power Supply System firmware and host/service stack.

For current operational, wire-protocol, and behavioral specifications, see [`docs/guide/`](../guide/). For as-built structural and runtime diagrams, see [`docs/architecture/`](../architecture/). Superseded feature specs live in [`docs/archive/specs/`](../archive/specs/).

| ADR | Title | Scope |
| --- | --- | --- |
| [ADR 001](001-production-vs-simulator-split.md) | Production Controller vs. Modbus Simulator Split | `applications/psb_controller` vs `demos/modbus_sim` & `controller_split.sh` guard |
| [ADR 002](002-modbus-config-lifecycle-and-system-reset.md) | Modbus Configuration Lifecycle and System Reset Ownership | `active_cfg` vs `boot_cfg` (`"mb/cfg"`) and delayed `sys_status` cold reset |
| [ADR 003](003-typed-canonical-register-catalog.md) | Typed Canonical Register Catalog (`reg_store`) | Module-owned canonical state, ROM iterable descriptors, per-scalar coherence |
| [ADR 004](004-register-catalog-module-integration.md) | Register Catalog Module Integration | O(1) handle views, frontend isolation, removal of dense mirrors |
| [ADR 005](005-version-management-and-board-identity.md) | Version Management and Board Identity Contract | 5-dimension versioning (`VARIANT_ID`, `BOARD_HW_REVISION`, `FW_VERSION`, protocol, tool tags) |
| [ADR 006](006-psb-serial-bus-session-split-and-topology.md) | `PsbSerialBus` / `PsbBoardSession` Split and Shared Topology Schema | Single-worker-per-RS485-bus serialization and shared `topology.toml` |
| [ADR 007](007-psb-svc-service-layer-architecture.md) | `psb-svc` Service Layer Architecture | `ServiceRuntime` (consolidated into `Psb::Core` per ADR 010), Unix-socket gRPC, snapshots, event replay, calibration exclusion |
| [ADR 008](008-muon-domain-integration-and-gateway-boundary.md) | Muon Domain Integration and `psb-gateway` Boundary | Control-plane domain boundary, `psb-svc@hv`/`lv` instances, separate Drogon gateway |
| [ADR 009](009-gateway-auth-and-write-ownership-lease.md) | `psb-gateway` Auth and Service-Owned Write Ownership Lease | Operator roles, `expectedLeaseId` preconditions, Lease Participants, Local Override audit |
| [ADR 010](010-four-tier-host-architecture-and-sdk.md) | Four-Tier Host Architecture, Native WebView Shell, and Tier 0 SDK | `Psb::*` SDK (`find_package(Psb)`), `psb-factory`, `psb-desktop`/`psb-tui`, `psb-svc`/`psb-gateway`/`psbctl`, retired legacy tools |
