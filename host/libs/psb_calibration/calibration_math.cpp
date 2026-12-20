// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "calibration_math.h"
#include "calibration_safety.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace psb::cal {

namespace {

constexpr int kMinCalKExp = -12;
constexpr int kMaxCalKExp = 4;
constexpr double kMaxCalK = 999999999.0;

constexpr double kPow10[13] = {
    1.0,
    10.0,
    100.0,
    1000.0,
    10000.0,
    100000.0,
    1000000.0,
    10000000.0,
    100000000.0,
    1000000000.0,
    10000000000.0,
    100000000000.0,
    1000000000000.0,
};

int16_t inferPowerOfTenExp(double divisor) {
    for (int exp = kMinCalKExp; exp <= kMaxCalKExp; ++exp) {
        const double expectedDivisor = (exp <= 0)
            ? kPow10[-exp]
            : (1.0 / kPow10[exp]);
        if (std::abs(divisor - expectedDivisor) <= expectedDivisor * 1e-9) {
            return static_cast<int16_t>(exp);
        }
    }
    return 0;
}

bool interruptibleSleepMs(int ms, const std::atomic<bool>* abortFlag) {
    if (abortFlag && abortFlag->load()) {
        return false;
    }
    if (ms <= 0) {
        return true;
    }
    if (!abortFlag) {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        return true;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!abortFlag->load()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return true;
        }
        const auto sliceEnd = std::min(deadline, now + std::chrono::milliseconds(20));
        std::this_thread::sleep_until(sliceEnd);
    }
    return false;
}

} // namespace

LinearFitResult computeLinearFit(const std::vector<double>& x, const std::vector<double>& y) {
    LinearFitResult r;
    const size_t n = x.size();
    if (n < 2 || n != y.size()) {
        return r;
    }

    double sumX = 0.0;
    double sumY = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(x[i]) || !std::isfinite(y[i])) {
            return r;
        }
        sumX += x[i];
        sumY += y[i];
    }

    const double nD = static_cast<double>(n);
    const double meanX = sumX / nD;
    const double meanY = sumY / nD;
    if (!std::isfinite(meanX) || !std::isfinite(meanY)) {
        return r;
    }

    double sxx = 0.0;
    double sxy = 0.0;
    double syy = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double dx = x[i] - meanX;
        const double dy = y[i] - meanY;
        sxx += dx * dx;
        sxy += dx * dy;
        syy += dy * dy;
    }

    const double denom = nD * sxx;
    if (!std::isfinite(denom) || std::abs(denom) < 1e-12) {
        return r;
    }

    const double slope = sxy / sxx;
    const double intercept = meanY - slope * meanX;
    if (!std::isfinite(slope) || !std::isfinite(intercept)) {
        return r;
    }

    double ssRes = 0.0;
    double maxAbsRes = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double res = y[i] - (slope * x[i] + intercept);
        const double absRes = std::abs(res);
        if (absRes > maxAbsRes) {
            maxAbsRes = absRes;
        }
        ssRes += res * res;
    }

    const double rmsRes = std::sqrt(ssRes / nD);
    const double r2 = (syy < 1e-24)
        ? ((ssRes < 1e-24) ? 1.0 : 0.0)
        : (1.0 - ssRes / syy);

    if (!std::isfinite(r2) || !std::isfinite(maxAbsRes) || !std::isfinite(rmsRes)) {
        return r;
    }

    r.slope = slope;
    r.intercept = intercept;
    r.r2 = r2;
    r.maxAbsResidual = maxAbsRes;
    r.rmsResidual = rmsRes;
    r.pointCount = n;
    r.valid = true;
    return r;
}

AxisCoeffRegisters encodeAxisFixedDivisor(const LinearFitResult& fit, double divisor) {
    AxisCoeffRegisters out;
    if (!fit.valid || !std::isfinite(fit.slope) || !std::isfinite(fit.intercept) ||
        !std::isfinite(divisor) || divisor <= 0.0) {
        return out;
    }
    if (fit.slope < 0.0) {
        return out;
    }

    const double rawK = std::round(fit.slope * divisor);
    const double rawB = std::round(fit.intercept);

    out.kExp = inferPowerOfTenExp(divisor);
    if (std::isfinite(rawK)) {
        out.k = static_cast<uint32_t>(std::clamp(rawK, 0.0, kMaxCalK));
    }
    if (std::isfinite(rawB)) {
        out.b = static_cast<int32_t>(std::clamp(rawB, -2147483648.0, 2147483647.0));
    }

    if (!std::isfinite(rawK) || !std::isfinite(rawB) ||
        rawK < 0.0 || rawK > kMaxCalK ||
        rawB < -2147483648.0 || rawB > 2147483647.0) {
        out.valid = false;
        return out;
    }

    out.valid = true;
    return out;
}

AxisCoeffRegisters encodeAxisWithAutoExp(const LinearFitResult& fit) {
    AxisCoeffRegisters out;
    if (!fit.valid || !std::isfinite(fit.slope) || !std::isfinite(fit.intercept)) {
        return out;
    }
    if (fit.slope <= 0.0) {
        return out;
    }

    const double rawB = std::round(fit.intercept);
    if (std::isfinite(rawB)) {
        out.b = static_cast<int32_t>(std::clamp(rawB, -2147483648.0, 2147483647.0));
    }
    if (!std::isfinite(rawB) || rawB < -2147483648.0 || rawB > 2147483647.0) {
        return out;
    }

    for (int exp = kMinCalKExp; exp <= kMaxCalKExp; ++exp) {
        const double scaled = (exp <= 0)
            ? (fit.slope * kPow10[-exp])
            : (fit.slope / kPow10[exp]);
        const double kCandidate = std::round(scaled);
        if (std::isfinite(kCandidate) && kCandidate >= 1.0 && kCandidate <= kMaxCalK) {
            out.k = static_cast<uint32_t>(kCandidate);
            out.kExp = static_cast<int16_t>(exp);
            out.valid = true;
            return out;
        }
    }

    return out;
}

bool verifyFitResiduals(const LinearFitResult& fit,
                        const double maxAllowedAbsResidual,
                        double minR2) {
    if (!fit.valid || !std::isfinite(maxAllowedAbsResidual) || maxAllowedAbsResidual < 0.0 ||
        !std::isfinite(minR2) || !std::isfinite(fit.maxAbsResidual) || !std::isfinite(fit.r2)) {
        return false;
    }
    return fit.maxAbsResidual <= maxAllowedAbsResidual && fit.r2 >= minR2;
}

SweepOutcome runCalibrationSweep(
    psb::PsbBoardSession& session,
    int channelIndex,
    const CalibrationSweepConfig& cfg,
    const std::atomic<bool>* abortFlag,
    const std::function<void(const SweepProgress&)>& onProgress) {
    SweepOutcome outcome;

    if (channelIndex < 0) {
        outcome.error = "invalid channel index";
        return outcome;
    }
    if (cfg.dacMin < 0 || cfg.dacMax > 65535 || cfg.dacMin > cfg.dacMax) {
        outcome.error = "invalid DAC sweep range";
        return outcome;
    }
    if (cfg.stepSize <= 0) {
        outcome.error = "invalid sweep step size";
        return outcome;
    }
    if (cfg.settlementMs < 0 || cfg.cooldownMs < 0 || cfg.safeRampDownIntervalMs < 0) {
        outcome.error = "negative sweep timing parameter";
        return outcome;
    }
    if (abortFlag && abortFlag->load()) {
        outcome.aborted = true;
        outcome.error = "aborted";
        return outcome;
    }

    if (!session.writeCalibrationOutputEnable(channelIndex, true)) {
        outcome.error = session.lastError().empty()
            ? "failed to enable calibration output"
            : session.lastError();
        return outcome;
    }

    uint16_t lastCommandedDac = 0;
    const int totalSteps = (cfg.dacMax - cfg.dacMin) / cfg.stepSize + 1;
    int stepIndex = 0;

    for (int dac = cfg.dacMin; dac <= cfg.dacMax; dac += cfg.stepSize) {
        if (abortFlag && abortFlag->load()) {
            outcome.aborted = true;
            outcome.error = "aborted";
            break;
        }

        const uint16_t dacCode = static_cast<uint16_t>(dac);
        if (!session.writeRawDacCode(channelIndex, dacCode)) {
            outcome.error = session.lastError().empty()
                ? "failed to write raw DAC code"
                : session.lastError();
            break;
        }
        lastCommandedDac = dacCode;

        if (!interruptibleSleepMs(cfg.settlementMs, abortFlag)) {
            outcome.aborted = true;
            outcome.error = "aborted";
            break;
        }

        if (!session.sendCalibrationSampleCommand(channelIndex)) {
            outcome.error = session.lastError().empty()
                ? "failed to send calibration sample command"
                : session.lastError();
            break;
        }

        if (!interruptibleSleepMs(cfg.cooldownMs, abortFlag)) {
            outcome.aborted = true;
            outcome.error = "aborted";
            break;
        }

        CalibrationSnapshot snap;
        if (!session.readCalibrationSnapshotChecked(channelIndex, snap)) {
            outcome.error = session.lastError().empty()
                ? "failed to read calibration snapshot"
                : session.lastError();
            break;
        }

        CalibrationPoint pt;
        pt.dacCode = dac;
        pt.adcV = snap.rawAdcVoltage;
        pt.adcI = snap.rawAdcCurrent;
        outcome.points.push_back(pt);

        if (onProgress) {
            SweepProgress prog;
            prog.stepIndex = stepIndex;
            prog.totalSteps = totalSteps;
            prog.dacCode = dac;
            prog.adcV = snap.rawAdcVoltage;
            prog.adcI = snap.rawAdcCurrent;
            onProgress(prog);
        }
        ++stepIndex;
    }

    std::string rampErr;
    const bool rampOk = safeRampDownDac(
        session,
        channelIndex,
        lastCommandedDac,
        cfg.safeRampDownStepDac,
        cfg.safeRampDownIntervalMs,
        &rampErr);

    if (!outcome.aborted && outcome.error.empty()) {
        if (rampOk) {
            outcome.ok = true;
        } else {
            outcome.ok = false;
            outcome.error = rampErr.empty() ? "safe ramp-down failed" : rampErr;
        }
    }

    return outcome;
}

} // namespace psb::cal
