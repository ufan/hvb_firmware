# C API Reference — Voltage Control Domain Library

## Architecture

```
Host (Modbus / Shell / CAN)
        │
        ▼
  reg_read() / reg_write()          ← Register Catalog (public API)
        │
        ├── read: mutex-locked copy from vc_controller / vc_channel state
        └── write: builds vc_runtime_command → msgq → worker thread
                │
                ▼
  Runtime Worker Thread             ← vc_runtime.c (command queue + tick)
        │
        ▼
  vc_controller                     ← vc_controller.c (modes, channels, calibration)
        │
        ▼
  vc_channel[]                      ← vc_channel.c (SMF state machine per channel)
        │
        ▼
  vc_channel_api (vtable)           ← vc_channel_api.h (hardware abstraction)
        │
        ▼
  hvb_vc_channel / lvb_vc_channel / stub  ← driver implementations
```

**Data flow:**
- Writes: `reg_write(id, value, timeout)` → `vc_catalog_write()` → builds `vc_runtime_command` → `k_msgq_put` → worker thread → `vc_runtime_dispatch_command()` → controller → channel → API vtable → hardware. Caller blocks until processed.
- Reads: `reg_read(id, &value)` → `vc_catalog_read()` → `k_mutex_lock(&runtime->lock)` → copy from controller/channel state → non-blocking return.
- The register catalog (`lib/reg_store/reg_catalog.c`) maps protocol wire addresses to semantic register IDs and dispatches through owner vtables.

**Thread model:** Single worker thread owns all mutable state. Writes block until the worker thread processes the command. Reads copy state under a mutex — non-blocking.

## Facade API (`vc.h`)

The top-level VC API has three lifecycle functions. All domain interaction after init goes through the Register Catalog.

```c
#include "voltage_control/vc.h"
```

Required Kconfig: `CONFIG_VC_RUNTIME=y`

### Lifecycle

```c
#include "voltage_control/vc.h"

int main(void)
{
    /* 1. Init — builds singleton from DTS vc_controller node,
     *    auto-loads persisted config from NVS, starts worker thread. */
    struct vc_ctx *ctx = vc_init();
    if (!ctx) {
        return -1;
    }

    /* 2. Start hardware sampling (ADC loop on each channel) */
    vc_ctx_start(ctx);

    /* 3. Use register catalog for reads/writes */
    /* ... */

    /* 4. Optional: tear down */
    vc_destroy(ctx);
    return 0;
}
```

| Function | Description |
|----------|-------------|
| `struct vc_ctx *vc_init(void)` | Build singleton from DTS. Auto-loads persisted config from NVS. Returns NULL on failure. |
| `void vc_destroy(struct vc_ctx *ctx)` | Stop worker thread and release context. |
| `enum vc_status vc_ctx_start(struct vc_ctx *ctx)` | Start async hardware sampling on all channels. Call once after `vc_init()`. |

## Register Catalog API

The primary API for reading and writing domain state. Defined in `include/reg_store/reg_catalog.h`. All frontends (Modbus, shell, future CAN) use this.

### Core Functions

```c
#include "reg_store/reg_catalog.h"

/* Read a register by semantic ID. Non-blocking. */
enum reg_status reg_read(reg_id_t id, union reg_value *out);

/* Write a register by semantic ID. Blocks until worker thread processes. */
enum reg_status reg_write(reg_id_t id, union reg_value value,
                          k_timeout_t timeout);

/* Look up a register descriptor by semantic ID. */
const struct reg_descriptor *reg_describe(reg_id_t id);

/* Read/write via descriptor handle (avoids repeated lookups). */
enum reg_status reg_handle_read(reg_handle_t handle, union reg_value *out);
enum reg_status reg_handle_write(reg_handle_t handle, union reg_value value,
                                 k_timeout_t timeout);
```

### Semantic Register IDs

Register IDs encode module, channel instance, and field into a single `uint32_t`:

```c
#define REG_ID(module, instance, field) \
    ((((reg_id_t)(module) & 0xffU) << 24) |  \
     (((reg_id_t)(instance) & 0xffU) << 16) |  \
     ((reg_id_t)(field) & 0xffffU))

#define REG_ID_MODULE(id)   (((id) >> 24) & 0xffU)
#define REG_ID_INSTANCE(id) (((id) >> 16) & 0xffU)
#define REG_ID_FIELD(id)    ((id) & 0xffffU)
```

Convenience macros for semantic register IDs (`include/reg_store/reg_schema.h`; wire-address constants live in `include/reg_store/reg_map.h`):

```c
#include "reg_store/reg_schema.h"

// Per-channel VC register: REG_VC_ID(channel, REG_VC_FIELD_*)
// Global VC register:      REG_VC_GLOBAL_ID(REG_VC_GLOBAL_FIELD_*)
// System status register:  REG_SYS_STATUS_ID(REG_SYS_STATUS_FIELD_*)
// Modbus adapter register: REG_MODBUS_ID(REG_MODBUS_FIELD_*)
// Env monitor register:    REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_*)  /* REG_MODULE_ENV_MONITOR = 4 */
```

### Register Value Union

```c
union reg_value {
    uint16_t u16;
    int16_t  s16;
    uint32_t u32;
    int32_t  s32;
    bool     boolean;
};
```

### Status Codes

```c
enum reg_status {
    REG_OK              =  0,
    REG_NOT_FOUND       = -1,  // No descriptor for this ID
    REG_INVALID_ARGUMENT = -2,
    REG_INVALID_VALUE   = -3,
    REG_READ_ONLY       = -4,
    REG_WRITE_ONLY      = -5,
    REG_UNSUPPORTED     = -6,  // Channel or capability not available
    REG_BUSY            = -7,
    REG_IO_ERROR        = -8,
};
```

### Example: Read Channel Voltage

```c
union reg_value val;
enum reg_status st = reg_read(REG_VC_ID(0, REG_VC_FIELD_MEASURED_VOLTAGE), &val);
if (st == REG_OK) {
    int32_t voltage_mV = val.s32;  // 10^VOLTAGE_UNIT_EXP V/LSB (1 mV/LSB default)
}
```

### Example: Set Channel Target

```c
union reg_value val = { .s32 = 500000 };  // 500.000 V (500000 × 1 mV)
enum reg_status st = reg_write(
    REG_VC_ID(0, REG_VC_FIELD_CFG_TARGET_VOLTAGE),
    val, K_SECONDS(1));
```

## Runtime Command API (Direct)

For internal use when the register catalog is not desired. Defined in `include/voltage_control/vc_runtime.h`.

```c
#include "voltage_control/vc_runtime.h"

/* Submit a raw command. Blocks until worker thread processes it. */
enum vc_status vc_runtime_submit_command(struct vc_runtime *runtime,
                                         const struct vc_runtime_command *cmd,
                                         k_timeout_t timeout);

/* Convenience wrappers: */
enum vc_status vc_runtime_set_operating_mode(struct vc_runtime *runtime,
                                             enum vc_operating_mode mode,
                                             k_timeout_t timeout);
enum vc_status vc_runtime_set_system_field(struct vc_runtime *runtime,
                                           enum vc_config_field field,
                                           uint16_t value, k_timeout_t timeout);
enum vc_status vc_runtime_set_channel_field(struct vc_runtime *runtime,
                                            uint8_t channel,
                                            enum vc_config_field field,
                                            uint16_t value, k_timeout_t timeout);
enum vc_status vc_runtime_set_channel_cal_field(struct vc_runtime *runtime,
                                                uint8_t channel,
                                                enum vc_cal_field field,
                                                uint16_t value, k_timeout_t timeout);
```

### Command Structure

```c
enum vc_runtime_command_type {
    VC_RUNTIME_CMD_SET_OPERATING_MODE = 0,
    VC_RUNTIME_CMD_OUTPUT_ACTION,
    VC_RUNTIME_CMD_FAULT_COMMAND,
    VC_RUNTIME_CMD_CALIBRATION_UNLOCK,
    VC_RUNTIME_CMD_CALIBRATION_OUTPUT_ENABLE,
    VC_RUNTIME_CMD_CALIBRATION_RAW_DAC,
    VC_RUNTIME_CMD_CALIBRATION_SAMPLE,
    VC_RUNTIME_CMD_CALIBRATION_COMMIT,
    VC_RUNTIME_CMD_CALIBRATION_EXIT,
    VC_RUNTIME_CMD_SYSTEM_PARAM_ACTION,
    VC_RUNTIME_CMD_CHANNEL_PARAM_ACTION,
    VC_RUNTIME_CMD_SET_SYSTEM_FIELD,
    VC_RUNTIME_CMD_SET_CHANNEL_FIELD,
    VC_RUNTIME_CMD_SET_CHANNEL_CAL_FIELD,
};

struct vc_runtime_command {
    enum vc_runtime_command_type type;
    uint8_t channel;
    union {
        enum vc_operating_mode        operating_mode;
        enum vc_output_action         output_action;
        enum vc_channel_fault_command fault_command;
        uint16_t                      calibration_unlock_value;
        bool                          calibration_output_enable;
        uint32_t                      calibration_raw_dac;
        uint16_t                      calibration_max_raw_dac;
        enum vc_param_action          param_action;
        struct vc_field_write         field_write;
        struct { enum vc_cal_field field; uint16_t value; } cal_field_write;
    } payload;
    struct k_sem *result_sem;     // caller-provided sem for blocking
    enum vc_status *result;       // output: command result
};
```

## Data Model

The firmware uses a layered data model with distinct representations for hardware raw values, calibrated product state, persisted settings, and protocol-visible registers.

### Layers (bottom-up)

```
Layer 4:  Register Store          reg_catalog.c       ISR-safe descriptor-based
        (semantic register                              register catalog with owner
         address space)                                 vtables for read/write dispatch

Layer 3:  Domain State            vc_controller.c     Operating mode, cal state,
        (authoritative runtime    vc_channel.c         calibrated V/I, targets,
         product policy)                                ramping, faults, SMF states

Layer 2:  Measurement Snapshot    vc_channel_buffer    Raw ADC voltage/current + timestamps,
        (hardware evidence)       (linker section)      populated by HW driver (async)
```

Note: The register catalog in the current codebase is a descriptor-based catalog with owner vtables (`lib/reg_store/reg_catalog.c`). Register values are read and written through `reg_read()`/`reg_write()` which dispatch to the owning module's vtable. There is no separate `_input[]`/`_holding[]` flat array layer; the catalog maps semantic IDs directly to domain state via owner callbacks.

### Layer 2: Measurement Snapshot

Defined by `struct vc_channel_buffer` in `include/voltage_control/vc_channel_api.h`:

```c
struct vc_channel_buffer {
    struct k_spinlock lock;
    uint8_t  channel_id;
    int32_t  raw_voltage;           /* raw ADC counts */
    uint32_t voltage_timestamp_ms;  /* k_uptime_get_32() when sampled */
    int32_t  raw_current;           /* raw ADC counts */
    uint32_t current_timestamp_ms;
};
```

- **Who writes:** Hardware channel drivers (`hvb_vc_channel`, `lvb_vc_channel`) via their async ADC sampling work loops, using `vc_channel_buffer_publish_voltage()` / `vc_channel_buffer_publish_current()` inline helpers.
- **Who reads:** The domain runtime (`vc_channel_run()`) via `vc_channel_buffer_read()`. Timestamp comparison detects fresh vs. stale data.
- **Memory:** Iterable linker section — one buffer per channel, statically allocated by DTS macros. Accessed via `VC_CHANNEL_BUFFER_EXTERN()` / `VC_CHANNEL_BUFFER_PTR()`.
- **Concurrency:** Spinlock-protected for ISR-safe producer access.

### Layer 3: Domain State

The authoritative mutable state owned by the runtime worker thread. Consists of:

| Component | Struct | Location | Contents |
|-----------|--------|----------|----------|
| System config | `vc_system_config` | `vc_controller.sys_cfg` | Operating mode, startup policy |
| System runtime | — | `vc_controller` | `cal_unlocked`, `cal_unlock_step`, `pre_cal_mode`, `cal_watchdog_ms` |
| Channel config | `vc_channel_config` | `vc_channel.config` | Target / startup enable, ramp, recovery, protection, derate |
| Cal config | `vc_channel_cal_config` | `vc_channel.cal_config` | 9 calibration fields (3 `k` mantissas + 3 `b` offsets + 3 `*_k_exp` decimal exponents) |
| Channel runtime | — | `vc_channel` | `measured_voltage`, `measured_current`, `raw_adc_voltage`, `raw_adc_current`, `operational_target_voltage`, `raw_dac_readback`, `output_enabled`, `cal_output_enabled`, `active_fault_cause`, `fault_history_cause`, `status_bits`, SMF state, ramp accumulator, retry state |

**Lifecycle:**
- **System + channel config** loaded from NVS on boot (3-phase auto-load: sys config → channel configs → apply mode). System `VC_PARAM_ACTION_SAVE` persists `vc/sys`; per-channel `VC_PARAM_ACTION_SAVE` persists `vc/chN/cfg`.
- **Cal config** loaded from NVS per-channel on boot or channel `VC_PARAM_ACTION_LOAD`. **Persisted ONLY on `CAL_COMMIT_CMD` (`vc cal <ch> commit`)** — `VC_PARAM_ACTION_SAVE` never writes `vc/chN/cal`.
- **Channel runtime** derived from config + hardware input at every tick (`vc_channel_run()` in `vc_channel.c`):
  1. Consume fresh raw ADC data from measurement buffer (Layer 2) via timestamp comparison
  2. Apply calibration: `measured = raw × k × 10^k_exp + b` (default `k_exp`: `-6` measurement axes, `-4` output axis — see `channel-capability-model.md`)
  3. Run current protection check (`tick_current_protection()`) on fresh current samples when not ramping
  4. Advance ramping state machine (`vc_channel_tick_ramp()`, applying `apply_hw()`)
  5. Evaluate Automatic-mode fault recovery (`tick_recovery()`, applying `apply_hw()` on retry)
- In **calibration mode**, `vc_controller_tick()` decrements the 300s inactivity watchdog (`CONFIG_VC_CAL_WATCHDOG_TIMEOUT_S`) and skips normal channel ticks. Raw DAC writes go direct to hardware through `vc_channel_cal_set_raw_dac()` → `apply_hw()`.

**Key distinction — Config vs. Runtime:**
- `configured_target_voltage` (config) — host-provided target (`×100 mV`), persisted in `vc/chN/cfg`.
- `operational_target_voltage` (runtime) — what the channel is *currently* driving toward (`×100 mV`). Can differ from config during ramping, auto-derate, or protection.

### Persistent Storage

Config and cal config persist to NVS flash via Zephyr Settings (`vc_storage_settings.c`):

| NVS Key | Contents | Loaded on | Saved on | Factory Reset behavior |
|---------|----------|-----------|----------|------------------------|
| `vc/sys` | `vc_system_config` | Boot (phase 1), Sys Load | `SYS_PARAM_ACTION = SAVE` | Erased by `SYS_PARAM_ACTION = FACTORY_RESET` (`erase_all()`) |
| `vc/chN/cfg` | `vc_channel_config` | Boot (phase 2), Ch Load | **`CH_PARAM_ACTION = SAVE` ONLY** (`SYS_PARAM_ACTION = SAVE` does **not** save `vc/chN/cfg`) | **RAM-only reset** on `CH_PARAM_ACTION = FACTORY_RESET` (NVS `vc/chN/cfg` is not deleted); erased in NVS by `SYS_PARAM_ACTION = FACTORY_RESET` (`erase_all()`) |
| `vc/chN/cal` | `vc_channel_cal_config` | Boot (phase 2), Ch Load, Ch Factory Reset | **`CAL_COMMIT_CMD` (`vc cal <ch> commit`) ONLY** | **Preserved** by `CH_PARAM_ACTION = FACTORY_RESET`, **WIPED** by `SYS_PARAM_ACTION = FACTORY_RESET` (`erase_all()`) |
| `mb/cfg` | `mb_adapter_config` | Boot, `mb load`, Sys Load | Immediate on Modbus FC06 write to offset 2/3 (`boot_cfg`), or `mb save` (`active_cfg`) | Reset to compiled Kconfig defaults (`boot_cfg` on FC06 Sys Factory Reset, live+`boot_cfg` on `mb factory`) |
| `env/poll_s` | External env poll interval (`uint16_t`, `0..3600 s`) | Boot, Sys Load (`VC_SYS_PARAM_HOOK_DEFINE`) | `SYS_PARAM_ACTION = SAVE` (via `VC_SYS_PARAM_HOOK_DEFINE`) | Reset to `CONFIG_ENV_MONITOR_DEFAULT_POLL_INTERVAL_S` (`5 s`) and deleted on `SYS_PARAM_ACTION = FACTORY_RESET` |

**Startup auto-load sequence:**
1. **Phase 1:** Load system config (`vc/sys`) for `startup_channel_policy`. Do not apply `operating_mode` yet.
2. **Phase 2:** Load channel op-config + cal-config per startup policy (`0` = load `vc/chN/cfg` + `vc/chN/cal` from NVS, `1` = factory reset RAM op-config then load `vc/chN/cal` from NVS).
3. **Phase 3:** Apply system config — if `operating_mode` is `AUTOMATIC`, every non-faulted channel wanting output (non-zero `configured_target_voltage` on `CH_CAP_RAW_OUTPUT_DRIVE` channels, or `configured_output_enabled == true` on switchable fixed-voltage channels) is auto-enabled.

## VC Channel Hardware API (`vc_channel_api.h`)

The vtable that hardware channel drivers must implement (`include/voltage_control/vc_channel_api.h`). The first six functions are required; `get_dt_defaults` is optional (NULL means the channel uses Kconfig defaults only — see `docs/guide/vc-runtime-execution.md` §4, Step 3b for how to implement it).

```c
typedef void (*vc_meas_ready_cb_t)(uint8_t channel, void *user_data);

struct vc_channel_api {
    int (*set_output)(const struct device *dev, uint16_t code);
    int (*set_enable)(const struct device *dev, bool enable);
    int (*start_sampling)(const struct device *dev);
    int (*stop_sampling)(const struct device *dev);
    uint16_t (*get_capabilities)(const struct device *dev);
    int (*set_meas_callback)(const struct device *dev,
                             vc_meas_ready_cb_t cb, void *user_data);
    int (*get_dt_defaults)(const struct device *dev,           // optional
                           struct vc_channel_config *cfg,
                           struct vc_channel_cal_config *cal);
};
```

For a complete guide on writing a new hardware channel driver, see `docs/guide/vc-runtime-execution.md` Section 4.

## Snapshot API

Read-only snapshots of system and channel state are available through the controller.

```c
// System snapshot
void vc_controller_get_system_snapshot(const struct vc_controller *ctrl,
                                       struct vc_system_snapshot *snap);
// Per-channel snapshot
enum vc_status vc_controller_get_channel_snapshot(const struct vc_controller *ctrl,
                                                  uint8_t ch,
                                                  struct vc_channel_snapshot *snap);
// Channel config
enum vc_status vc_controller_get_channel_config(const struct vc_controller *ctrl,
                                                uint8_t ch,
                                                struct vc_channel_config *cfg);
// Channel cal config
enum vc_status vc_controller_get_channel_cal_config(const struct vc_controller *ctrl,
                                                    uint8_t ch,
                                                    struct vc_channel_cal_config *cal);
```

These are also accessible via `reg_read()` with the appropriate semantic register IDs, which is the preferred path for protocol frontends.

## Type Reference

### vc_status (error codes)

Defined in `include/voltage_control/vc_types.h`:

```c
enum vc_status {
    VC_OK                        =  0,
    VC_ERR_UNSUPPORTED_CHANNEL   = -1,
    VC_ERR_INVALID_VALUE         = -2,
    VC_ERR_INVALID_COMMAND       = -3,
    VC_ERR_UNSAFE_STATE          = -4,
    VC_ERR_STORAGE               = -5,
    VC_ERR_UNSUPPORTED_CAPABILITY = -6,
};
```

### vc_operating_mode

```c
enum vc_operating_mode {
    VC_OPERATING_MODE_NORMAL       = 0,
    VC_OPERATING_MODE_AUTOMATIC    = 1,
    VC_OPERATING_MODE_CALIBRATION  = 2,
};
```

### vc_output_action

```c
enum vc_output_action {
    VC_OUTPUT_ACTION_NONE              = 0,
    VC_OUTPUT_ACTION_ENABLE            = 1,
    VC_OUTPUT_ACTION_DISABLE_GRACEFUL  = 2,
    VC_OUTPUT_ACTION_DISABLE_IMMEDIATE = 3,
    VC_OUTPUT_ACTION_DISABLE_FORCE     = 4,
};
```

### vc_channel_fault_command

```c
enum vc_channel_fault_command {
    VC_CHANNEL_FAULT_COMMAND_NONE          = 0,
    VC_CHANNEL_FAULT_COMMAND_CLEAR_ACTIVE  = 1,
    VC_CHANNEL_FAULT_COMMAND_CLEAR_HISTORY = 2,
};
```

### vc_protection_mode

```c
enum vc_protection_mode {
    VC_PROTECTION_MODE_DISABLED             = 0,
    VC_PROTECTION_MODE_FLAG_ONLY            = 1,
    VC_PROTECTION_MODE_APPLY_OUTPUT_ACTION  = 2,
};
```

### vc_recovery_policy_mode

```c
enum vc_recovery_policy_mode {
    VC_RECOVERY_MANUAL_LATCH       = 0,
    VC_RECOVERY_AUTO_RETRY         = 1,
    VC_RECOVERY_AUTO_DERATE_RETRY  = 2,
    VC_RECOVERY_NEVER_RETRY        = 3,
};
```

### vc_param_action

```c
enum vc_param_action {
    VC_PARAM_ACTION_NONE          = 0,
    VC_PARAM_ACTION_SAVE          = 1,
    VC_PARAM_ACTION_LOAD          = 2,
    VC_PARAM_ACTION_FACTORY_RESET = 3,
};
```

### Fault Cause Bitmask

```c
#define VC_FAULT_CURRENT       0x0002
#define VC_FAULT_MEASUREMENT   0x0004
#define VC_FAULT_HARDWARE      0x0008
#define VC_FAULT_INTERLOCK     0x0010
#define VC_FAULT_RETRY_EXHAUST 0x0020
#define VC_FAULT_CFG_INVALID   0x0040
#define VC_FAULT_STALE         0x0080
```

### vc_config_field

```c
enum vc_config_field {
    /* System fields */
    VC_FIELD_OPERATING_MODE,
    VC_FIELD_STARTUP_CHANNEL_POLICY,

    /* Channel fields */
    VC_FIELD_CONFIGURED_TARGET_VOLTAGE,
    VC_FIELD_CONFIGURED_OUTPUT_ENABLED,
    VC_FIELD_RAMP_UP_STEP,
    VC_FIELD_RAMP_UP_INTERVAL,
    VC_FIELD_RAMP_DOWN_STEP,
    VC_FIELD_RAMP_DOWN_INTERVAL,
    VC_FIELD_RECOVERY_POLICY_MODE,
    VC_FIELD_AUTO_RETRY_DELAY,
    VC_FIELD_AUTO_RETRY_MAX_COUNT,
    VC_FIELD_AUTO_RETRY_WINDOW,
    VC_FIELD_CURRENT_SAFE_BAND_PCT,
    VC_FIELD_CURRENT_PROTECTION_MODE,
    VC_FIELD_CURRENT_PROT_OUT_ACTION,
    VC_FIELD_CURRENT_LIMIT_THRESHOLD,
    VC_FIELD_AUTO_DERATE_STEP,
};
```

### vc_cal_field

```c
enum vc_cal_field {
    VC_CAL_FIELD_OUTPUT_K,
    VC_CAL_FIELD_OUTPUT_B,
    VC_CAL_FIELD_MEASURED_V_K,
    VC_CAL_FIELD_MEASURED_V_B,
    VC_CAL_FIELD_MEASURED_I_K,
    VC_CAL_FIELD_MEASURED_I_B,
    VC_CAL_FIELD_OUTPUT_K_EXP,
    VC_CAL_FIELD_MEASURED_V_K_EXP,
    VC_CAL_FIELD_MEASURED_I_K_EXP,
};
```

### vc_system_snapshot

```c
struct vc_system_snapshot {
    uint16_t protocol_major;          /* Protocol major version */
    uint16_t protocol_minor;          /* Protocol minor version */
    uint16_t variant_id;              /* Board variant identifier */
    uint16_t system_capability_flags; /* SYS_CAP_* bitmask */
    uint16_t supported_channel_count; /* Number of channels */
    uint16_t active_channel_mask;     /* Present channel bitmask */
    enum vc_operating_mode active_operating_mode;
    uint16_t system_status;           /* System status bitmask */
    uint16_t system_fault_cause;      /* System fault bitmask */
    uint32_t cal_watchdog_remaining_ms;
};
```

### vc_channel_snapshot

```c
struct vc_channel_snapshot {
    int32_t measured_voltage;              /* Calibrated voltage (10^VOLTAGE_UNIT_EXP V/LSB) */
    int32_t measured_current;              /* Calibrated current (10^CURRENT_UNIT_EXP A/LSB) */
    int32_t operational_target_voltage;    /* Current ramp target (10^VOLTAGE_UNIT_EXP V/LSB) */
    uint16_t status_bits;                  /* Status bitmask */
    uint16_t active_fault_cause;           /* Active blocking faults */
    uint16_t fault_history_cause;          /* Recorded fault history */
    enum vc_output_action last_protection_output_action;
    uint16_t auto_retry_count;
    uint16_t auto_cooldown_remaining;      /* Seconds */
    uint32_t last_fault_timestamp;         /* Uptime seconds */
    uint16_t channel_capability_flags;     /* CH_CAP_* bitmask */
    int32_t raw_adc_voltage;               /* Raw ADC voltage reading */
    int32_t raw_adc_current;               /* Raw ADC current reading */
    uint16_t raw_dac_readback;             /* Last DAC code written (cal session) */
    uint16_t cal_output_enabled;           /* Calibration output active */
};
```

### vc_system_config

```c
struct vc_system_config {
    enum vc_operating_mode operating_mode;
    uint16_t startup_channel_policy;       /* 0=load, 1=factory reset */
};
```

### vc_channel_config

```c
struct vc_channel_config {
    int32_t configured_target_voltage;            /* 10^VOLTAGE_UNIT_EXP V/LSB (CH_CAP_RAW_OUTPUT_DRIVE) */
    bool configured_output_enabled;               /* startup/AUTO on/off (fixed-voltage ch) */
    uint32_t ramp_up_step;                        /* 10^VOLTAGE_UNIT_EXP V/LSB per interval */
    uint16_t ramp_up_interval;                    /* seconds (1 s/LSB) */
    uint32_t ramp_down_step;                      /* 10^VOLTAGE_UNIT_EXP V/LSB per interval */
    uint16_t ramp_down_interval;                  /* seconds (1 s/LSB) */
    enum vc_recovery_policy_mode recovery_policy_mode;
    uint16_t auto_retry_delay;                    /* seconds */
    uint16_t auto_retry_max_count;                /* 0..CONFIG_VC_MAX_RETRY_HISTORY */
    uint16_t auto_retry_window;                   /* seconds */
    uint16_t current_safe_band_pct;               /* 0–100 % */
    enum vc_protection_mode current_protection_mode;
    enum vc_output_action current_protection_output_action;
    int32_t current_limit_threshold;              /* 10^CURRENT_UNIT_EXP A/LSB */
    uint32_t auto_derate_step;                    /* 10^VOLTAGE_UNIT_EXP V/LSB per derate */
};
```

### vc_channel_cal_config

```c
struct vc_channel_cal_config {
    uint32_t output_calib_k;                  /* DAC 9-digit gain mantissa (default 32768000) */
    int32_t  output_calib_b;                  /* DAC offset (default 0) */
    uint32_t measured_voltage_calib_k;        /* Voltage meas 9-digit gain mantissa */
    int32_t  measured_voltage_calib_b;        /* Voltage meas offset */
    uint32_t measured_current_calib_k;        /* Current meas 9-digit gain mantissa */
    int32_t  measured_current_calib_b;        /* Current meas offset */
    int16_t  output_calib_k_exp;              /* Decimal exponent, default -9, valid [-12,4] */
    int16_t  measured_voltage_calib_k_exp;    /* Decimal exponent, default -9, valid [-12,4] */
    int16_t  measured_current_calib_k_exp;    /* Decimal exponent, default -8, valid [-12,4] */
};
```

## Calibration Formula

```
calibrated = raw × k × 10^k_exp + b
```

Three independent axes, each with its own 9-digit `uint32_t` mantissa and
`int16_t` decimal exponent (`[-12, 4]`, upgraded in Protocol v4.0 to eliminate
quantization error):
- **Output**: `raw_dac = target_voltage × output_calib_k × 10^output_calib_k_exp + output_calib_b`.
  Default (`jw_hvb`): `k = 32768000`, `k_exp = -9` (`0.032768` DAC counts/mV).
- **Voltage measurement**: `measured_v = raw_adc_voltage × measured_voltage_calib_k × 10^measured_voltage_calib_k_exp + measured_voltage_calib_b`
- **Current measurement**: `measured_i = raw_adc_current × measured_current_calib_k × 10^measured_current_calib_k_exp + measured_current_calib_b`

## Channel Capability Bitmask

Defined in `include/dt-bindings/voltage_control/capabilities.h`:

```c
#define CH_CAP_OUTPUT_ENABLE           0x0001  /* Has enable GPIO */
#define CH_CAP_RAW_OUTPUT_DRIVE        0x0002  /* Has DAC */
#define CH_CAP_VOLTAGE_MEASUREMENT     0x0004  /* Has ADC voltage channel */
#define CH_CAP_CURRENT_MEASUREMENT     0x0008  /* Has ADC current channel */
#define CH_CAP_HARDWARE_STATUS         0x0010  /* Has hardware status register */
```

## Modbus Adapter C API

Defined in `include/modbus_adapter/modbus_adapter.h`:

```c
#include "modbus_adapter/modbus_adapter.h"

struct vc_mb_adapter;

enum vc_mb_result {
    VC_MB_OK               = 0,
    VC_MB_ILLEGAL_FUNCTION = 1,
    VC_MB_ILLEGAL_ADDRESS  = 2,
    VC_MB_ILLEGAL_VALUE    = 3,
    VC_MB_DEVICE_FAILURE   = 4,
};

enum vc_baud_rate_code {
    VC_BAUD_RATE_115200 = 0,
    VC_BAUD_RATE_9600   = 1,
    VC_BAUD_RATE_19200  = 2,
    VC_BAUD_RATE_38400  = 3,
};

struct mb_adapter_config {
    uint16_t slave_address;
    uint16_t baud_rate_code;
};

/* Create adapter state and start the Zephyr Modbus RTU server from DTS */
int modbus_adapter_init(void);

/* Direct wire-level PDU dispatchers (used by modbus_adapter_init and unit tests) */
struct vc_mb_adapter *vc_mb_adapter_create(void);
enum vc_mb_result vc_mb_input_rd(struct vc_mb_adapter *a, uint16_t addr, uint16_t *reg);
enum vc_mb_result vc_mb_holding_rd(struct vc_mb_adapter *a, uint16_t addr, uint16_t *reg);
enum vc_mb_result vc_mb_holding_wr(struct vc_mb_adapter *a, uint16_t addr, uint16_t val);
```

Active and next-boot Modbus slave address / baud rate configuration (`REG_MODBUS_FIELD_*`) is read and written through the Register Catalog (`reg_read(REG_MODBUS_ID(...), ...)` / `reg_write(REG_MODBUS_ID(...), ...)`), not through separate C setter functions (see ADR 004).

## System Status C API

Defined in `include/sys_status/sys_status.h`:

```c
#include "sys_status/sys_status.h"

/* Schedule a delayed cold reboot (CONFIG_SYS_RESET_DELAY_MS, default 250 ms) */
int sys_status_request_reset(void);

/* Platform-specific immediate reboot hook (weakly overridable in tests) */
void sys_status_platform_reset(void);
```

Telemetry and identity fields (`REG_SYS_STATUS_FIELD_UPTIME`, `REG_SYS_STATUS_FIELD_FW_VERSION`, `REG_SYS_STATUS_FIELD_BOARD_TEMPERATURE`, `REG_SYS_STATUS_FIELD_BOARD_HUMIDITY`) and reset requests (`REG_SYS_STATUS_FIELD_RESET`) are accessed through the Register Catalog via `REG_SYS_STATUS_ID(...)` (`include/reg_store/reg_schema.h`).

`lib/sys_status/` splits hardware features into two independently build-time-configurable Kconfig options:
- `CONFIG_SYS_STATUS_HEARTBEAT`: drives the board heartbeat LED (`led0` DT alias).
- `CONFIG_SYS_STATUS_BOARD_ENV`: sensor-agnostic onboard T/RH polling via the `board-env-sensor` DT alias (scoped SHT3x BREAK pre-init when applicable, graceful runtime fault degradation to `ENV_TEMP_INVALID_RAW` / `ENV_HUMIDITY_INVALID_RAW`, advertises `SYS_CAP_ENV_SENSOR = 0x0002`).

## External Environment Monitor C API (`lib/env_monitor/`)

Standalone module (`CONFIG_ENV_MONITOR=y`, `REG_MODULE_ENV_MONITOR = 4`) monitoring an optional external sensor bound via the `ext-env-sensor` DT alias (`zephyr,deferred-init`, dedicated low-priority workqueue, hot-plug/brownout re-probe, and `i2c_recover_bus()`). Defined in `include/env_monitor/env_monitor.h`:

```c
#include "env_monitor/env_monitor.h"

#define ENV_MONITOR_MAX_POLL_INTERVAL_S 3600U

int env_monitor_get_poll_interval(uint16_t *interval_s);
int env_monitor_set_poll_interval(uint16_t interval_s);
```

Semantic registers (`include/reg_store/env_monitor_regs.def`, accessed via `REG_ENV_MONITOR_ID(...)`):
- `EXT_ENV_TEMPERATURE` (`0x0001`, `S16`, `0.1 °C/LSB`, FC04 `17`)
- `EXT_ENV_HUMIDITY` (`0x0002`, `U16`, `0.1 %RH/LSB`, FC04 `18`)
- `EXT_ENV_PRESSURE` (`0x0003`, `U16`, `0.1 hPa/LSB`, FC04 `19`)
- `EXT_ENV_STATUS` (`0x0004`, `U16`, `EXT_ENV_STATUS_*` bitmask, FC04 `20`)
- `EXT_ENV_POLL_INTERVAL` (`0x0101`, `U16`, `0`=paused or `1..3600 s`, FC03/06 `4`)

### System Param Action Hook (`vc_param_hook.h`)

Independent firmware modules register NVS persistence hooks in ROM without coupling `lib/voltage_control/` to optional libraries (`include/voltage_control/vc_param_hook.h`):

```c
#include "voltage_control/vc_param_hook.h"

struct vc_sys_param_hook {
    int (*on_action)(enum vc_param_action action);
};

VC_SYS_PARAM_HOOK_DEFINE(env_monitor_param_hook, env_monitor_on_sys_param_action);
```

`vc_runtime` iterates the `vc_sys_param_hook` linker section after core `vc/sys` handling on `SYS_PARAM_ACTION` (`SAVE`, `LOAD`, `FACTORY_RESET`).

## Host Service & Gateway External Environment Surfaces

- **gRPC (`psb-svc`)**: `BoardSnapshot` exposes `ext_env_supported`, `ext_env_temperature_raw`, `ext_env_humidity_raw`, `ext_env_pressure_raw`, `ext_env_status`, and `ext_env_poll_interval_sec`; mutating RPC `SetExtEnvPollInterval(SetExtEnvPollIntervalRequest)` validates `0..3600 s` through `ServiceWriteGate` and `ServiceCommandAuditor`.
- **HTTP Gateway (`psb-gateway`)**: `GET /api/snapshot` includes a per-board `ext_env` JSON object (`supported`, `present`, `valid`, `stale`, `fault`, `paused`, `status_mask`, raw + scaled `temperature_c` / `humidity_pct` / `pressure_hpa` with JSON `null` for invalid sentinels, and `poll_interval_sec`); `POST /api/boards/{board_id}/ext-env/poll-interval` accepts `{"interval_sec": 0..3600}` under standard API-key auth and write-lease headers/body rules.
- **Operator CLI (`psbctl`)**: `psbctl status` / `psbctl --json status` render external environment telemetry when supported; `psbctl ext-env-interval <board> <0..3600>` updates the board's poll interval.

## Thread Safety

| Operation | Thread Model |
|-----------|-------------|
| `reg_read()` | Non-blocking. Copies from owner state (`runtime->lock` mutex for VC, `mb->lock` mutex for Modbus config, atomic reads for `sys_status`). |
| `reg_write()` | Synchronous. For VC domain registers, builds `vc_runtime_command` → `k_msgq_put` → `k_sem_take` until the worker thread completes execution. |
| `vc_runtime_submit_command()` | Same blocking pattern. Result semaphore and status pointer are managed on caller stack. |
| `vc_ctx_start()` / `vc_controller_start_sampling()` | Called once from `main()` after `vc_init()` to start async ADC work loops. |
| `vc_mb_input_rd()` / `vc_mb_holding_rd()` / `vc_mb_holding_wr()` | Invoked from the Zephyr Modbus RTU server callback context; delegates to `reg_read()` / `reg_write()`. |
| `sys_status_request_reset()` | Schedules delayed `k_work_delayable` cold reboot so the caller's response frame drains cleanly first. |

## C++17 In-Process SDK (`Psb::Sdk` v2.0)

External C++17 platforms integrate `jw_hvb` / `jw_lvb` boards in-process without framework or Modbus-library lock-in via 3 opt-in CMake components (`find_package(Psb 2.0 COMPONENTS Sdk|Core|Store)`):

| Component | Target | External Dependencies | Purpose |
|-----------|--------|----------------------|---------|
| `Sdk` | `Psb::Sdk` | Pure C++17 STL (`Threads`, `-fPIC`) | `IModbusTransport`, `CallbackModbusTransport`, `LockingModbusTransport`, `MemoryModbusTransport`, optional header-only `LibmodbusTransport`, passive single-board SI `PsbBoard`, `PsbBoardSession`. |
| `Core` | `Psb::Core` | `Psb::Sdk` + `libpsb_bundled_modbuslib.a` + `toml++` | Built-in `PsbSerialBus`, `scanBus()`, `ServiceRuntime`, `BoardRuntime` (`BoardRuntime::fromTransport()`). |
| `Store` | `Psb::Store` | `Psb::Core` + `SQLite3` | SQLite WAL `TelemetryStore`, `InfluxPushSink`, `Psb::StoreOpenMetrics`. |

### Recipe 1: Shared `stephane/libmodbus` (`modbus_t*`) Context

```cpp
#include <psb/psb.h>
#include <psb/transport/libmodbus_transport.h> // optional header-only; safe ON/OFF macros

auto busMutex = std::make_shared<std::mutex>();
// Non-owning: caller retains ownership of shared modbus_t* across PSB + other sensors.
// Both slaveId (>= libmodbus 3.1.4) and response_timeout are restored via RAII.
auto transport = std::make_shared<psb::LibmodbusTransport>(sharedCtx, busMutex);
auto hvb = psb::PsbBoard::fromModbus(transport, /*slaveId=*/1);

if (auto r = hvb->connectAndVerify(); !r) {
    // Handle ProtocolMismatch / CalibrationModeBlocked / TransportIoError
}
psb::BoardPollSi snap;
if (hvb->poll(snap)) {
    // snap.channels[0].measuredVoltageV (V), measuredCurrentA (A)
}
```

### Recipe 2: Any Other Modbus Library (`CallbackModbusTransport`)

```cpp
#include <psb/psb.h>

auto raw = std::make_shared<psb::CallbackModbusTransport>(
    [&](int slave, uint16_t addr, uint16_t count, uint16_t* out, int timeoutMs, std::string& err) {
        return myMaster.readInput(slave, addr, count, out, timeoutMs, err);
    },
    [&](int slave, uint16_t addr, uint16_t count, uint16_t* out, int timeoutMs, std::string& err) {
        return myMaster.readHolding(slave, addr, count, out, timeoutMs, err);
    },
    [&](int slave, uint16_t addr, uint16_t count, const uint16_t* vals, int timeoutMs, std::string& err) {
        return myMaster.writeMultipleOrSingle(slave, addr, count, vals, timeoutMs, err);
    });
auto shared = std::make_shared<psb::LockingModbusTransport>(raw, busMutex);
auto board = psb::PsbBoard::fromModbus(shared, /*slaveId=*/1);
```

### Recipe 3: Embedding `psb::PsbBoard` in a Third-Party Multi-Vendor Domain

`PsbBoard` owns zero background threads, so external platforms wrap it directly alongside non-Jianwei boards under their own domain interface, executor, and wire protocol (gRPC, Zenoh, EPICS, TANGO, ROS2):

```cpp
class MyHvDomain {
public:
    void addJianweiBoard(const std::string& id, std::shared_ptr<psb::IModbusTransport> bus, int slave) {
        auto board = psb::PsbBoard::fromModbus(std::move(bus), slave);
        if (board->connectAndVerify()) m_jianwei[id] = std::move(board);
    }
    void addOtherVendorBoard(const std::string& id, std::unique_ptr<MyVendorDriver> drv) {
        m_other[id] = std::move(drv);
    }
    void emergencyAllOff() {
        for (auto& [id, b] : m_jianwei) (void)b->emergencyShutdownBoard();
        for (auto& [id, d] : m_other) d->shutdownImmediate();
    }
private:
    std::map<std::string, std::unique_ptr<psb::PsbBoard>> m_jianwei;
    std::map<std::string, std::unique_ptr<MyVendorDriver>> m_other;
};
```

> Bundled `serhmarch/ModbusLib` inside `Psb::Core` compiles with `MB_C_SUPPORT_DISABLE=ON`, hidden visibility, and archive name `libpsb_bundled_modbuslib.a` — linking both system `-lmodbus` and `Psb::Core` into the same binary is safe and regression-tested in `psb_sdk_consumer_test`.

## Related Documentation

- **VC Runtime & Channel Execution**: `docs/guide/vc-runtime-execution.md` — worker thread, SMF state machine, mode logic, writing HW drivers
- **Shell Reference**: `docs/guide/shell-reference.md` — complete `vc`, `mb`, `ss` command tree
- **Modbus Register Map**: `docs/guide/modbus-reference.md` — protocol v4.0 register layout
- **Calibration Docs**: `docs/guide/psb-calib-guide.md` (factory operator SOP), `docs/guide/calibration-theory.md` (math & circuit physics), `docs/guide/psb-factory-reference.md` (expert CLI/REPL)
- **PSB TUI Guide**: `docs/guide/psb-tui-guide.md` — interactive monitoring/control dashboard user guide
- **Operating Mode Guide**: `docs/guide/operating-mode-guide.md` — Normal vs. Automatic mode, protection and recovery policy
