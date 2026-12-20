# Ubiquitous Language

## Board family and variants

| Term | Definition | Aliases to avoid |
| --- | --- | --- |
| **Voltage-Control Board** | A Jianwei board that controls one or more voltage output channels and reports voltage/current telemetry. | HVB when referring to the whole product family |
| **HVB Variant** | The current Jianwei high-voltage board variant used as the first implementation of the voltage-control architecture. | Treating HVB as the whole architecture |
| **Variant Profile** | A board-specific description of channel count, ranges, precision, safety capabilities, and hardware bindings. | Board config, hardware config when discussing product capabilities |
| **Channel** | One independently controlled voltage output path with its own target, telemetry, protection settings, and runtime state. | Output, rail, module when independence matters |


## Runtime architecture

| Term | Definition | Aliases to avoid |
| --- | --- | --- |
| **Domain Runtime Library** | The Zephyr-native reusable product-policy library that owns voltage-control modes, validation, ramping, protection, recovery, calibration policy, persistence semantics, and host-visible snapshots. | Zephyr-free domain, protocol domain, app framework |
| **Virtual Voltage Channel** | A board-variant-provided abstraction for one controllable voltage channel that exposes channel capabilities and raw hardware evidence to the Domain Runtime Library. | Channel service when the intent is the channel abstraction, hardware support when product capabilities matter |
| **Virtual Channel Provider** | A Zephyr-style implementation of a Virtual Voltage Channel using devicetree-derived configuration, runtime data, and API callbacks. | Driver when discussing the product-facing channel boundary |
| **Channel Capability** | A static board-design ability of a Virtual Voltage Channel, such as on/off, raw output drive, voltage measurement, current measurement, or hardware status. Capabilities are derived from devicetree/Kconfig composition and are not dynamically negotiated at runtime. Calibration surfaces derive from Calibration Mode plus the relevant raw output or measurement capability. | Inferring capability from C function presence; treating capability as runtime configuration |
| **Frontend Adapter** | A user- or host-facing adapter that reads and writes Semantic Registers through the Register Catalog. | Direct channel-service access or private module-state access |
| **Runtime Config Snapshot** | A complete versioned runtime intent published by the Domain Runtime Library for Virtual Channel Providers to apply. | Partial config update when crossing the domain/channel boundary |
| **Measurement Snapshot** | Raw hardware evidence published by a Virtual Channel Provider, including publication generation and measurement timestamp concepts. It is already-published evidence, not a blocking request to acquire new hardware data. | Domain snapshot when the data has not yet been interpreted by product policy |
| **Semantic Register** | A protocol-neutral, typed, externally meaningful value or operation identified by module, instance, and field. | A Modbus wire address or an arbitrary private field |
| **Register Catalog** | The firmware-wide static catalog that describes Semantic Registers and routes reads and owner-mediated writes to canonical module state. | A copied Modbus holding/input array |
| **Register View** | An adapter-specific mapping from external addresses or controls to Semantic Registers, such as the Modbus v4 map. | Canonical product state |
| **Register Handle** | A static descriptor reference used by a Register View to access a known Semantic Register without repeating an ID lookup. | Runtime registration or a copied register value |
| **Presentation Snapshot** | An aggregate assembled on demand for display or compatibility. It is not canonical storage and does not promise one generation across all fields. | A periodically copied read model |

## Host service integration

| Term | Definition | Aliases to avoid |
| --- | --- | --- |
| **Power Supply Service** | The host-side service abstraction implemented by `psb-svc`; it owns configured board connections and exposes the integrated power supply domain to larger systems, middleware, applications, or system orchestration. | Treating gRPC or the HTTP gateway as the service boundary, direct Modbus access from system integrators |
| **Power Supply Service Instance** | One running `psb-svc` daemon with its own service identity, config, topology file, local API socket, event stream, and board ownership boundary. | Gateway instance, topology group, process when the hardware ownership boundary matters |
| **Gateway Process** | One running host-side HTTP/SSE adapter process, such as `psb-gateway`, that exposes browser or remote-client access to a Power Supply Service Instance without owning board runtime state. | Power Supply Service, service instance |
| **Service Communication Adapter** | A host-side transport binding, such as Unix-domain gRPC, D-Bus, Zenoh, ZeroMQ, or a future secured remote gateway, that exposes the Power Supply Service API without owning board runtime policy. | Duplicating board runtime logic in each transport, confusing this with firmware Frontend Adapter |
| **Service Write Policy Gate** | The host-side authorization and policy boundary that every mutating Power Supply Service operation must pass before touching hardware. | Per-adapter write permission as the final authority |
| **Serial Bus Owner** | The single active Modbus master process that currently owns a physical PSB RS485 serial bus port. | Shared bus access, multiple active tools on one RS485 port |
| **Topology Authoring Mode** | A bench, factory, or debug workflow where local tools talk directly to boards through Modbus to scan hardware and produce the shared topology/grouping config file for later deployment. | Service runtime, production ownership |
| **Service Runtime Mode** | A deployed workflow where `psb-svc` loads the authored topology/grouping config and becomes the running source of truth for board state, groups, events, and commands. | TUI-owned runtime, gateway-owned topology |
| **Operator Identity** | The authenticated human or integration client identity attached to remote gateway requests and propagated into service command audit records. | API key when the key only proves possession, browser session when the person/client identity is meant |
| **Credential Type** | Whether an Operator Identity credential represents one accountable principal (`individual`) or a deliberately shared credential (`shared`) with weaker attribution. | Inferring audit semantics from the operator ID string |
| **Operator Role** | A deployment-defined permission set assigned to an Operator Identity, such as viewer, operator, maintainer, or administrator. | UI mode, login type |
| **Write Ownership Lease** | A time-limited exclusive permission for one remote/browser Operator Identity to issue mutating commands through a Gateway Process within a Power Supply Service-owned Write Scope. | Local maintenance permission, lock when duration/owner/scope are not explicit, gateway-local lock for production ownership |
| **Lease Participant** | One active browser tab or session authenticated as the Operator Identity that owns the current Write Ownership Lease. | Lease owner when the operator identity, not the tab, owns the lease |
| **Write Scope** | The target range controlled by a Write Ownership Lease, initially the full Power Supply Service Instance and later possibly a board, Operator Channel Group, or domain. | Global lock when narrower scopes are being discussed, gateway instance when the scope protects `psb-svc` hardware ownership |
| **Admin Lease Override** | An audited admin action that force-releases or force-acquires a remote/browser Write Ownership Lease held by another Operator Identity. A reason may be attached but is not required. | Normal acquire when no conflicting owner exists |
| **Local Override** | An audit-only record for a local Unix-socket mutating command accepted while a remote/browser Operator Identity currently holds a Write Ownership Lease. It does not change lease ownership or expiry. | Lease violation when local policy intentionally allows it, lease takeover |
| **Command Audit Record** | A durable or journald-captured record of a requested mutating service command, including identity, role, target, result, timestamp, and reason. | Log line when the record is part of the stable audit contract |

## Voltage control state

| Term | Definition | Aliases to avoid |
| --- | --- | --- |
| **Configured Target Voltage** | The host- or configuration-provided target voltage stored in channel settings. | Setpoint, output command |
| **Operational Target Voltage** | The voltage a channel is currently trying to reach. | Setpoint when the value may be derated |
| **Output Drive Level** | The immediate hardware drive value sent to output hardware, such as a DAC code or PWM duty cycle. | Output command, setpoint |
| **Output Enable** | The runtime gate that allows a channel output to be energized when the variant has such a control. | HW switch, run state |
| **Output Action** | A requested output-state transition such as enable, graceful disable, immediate disable, force output zero, or clamp. | Channel command when it mixes fault clearing, protection action when context matters |

## Protection and recovery

| Term | Definition | Aliases to avoid |
| --- | --- | --- |
| **Protection Mode** | Whether voltage or current protection is disabled, records Fault History only, or applies a Protection Output Action. | Limit mode |
| **Protection Output Action** | The Output Action applied when a protection event occurs and its Protection Mode applies an action. | Fault command |
| **Active Fault Block** | A current blocking condition that prevents enabling or automatic recovery until cleared according to domain rules. | Flag, latched flag |
| **Fault History** | A record that a fault event occurred and remains visible until explicitly cleared. | Latched fault when the condition is historical only |
| **Safe Band** | A configured hysteresis margin used before automatic recovery retries. | Tolerance when discussing retry eligibility |
| **Recovery Policy Mode** | The system-wide automatic recovery behavior selected for Automatic Mode. | Retry mode when it ignores Normal Mode behavior |

## Operating modes and protocols

| Term | Definition | Aliases to avoid |
| --- | --- | --- |
| **Normal Mode** | The operating mode where channel outputs are explicitly controlled by a remote frontend and protection disables require manual clear/re-enable. | Manual mode |
| **Automatic Mode** | The operating mode where configured channels may auto-start after boot and selected protection events may recover using bounded retry policy. | Auto mode when formal register names are needed |
| **Calibration Mode** | The volatile professional operating mode used during factory manufacturing and service debug. It bypasses the normal calibrated voltage-control loop and exposes raw DAC/ADC control surfaces while hard safety rails remain active. Calibration Mode is not an end-user mode and must not be persisted as a boot mode. | Factory mode when discussing the domain operating mode, raw debug mode when it hides calibration coefficient workflow |
| **Calibration Unlock** | The volatile two-step Modbus guard that must be completed before entering Calibration Mode. It prevents accidental entry by normal tools; it is not cryptographic authentication. | Password, login, authentication |
| **Calibration Output Enable** | The per-channel runtime gate that permits raw DAC output in Calibration Mode. Only one channel may have Calibration Output Enable active at a time. | Reusing Output Enable when the control path is raw calibration rather than normal product output |
| **Calibration Commit** | The per-channel action that persists approved calibration coefficients after factory or service tooling has calculated them externally. It saves calibration coefficients only, not raw debug state or temporary output values. | Channel save when the intent is specifically to persist calibration coefficients |
| **Calibration Certificate** | The traceable single-page A4 PASS/FAIL PDF report and companion `.json` / `batch_ledger.csv` record produced by `psb-calib` after closed-loop self-test verification. | Ad-hoc terminal screenshot, unsigned raw log |
| **Production Calibration Fixture (`JW_HVB_CAL_FIXTURE`)** | The dedicated test/calibration fixture exposing shrouded 4 mm isolated jacks (`J_HI0`/`J_GND0`, `J_HI1`/`J_GND1` wired to `GND1`, never `TP6`) and switched HV loads (`SW_LOAD0`/`SW_LOAD1`) for hands-free batch `jw_hvb` calibration (`ref/jw_hvb/cal_fixture_design.md`). | Direct mainboard handheld probe touching SMD pads or `TP6` |
| **Protocol Adapter** | A frontend-specific translation layer that maps protocol requests to protocol-neutral domain commands and snapshots. | UI when discussing firmware module boundaries |
| **Modbus Adapter** | The Protocol Adapter that maps Modbus registers and exceptions to voltage-control domain operations. | Modbus domain, Modbus business logic |
| **Active Modbus Configuration** | The slave address and baud rate currently used by the live Modbus server. Technician shell changes may alter it immediately. | Current config when it is unclear whether current means live or stored |
| **Next-Boot Modbus Configuration** | The validated, persisted slave address and baud rate that Modbus FC03 exposes and the firmware activates only after software reset or power cycle. | Pending config, saved config |
| **Compiled Modbus Defaults** | The product-default Modbus slave address and baud rate derived from Kconfig. | Hardcoded defaults when values are build-configurable |
| **System Reset** | A delayed system-level cold reboot requested through the system module. It is not a voltage-control domain parameter action and has no channel scope. | VC reset, channel reset, parameter reset when reboot is intended |
| **Board Environment Sensor** | An optional onboard PCB temperature/humidity sensor managed by `lib/sys_status/` (`CONFIG_SYS_STATUS_BOARD_ENV`, `board-env-sensor` DT alias), advertised by `SYS_CAP_ENV_SENSOR` (`0x0002`) at System Input offsets 6–7. | External sensor, chamber sensor |
| **External Environment Monitor** | The standalone optional firmware module `lib/env_monitor/` (`REG_MODULE_ENV_MONITOR = 4`, `ext-env-sensor` DT alias, e.g. external BME280 on `jw_hvb@B`) that polls external temperature, humidity, and pressure on its own workqueue with hot-plug/brownout re-probe and `EXT_ENV_POLL_INTERVAL` control (`0` = paused, `1..3600 s`), advertised by `SYS_CAP_EXT_ENV_SENSOR` (`0x0008`). | Board temp/humidity sensor, `sys_status` sensor |

## Relationships

- A **Voltage-Control Board** has one **Variant Profile**.
- A **Variant Profile** defines zero or more addressable **Channels**.
- A **Channel** has one **Configured Target Voltage** and one **Operational Target Voltage**.
- A **Channel** may have an **Output Enable** if the **Variant Profile** provides a separate enable control.
- A **Channel** may have a **Calibration Output Enable**, which is distinct from the normal **Output Enable** and only valid in **Calibration Mode**. Only one channel may have **Calibration Output Enable** active at a time.
- An **Output Action** changes runtime output state but does not change **Configured Target Voltage** unless the host writes that setting directly.
- **Output Actions** are rejected while in **Calibration Mode**; raw output is controlled via **Calibration Output Enable** instead.
- A **Protection Mode** determines whether a protection event records only **Fault History** or applies a **Protection Output Action**.
- An **Active Fault Block** blocks enable/retry; **Fault History** records that an event happened.
- **Automatic Mode** may retry selected future faults according to **Recovery Policy Mode**; **Normal Mode** always requires manual clear/re-enable after blocking protection events.
- **Calibration Mode** requires **Calibration Unlock** before entry. Hard safety rails remain active, but calibrated protection is bypassed while coefficients may be incomplete.
- A **Calibration Commit** persists calibration coefficients per channel; it does not save raw debug state, temporary output values, or the **Calibration Mode** operating state itself.
- A **Protocol Adapter** translates frontend-specific representations into domain operations without owning product behavior.
- A **Frontend Adapter** uses the **Domain Runtime Library** and must not call a **Virtual Channel Provider** directly.
- A **Virtual Voltage Channel** advertises **Channel Capabilities** to the **Domain Runtime Library**.
- A **Measurement Snapshot** is raw evidence from a **Virtual Channel Provider**; calibrated and policy-derived values are separate **Semantic Registers** owned by the Domain Runtime Library.
- Frontend Adapters access externally meaningful state through the **Register Catalog** and implement protocol-specific **Register Views**.
- Semantic Register module IDs identify the canonical state owner. Voltage-control module-wide registers use the global instance; channel registers use instances 0 through 15.
- Register Views keep static **Register Handles**. Generic Semantic Register ID lookup is reserved for diagnostics and infrequent dynamic access.
- A **Runtime Config Snapshot** is published as a complete versioned intent, not as partial field updates.
- A **Service Communication Adapter** exposes the host-side **Power Supply Service** and must not duplicate board runtime ownership or bypass the **Service Write Policy Gate**.
- A physical PSB RS485 bus port has one **Serial Bus Owner** at a time. In **Service Runtime Mode**, the owner is `psb-svc`; in **Topology Authoring Mode**, the owner may be a local direct-Modbus TUI/GUI/CLI tool.
- **Topology Authoring Mode** may use direct Modbus access through the demo TUI/GUI/CLI to generate config files; **Service Runtime Mode** uses `psb-svc` as the only live owner of the configured hardware.
- A config file generated in **Topology Authoring Mode** becomes the initial truth for **Service Runtime Mode** only after it is deployed or loaded by `psb-svc`.

## Host topology and grouping

| Term | Definition | Aliases to avoid |
| --- | --- | --- |
| **Board Nickname** | A user-defined topology name for one board. It is unique within a topology and remains the stable board identity when a board moves to another bus or slave ID. | Board alias when the value identifies a physical board in the topology |
| **Board Channel ID** | The canonical hardware-facing identity of a board channel, written as `board_nickname/CHn`, where `CHn` is the channel index reported by firmware. | Channel alias when the UI is in board/topology context |
| **Group Name** | A user-defined operator-facing channel group name. It is unique within a topology. | Board group when the grouping is end-user workflow, not hardware topology |
| **Operator Channel Group** | A topology-defined collection of board channels with operator-facing aliases, used to present an end-user workflow view over the underlying board/channel topology. | Gateway instance, service instance |
| **Group Channel Alias** | A user-defined operator-facing channel name that is unique within its group and stored on the group channel membership. | Board channel alias |
| **Group Channel ID** | The canonical operator-facing identity of a grouped channel, written as `group_name/alias`. | Global alias when the group name is needed for uniqueness |

## Example dialogue

> **Dev:** "If the host writes **Configured Target Voltage** to 0, is that the same as **Disable Graceful**?"

> **Domain expert:** "No. Writing **Configured Target Voltage** to 0 asks the channel to ramp toward 0 V, but it does not explicitly clear **Output Enable**. **Disable Graceful** ramps down and then disables **Output Enable**."

> **Dev:** "During **Automatic Mode** recovery, why do we also expose **Operational Target Voltage**?"

> **Domain expert:** "Because auto-derating may lower the **Operational Target Voltage** while the **Configured Target Voltage** remains unchanged for future enables."

> **Dev:** "If protection is **Flag Only**, does it create an **Active Fault Block**?"

> **Domain expert:** "No. It records **Fault History** only. An **Active Fault Block** is reserved for conditions that block enable or retry."

> **Dev:** "Can the **Modbus Adapter** clear unsafe hardware directly?"

> **Domain expert:** "No. The **Modbus Adapter** translates register writes into domain operations; the **Domain Runtime Library** protection policy decides whether a fault clear or output action is allowed."

> **Dev:** "Can a field tech change calibration coefficients while in **Normal Mode**?"

> **Domain expert:** "No. Calibration coefficient writes are rejected unless the domain is in **Calibration Mode**. The host must complete the two-step **Calibration Unlock**, enter **Calibration Mode**, write the coefficients, and then issue a **Calibration Commit** to persist them."

> **Dev:** "Does **Calibration Output Enable** mean a channel's normal output is active?"

> **Domain expert:** "No. **Calibration Output Enable** is a separate raw control gate that only exists in **Calibration Mode**. Normal **Output Actions** are rejected while in **Calibration Mode**, and **Calibration Output Enable** is cleared on exit."

> **Dev:** "Can the embedded shell sample a **Virtual Voltage Channel** directly for debugging?"

> **Domain expert:** "No. The shell is a **Frontend Adapter**. It reads **Semantic Registers** or writes commands through the **Register Catalog**; only the **Domain Runtime Library** talks to **Virtual Channel Providers**."

> **Dev:** "Why keep a **Measurement Snapshot** when measurements are exposed through the **Register Catalog**?"

> **Domain expert:** "A **Measurement Snapshot** is raw evidence with generation and timestamp. Calibrated product values are separate **Semantic Registers** owned by the Domain Runtime Library after policy has been applied."

## Flagged ambiguities

- "Setpoint" was used for several concepts; use **Configured Target Voltage**, **Operational Target Voltage**, or **Output Drive Level** depending on whether the value is stored configuration, runtime target, or immediate hardware drive.
- "Output command" was ambiguous; use **Output Action** for transitions and **Output Drive Level** for the immediate hardware drive value.
- "HW Switch" and "SW Switch" came from the old Modbus model; use **Output Enable** for the runtime gate and **Output Action** for enable/disable requests.
- "Flag" was ambiguous between historical telemetry and blocking state; use **Fault History** for recorded events and **Active Fault Block** for blocking conditions.
- "Limit mode" hid two decisions; use **Protection Mode** for detection behavior and **Protection Output Action** for the output-state response.
- "Active channel" and "unsupported channel" should not be separate protocol concepts in the initial implementation; unsupported access returns Modbus illegal address.
- "Factory mode" was used for **Calibration Mode**; use **Calibration Mode** for the domain operating mode to distinguish it from any higher-level factory test orchestrator.
- "Password" or "login" were used for the unlock sequence; use **Calibration Unlock** since the guard is not cryptographic authentication but a two-step accidental-entry barrier. The unlock is volatile and self-clearing.
- "Channel save" was used for persisting coefficients; use **Calibration Commit** when the intent is specifically to persist calibration coefficients, not general channel configuration.
- "Channel service" was overloaded between product policy and board hardware abstraction; use **Domain Runtime Library** for policy and **Virtual Voltage Channel** or **Virtual Channel Provider** for the board-implemented channel boundary.
- "Snapshot" was ambiguous; use **Measurement Snapshot** for raw channel evidence and **Presentation Snapshot** only for an on-demand aggregate.
- "Frontend" should refer to user/host interaction surfaces; use **Frontend Adapter** for Modbus, shell, future CAN/TCP/IP, or local display/buttons.
- "Alias" is ambiguous in host tools. In topology and board dashboards, use **Board Channel ID**. In group dashboards, use **Group Channel Alias** or **Group Channel ID**.
