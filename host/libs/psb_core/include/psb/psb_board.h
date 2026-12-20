// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "psb/enums.h"
#include "psb/error.h"
#include "psb/types_si.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace psb {

class IModbusTransport;
class PsbBoardSession;

// Passive, zero-thread, single-board physical-SI handle for Jianwei voltage
// control boards (jw_hvb, jw_lvb). Owns no background threads and imposes no
// domain protocol or scheduler; callers drive it on their own thread/event loop.
class PsbBoard {
public:
    static std::unique_ptr<PsbBoard> fromModbus(std::shared_ptr<IModbusTransport> transport,
                                                int slaveId);

    ~PsbBoard();

    PsbBoard(PsbBoard&&) noexcept;
    PsbBoard& operator=(PsbBoard&&) noexcept;
    PsbBoard(const PsbBoard&) = delete;
    PsbBoard& operator=(const PsbBoard&) = delete;

    // Verifies Protocol v4.x compatibility, caches board unit exponents and
    // per-channel capability flags, and returns CalibrationModeBlocked if the
    // board is currently left in OpMode::Calibration.
    SdkResult connectAndVerify(int timeoutMs = -1);
    void disconnect();
    bool isConnected() const;
    int slaveId() const;

    // Synchronous SI reads
    SdkResult poll(BoardPollSi& out, int timeoutMs = -1);
    SdkResult readBoardInfo(BoardInfoSi& out, int timeoutMs = -1);
    SdkResult readEnvironment(EnvironmentSi& out, int timeoutMs = -1);
    SdkResult readChannelStatus(int channel, ChannelStatusSi& out, int timeoutMs = -1);
    SdkResult readChannelConfig(int channel, ChannelConfigSi& out);

    // Synchronous SI writes (operational — OpMode::Calibration is blocked)
    SdkResult setOperatingMode(OpMode mode);
    SdkResult setTargetVoltageV(int channel, double volts);
    SdkResult enableOutput(int channel);
    SdkResult disableOutput(int channel, bool immediate = false);
    SdkResult emergencyShutdownChannel(int channel);
    SdkResult emergencyShutdownBoard();
    SdkResult clearChannelFaults(int channel, bool clearHistory = false);
    SdkResult setRampConfig(int channel,
                            double upStepV, uint16_t upIntervalSec,
                            double downStepV, uint16_t downIntervalSec);
    SdkResult setOvercurrentProtection(int channel,
                                       ProtectionMode mode,
                                       OutputAction action,
                                       double thresholdA,
                                       uint16_t safeBandPct = 10,
                                       double autoDerateStepV = 0.0);
    SdkResult setRecoveryConfig(int channel,
                                RecoveryPolicy policy,
                                uint16_t retryDelaySec,
                                uint16_t maxRetries,
                                uint16_t windowSec);
    SdkResult setExtEnvPollIntervalSec(uint16_t seconds);
    SdkResult saveParameters(std::optional<int> channel = std::nullopt);
    SdkResult reloadParameters(std::optional<int> channel = std::nullopt);

    // Low-level register escape hatch
    PsbBoardSession& session() noexcept;
    const PsbBoardSession& session() const noexcept;

private:
    struct Impl;
    explicit PsbBoard(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace psb
