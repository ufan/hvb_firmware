// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

namespace psb {

// ============================================================================
//  Enumerations — synced with firmware include/voltage_control/vc_types.h
// ============================================================================

enum class OpMode : uint16_t {
    Normal      = 0,
    Automatic   = 1,
    Calibration = 2,
};

enum class OutputAction : uint16_t {
    None               = 0,
    Enable             = 1,
    DisableGraceful    = 2,
    DisableImmediate   = 3,
    ForceOutputZero    = 4,
};

enum class ChannelFaultCommand : uint16_t {
    None                  = 0,
    ClearActiveFaultBlock = 1,
    ClearFaultHistory     = 2,
};

enum class ParamAction : uint16_t {
    None          = 0,
    Save          = 1,
    Load          = 2,
    FactoryReset  = 3,
    SoftwareReset = 255,
};

enum class ProtectionMode : uint16_t {
    Disabled           = 0,
    FlagOnly           = 1,
    ApplyOutputAction  = 2,
};

enum class RecoveryPolicy : uint16_t {
    ManualLatch     = 0,
    AutoRetry       = 1,
    AutoDerateRetry = 2,
    NeverRetry      = 3,
};

// Firmware uses enums directly; keep ActionContext for tool-side validation
enum class ActionContext {
    Host,
    Protection,
};

// ============================================================================
//  Bitmask constants — synced with firmware include/voltage_control/vc_types.h
// ============================================================================

namespace ChStatus {
    // Firmware status_bits layout (computed in vc_channel_run)
    inline constexpr uint16_t OUTPUT_DRIVE_NONZERO = 0x0001;
    inline constexpr uint16_t OUTPUT_ENABLE_ACTIVE = 0x0002;
    inline constexpr uint16_t RAMPING_ACTIVE       = 0x0004;
    inline constexpr uint16_t ACTIVE_FAULT         = 0x0008;
    inline constexpr uint16_t FAULT_HISTORY        = 0x0010;
    inline constexpr uint16_t COOLDOWN_ACTIVE      = 0x0020;
    inline constexpr uint16_t MEASUREMENT_STALE    = 0x0040;
}

// Mirror of firmware VC_FAULT_* defines (include/voltage_control/vc_types.h:17-23)
namespace FaultCause {
    inline constexpr uint16_t CURRENT        = 0x0002;
    inline constexpr uint16_t MEASUREMENT    = 0x0004;
    inline constexpr uint16_t HARDWARE       = 0x0008;
    inline constexpr uint16_t INTERLOCK      = 0x0010;
    inline constexpr uint16_t RETRY_EXHAUST  = 0x0020;
    inline constexpr uint16_t CFG_INVALID    = 0x0040;
    inline constexpr uint16_t STALE          = 0x0080;
}

// ============================================================================
//  Output action context validation
// ============================================================================

inline bool isValidOutputAction(OutputAction action, ActionContext ctx) {
    switch (action) {
    case OutputAction::None:
    case OutputAction::DisableGraceful:
    case OutputAction::DisableImmediate:
        return true;
    case OutputAction::Enable:
        return ctx == ActionContext::Host;
    case OutputAction::ForceOutputZero:
        return ctx == ActionContext::Protection;
    }
    return false;
}

// ============================================================================
//  String conversion helpers
// ============================================================================

inline const char* opModeName(OpMode m) {
    switch (m) {
    case OpMode::Normal:      return "Normal";
    case OpMode::Automatic:   return "Automatic";
    case OpMode::Calibration: return "Calibration";
    }
    return "?";
}

inline const char* outputActionName(OutputAction a) {
    switch (a) {
    case OutputAction::None:             return "None";
    case OutputAction::Enable:           return "Enable";
    case OutputAction::DisableGraceful:  return "DisableGraceful";
    case OutputAction::DisableImmediate: return "DisableImmediate";
    case OutputAction::ForceOutputZero:  return "ForceZero";
    }
    return "?";
}

inline const char* faultCommandName(ChannelFaultCommand c) {
    switch (c) {
    case ChannelFaultCommand::None:                  return "None";
    case ChannelFaultCommand::ClearActiveFaultBlock: return "ClearActive";
    case ChannelFaultCommand::ClearFaultHistory:     return "ClearHistory";
    }
    return "?";
}

inline const char* protectionModeName(ProtectionMode m) {
    switch (m) {
    case ProtectionMode::Disabled:          return "Disabled";
    case ProtectionMode::FlagOnly:          return "FlagOnly";
    case ProtectionMode::ApplyOutputAction: return "ApplyAction";
    }
    return "?";
}

inline const char* recoveryPolicyName(RecoveryPolicy p) {
    switch (p) {
    case RecoveryPolicy::ManualLatch:     return "ManualLatch";
    case RecoveryPolicy::AutoRetry:       return "AutoRetry";
    case RecoveryPolicy::AutoDerateRetry: return "AutoDerate";
    case RecoveryPolicy::NeverRetry:      return "NeverRetry";
    }
    return "?";
}

inline const char* paramActionName(ParamAction a) {
    switch (a) {
    case ParamAction::None:          return "None";
    case ParamAction::Save:          return "Save";
    case ParamAction::Load:          return "Load";
    case ParamAction::FactoryReset:  return "FactoryReset";
    case ParamAction::SoftwareReset: return "SoftwareReset";
    }
    return "?";
}

} // namespace psb
