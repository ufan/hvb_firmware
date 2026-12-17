# Operating Mode Guide — Normal vs. Automatic

This guide covers `operating_mode`'s two supervised-operation states — **Normal**
and **Automatic** — with a focus on how current protection and recovery policy
behave differently in each. **Calibration mode is out of scope**; it's a
separate, exclusive maintenance state covered in `docs/guide/calibration-theory.md` and `docs/guide/psb-factory-reference.md`.

Related references: `docs/guide/parameter-reference.md` (field-by-field
defaults and units), `docs/guide/modbus-reference.md` (register addresses),
`docs/guide/shell-reference.md` (shell command syntax).

---

## 1. The two modes, in one sentence each

- **Normal** — the channel does exactly what it's told, and nothing more. A
  fault always latches and stays latched until an operator explicitly clears
  it. No autonomous behavior of any kind.
- **Automatic** — the channel still requires an operator to configure it, but
  once configured it can autonomously re-enable itself after a fault, if
  `recovery_policy_mode` says it should.

Everything else — ramping, calibration application, the current-limit trip
condition itself — behaves identically in both modes. The only thing
`operating_mode` changes is **whether a fault is allowed to clear itself**.

---

## 2. What actually happens when you switch modes

`vc_controller_set_operating_mode()` (`lib/voltage_control/vc_controller.c`)
enforces transition safety and applies collective channel side effects:

| Transition | Behavior & Side Effects |
|---|---|
| **Normal → Automatic** | **Rejected (`VC_ERR_UNSAFE_STATE` / Modbus `0x03`) if any channel on the board has an active fault** (`active_fault_cause != 0`), preventing a fault latched in Normal mode from silently riding along into Automatic recovery eligibility. When no channel is faulted, every channel configured to run — non-zero `configured_target_voltage` on DAC channels (`CH_CAP_RAW_OUTPUT_DRIVE`), or `configured_output_enabled == true` on switchable fixed-voltage channels (`!CH_CAP_RAW_OUTPUT_DRIVE`, e.g. `jw_lvb` CH1–CH9) — is auto-enabled (`VC_OUTPUT_ACTION_ENABLE`). |
| **Automatic → Normal** | **Always allowed regardless of fault state**, providing an unconditional safe retreat to fully supervised mode. Every channel receives `VC_OUTPUT_ACTION_DISABLE_GRACEFUL` — DAC outputs ramp down to `0 V` and turn off, and switchable fixed-voltage outputs turn off (locked always-on channels lacking `CH_CAP_OUTPUT_ENABLE`, such as `jw_lvb` CH0, ignore host disable commands). Automatic mode never leaves a controllable output running after stepping back to Normal. |
| **Calibration → Normal / Automatic** | Resets all channels out of `CalibrationOutput` to `DisabledSafe` first; if restoring `Automatic`, non-faulted channels that want output (`configured_target_voltage != 0` on DAC channels or `configured_output_enabled == true` on fixed-voltage channels) are then auto-enabled. Entering `Normal` performs no auto-enable — you always explicitly send `Output Action = Enable` yourself. |

> **System-wide fault gate note:** The `Normal → Automatic` check is board-wide (any single faulted channel blocks the mode switch for the entire board), even though `recovery_policy_mode` is configured per channel. Operators must clear active faults (`Fault Command = Clear Active`) before entering Automatic mode.

---

## 3. Current protection — the trip condition (same in both modes)

Protection is armed per channel via three fields, all part of
`vc_channel_config`:

| Field | Meaning |
|---|---|
| `current_protection_mode` | `DISABLED` \| `FLAG_ONLY` \| `APPLY_OUTPUT_ACTION` |
| `current_protection_output_action` | What to do when it fires, if mode is `APPLY_OUTPUT_ACTION`: `DISABLE_GRACEFUL` \| `DISABLE_IMMEDIATE` \| `DISABLE_FORCE` |
| `current_limit_threshold` | Trip point in `10^CURRENT_UNIT_EXP A/LSB` (`jw_hvb` default: `10000` × `0.1 nA` = `1000 nA`; `jw_lvb` default: `6000` × `1 mA` = `6 A`) |

The trip condition itself has **no hysteresis**:

```c
if (measured_current > current_limit_threshold) { /* fault fires */ }
```

`current_safe_band_pct` is a completely separate concept — it never affects
*whether* a fault trips, only whether the channel is currently considered
*safe enough to clear*:

```c
safe_to_clear = measured_current <= current_limit_threshold × (100 − current_safe_band_pct) / 100
```

Both `FLAG_ONLY` and `APPLY_OUTPUT_ACTION` record the trip in
`fault_history_cause`. Only `APPLY_OUTPUT_ACTION` also sets
`active_fault_cause` and actually disables the output — `FLAG_ONLY` is
observation-only by design.

**Evaluation is sample-driven, never write-driven.** Protection is checked
exactly once — inside `vc_channel_consume_current()`, whenever a fresh
current sample arrives. It is *not* re-evaluated when you write
`current_protection_mode`, `..._output_action`, or `..._threshold`. This
matters because those three fields arrive as three separate Modbus register
writes: if protection re-evaluated on every individual write, an
in-flight reconfiguration could trip against a stale, half-updated
combination. Config writes now always land as a complete, consistent set
before the next evaluation happens.

---

## 4. Recovery policy — what differs between Normal and Automatic

`recovery_policy_mode` (per channel) only has an effect **in Automatic
mode**. In Normal mode, every fault latches and stays latched, full stop,
regardless of this setting.

| Policy | Normal mode | Automatic mode |
|---|---|---|
| `MANUAL_LATCH` (default) | Latches; manual clear required | Latches; manual clear required (identical to Normal) |
| `NEVER_RETRY` | Latches; manual clear required | Same as `MANUAL_LATCH` in this implementation |
| `AUTO_RETRY` | Latches; manual clear required | After `auto_retry_delay` seconds *and* once `measured_current` is back within the safe band, clears the fault and ramps back to `configured_target_voltage` |
| `AUTO_DERATE_RETRY` | Latches; manual clear required | Same as `AUTO_RETRY`, but each retry targets `configured_target_voltage − (attempt_number × auto_derate_step)`. Reaching zero or below exhausts immediately instead of retrying at an invalid target |

Only `VC_FAULT_CURRENT` is ever auto-recoverable. Hardware, interlock,
measurement, and stale-data faults always require a manual clear in *both*
modes — there is only ever a "safe now?" check for current faults (the
current safe-band), so nothing else has a defined condition under which
auto-retry could safely proceed.

**Retry accounting** uses a sliding window, not a simple counter:

- Each retry attempt is timestamped. Attempts older than `auto_retry_window`
  seconds age out and stop counting.
- If the next retry would exceed `auto_retry_max_count` attempts still inside
  the window, the channel latches with `VC_FAULT_RETRY_EXHAUST` added to the
  fault cause — this combination specifically means *"auto-retry gave up,"*
  not *"still faulted, a retry is still coming."*
- Because the window ages out on its own, `auto_retry_count` naturally
  returns to 0 if the channel runs cleanly for longer than the window —
  there's no separate "reset" action needed.

---

## 5. Channel state machine

![Channel state machine](assets/operating-mode-channel-states.png)

The states relevant to Normal/Automatic operation (Calibration's own state is
omitted — it's a separate, exclusive mode entered only via the calibration
unlock sequence):

- **DisabledSafe** — output off, DAC commanded to 0, hardware fully
  de-energized. Entry state after init, after `DisableForce`, and after a
  graceful ramp-to-zero completes.
- **DisabledHvOn** — output off but the HV stage's hardware enable is left
  on, commanding 0 V. Entered by `DisableImmediate` — a faster stop than
  graceful, but not a full hardware cutoff like `DisableForce`.
- **Ramping** — output enabled, `operational_target_voltage` moving toward a
  target. This single state covers three distinct intents: ramping up to a
  newly configured target, ramping down to zero for a graceful disable, and
  ramping to a (possibly derated) target during an automatic retry.
- **EnabledHolding** — output enabled, steady at target.
- **FaultLatched** — `active_fault_cause` is set. The only ways out are a
  manual Clear Active command, or (Automatic mode only) the recovery flow.
- **RetryCooldown** — waiting for `auto_retry_delay` to elapse and the
  current safe-band condition to be met before attempting a retry. **Only
  reachable in Automatic mode** — this is the one state Normal mode never
  enters.

**`Configured Target Voltage = 0` vs. `Output Action = Disable Graceful`:**
Writing `Configured Target Voltage = 0` while enabled ramps the output down to
`0 V` and leaves the channel in **`EnabledHolding`** (`output_enabled == true`,
HV stage enabled at `0 V`, ready to ramp up immediately when a non-zero target
is written). By contrast, `Output Action = Disable Graceful` ramps down to
`0 V`, **clears `output_enabled`**, transitions to **`DisabledSafe`**
(de-energizing the HV stage), and **preserves `Configured Target Voltage`** for
the next `Enable`.

---

## 6. Fault handling walkthrough

### Normal mode: fault always requires a manual clear

![Normal mode fault sequence](assets/operating-mode-normal-fault.png)

The `tick_recovery()` step (`lib/voltage_control/vc_channel.c`) checks the
current operating mode first, before anything else. In Normal mode, that
check fails immediately and the function returns — no cooldown state is ever
entered, no retry is ever attempted, regardless of what
`recovery_policy_mode` is configured to. The channel sits in `FaultLatched`
until an operator sends `Fault Command = Clear Active` (rejected if still
unsafe) followed by `Output Action = Enable`.

### Automatic mode: `AUTO_RETRY` / `AUTO_DERATE_RETRY` can self-heal

![Automatic mode fault sequence](assets/operating-mode-automatic-fault.png)

Same trip, same `FaultLatched` entry — but on the very next
`tick_recovery()` call, the mode check now passes. The channel moves into
`RetryCooldown`, counts down `auto_retry_delay`, then polls the safe-band
condition every tick until it's satisfied. Once safe, it checks the sliding
window: if a retry slot remains, it clears the fault, computes the (possibly
derated) target, and re-enables — driven by the *same* `vc_channel_tick_ramp()`
machinery as any other enable, so a recovery is a normal graceful ramp-up,
not an instant jump. If no slot remains, it latches with
`VC_FAULT_RETRY_EXHAUST` instead, and stays there — Automatic mode does not
retry forever.
