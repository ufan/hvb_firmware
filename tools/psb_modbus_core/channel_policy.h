#pragma once

// Single-source channel capability policy for host C++17 tools and services.
// Per-register CH_CAP_* capability gates come directly from
// include/reg_store/vc_regs.def via include/reg_store/reg_schema.h, so
// firmware (vc_runtime.c, modbus_register.c) and host C++ never drift.
// See docs/guide/channel-capability-model.md.

#include <cstdint>

#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"

namespace psb {

// Capability-aware channel on/off derivation — shared by every client
// (psb_demo_tui, psb_demo_gui, ...) so "is this channel on" can never be
// computed two different ways that disagree with each other.
//   - OUTPUT_ENABLE + RAW_OUTPUT_DRIVE (e.g. jw_hvb): both the enable gate
//     and the drive value matter — enabled but driving 0 still reads "off".
//   - OUTPUT_ENABLE only (e.g. jw_lvb fixed-voltage channels): no drive
//     concept exists at all, so the enable gate alone decides.
//   - RAW_OUTPUT_DRIVE only (a DAC with no enable gate — locked always-on,
//     still drive-adjustable): on purely reflects the drive value.
//   - Neither: no output capability at all: never on.
inline bool channelIsOn(bool hasOutputEnable, bool hasRawOutputDrive,
                        bool enableActive, bool driveNonzero) {
    if (hasOutputEnable && hasRawOutputDrive) return enableActive && driveNonzero;
    if (hasOutputEnable) return enableActive;
    if (hasRawOutputDrive) return driveNonzero;
    return false;
}

inline bool channelRegSupported(uint16_t vcField, uint16_t caps) {
    return reg_vc_field_supported(vcField, caps);
}

inline bool channelRegSupported(reg_vc_field vcField, uint16_t caps) {
    return reg_vc_field_supported(static_cast<uint16_t>(vcField), caps);
}

struct ChannelPolicy {
    static inline bool supportsField(uint16_t vcField, uint16_t caps) {
        return reg_vc_field_supported(vcField, caps);
    }

    static inline bool supportsField(reg_vc_field vcField, uint16_t caps) {
        return reg_vc_field_supported(static_cast<uint16_t>(vcField), caps);
    }

    static inline bool supportsOrdinal(reg_vc_ordinal ordinal, uint16_t caps) {
        return reg_vc_ordinal_supported(ordinal, caps);
    }

    static inline bool supportsInputOffset(uint16_t off, uint16_t caps) {
        if (off >= CH_BLOCK_SIZE) return false;
        switch (off) {
#define PSB_CH_IN_16(name, offset) \
        case (offset): return reg_vc_ordinal_supported(REG_VC_ORD_##name, caps);
#define PSB_CH_IN_32(name, offset) \
        case (offset): \
        case ((offset) + 1): return reg_vc_ordinal_supported(REG_VC_ORD_##name, caps);
#define PSB_CH_HOLDING_16(name, offset)
#define PSB_CH_HOLDING_32(name, offset)
#define PSB_CH_INPUT_16(name, offset) PSB_CH_IN_16(name, offset)
#define PSB_CH_INPUT_32(name, offset) PSB_CH_IN_32(name, offset)
#define MODBUS_SYS16(name, bank, offset, poll_cat)
#define MODBUS_SYS32(name, bank, offset, poll_cat)
#define MODBUS_VC16(name, bank, offset, poll_cat) PSB_CH_##bank##_16(name, offset)
#define MODBUS_VC32(name, bank, offset, poll_cat) PSB_CH_##bank##_32(name, offset)
#include "reg_store/modbus_view.def"
#undef MODBUS_SYS16
#undef MODBUS_SYS32
#undef MODBUS_VC16
#undef MODBUS_VC32
#undef PSB_CH_INPUT_16
#undef PSB_CH_INPUT_32
#undef PSB_CH_HOLDING_16
#undef PSB_CH_HOLDING_32
#undef PSB_CH_IN_16
#undef PSB_CH_IN_32
        default:
            return true; // Reserved unmapped offsets (< CH_BLOCK_SIZE) read as 0
        }
    }

    static inline bool supportsHoldingOffset(uint16_t off, uint16_t caps) {
        if (off >= CH_BLOCK_SIZE) return false;
        switch (off) {
#define PSB_CH_HLD_16(name, offset) \
        case (offset): return reg_vc_ordinal_supported(REG_VC_ORD_##name, caps);
#define PSB_CH_HLD_32(name, offset) \
        case (offset): \
        case ((offset) + 1): return reg_vc_ordinal_supported(REG_VC_ORD_##name, caps);
#define PSB_CH_INPUT_16(name, offset)
#define PSB_CH_INPUT_32(name, offset)
#define PSB_CH_HOLDING_16(name, offset) PSB_CH_HLD_16(name, offset)
#define PSB_CH_HOLDING_32(name, offset) PSB_CH_HLD_32(name, offset)
#define MODBUS_SYS16(name, bank, offset, poll_cat)
#define MODBUS_SYS32(name, bank, offset, poll_cat)
#define MODBUS_VC16(name, bank, offset, poll_cat) PSB_CH_##bank##_16(name, offset)
#define MODBUS_VC32(name, bank, offset, poll_cat) PSB_CH_##bank##_32(name, offset)
#include "reg_store/modbus_view.def"
#undef MODBUS_SYS16
#undef MODBUS_SYS32
#undef MODBUS_VC16
#undef MODBUS_VC32
#undef PSB_CH_INPUT_16
#undef PSB_CH_INPUT_32
#undef PSB_CH_HOLDING_16
#undef PSB_CH_HOLDING_32
#undef PSB_CH_HLD_16
#undef PSB_CH_HLD_32
        default:
            return true; // Reserved unmapped offsets (< CH_BLOCK_SIZE) read as 0
        }
    }

    static inline bool supportsMeasuredVoltage(uint16_t caps) {
        return supportsField(REG_VC_FIELD_MEASURED_VOLTAGE, caps);
    }
    static inline bool supportsMeasuredCurrent(uint16_t caps) {
        return supportsField(REG_VC_FIELD_MEASURED_CURRENT, caps);
    }
    static inline bool supportsTargetVoltageConfig(uint16_t caps) {
        return supportsField(REG_VC_FIELD_CFG_TARGET_VOLTAGE, caps);
    }
    static inline bool supportsOutputEnabledConfig(uint16_t caps) {
        return supportsField(REG_VC_FIELD_CFG_OUTPUT_ENABLED, caps);
    }
    static inline bool supportsCurrentProtection(uint16_t caps) {
        return supportsField(REG_VC_FIELD_CURRENT_PROTECTION_MODE, caps);
    }
    static inline bool supportsAutoDerate(uint16_t caps) {
        return supportsField(REG_VC_FIELD_AUTO_DERATE_STEP, caps);
    }
    static inline bool supportsOutputCal(uint16_t caps) {
        return supportsField(REG_VC_FIELD_OUTPUT_CAL_K, caps);
    }
    static inline bool supportsMeasuredVCal(uint16_t caps) {
        return supportsField(REG_VC_FIELD_MEASURED_V_CAL_K, caps);
    }
    static inline bool supportsMeasuredICal(uint16_t caps) {
        return supportsField(REG_VC_FIELD_MEASURED_I_CAL_K, caps);
    }
    static inline bool supportsCalSample(uint16_t caps) {
        return supportsField(REG_VC_FIELD_CAL_SAMPLE_CMD, caps);
    }
    static inline bool supportsCalCommit(uint16_t caps) {
        return supportsField(REG_VC_FIELD_CAL_COMMIT_CMD, caps);
    }
};

} // namespace psb
