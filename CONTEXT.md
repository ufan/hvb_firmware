# Jianwei Power Supply System

This context defines the shared language for the Jianwei Power Supply System. It covers high-voltage and low-voltage board variants, single-channel and multi-channel boards, host tools, service adapters, and firmware protocol adapters such as Modbus.

## Language

**Voltage-Control Board**:
A Jianwei board that controls one or more voltage output channels and reports voltage/current telemetry. The term covers high-voltage and low-voltage variants.
_Avoid_: HVB when referring to the whole product family

**HVB Variant**:
The current Jianwei high-voltage board variant used as the first concrete implementation of the voltage-control architecture.
_Avoid_: Treating HVB as the whole architecture

**Variant Profile**:
A board-specific description of capabilities such as channel count, voltage/current ranges, precision, safety capabilities, and hardware bindings.
_Avoid_: Board config, hardware config when discussing product capabilities

**Channel**:
One independently controlled voltage output path with its own target, telemetry, protection settings, and runtime state.
_Avoid_: Output, rail, module when independence matters

**Domain Runtime Library**:
The Zephyr-native reusable product-policy library that owns voltage-control modes, validation, ramping, protection, recovery, calibration policy, persistence semantics, and host-visible snapshots.
_Avoid_: Zephyr-free domain, protocol domain, app framework

**Virtual Voltage Channel**:
A board-variant-provided abstraction for one controllable voltage channel that exposes channel capabilities and raw hardware evidence to the Domain Runtime Library.
_Avoid_: Channel service when the intent is the channel abstraction, hardware support when product capabilities matter

**Virtual Channel Provider**:
A Zephyr-style implementation of a Virtual Voltage Channel using devicetree-derived configuration, runtime data, and API callbacks.
_Avoid_: Driver when discussing the product-facing channel boundary

**Channel Capability**:
A static board-design ability of a Virtual Voltage Channel, such as on/off, raw output drive, voltage measurement, current measurement, or hardware status. Capabilities are derived from devicetree/Kconfig composition and are not dynamically negotiated at runtime. Calibration surfaces derive from Calibration Mode plus the relevant raw output or measurement capability.
_Avoid_: Inferring capability from C function presence; treating capability as runtime configuration

**Configured Target Voltage**:
The host- or configuration-provided target voltage stored in channel settings.
_Avoid_: Setpoint, ambiguous command wording

**Operational Target Voltage**:
The voltage a channel is currently trying to reach. It can differ from Configured Target Voltage during automatic recovery, such as auto-derating.
_Avoid_: Setpoint when the value may be derated

**Output Drive Level**:
The immediate hardware drive value sent to output hardware, such as a DAC code or PWM duty cycle.
_Avoid_: Output command, setpoint

**Output Enable**:
The runtime gate that allows a channel output to be energized, such as an HV module run/stop signal when the variant has one.
_Avoid_: HW switch, run state

**Output Action**:
A requested output-state transition, such as enable, graceful disable, immediate disable, force output zero, or clamp.
_Avoid_: Mixing output actions with fault-clear commands

**Protection Mode**:
Whether a voltage or current protection is disabled, records only fault history, or applies a protection output action.
_Avoid_: Limit mode when it hides the difference between detection and action

**Protection Output Action**:
The output action applied when a protection event occurs and its Protection Mode applies an action.
_Avoid_: Fault command

**Active Fault Block**:
A current blocking condition that prevents enabling or automatic recovery until cleared according to domain rules.
_Avoid_: Flag when the condition blocks operation

**Fault History**:
The record that a fault event occurred. It remains visible until explicitly cleared and is not the same as an Active Fault Block.
_Avoid_: Latched fault when the condition is historical only

**Safe Band**:
A configured hysteresis margin used before automatic recovery retries. Current recovery uses a below-threshold percentage; voltage recovery uses a percentage band around the target.
_Avoid_: Tolerance when discussing retry eligibility

**Normal Mode**:
The operating mode where channel outputs are explicitly controlled by a remote frontend and protection disables require manual clear/re-enable.
_Avoid_: Manual mode

**Automatic Mode**:
The operating mode where configured channels may auto-start after boot and selected protection events may recover using bounded retry policy.
_Avoid_: Auto mode when formal register names are needed

**Calibration Mode**:
The volatile professional operating mode used during factory manufacturing and service debug. It bypasses the normal calibrated voltage-control loop and exposes raw DAC/ADC control surfaces while hard safety rails remain active. Calibration Mode is not an end-user mode and must not be persisted as a boot mode.
_Avoid_: Factory mode when discussing the domain operating mode, raw debug mode when it hides calibration coefficient workflow

**Calibration Unlock**:
The volatile two-step Modbus guard that must be completed before entering Calibration Mode. It prevents accidental entry by normal tools; it is not cryptographic authentication.
_Avoid_: Password, login, authentication

**Calibration Output Enable**:
The per-channel runtime gate that permits raw DAC output in Calibration Mode. Only one channel may have Calibration Output Enable active at a time.
_Avoid_: Reusing Output Enable when the control path is raw calibration rather than normal product output

**Calibration Commit**:
The per-channel action that persists approved calibration coefficients after factory or service tooling has calculated them externally. It saves calibration coefficients only, not raw debug state or temporary output values.
_Avoid_: Channel save when the intent is specifically to persist calibration coefficients

**Protocol Adapter**:
A frontend-specific translation layer, such as Modbus, that maps protocol requests to protocol-neutral domain commands and snapshots.
_Avoid_: UI when discussing firmware module boundaries

**Frontend Adapter**:
A user- or host-facing adapter, such as Modbus, embedded shell, future CAN/TCP/IP, or local display/buttons, that submits commands to and reads snapshots from the Domain Runtime Library.
_Avoid_: Direct channel-service access

**Runtime Config Snapshot**:
A complete versioned runtime intent published by the Domain Runtime Library for Virtual Channel Providers to apply.
_Avoid_: Partial config update when crossing the domain/channel boundary

**Measurement Snapshot**:
Raw hardware evidence published by a Virtual Channel Provider, including publication generation and measurement timestamp concepts. It is already-published evidence, not a blocking request to acquire new hardware data.
_Avoid_: Domain snapshot when the data has not yet been interpreted by product policy

**Domain Snapshot**:
The host-visible product read model produced by the Domain Runtime Library after applying calibration, freshness, protection, recovery, and status policy.
_Avoid_: Raw measurement snapshot

**Power Supply Service**:
The host-side service abstraction implemented by `psb-svc`; it owns configured board connections and exposes the integrated power supply domain to larger systems, middleware, applications, or system orchestration.
_Avoid_: Treating gRPC or the HTTP gateway as the service boundary, direct Modbus access from system integrators

**Power Supply Service Instance**:
One running `psb-svc` daemon with its own service identity, config, topology file, local API socket, event stream, and board ownership boundary.
_Avoid_: Gateway instance, topology group

**Gateway Process**:
One running host-side HTTP/WebSocket adapter process, such as `psb-gateway`, that exposes browser or remote-client access to a Power Supply Service Instance without owning board runtime state.
_Avoid_: Power Supply Service, service instance

**Service Communication Adapter**:
A host-side transport binding, such as Unix-domain gRPC, D-Bus, Zenoh, ZeroMQ, or a future secured remote gateway, that exposes the Power Supply Service API without owning board runtime policy.
_Avoid_: Duplicating board runtime logic in each transport, confusing this with firmware Frontend Adapter

**Service Write Policy Gate**:
The host-side authorization and policy boundary that every mutating Power Supply Service operation must pass before touching hardware.
_Avoid_: Per-adapter write permission as the final authority

**Serial Bus Owner**:
The single active Modbus master process that currently owns a physical PSB RS485 serial bus port.
_Avoid_: Shared bus access, multiple active tools on one RS485 port

**Topology Authoring Mode**:
A bench, factory, or debug workflow where local tools talk directly to boards through Modbus to scan hardware and produce the shared topology/grouping config file for later deployment.
_Avoid_: Service runtime, production ownership

**Service Runtime Mode**:
A deployed workflow where `psb-svc` loads the authored topology/grouping config and becomes the running source of truth for board state, groups, events, and commands.
_Avoid_: TUI-owned runtime, gateway-owned topology

**Write Ownership Lease**:
A time-limited exclusive permission for one remote/browser Operator Identity to issue mutating commands through a Gateway Process within a Power Supply Service-owned Write Scope.
_Avoid_: Local maintenance permission, gateway-local lock for production ownership

**Lease Participant**:
One active browser tab or session authenticated as the Operator Identity that owns the current Write Ownership Lease.
_Avoid_: Lease owner when the operator identity, not the tab, owns the lease

**Write Scope**:
The target range controlled by a Write Ownership Lease, initially the full Power Supply Service Instance and later possibly a board, Operator Channel Group, or domain.
_Avoid_: Gateway instance when the scope protects `psb-svc` hardware ownership

**Admin Lease Override**:
An audited admin action that force-releases or force-acquires a remote/browser Write Ownership Lease held by another Operator Identity. A reason may be attached but is not required.
_Avoid_: Normal acquire when no conflicting owner exists

**Local Override**:
An audit-only record for a local Unix-socket mutating command accepted while a remote/browser Operator Identity currently holds a Write Ownership Lease. It does not change lease ownership or expiry.
_Avoid_: Lease violation when local policy intentionally allows it, lease takeover

**Operator Channel Group**:
A topology-defined collection of board channels with operator-facing aliases, used to present an end-user workflow view over the underlying board/channel topology.
_Avoid_: Gateway instance, service instance
