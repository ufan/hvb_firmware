// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>
#include <utility>

namespace psb {

enum class SdkErrorCode {
    Ok = 0,
    NotConnected,
    TransportIoError,
    ProtocolMismatch,
    CalibrationModeBlocked,
    UnsupportedCapability,
    InvalidArgument,
    DeviceRejected,
};

inline const char* sdkErrorCodeName(SdkErrorCode code) noexcept {
    switch (code) {
    case SdkErrorCode::Ok:                     return "Ok";
    case SdkErrorCode::NotConnected:           return "NotConnected";
    case SdkErrorCode::TransportIoError:       return "TransportIoError";
    case SdkErrorCode::ProtocolMismatch:       return "ProtocolMismatch";
    case SdkErrorCode::CalibrationModeBlocked: return "CalibrationModeBlocked";
    case SdkErrorCode::UnsupportedCapability:  return "UnsupportedCapability";
    case SdkErrorCode::InvalidArgument:        return "InvalidArgument";
    case SdkErrorCode::DeviceRejected:         return "DeviceRejected";
    }
    return "Unknown";
}

struct SdkResult {
    SdkErrorCode code = SdkErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == SdkErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static SdkResult success() { return {}; }
    static SdkResult failure(SdkErrorCode c, std::string msg) {
        return SdkResult{c, std::move(msg)};
    }
};

} // namespace psb
