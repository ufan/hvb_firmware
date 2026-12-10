// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "psb_board_session.h"

namespace psb::cal {

bool safeRampDownDac(psb::PsbBoardSession& session,
                     int channelIndex,
                     uint16_t currentDacCode,
                     uint16_t stepDac = 512,
                     int stepIntervalMs = 20,
                     std::string* errorOut = nullptr);

int safeAllCalibrationChannels(psb::PsbBoardSession& session,
                               int numChannels,
                               uint16_t stepDac = 512,
                               int stepIntervalMs = 20);

bool unlockAndEnterCalibration(psb::PsbBoardSession& session,
                               std::string* errorOut = nullptr);

class CalibrationSessionGuard {
public:
    CalibrationSessionGuard(psb::PsbBoardSession& session,
                            int numChannels,
                            bool active = true,
                            uint16_t stepDac = 512,
                            int stepIntervalMs = 20);
    ~CalibrationSessionGuard();

    CalibrationSessionGuard(const CalibrationSessionGuard&) = delete;
    CalibrationSessionGuard& operator=(const CalibrationSessionGuard&) = delete;

    bool isActive() const noexcept;
    bool isArmed() const noexcept { return isActive(); }

    void arm() noexcept;
    void disarm() noexcept;
    void release() noexcept;
    bool exitNow();

private:
    psb::PsbBoardSession& m_session;
    int m_numChannels = 0;
    bool m_active = false;
    uint16_t m_stepDac = 512;
    int m_stepIntervalMs = 20;
};

struct FuncPointResult {
    int ch = 0;
    double targetV = 0.0;
    double measuredV = 0.0;
    double errorPct = 0.0;
    double tolerancePct = 2.0;
    bool pass = false;
    std::string detail;
};

struct FuncVerifyConfig {
    std::vector<int> channels;
    std::vector<double> targetVolts;
    double tolerancePct = 2.0;
    int settleMs = 300;
    int retriesOnFault = 1;
};

struct FuncVerifyResult {
    bool pass = false;
    bool aborted = false;
    std::vector<FuncPointResult> points;
};

FuncVerifyResult runFunctionalVerification(
    psb::PsbBoardSession& session,
    const FuncVerifyConfig& cfg,
    const std::atomic<bool>* abortFlag = nullptr);

} // namespace psb::cal
