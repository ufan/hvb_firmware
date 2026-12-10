// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "psb_board_session.h"

namespace psb::cal {

struct CalibrationPoint {
    int dacCode = 0;
    int32_t adcV = 0;
    int32_t adcI = 0;
    double dmmV = 0.0;
    double dmmI = 0.0;
    bool hasDmmV = false;
    bool hasDmmI = false;
};

struct LinearFitResult {
    double slope = 1.0;
    double intercept = 0.0;
    double r2 = 0.0;
    double maxAbsResidual = 0.0;
    double rmsResidual = 0.0;
    size_t pointCount = 0;
    bool valid = false;
};

struct AxisCoeffRegisters {
    uint16_t k = 0;
    int16_t kExp = 0;
    int16_t b = 0;
    bool valid = false;
};

LinearFitResult computeLinearFit(const std::vector<double>& x, const std::vector<double>& y);

AxisCoeffRegisters encodeAxisFixedDivisor(const LinearFitResult& fit, double divisor);

AxisCoeffRegisters encodeAxisWithAutoExp(const LinearFitResult& fit);

bool verifyFitResiduals(const LinearFitResult& fit,
                        const double maxAllowedAbsResidual,
                        double minR2 = 0.99);

struct CalibrationSweepConfig {
    int dacMin = 0;
    int dacMax = 4095;
    int stepSize = 256;
    int settlementMs = 300;
    int cooldownMs = 50;
    uint16_t safeRampDownStepDac = 512;
    int safeRampDownIntervalMs = 20;
};

struct SweepProgress {
    int stepIndex = 0;
    int totalSteps = 0;
    int dacCode = 0;
    int32_t adcV = 0;
    int32_t adcI = 0;
};

struct SweepOutcome {
    bool ok = false;
    bool aborted = false;
    std::string error;
    std::vector<CalibrationPoint> points;
};

SweepOutcome runCalibrationSweep(
    psb::PsbBoardSession& session,
    int channelIndex,
    const CalibrationSweepConfig& cfg,
    const std::atomic<bool>* abortFlag = nullptr,
    const std::function<void(const SweepProgress&)>& onProgress = {});

} // namespace psb::cal
