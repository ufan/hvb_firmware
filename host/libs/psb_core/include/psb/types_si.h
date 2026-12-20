// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "psb/enums.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace psb {

// Firmware-faithful SI value structs — zero dependency on reg_store/reg_map.h
// or raw wire scaling exponents.

struct BoardInfoSi {
    int slaveId = 1;
    int protocolMajor = 0;
    int protocolMinor = 0;
    int variantId = 0;
    std::string variantName;
    int hwRevision = 0;
    std::string hwRevisionLabel;
    uint32_t fwVersionPacked = 0;
    std::string fwVersionString;
    int supportedChannels = 0;
    uint16_t activeChannelMask = 0;
    uint16_t sysCapFlags = 0;
    bool supportsAutomaticMode = false;
    bool supportsOnboardEnvSensor = false;
    bool supportsCalibrationMode = false;
    bool supportsExtEnvSensor = false;
    OpMode activeOpMode = OpMode::Normal;
    uint32_t uptimeSec = 0;
    uint16_t sysStatus = 0;
    uint16_t faultCause = 0;
    int16_t voltageUnitExp = -3;
    int16_t currentUnitExp = -12;
};

struct EnvironmentSi {
    std::optional<double> onboardTempC;
    std::optional<double> onboardHumidityPct;
    bool hasExtSensor = false;
    bool extDataValid = false;
    uint16_t extStatusFlags = 0;
    uint16_t extPollIntervalSec = 0;
    std::optional<double> extTempC;
    std::optional<double> extHumidityPct;
    std::optional<double> extPressureHpa;
};

struct ChannelStatusSi {
    int channelIndex = 0;
    uint16_t capabilityFlags = 0;
    bool hasOutputEnable = false;
    bool hasAdjustableVoltage = false;
    bool hasVoltageMeasurement = false;
    bool hasCurrentMeasurement = false;
    bool isOutputOn = false;
    bool outputEnableActive = false;
    bool outputDriveNonzero = false;
    bool rampingActive = false;
    bool activeFault = false;
    bool faultHistory = false;
    bool cooldownActive = false;
    bool measurementStale = false;
    uint16_t statusFlags = 0;
    uint16_t activeFaultFlags = 0;
    uint16_t faultHistoryFlags = 0;
    int retryCount = 0;
    int cooldownRemainingSec = 0;
    uint32_t lastFaultTimestampSec = 0;
    double operationalTargetVoltageV = 0.0;
    double measuredVoltageV = 0.0;
    double measuredCurrentA = 0.0;
    std::optional<int32_t> rawAdcVoltage;
    std::optional<int32_t> rawAdcCurrent;
};

struct ChannelConfigSi {
    double configuredTargetVoltageV = 0.0;
    bool startupOutputEnabled = false;
    double rampUpStepV = 0.0;
    uint16_t rampUpIntervalSec = 0;
    double rampDownStepV = 0.0;
    uint16_t rampDownIntervalSec = 0;
    ProtectionMode currentProtectionMode = ProtectionMode::Disabled;
    OutputAction currentProtectionAction = OutputAction::None;
    double currentLimitThresholdA = 0.0;
    uint16_t currentSafeBandPct = 10;
    double autoDerateStepV = 0.0;
    RecoveryPolicy recoveryPolicy = RecoveryPolicy::ManualLatch;
    uint16_t autoRetryDelaySec = 0;
    uint16_t autoRetryMaxCount = 0;
    uint16_t autoRetryWindowSec = 0;
};

struct BoardPollSi {
    BoardInfoSi board;
    EnvironmentSi environment;
    std::vector<ChannelStatusSi> channels;
};

} // namespace psb
