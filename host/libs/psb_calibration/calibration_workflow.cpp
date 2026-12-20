// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "calibration_workflow.h"

#include "calibration_safety.h"
#include "register_map.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <sstream>
#include <thread>

namespace psb::cal {

namespace {

constexpr int kMinCalKExp = -12;
constexpr int kMaxCalKExp = 4;
constexpr long long kMaxCalK = 999999999LL;
constexpr uint16_t kVariantJwLvb = 2;

void setErr(std::string* errorOut, const std::string& msg) {
    if (errorOut) {
        *errorOut = msg;
    }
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

bool ensureCalibrationModeActive(psb::PsbBoardSession& session, std::string* errorOut) {
    SystemInfo sysInfo;
    if (!session.readSystemInfoChecked(sysInfo)) {
        setErr(errorOut, session.lastError().empty()
                             ? "Failed to read system info before entering Calibration Mode"
                             : session.lastError());
        return false;
    }
    if (sysInfo.activeOpMode == OpMode::Calibration) {
        return true;
    }
    return unlockAndEnterCalibration(session, errorOut);
}

void steppedReverseRampDown(psb::PsbBoardSession& session,
                            int ch,
                            const std::vector<uint16_t>& visitedCodes,
                            int stepDelayMs,
                            std::vector<uint16_t>& rampDownOut) {
    std::vector<uint16_t> descent;
    if (visitedCodes.size() > 1) {
        descent.reserve(visitedCodes.size() - 1);
        for (size_t i = 0; i + 1 < visitedCodes.size(); ++i) {
            if (visitedCodes[i] > 0) {
                descent.push_back(visitedCodes[i]);
            }
        }
        std::sort(descent.begin(), descent.end(), std::greater<uint16_t>());
        descent.erase(std::unique(descent.begin(), descent.end()), descent.end());
    }

    for (uint16_t code : descent) {
        rampDownOut.push_back(code);
        (void)session.writeRawDacCode(ch, code);
        if (stepDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(stepDelayMs));
        }
    }

    if (!visitedCodes.empty()) {
        rampDownOut.push_back(0);
    }
    (void)session.writeRawDacCode(ch, 0);
    if (!visitedCodes.empty() && stepDelayMs > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(stepDelayMs));
    }
    (void)session.writeCalibrationOutputEnable(ch, false);
}

bool waitForStableRawVoltage(psb::PsbBoardSession& session,
                             int ch,
                             uint16_t caps,
                             const HvbCalibrationConfig& cfg,
                             const std::atomic<bool>* abortFlag,
                             int32_t& lastRawVOut,
                             bool& settledOut,
                             bool& abortedOut) {
    settledOut = false;
    abortedOut = false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, cfg.settleTimeoutMs));
    bool hasPrev = false;
    int32_t prevV = 0;
    int stableCount = 0;
    int attempts = 0;

    while (true) {
        if (abortFlag && abortFlag->load()) {
            abortedOut = true;
            return false;
        }
        if (!session.sendCalibrationSampleCommand(ch)) {
            return false;
        }
        ChannelInfo ci;
        if (!session.readChannelInfoChecked(ch, caps, ci)) {
            return false;
        }
        ++attempts;
        if ((ci.status & ChStatus::MEASUREMENT_STALE) == 0) {
            CalibrationSnapshot snap;
            if (!session.readCalibrationSnapshotChecked(ch, snap)) {
                return false;
            }
            const int32_t v = snap.rawAdcVoltage;
            lastRawVOut = v;
            const double tol = std::max(cfg.settleToleranceFloor,
                                        std::abs(static_cast<double>(v)) * cfg.settleToleranceFrac);
            if (hasPrev && std::abs(static_cast<double>(v) - static_cast<double>(prevV)) <= tol) {
                ++stableCount;
                if (stableCount >= std::max(1, cfg.settleStableCount)) {
                    settledOut = true;
                    return true;
                }
            } else {
                stableCount = 0;
            }
            prevV = v;
            hasPrev = true;
        }

        if (std::chrono::steady_clock::now() >= deadline) {
            settledOut = (attempts > 0 && cfg.settleStableCount <= 0);
            return true;
        }
        if (!interruptibleSleepMs(cfg.settlePollMs, abortFlag)) {
            abortedOut = true;
            return false;
        }
    }
}

bool sampleHvbPoint(psb::PsbBoardSession& session,
                    int ch,
                    uint16_t caps,
                    int nSamples,
                    int interSampleMs,
                    IDmmClient* dmm,
                    const std::atomic<bool>* abortFlag,
                    std::vector<double>& rawVOut,
                    std::vector<double>& rawIOut,
                    std::vector<double>& dmmVOut,
                    bool& abortedOut,
                    std::string& errorOut) {
    rawVOut.clear();
    rawIOut.clear();
    dmmVOut.clear();
    abortedOut = false;
    const int n = std::max(1, nSamples);

    for (int i = 0; i < n; ++i) {
        if (abortFlag && abortFlag->load()) {
            abortedOut = true;
            errorOut = "Calibration aborted by operator";
            return false;
        }
        if (!session.sendCalibrationSampleCommand(ch)) {
            errorOut = session.lastError().empty()
                           ? "Calibration sample command failed"
                           : session.lastError();
            return false;
        }
        ChannelInfo ci;
        if (!session.readChannelInfoChecked(ch, caps, ci)) {
            errorOut = session.lastError().empty()
                           ? "Failed to read channel raw ADC values"
                           : session.lastError();
            return false;
        }
        if ((ci.status & ChStatus::MEASUREMENT_STALE) == 0) {
            CalibrationSnapshot snap;
            if (!session.readCalibrationSnapshotChecked(ch, snap)) {
                errorOut = session.lastError().empty()
                               ? "Failed to read calibration snapshot"
                               : session.lastError();
                return false;
            }
            double dmmV = 0.0;
            if (dmm != nullptr) {
                if (!dmm->readDcVolts(dmmV, &errorOut)) {
                    return false;
                }
                dmmVOut.push_back(dmmV);
            }
            rawVOut.push_back(static_cast<double>(snap.rawAdcVoltage));
            rawIOut.push_back(static_cast<double>(snap.rawAdcCurrent));
        }
        if (i + 1 < n && !interruptibleSleepMs(interSampleMs, abortFlag)) {
            abortedOut = true;
            errorOut = "Calibration aborted by operator";
            return false;
        }
    }
    if (rawVOut.empty() || (dmm != nullptr && dmmVOut.empty())) {
        errorOut = "No non-stale ADC/DMM samples collected at calibration point";
        return false;
    }
    return true;
}

double vectorMean(const std::vector<double>& v) {
    if (v.empty()) {
        return 0.0;
    }
    return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
}

std::vector<int> samplesForPoints(const std::vector<double>& fractions,
                                  const std::vector<int>& configured) {
    std::vector<int> out;
    out.reserve(fractions.size());
    for (size_t i = 0; i < fractions.size(); ++i) {
        if (i < configured.size()) {
            out.push_back(std::max(1, configured[i]));
        } else if (!configured.empty()) {
            out.push_back(std::max(1, configured.back()));
        } else {
            out.push_back(5);
        }
    }
    return out;
}

std::string formatDoubleFixed(double v, int decimals) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

} // namespace

// ---------------------------------------------------------------------------
// Coefficient Math Helpers
// ---------------------------------------------------------------------------
bool readChannelCalTriplet(psb::PsbBoardSession& session,
                           int ch,
                           ChannelCalTriplet& out,
                           std::string* errorOut) {
    uint16_t caps = 0;
    if (!session.readChannelCapabilities(ch, caps)) {
        setErr(errorOut, session.lastError().empty()
                             ? "Failed to read channel capabilities"
                             : session.lastError());
        return false;
    }
    ChannelCalConfig cfg;
    if (!session.readChannelCalConfigChecked(ch, caps, cfg)) {
        setErr(errorOut, session.lastError().empty()
                             ? "Failed to read channel calibration coefficients"
                             : session.lastError());
        return false;
    }

    out = ChannelCalTriplet{};
    if ((caps & CH_CAP_RAW_OUTPUT_DRIVE) != 0) {
        out.out.k = cfg.outCalK;
        out.out.kExp = cfg.outCalKExp;
        out.out.b = cfg.outCalB;
        out.out.valid = true;
    }
    if ((caps & CH_CAP_VOLTAGE_MEASUREMENT) != 0) {
        out.measV.k = cfg.measVCalK;
        out.measV.kExp = cfg.measVCalKExp;
        out.measV.b = cfg.measVCalB;
        out.measV.valid = true;
    }
    if ((caps & CH_CAP_CURRENT_MEASUREMENT) != 0) {
        out.measI.k = cfg.measICalK;
        out.measI.kExp = cfg.measICalKExp;
        out.measI.b = cfg.measICalB;
        out.measI.valid = true;
    }
    out.valid = true;
    return true;
}

double applyCalGain(double raw, uint32_t k, int16_t kExp) {
    return raw * static_cast<double>(k) * std::pow(10.0, static_cast<double>(kExp));
}

uint16_t dacCodeForVoltageRaw(double targetVRaw,
                              uint32_t outK,
                              int16_t outKExp,
                              int32_t outB) {
    const double rawCode = applyCalGain(targetVRaw, outK, outKExp) + static_cast<double>(outB);
    if (!std::isfinite(rawCode)) {
        return 0;
    }
    const long long rounded = std::llround(rawCode);
    return static_cast<uint16_t>(std::clamp<long long>(rounded, 0LL, 65535LL));
}

AxisCoeffRegisters encodeGainWithExpHint(double gain, int16_t kExpHint) {
    AxisCoeffRegisters out;
    if (!std::isfinite(gain) || gain <= 0.0) {
        return out;
    }

    int kExp = std::clamp<int>(kExpHint, kMinCalKExp, kMaxCalKExp);
    for (int iter = 0; iter < 24; ++iter) {
        const double d = std::pow(10.0, static_cast<double>(-kExp));
        const long long k = std::llround(gain * d);
        if (k > kMaxCalK) {
            if (kExp < kMaxCalKExp) {
                ++kExp;
                continue;
            }
            break;
        }
        // Shift toward higher precision (more negative kExp) up to 9-digit mantissa.
        if (kExp > kMinCalKExp) {
            const long long kFiner = std::llround(gain * std::pow(10.0, static_cast<double>(-(kExp - 1))));
            if (kFiner >= 1LL && kFiner <= kMaxCalK) {
                --kExp;
                continue;
            }
        }
        if (k >= 1LL && k <= kMaxCalK) {
            out.k = static_cast<uint32_t>(k);
            out.kExp = static_cast<int16_t>(kExp);
            out.valid = true;
            return out;
        }
        if (kExp < kMaxCalKExp) {
            ++kExp;
        } else {
            break;
        }
    }

    kExp = std::clamp(kExp, kMinCalKExp, kMaxCalKExp);
    const double d = std::pow(10.0, static_cast<double>(-kExp));
    const double scaled = gain * d;
    if (!std::isfinite(scaled) || scaled < 0.5 || scaled > static_cast<double>(kMaxCalK) + 0.5) {
        out.valid = false;
        return out;
    }
    const long long k = std::llround(scaled);
    if (k < 1LL || k > kMaxCalK) {
        out.valid = false;
        return out;
    }
    out.k = static_cast<uint32_t>(k);
    out.kExp = static_cast<int16_t>(kExp);
    out.valid = true;
    return out;
}

HvbFitResult fitHvbMeasV(const std::vector<double>& rawVMeans,
                         const std::vector<double>& dmmVoltsMeans,
                         int16_t vKExpHint,
                         double maxAllowedResidualV,
                         int16_t voltageUnitExp) {
    HvbFitResult res;
    if (rawVMeans.size() < 2 || rawVMeans.size() != dmmVoltsMeans.size()) {
        res.error = "fitHvbMeasV requires >= 2 matching sample points";
        return res;
    }

    const double unitV = std::pow(10.0, static_cast<double>(voltageUnitExp));
    std::vector<double> dmmVRaw;
    dmmVRaw.reserve(dmmVoltsMeans.size());
    for (double v : dmmVoltsMeans) {
        dmmVRaw.push_back(v / unitV);
    }

    const LinearFitResult lin = computeLinearFit(rawVMeans, dmmVRaw);
    if (!lin.valid || lin.slope <= 0.0) {
        res.error = "Degenerate or non-positive meas-v linear fit";
        return res;
    }

    const long long roundedB = std::llround(lin.intercept);
    if (roundedB < INT32_MIN || roundedB > INT32_MAX) {
        res.error = "v_cal_b=" + std::to_string(roundedB) + " out of int32 range";
        return res;
    }

    AxisCoeffRegisters coeffs = encodeGainWithExpHint(lin.slope, vKExpHint);
    if (!coeffs.valid) {
        res.error = "meas-v gain out of representable 9-digit range";
        return res;
    }
    coeffs.b = static_cast<int32_t>(roundedB);

    const double qSlope = static_cast<double>(coeffs.k) * std::pow(10.0, static_cast<double>(coeffs.kExp));
    double maxAbsResidRaw = 0.0;
    res.residualsV.reserve(rawVMeans.size());
    for (size_t i = 0; i < rawVMeans.size(); ++i) {
        const double pred = rawVMeans[i] * qSlope + static_cast<double>(coeffs.b);
        const double r = dmmVRaw[i] - pred;
        maxAbsResidRaw = std::max(maxAbsResidRaw, std::abs(r));
        res.residualsV.push_back(r * unitV);
    }
    res.maxResidualV = maxAbsResidRaw * unitV;
    res.coeffs = coeffs;

    if (!std::isfinite(res.maxResidualV) || res.maxResidualV > maxAllowedResidualV) {
        res.error = "meas-v max residual " + formatDoubleFixed(res.maxResidualV, 4) +
                    " V exceeds " + formatDoubleFixed(maxAllowedResidualV, 2) + " V";
        return res;
    }
    res.ok = true;
    return res;
}

HvbFitResult fitHvbOutCal(const std::vector<double>& unloadedTrueVRaw,
                          const std::vector<int>& dacCodes,
                          int16_t outKExpHint,
                          double maxAllowedResidualV,
                          int16_t voltageUnitExp) {
    HvbFitResult res;
    if (unloadedTrueVRaw.size() < 2 || unloadedTrueVRaw.size() != dacCodes.size()) {
        res.error = "fitHvbOutCal requires >= 2 matching sample points";
        return res;
    }

    std::vector<double> dacDoubles;
    dacDoubles.reserve(dacCodes.size());
    for (int c : dacCodes) {
        dacDoubles.push_back(static_cast<double>(c));
    }

    const LinearFitResult lin = computeLinearFit(unloadedTrueVRaw, dacDoubles);
    if (!lin.valid || lin.slope <= 0.0) {
        res.error = "Degenerate or non-positive out linear fit";
        return res;
    }

    const long long roundedB = std::llround(lin.intercept);
    if (roundedB < INT32_MIN || roundedB > INT32_MAX) {
        res.error = "out_cal_b=" + std::to_string(roundedB) + " out of int32 range";
        return res;
    }

    AxisCoeffRegisters coeffs = encodeGainWithExpHint(lin.slope, outKExpHint);
    if (!coeffs.valid) {
        res.error = "out gain out of representable 9-digit range";
        return res;
    }
    coeffs.b = static_cast<int32_t>(roundedB);

    const double unitV = std::pow(10.0, static_cast<double>(voltageUnitExp));
    const double qSlope = static_cast<double>(coeffs.k) * std::pow(10.0, static_cast<double>(coeffs.kExp));
    double maxAbsResidDac = 0.0;
    res.residualsV.reserve(unloadedTrueVRaw.size());
    for (size_t i = 0; i < unloadedTrueVRaw.size(); ++i) {
        const double predDac = unloadedTrueVRaw[i] * qSlope + static_cast<double>(coeffs.b);
        const double rDac = dacDoubles[i] - predDac;
        maxAbsResidDac = std::max(maxAbsResidDac, std::abs(rDac));
        res.residualsV.push_back((rDac / qSlope) * unitV);
    }
    res.maxResidualV = (maxAbsResidDac / qSlope) * unitV;
    res.coeffs = coeffs;

    if (!std::isfinite(res.maxResidualV) || res.maxResidualV > maxAllowedResidualV) {
        res.error = "out max residual " + formatDoubleFixed(res.maxResidualV, 4) +
                    " V exceeds " + formatDoubleFixed(maxAllowedResidualV, 2) + " V";
        return res;
    }
    res.ok = true;
    return res;
}

HvbCurrentOffsetResult evaluateHvbUnloadedIOffset(const std::vector<double>& rawIMeans,
                                                  uint32_t iK,
                                                  int16_t iKExp,
                                                  int32_t iBOld,
                                                  double loadSuspectFraction,
                                                  int16_t currentUnitExp) {
    HvbCurrentOffsetResult res;
    if (rawIMeans.empty()) {
        res.error = "No raw current samples supplied";
        return res;
    }

    const double unitA = std::pow(10.0, static_cast<double>(currentUnitExp));
    // Physical unloaded current suspect ceiling (~6.55 uA * loadSuspectFraction, ~328 nA at 5%)
    const double loadThresholdA = loadSuspectFraction * 6.5535e-6;
    const double loadThreshold = loadThresholdA / unitA;
    std::vector<double> calibratedOld;
    std::vector<double> impliedB;
    calibratedOld.reserve(rawIMeans.size());
    impliedB.reserve(rawIMeans.size());

    double maxAbsOld = 0.0;
    for (double rawI : rawIMeans) {
        const double scaled = applyCalGain(rawI, iK, iKExp);
        const double cOld = scaled + static_cast<double>(iBOld);
        calibratedOld.push_back(cOld);
        maxAbsOld = std::max(maxAbsOld, std::abs(cOld));

        const double imp = -scaled;
        impliedB.push_back(imp);
        const long long r = std::llround(imp);
        res.impliedBPerPoint.push_back(static_cast<int32_t>(std::clamp<long long>(
            r, static_cast<long long>(INT32_MIN), static_cast<long long>(INT32_MAX))));
    }

    const auto [minOldIt, maxOldIt] = std::minmax_element(calibratedOld.begin(), calibratedOld.end());
    const double iSpanOld = *maxOldIt - *minOldIt;
    const auto [minImpIt, maxImpIt] = std::minmax_element(impliedB.begin(), impliedB.end());
    res.spreadRaw = *maxImpIt - *minImpIt;

    if (maxAbsOld > loadThreshold || iSpanOld > loadThreshold) {
        res.error = "real load suspected (max |I|=" + formatDoubleFixed(maxAbsOld * unitA * 1e9, 1) +
                    " nA, spread=" + formatDoubleFixed(iSpanOld * unitA * 1e9, 1) +
                    " nA, threshold=" + formatDoubleFixed(loadThresholdA * 1e9, 1) + " nA)";
        return res;
    }

    const long long iBNew = std::llround(impliedB[0]);
    if (iBNew < INT32_MIN || iBNew > INT32_MAX) {
        res.error = "i_cal_b=" + std::to_string(iBNew) + " out of int32 range";
        return res;
    }

    res.iB = static_cast<int32_t>(iBNew);
    res.ok = true;
    return res;
}

bool looksLikeLvbRealLoad(double meanMa,
                          double stdevMa,
                          double absMeanThresholdMa,
                          double maxRelNoise) {
    if (std::abs(meanMa) < absMeanThresholdMa) {
        return false;
    }
    const double relNoise = (std::abs(meanMa) > 1e-9) ? (stdevMa / std::abs(meanMa)) : 0.0;
    return relNoise < maxRelNoise;
}

LvbZeroOffsetChannelResult evaluateLvbZeroCurrentOffset(
    int ch,
    const std::vector<double>& measCurrentSamplesRaw,
    int32_t bOld,
    int16_t currentUnitExp,
    double absLoadMeanThresholdMa,
    double maxLoadRelNoise,
    bool forceLoaded) {
    LvbZeroOffsetChannelResult res;
    res.ch = ch;
    res.bOld = bOld;
    res.sampleCount = static_cast<int>(measCurrentSamplesRaw.size());

    if (measCurrentSamplesRaw.empty()) {
        res.skipped = true;
        res.skipReason = "no valid (non-stale) samples collected";
        return res;
    }

    const double meanRaw = vectorMean(measCurrentSamplesRaw);
    double stdevRaw = 0.0;
    if (measCurrentSamplesRaw.size() > 1) {
        double sumSq = 0.0;
        for (double v : measCurrentSamplesRaw) {
            const double d = v - meanRaw;
            sumSq += d * d;
        }
        stdevRaw = std::sqrt(sumSq / static_cast<double>(measCurrentSamplesRaw.size() - 1));
    }

    const double rawToMa = std::pow(10.0, static_cast<double>(currentUnitExp) + 3.0);
    res.meanMa = meanRaw * rawToMa;
    res.stdevMa = stdevRaw * rawToMa;

    if (looksLikeLvbRealLoad(res.meanMa, res.stdevMa, absLoadMeanThresholdMa, maxLoadRelNoise) &&
        !forceLoaded) {
        res.skipped = true;
        res.skipReason = "looks like a real load, not no-load noise (mean=" +
                         formatDoubleFixed(res.meanMa, 1) + " mA, stdev=" +
                         formatDoubleFixed(res.stdevMa, 1) + " mA)";
        return res;
    }

    const long long bNew = std::llround(static_cast<double>(bOld) - meanRaw);
    if (bNew < INT32_MIN || bNew > INT32_MAX) {
        res.skipped = true;
        res.skipReason = "computed B=" + std::to_string(bNew) + " out of int32 range";
        return res;
    }
    res.bNew = static_cast<int32_t>(bNew);
    return res;
}

// ---------------------------------------------------------------------------
// Hardware Workflows
// ---------------------------------------------------------------------------
HvbStep1Outcome runHvbStep1MeasV(psb::PsbBoardSession& session,
                                 IDmmClient& dmm,
                                 int ch,
                                 const HvbCalibrationConfig& cfg,
                                 const std::atomic<bool>* abortFlag) {
    HvbStep1Outcome outcome;
    if (abortFlag && abortFlag->load()) {
        outcome.aborted = true;
        outcome.error = "Aborted before start";
        return outcome;
    }

    uint16_t caps = 0;
    if (!session.readChannelCapabilities(ch, caps)) {
        outcome.error = session.lastError().empty()
                            ? "Failed to read channel capabilities"
                            : session.lastError();
        return outcome;
    }
    if ((caps & (CH_CAP_RAW_OUTPUT_DRIVE | CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT)) !=
        (CH_CAP_RAW_OUTPUT_DRIVE | CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT)) {
        outcome.error = "Channel does not support HVB voltage/current/DAC calibration";
        return outcome;
    }

    if (!readChannelCalTriplet(session, ch, outcome.beforeCal, &outcome.error)) {
        return outcome;
    }
    if (!ensureCalibrationModeActive(session, &outcome.error)) {
        return outcome;
    }
    if (!dmm.configureDcVolts(cfg.dmmRangeV, cfg.dmmNplc, &outcome.error)) {
        return outcome;
    }
    if (cfg.fractions.size() < 2) {
        outcome.error = "At least 2 calibration fractions required";
        return outcome;
    }

    if (!session.writeCalibrationOutputEnable(ch, true)) {
        outcome.error = session.lastError().empty()
                            ? "Failed to enable calibration output"
                            : session.lastError();
        return outcome;
    }

    const auto sampleCounts = samplesForPoints(cfg.fractions, cfg.samplesPerPoint);
    std::vector<double> rawVMeans;
    std::vector<double> dmmVMeans;
    bool aborted = false;

    for (size_t i = 0; i < cfg.fractions.size(); ++i) {
        if (abortFlag && abortFlag->load()) {
            aborted = true;
            outcome.error = "Aborted during Step 1 sweep";
            break;
        }
        const double unitV = std::pow(10.0, static_cast<double>(session.voltageUnitExp()));
        const double targetVRaw = std::round(cfg.fractions[i] * cfg.maxVoltageRaw);
        const double nominalV = targetVRaw * unitV;
        const uint16_t dacCode = dacCodeForVoltageRaw(
            targetVRaw,
            outcome.beforeCal.out.k,
            outcome.beforeCal.out.kExp,
            outcome.beforeCal.out.b);

        if (cfg.onProgress) {
            cfg.onProgress({ch, static_cast<int>(i), static_cast<int>(cfg.fractions.size()),
                            nominalV, dacCode, "step1_meas_v"});
        }

        if (!session.writeRawDacCode(ch, dacCode)) {
            outcome.error = session.lastError().empty()
                                ? "Failed to write calibration DAC code"
                                : session.lastError();
            break;
        }
        outcome.visitedDacCodes.push_back(dacCode);

        if (cfg.onBeforeSample) {
            cfg.onBeforeSample(ch, static_cast<int>(i), dacCode);
        }

        int32_t settledRaw = 0;
        bool settled = false;
        bool waitAborted = false;
        if (!waitForStableRawVoltage(session, ch, caps, cfg, abortFlag,
                                     settledRaw, settled, waitAborted)) {
            if (waitAborted) {
                aborted = true;
                outcome.error = "Aborted during Step 1 settle";
            } else {
                outcome.error = session.lastError().empty()
                                    ? "Failed polling voltage stability"
                                    : session.lastError();
            }
            break;
        }

        std::vector<double> vs, ins, dmms;
        bool sampleAborted = false;
        std::string sampleErr;
        if (!sampleHvbPoint(session, ch, caps, sampleCounts[i], cfg.interSampleMs, &dmm,
                            abortFlag, vs, ins, dmms, sampleAborted, sampleErr)) {
            aborted = sampleAborted;
            outcome.error = sampleErr;
            break;
        }

        const double vMean = vectorMean(vs);
        const double iMean = vectorMean(ins);
        const double dmmMean = vectorMean(dmms);
        rawVMeans.push_back(vMean);
        dmmVMeans.push_back(dmmMean);

        HvbPointRecord pt;
        pt.nominalV = nominalV;
        pt.dacCode = dacCode;
        pt.settled = settled;
        pt.nSamples = static_cast<int>(vs.size());
        pt.rawVMean = vMean;
        pt.rawIMean = iMean;
        pt.refVolts = dmmMean;
        outcome.points.push_back(pt);
    }

    // Guaranteed stepped reverse ramp-down through visited DAC codes -> 0 -> cal disable.
    steppedReverseRampDown(session, ch, outcome.visitedDacCodes,
                           cfg.rampDownStepMs, outcome.rampDownDacCodes);

    outcome.aborted = aborted;
    if (aborted || !outcome.error.empty()) {
        return outcome;
    }

    outcome.fit = fitHvbMeasV(rawVMeans, dmmVMeans,
                              outcome.beforeCal.measV.kExp, cfg.maxResidualV,
                              session.voltageUnitExp());
    for (size_t i = 0; i < outcome.points.size() && i < outcome.fit.residualsV.size(); ++i) {
        outcome.points[i].residualV = outcome.fit.residualsV[i];
    }
    if (!outcome.fit.ok) {
        outcome.error = outcome.fit.error;
        return outcome;
    }

    if (!session.writeCalibrationMeasVAxis(ch, outcome.fit.coeffs.k, outcome.fit.coeffs.b,
                                           outcome.fit.coeffs.kExp) ||
        !session.sendCalibrationCommitCommand(ch)) {
        outcome.error = session.lastError().empty()
                            ? "Failed writing or committing Step 1 meas-v calibration"
                            : session.lastError();
        return outcome;
    }

    outcome.committed = true;
    outcome.ok = true;
    return outcome;
}

bool verifyDmmDisconnected(IDmmClient& dmm,
                           double maxVolts,
                           double& actualVoltsOut,
                           std::string* errorOut) {
    actualVoltsOut = 0.0;
    if (dmm.transportKind() == DmmTransportKind::Manual) {
        return true;
    }
    if (!dmm.readDcVolts(actualVoltsOut, errorOut)) {
        return false;
    }
    if (std::abs(actualVoltsOut) > maxVolts) {
        setErr(errorOut, "DMM still reads " + formatDoubleFixed(actualVoltsOut, 2) +
                             " V (exceeds " + formatDoubleFixed(maxVolts, 1) +
                             " V disconnect limit); disconnect DMM leads before Step 2");
        return false;
    }
    return true;
}

HvbStep2Outcome runHvbStep2UnloadedOutAndIOffset(psb::PsbBoardSession& session,
                                                   int ch,
                                                   const HvbCalibrationConfig& cfg,
                                                   const AxisCoeffRegisters* measVCoeffsOverride,
                                                   const std::atomic<bool>* abortFlag) {
    HvbStep2Outcome outcome;
    if (abortFlag && abortFlag->load()) {
        outcome.aborted = true;
        outcome.error = "Aborted before Step 2";
        return outcome;
    }

    uint16_t caps = 0;
    if (!session.readChannelCapabilities(ch, caps)) {
        outcome.error = session.lastError().empty()
                            ? "Failed to read channel capabilities"
                            : session.lastError();
        return outcome;
    }
    if (!readChannelCalTriplet(session, ch, outcome.beforeCal, &outcome.error)) {
        return outcome;
    }
    if (!ensureCalibrationModeActive(session, &outcome.error)) {
        return outcome;
    }
    if (cfg.fractions.size() < 2) {
        outcome.error = "At least 2 calibration fractions required";
        return outcome;
    }

    const AxisCoeffRegisters vCal =
        (measVCoeffsOverride && measVCoeffsOverride->valid)
            ? *measVCoeffsOverride
            : outcome.beforeCal.measV;

    if (!session.writeCalibrationOutputEnable(ch, true)) {
        outcome.error = session.lastError().empty()
                            ? "Failed to enable calibration output for Step 2"
                            : session.lastError();
        return outcome;
    }

    const auto sampleCounts = samplesForPoints(cfg.fractions, cfg.samplesPerPoint);
    std::vector<double> trueVRawList;
    std::vector<int> dacList;
    std::vector<double> rawIMeans;
    bool aborted = false;

    for (size_t i = 0; i < cfg.fractions.size(); ++i) {
        if (abortFlag && abortFlag->load()) {
            aborted = true;
            outcome.error = "Aborted during Step 2 sweep";
            break;
        }
        const double unitV = std::pow(10.0, static_cast<double>(session.voltageUnitExp()));
        const double targetVRaw = std::round(cfg.fractions[i] * cfg.maxVoltageRaw);
        const double nominalV = targetVRaw * unitV;
        const uint16_t dacCode = dacCodeForVoltageRaw(
            targetVRaw,
            outcome.beforeCal.out.k,
            outcome.beforeCal.out.kExp,
            outcome.beforeCal.out.b);

        if (cfg.onProgress) {
            cfg.onProgress({ch, static_cast<int>(i), static_cast<int>(cfg.fractions.size()),
                            nominalV, dacCode, "step2_unloaded"});
        }

        if (!session.writeRawDacCode(ch, dacCode)) {
            outcome.error = session.lastError().empty()
                                ? "Failed writing Step 2 DAC code"
                                : session.lastError();
            break;
        }
        outcome.visitedDacCodes.push_back(dacCode);

        if (cfg.onBeforeSample) {
            cfg.onBeforeSample(ch, static_cast<int>(i), dacCode);
        }

        int32_t settledRaw = 0;
        bool settled = false;
        bool waitAborted = false;
        if (!waitForStableRawVoltage(session, ch, caps, cfg, abortFlag,
                                     settledRaw, settled, waitAborted)) {
            if (waitAborted) {
                aborted = true;
                outcome.error = "Aborted during Step 2 settle";
            } else {
                outcome.error = session.lastError().empty()
                                    ? "Failed polling Step 2 voltage stability"
                                    : session.lastError();
            }
            break;
        }

        std::vector<double> vs, ins, dummy;
        bool sampleAborted = false;
        std::string sampleErr;
        if (!sampleHvbPoint(session, ch, caps, sampleCounts[i], cfg.interSampleMs, nullptr,
                            abortFlag, vs, ins, dummy, sampleAborted, sampleErr)) {
            aborted = sampleAborted;
            outcome.error = sampleErr;
            break;
        }

        const double vMean = vectorMean(vs);
        const double iMean = vectorMean(ins);
        const double trueVRaw = applyCalGain(vMean, vCal.k, vCal.kExp) + static_cast<double>(vCal.b);
        trueVRawList.push_back(trueVRaw);
        dacList.push_back(static_cast<int>(dacCode));
        rawIMeans.push_back(iMean);

        HvbPointRecord pt;
        pt.nominalV = nominalV;
        pt.dacCode = dacCode;
        pt.settled = settled;
        pt.nSamples = static_cast<int>(vs.size());
        pt.rawVMean = vMean;
        pt.rawIMean = iMean;
        pt.refVolts = trueVRaw * std::pow(10.0, static_cast<double>(session.voltageUnitExp()));
        outcome.points.push_back(pt);
    }

    steppedReverseRampDown(session, ch, outcome.visitedDacCodes,
                           cfg.rampDownStepMs, outcome.rampDownDacCodes);

    outcome.aborted = aborted;
    if (aborted || !outcome.error.empty()) {
        return outcome;
    }

    outcome.outFit = fitHvbOutCal(trueVRawList, dacList,
                                  outcome.beforeCal.out.kExp, cfg.maxResidualV,
                                  session.voltageUnitExp());
    for (size_t i = 0; i < outcome.points.size() && i < outcome.outFit.residualsV.size(); ++i) {
        outcome.points[i].residualV = outcome.outFit.residualsV[i];
    }

    outcome.iFit = evaluateHvbUnloadedIOffset(
        rawIMeans,
        outcome.beforeCal.measI.k,
        outcome.beforeCal.measI.kExp,
        outcome.beforeCal.measI.b,
        cfg.loadSuspectFraction,
        session.currentUnitExp());

    if (!outcome.outFit.ok) {
        outcome.error = outcome.outFit.error;
        return outcome;
    }
    if (cfg.requireUnloadedCurrentCheck && !outcome.iFit.ok) {
        outcome.error = "Step 2 rejected (" + outcome.iFit.error + ") — out_cal and i_cal_b not committed";
        return outcome;
    }

    if (!session.writeCalibrationOutputAxis(ch, outcome.outFit.coeffs.k, outcome.outFit.coeffs.b,
                                            outcome.outFit.coeffs.kExp)) {
        outcome.error = session.lastError().empty()
                            ? "Failed writing Step 2 out_cal registers"
                            : session.lastError();
        return outcome;
    }
    outcome.committedOut = true;

    if (outcome.iFit.ok) {
        // Update i_cal_b ONLY; preserve factory/calibrated i_cal_k / i_cal_k_exp untouched.
        if (!session.writeCalibrationMeasIAxis(ch, outcome.beforeCal.measI.k, outcome.iFit.iB,
                                               outcome.beforeCal.measI.kExp)) {
            outcome.error = session.lastError().empty()
                                ? "Failed writing Step 2 i_cal_b register"
                                : session.lastError();
            return outcome;
        }
        outcome.committedIB = true;
    }

    if (!session.sendCalibrationCommitCommand(ch)) {
        outcome.error = session.lastError().empty()
                            ? "Failed committing Step 2 calibration"
                            : session.lastError();
        return outcome;
    }

    (void)readChannelCalTriplet(session, ch, outcome.afterCal);
    outcome.ok = true;
    return outcome;
}

HvbSelfCalOutcome runHvbSelfCalChannel(psb::PsbBoardSession& session,
                                       int ch,
                                       const HvbCalibrationConfig& cfg,
                                       const std::atomic<bool>* abortFlag) {
    HvbSelfCalOutcome outcome;
    if (abortFlag && abortFlag->load()) {
        outcome.aborted = true;
        outcome.error = "Aborted before self-calibration";
        return outcome;
    }

    uint16_t caps = 0;
    if (!session.readChannelCapabilities(ch, caps)) {
        outcome.error = session.lastError().empty()
                            ? "Failed reading channel capabilities"
                            : session.lastError();
        return outcome;
    }
    if (!readChannelCalTriplet(session, ch, outcome.beforeCal, &outcome.error)) {
        return outcome;
    }
    if (!ensureCalibrationModeActive(session, &outcome.error)) {
        return outcome;
    }
    if (cfg.fractions.size() < 2) {
        outcome.error = "At least 2 calibration fractions required";
        return outcome;
    }
    if (!session.writeCalibrationOutputEnable(ch, true)) {
        outcome.error = session.lastError().empty()
                            ? "Failed enabling calibration output for self-cal"
                            : session.lastError();
        return outcome;
    }

    const auto sampleCounts = samplesForPoints(cfg.fractions, cfg.samplesPerPoint);
    std::vector<double> rawVMeans, targetVoltsList, rawIMeans;
    bool aborted = false;

    for (size_t i = 0; i < cfg.fractions.size(); ++i) {
        if (abortFlag && abortFlag->load()) {
            aborted = true;
            outcome.error = "Aborted during self-cal sweep";
            break;
        }
        const double unitV = std::pow(10.0, static_cast<double>(session.voltageUnitExp()));
        const double targetVRaw = std::round(cfg.fractions[i] * cfg.maxVoltageRaw);
        const double nominalV = targetVRaw * unitV;
        const uint16_t dacCode = dacCodeForVoltageRaw(
            targetVRaw,
            outcome.beforeCal.out.k,
            outcome.beforeCal.out.kExp,
            outcome.beforeCal.out.b);

        if (cfg.onProgress) {
            cfg.onProgress({ch, static_cast<int>(i), static_cast<int>(cfg.fractions.size()),
                            nominalV, dacCode, "self_cal"});
        }

        if (!session.writeRawDacCode(ch, dacCode)) {
            outcome.error = session.lastError().empty()
                                ? "Failed writing self-cal DAC code"
                                : session.lastError();
            break;
        }
        outcome.visitedDacCodes.push_back(dacCode);

        if (cfg.onBeforeSample) {
            cfg.onBeforeSample(ch, static_cast<int>(i), dacCode);
        }

        int32_t settledRaw = 0;
        bool settled = false;
        bool waitAborted = false;
        if (!waitForStableRawVoltage(session, ch, caps, cfg, abortFlag,
                                     settledRaw, settled, waitAborted)) {
            if (waitAborted) {
                aborted = true;
                outcome.error = "Aborted during self-cal settle";
            } else {
                outcome.error = session.lastError().empty()
                                    ? "Failed polling self-cal stability"
                                    : session.lastError();
            }
            break;
        }

        std::vector<double> vs, ins, dummy;
        bool sampleAborted = false;
        std::string sampleErr;
        if (!sampleHvbPoint(session, ch, caps, sampleCounts[i], cfg.interSampleMs, nullptr,
                            abortFlag, vs, ins, dummy, sampleAborted, sampleErr)) {
            aborted = sampleAborted;
            outcome.error = sampleErr;
            break;
        }

        const double vMean = vectorMean(vs);
        const double iMean = vectorMean(ins);
        rawVMeans.push_back(vMean);
        targetVoltsList.push_back(nominalV);
        rawIMeans.push_back(iMean);

        HvbPointRecord pt;
        pt.nominalV = nominalV;
        pt.dacCode = dacCode;
        pt.settled = settled;
        pt.nSamples = static_cast<int>(vs.size());
        pt.rawVMean = vMean;
        pt.rawIMean = iMean;
        pt.refVolts = nominalV;
        outcome.points.push_back(pt);
    }

    steppedReverseRampDown(session, ch, outcome.visitedDacCodes,
                           cfg.rampDownStepMs, outcome.rampDownDacCodes);

    outcome.aborted = aborted;
    if (aborted || !outcome.error.empty()) {
        return outcome;
    }

    outcome.iFit = evaluateHvbUnloadedIOffset(
        rawIMeans,
        outcome.beforeCal.measI.k,
        outcome.beforeCal.measI.kExp,
        outcome.beforeCal.measI.b,
        cfg.loadSuspectFraction,
        session.currentUnitExp());
    if (!outcome.iFit.ok) {
        outcome.error = "Self-cal aborted (" + outcome.iFit.error + ") — real load invalidates unloaded assumption";
        return outcome;
    }

    outcome.vFit = fitHvbMeasV(rawVMeans, targetVoltsList,
                               outcome.beforeCal.measV.kExp, cfg.maxResidualV,
                               session.voltageUnitExp());
    for (size_t i = 0; i < outcome.points.size() && i < outcome.vFit.residualsV.size(); ++i) {
        outcome.points[i].residualV = outcome.vFit.residualsV[i];
    }
    if (!outcome.vFit.ok) {
        outcome.error = outcome.vFit.error;
        return outcome;
    }

    if (!session.writeCalibrationMeasVAxis(ch, outcome.vFit.coeffs.k, outcome.vFit.coeffs.b,
                                           outcome.vFit.coeffs.kExp) ||
        !session.writeCalibrationMeasIAxis(ch, outcome.beforeCal.measI.k, outcome.iFit.iB,
                                           outcome.beforeCal.measI.kExp) ||
        !session.sendCalibrationCommitCommand(ch)) {
        outcome.error = session.lastError().empty()
                            ? "Failed writing or committing self-cal coefficients"
                            : session.lastError();
        return outcome;
    }

    outcome.committedMeasV = true;
    outcome.committedIB = true;
    (void)readChannelCalTriplet(session, ch, outcome.afterCal);
    outcome.ok = true;
    return outcome;
}

LvbSelfCalOutcome runLvbSelfCalWorkflow(psb::PsbBoardSession& session,
                                        const LvbCalibrationConfig& cfg,
                                        const std::atomic<bool>* abortFlag) {
    LvbSelfCalOutcome outcome;
    if (abortFlag && abortFlag->load()) {
        outcome.aborted = true;
        outcome.error = "Aborted before jw_lvb self-cal";
        return outcome;
    }

    SystemInfo sysInfo;
    if (!session.readSystemInfoChecked(sysInfo)) {
        outcome.error = session.lastError().empty()
                            ? "Failed to read system info for jw_lvb"
                            : session.lastError();
        return outcome;
    }
    if (sysInfo.variantId != kVariantJwLvb) {
        outcome.error = "Connected board reports VARIANT_ID=" +
                        std::to_string(sysInfo.variantId) + ", expected 2 (jw_lvb)";
        return outcome;
    }

    std::vector<int> targetChannels = cfg.channels;
    if (targetChannels.empty()) {
        for (int ch = 0; ch < sysInfo.supportedChannels; ++ch) {
            targetChannels.push_back(ch);
        }
    }

    const int nSamples = std::max(1, cfg.samplesPerChannel);
    int commitCandidates = 0;
    std::map<int, uint32_t> iCalKByChannel;
    std::map<int, int16_t> iCalKExpByChannel;

    for (int ch : targetChannels) {
        if (abortFlag && abortFlag->load()) {
            outcome.aborted = true;
            outcome.error = "Aborted during jw_lvb sampling";
            return outcome;
        }

        LvbZeroOffsetChannelResult chRes;
        chRes.ch = ch;

        ChannelInfo ci;
        if (!session.readChannelInfoChecked(ch, ci)) {
            chRes.skipped = true;
            chRes.skipReason = "failed to read channel info";
            outcome.channels.push_back(std::move(chRes));
            continue;
        }
        if ((ci.chCapFlags & CH_CAP_CURRENT_MEASUREMENT) == 0) {
            chRes.skipped = true;
            chRes.skipReason = "no CURRENT_MEASUREMENT capability";
            outcome.channels.push_back(std::move(chRes));
            continue;
        }
        if ((ci.status & ChStatus::OUTPUT_ENABLE_ACTIVE) == 0) {
            chRes.skipped = true;
            chRes.skipReason = "channel not enabled (must be ON to calibrate ACS712 under real operating condition)";
            outcome.channels.push_back(std::move(chRes));
            continue;
        }

        ChannelCalConfig calCfg;
        if (!session.readChannelCalConfigChecked(ch, ci.chCapFlags, calCfg)) {
            chRes.skipped = true;
            chRes.skipReason = "failed reading current i_cal_b";
            outcome.channels.push_back(std::move(chRes));
            continue;
        }
        iCalKByChannel[ch] = calCfg.measICalK;
        iCalKExpByChannel[ch] = calCfg.measICalKExp;

        std::vector<double> samples;
        samples.reserve(static_cast<size_t>(nSamples));
        for (int s = 0; s < nSamples; ++s) {
            if (abortFlag && abortFlag->load()) {
                outcome.aborted = true;
                outcome.error = "Aborted during jw_lvb sampling";
                return outcome;
            }
            if (cfg.onBeforeSample) {
                cfg.onBeforeSample(ch, s);
            }
            if (cfg.onProgress) {
                cfg.onProgress(ch, s, nSamples);
            }
            ChannelInfo cur;
            if (session.readChannelInfoChecked(ch, ci.chCapFlags, cur) &&
                (cur.status & ChStatus::MEASUREMENT_STALE) == 0) {
                samples.push_back(static_cast<double>(cur.currentRaw));
            }
            if (s + 1 < nSamples && !interruptibleSleepMs(cfg.interSampleMs, abortFlag)) {
                outcome.aborted = true;
                outcome.error = "Aborted during jw_lvb sampling";
                return outcome;
            }
        }

        chRes = evaluateLvbZeroCurrentOffset(
            ch, samples, calCfg.measICalB, sysInfo.currentUnitExp,
            cfg.absLoadMeanThresholdMa, cfg.maxLoadRelNoise, cfg.forceLoaded);
        if (!chRes.skipped) {
            ++commitCandidates;
        }
        outcome.channels.push_back(std::move(chRes));
    }

    if (commitCandidates == 0) {
        outcome.error = "No eligible/unloaded jw_lvb channels to commit";
        return outcome;
    }

    {
        CalibrationSessionGuard guard(session, sysInfo.supportedChannels, false);
        if (!unlockAndEnterCalibration(session, &outcome.error)) {
            return outcome;
        }
        guard.arm();

        for (auto& chRes : outcome.channels) {
            if (chRes.skipped) {
                continue;
            }
            const uint32_t iCalK = iCalKByChannel.count(chRes.ch) ? iCalKByChannel[chRes.ch] : 100000000U;
            const int16_t iCalKExp =
                iCalKExpByChannel.count(chRes.ch) ? iCalKExpByChannel[chRes.ch] : -6;
            if (!session.writeCalibrationMeasIAxis(chRes.ch, iCalK, chRes.bNew, iCalKExp) ||
                !session.sendCalibrationCommitCommand(chRes.ch)) {
                outcome.error = session.lastError().empty()
                                    ? ("Failed writing/committing CH" + std::to_string(chRes.ch) + " i_cal_b")
                                    : session.lastError();
                return outcome;
            }
            chRes.committed = true;
            if (cfg.onAfterCommit) {
                cfg.onAfterCommit(chRes.ch, chRes.bNew);
            }
        }
        if (!guard.exitNow()) {
            outcome.error = session.lastError().empty()
                                ? "Failed exiting Calibration Mode cleanly"
                                : session.lastError();
            return outcome;
        }
    }

    for (auto& chRes : outcome.channels) {
        if (chRes.skipped) {
            continue;
        }
        ChannelInfo postInfo;
        if (session.readChannelInfoChecked(chRes.ch, postInfo)) {
            chRes.postCalOutputEnabled = (postInfo.status & ChStatus::OUTPUT_ENABLE_ACTIVE) != 0;
        }
    }

    outcome.ok = true;
    return outcome;
}

ClosedLoopSelfTestReport runClosedLoopSelfTest(psb::PsbBoardSession& session,
                                               const ClosedLoopSelfTestConfig& cfg,
                                               const std::atomic<bool>* abortFlag) {
    ClosedLoopSelfTestReport report;

    auto notifyStage = [&](const std::string& stage, const std::string& detail) {
        if (cfg.onStage) {
            cfg.onStage(stage, detail);
        }
    };

    if (abortFlag && abortFlag->load()) {
        report.aborted = true;
        report.error = "Self-test aborted before start";
        return report;
    }

    SystemInfo preSys;
    if (!session.readSystemInfoChecked(preSys)) {
        report.error = session.lastError().empty()
                           ? "Failed reading pre-reboot system info"
                           : session.lastError();
        report.checkItems.push_back({"Board Info", false, report.error});
        return report;
    }
    report.preRebootUptimeSec = preSys.uptimeSec;

    if (preSys.activeOpMode == OpMode::Calibration) {
        (void)safeAllCalibrationChannels(session, preSys.supportedChannels);
        (void)session.exitCalibrationMode();
    }

    // 1. Soft Reboot + NVS Reload Verification
    notifyStage("reboot", "Performing soft reset to reload NVS");
    if (cfg.skipSoftReboot) {
        report.rebootOk = true;
        report.postRebootUptimeSec = preSys.uptimeSec;
        report.rebootDetail = "Skipped by configuration";
    } else {
        const bool trigOk = cfg.onTriggerReboot
                                ? cfg.onTriggerReboot(session)
                                : session.sendParamAction(-1, ParamAction::SoftwareReset);
        if (!trigOk) {
            report.rebootOk = false;
            report.rebootDetail = session.lastError().empty()
                                      ? "Failed to send SoftwareReset command"
                                      : session.lastError();
        } else {
            if (!interruptibleSleepMs(std::min(200, std::max(1, cfg.rebootPollMs)), abortFlag)) {
                report.aborted = true;
                report.error = "Aborted waiting for board soft reboot";
                return report;
            }
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(std::max(100, cfg.rebootPollTimeoutMs));
            SystemInfo postSys;
            bool reconnected = false;
            while (true) {
                if (abortFlag && abortFlag->load()) {
                    report.aborted = true;
                    report.error = "Aborted waiting for board soft reboot";
                    return report;
                }
                if (session.readSystemInfoChecked(postSys)) {
                    const bool uptimeResetOk =
                        (report.preRebootUptimeSec > 5)
                            ? (postSys.uptimeSec < report.preRebootUptimeSec &&
                               postSys.uptimeSec <= cfg.maxPostRebootUptimeSec)
                            : (postSys.uptimeSec <= cfg.maxPostRebootUptimeSec);
                    if (postSys.activeOpMode != OpMode::Calibration && uptimeResetOk) {
                        reconnected = true;
                        break;
                    }
                }
                if (std::chrono::steady_clock::now() >= deadline) {
                    break;
                }
                if (!interruptibleSleepMs(cfg.rebootPollMs, abortFlag)) {
                    report.aborted = true;
                    report.error = "Aborted waiting for board soft reboot";
                    return report;
                }
            }
            report.postRebootUptimeSec = postSys.uptimeSec;
            report.rebootOk = reconnected;
            report.rebootDetail = reconnected
                                      ? ("Soft reboot verified (uptime " +
                                         std::to_string(report.preRebootUptimeSec) + "s -> " +
                                         std::to_string(report.postRebootUptimeSec) + "s)")
                                      : "Timed out waiting for uptime reset & Normal mode after reset";
        }
    }
    report.checkItems.push_back({"Soft Reboot", report.rebootOk, report.rebootDetail});

    SystemInfo liveSys = preSys;
    (void)session.readSystemInfoChecked(liveSys);

    // 2. NVS Calibration Register Bit-for-Bit Readback
    notifyStage("nvs_readback", "Checking NVS calibration register readback");
    bool nvsOk = true;
    for (const auto& [ch, expCal] : cfg.expectedCal) {
        ChannelInfo ci;
        if (!session.readChannelInfoChecked(ch, ci)) {
            nvsOk = false;
            report.nvsMismatches.push_back("CH" + std::to_string(ch) + ": failed reading channel status");
            continue;
        }
        if ((ci.status & ChStatus::MEASUREMENT_STALE) != 0) {
            nvsOk = false;
            report.nvsMismatches.push_back("CH" + std::to_string(ch) + ": MEASUREMENT_STALE set after reboot");
        }
        if (ci.activeFault != 0) {
            nvsOk = false;
            report.nvsMismatches.push_back("CH" + std::to_string(ch) + ": activeFault=" + std::to_string(ci.activeFault));
        }

        ChannelCalTriplet rb;
        if (!readChannelCalTriplet(session, ch, rb)) {
            nvsOk = false;
            report.nvsMismatches.push_back("CH" + std::to_string(ch) + ": failed reading cal registers");
            continue;
        }

        auto checkAxis = [&](const char* axisName, bool enabled,
                             const AxisCoeffRegisters& got, const AxisCoeffRegisters& want) {
            if (!enabled || !want.valid) {
                return;
            }
            report.nvsFieldsChecked += 3;
            if (got.k == want.k) ++report.nvsFieldsMatched;
            else {
                nvsOk = false;
                report.nvsMismatches.push_back("CH" + std::to_string(ch) + " " + axisName + ".k: got " +
                                               std::to_string(got.k) + " != expected " + std::to_string(want.k));
            }
            if (got.kExp == want.kExp) ++report.nvsFieldsMatched;
            else {
                nvsOk = false;
                report.nvsMismatches.push_back("CH" + std::to_string(ch) + " " + axisName + ".kExp: got " +
                                               std::to_string(got.kExp) + " != expected " + std::to_string(want.kExp));
            }
            if (got.b == want.b) ++report.nvsFieldsMatched;
            else {
                nvsOk = false;
                report.nvsMismatches.push_back("CH" + std::to_string(ch) + " " + axisName + ".b: got " +
                                               std::to_string(got.b) + " != expected " + std::to_string(want.b));
            }
        };

        checkAxis("out", (ci.chCapFlags & CH_CAP_RAW_OUTPUT_DRIVE) != 0, rb.out, expCal.out);
        checkAxis("measV", (ci.chCapFlags & CH_CAP_VOLTAGE_MEASUREMENT) != 0, rb.measV, expCal.measV);
        checkAxis("measI", (ci.chCapFlags & CH_CAP_CURRENT_MEASUREMENT) != 0, rb.measI, expCal.measI);
    }
    report.nvsReadbackOk = nvsOk;
    std::string nvsDetail = std::to_string(report.nvsFieldsMatched) + "/" +
                            std::to_string(report.nvsFieldsChecked) + " NVS fields matched";
    if (!report.nvsMismatches.empty()) {
        nvsDetail += " (" + report.nvsMismatches.front() + ")";
    }
    report.checkItems.push_back({"NVS Readback", report.nvsReadbackOk, nvsDetail});

    // 3. Normal-Mode Functional Verification
    notifyStage("functional", "Running Normal-mode functional verification");
    std::vector<int> channelsToCheck = cfg.channels;
    if (channelsToCheck.empty()) {
        for (const auto& [ch, _] : cfg.expectedCal) {
            channelsToCheck.push_back(ch);
        }
        if (channelsToCheck.empty()) {
            for (int ch = 0; ch < liveSys.supportedChannels; ++ch) {
                channelsToCheck.push_back(ch);
            }
        }
    }

    bool allFuncOk = !channelsToCheck.empty();
    if (cfg.isHvb) {
        const std::vector<double> targets =
            cfg.verifyVoltagesV.empty() ? std::vector<double>{600.0, 1200.0, 1800.0}
                                        : cfg.verifyVoltagesV;

        for (int ch : channelsToCheck) {
            if (abortFlag && abortFlag->load()) {
                report.aborted = true;
                report.error = "Aborted during functional verification";
                return report;
            }
            FuncChannelVerifyResult chRes;
            chRes.ch = ch;
            auto loadIt = cfg.loadOhmsPerChannel.find(ch);
            const double loadOhms = (loadIt != cfg.loadOhmsPerChannel.end()) ? loadIt->second : 0.0;
            chRes.loadOhms = loadOhms;

            if (cfg.instrumentalMode && loadOhms <= 0.0) {
                chRes.pass = false;
                chRes.detail = "Missing load resistance specification for instrumental verification";
                allFuncOk = false;
                report.channelResults.push_back(std::move(chRes));
                continue;
            }

            bool chPass = true;
            for (double targetV : targets) {
                if (abortFlag && abortFlag->load()) {
                    report.aborted = true;
                    break;
                }
                FuncVerifyPointSummary pt;
                pt.targetV = targetV;
                const int32_t rawTarget = psb::reg::voltageFromV(targetV, liveSys.voltageUnitExp);
                if (!session.writeConfiguredTargetVoltage(ch, rawTarget) ||
                    !session.sendOutputAction(ch, OutputAction::Enable)) {
                    pt.pass = false;
                    pt.detail = "Failed setting target voltage or enabling CH" + std::to_string(ch);
                    chPass = false;
                    chRes.points.push_back(std::move(pt));
                    continue;
                }

                if (cfg.onNormalStep) {
                    cfg.onNormalStep(ch, targetV);
                }

                const auto rampDeadline = std::chrono::steady_clock::now() +
                                          std::chrono::milliseconds(std::max(0, cfg.rampWaitTimeoutMs));
                ChannelInfo ci;
                while (true) {
                    if (abortFlag && abortFlag->load()) {
                        report.aborted = true;
                        break;
                    }
                    if (!session.readChannelInfoChecked(ch, ci)) {
                        break;
                    }
                    if ((ci.status & ChStatus::RAMPING_ACTIVE) == 0 ||
                        std::chrono::steady_clock::now() >= rampDeadline) {
                        break;
                    }
                    if (!interruptibleSleepMs(cfg.rampPollMs, abortFlag)) {
                        report.aborted = true;
                        break;
                    }
                }
                if (report.aborted) {
                    break;
                }
                if (!interruptibleSleepMs(cfg.verifySettleMs, abortFlag)) {
                    report.aborted = true;
                    break;
                }
                if (!session.readChannelInfoChecked(ch, ci)) {
                    pt.pass = false;
                    pt.detail = "Failed reading settled channel telemetry";
                    chPass = false;
                    chRes.points.push_back(std::move(pt));
                    continue;
                }

                pt.measuredV = psb::reg::voltageToV(ci.voltageRaw, liveSys.voltageUnitExp);
                pt.measuredCurrentA = psb::reg::currentToA(ci.currentRaw, liveSys.currentUnitExp);
                pt.voltErrV = pt.measuredV - targetV;

                if (ci.activeFault != 0 || (ci.status & ChStatus::MEASUREMENT_STALE) != 0) {
                    pt.pass = false;
                    pt.detail = (ci.activeFault != 0) ? "Active fault during verification" : "Stale ADC measurement";
                    chPass = false;
                } else if (std::abs(pt.voltErrV) > cfg.maxVoltErrorV) {
                    pt.pass = false;
                    pt.detail = "Voltage error " + formatDoubleFixed(pt.voltErrV, 2) +
                                " V exceeds +/-" + formatDoubleFixed(cfg.maxVoltErrorV, 1) + " V";
                    chPass = false;
                } else if (cfg.instrumentalMode && loadOhms > 0.0) {
                    pt.expectedCurrentA = pt.measuredV / loadOhms;
                    pt.currentRelErr = (std::abs(pt.expectedCurrentA) > 1e-12)
                                           ? (pt.measuredCurrentA - pt.expectedCurrentA) / pt.expectedCurrentA
                                           : 0.0;
                    if (std::abs(pt.currentRelErr) > cfg.maxCurrentRelError) {
                        pt.pass = false;
                        pt.detail = "Current error " + formatDoubleFixed(pt.currentRelErr * 100.0, 2) +
                                    "% exceeds +/-" + formatDoubleFixed(cfg.maxCurrentRelError * 100.0, 1) + "%";
                        chPass = false;
                    } else {
                        pt.pass = true;
                        pt.detail = "OK";
                    }
                } else {
                    if (std::abs(pt.measuredCurrentA) > cfg.maxUnloadedHvbCurrentA) {
                        pt.pass = false;
                        pt.detail = "Unloaded leakage current out of tolerance";
                        chPass = false;
                    } else {
                        pt.pass = true;
                        pt.detail = "OK";
                    }
                }
                chRes.points.push_back(std::move(pt));
            }

            if (!session.sendOutputAction(ch, OutputAction::DisableGraceful)) {
                (void)session.sendOutputAction(ch, OutputAction::DisableImmediate);
            }
            (void)session.writeConfiguredTargetVoltage(ch, 0);
            {
                const auto chOffDeadline = std::chrono::steady_clock::now() +
                                           std::chrono::milliseconds(std::max(100, cfg.rampWaitTimeoutMs));
                ChannelInfo offCi;
                while (std::chrono::steady_clock::now() < chOffDeadline) {
                    if (abortFlag && abortFlag->load()) {
                        report.aborted = true;
                        break;
                    }
                    if (!session.readChannelInfoChecked(ch, offCi)) {
                        break;
                    }
                    const double vNow = psb::reg::voltageToV(offCi.voltageRaw, liveSys.voltageUnitExp);
                    if ((offCi.status & ChStatus::RAMPING_ACTIVE) == 0 &&
                        std::abs(vNow) <= cfg.safeDischargeMaxV) {
                        break;
                    }
                    if (!interruptibleSleepMs(cfg.rampPollMs, abortFlag)) {
                        report.aborted = true;
                        break;
                    }
                }
                if (std::chrono::steady_clock::now() >= chOffDeadline) {
                    (void)session.sendOutputAction(ch, OutputAction::DisableImmediate);
                }
            }

            chRes.pass = chPass && !report.aborted;
            if (!chRes.pass && chRes.detail.empty()) {
                chRes.detail = "One or more verification setpoints failed";
            } else if (chRes.pass) {
                chRes.detail = "All setpoints within tolerance";
            }
            if (!chRes.pass) {
                allFuncOk = false;
            }
            report.channelResults.push_back(std::move(chRes));
            if (report.aborted) {
                break;
            }
        }
    } else {
        // jw_lvb: verify active Normal-mode channels have zero faults, fresh ADC, and near-zero unloaded current.
        for (int ch : channelsToCheck) {
            FuncChannelVerifyResult chRes;
            chRes.ch = ch;
            ChannelInfo ci;
            if (!session.readChannelInfoChecked(ch, ci)) {
                chRes.pass = false;
                chRes.detail = "Failed reading jw_lvb channel status";
                allFuncOk = false;
                report.channelResults.push_back(std::move(chRes));
                continue;
            }
            if ((ci.chCapFlags & CH_CAP_CURRENT_MEASUREMENT) == 0) {
                chRes.pass = true;
                chRes.detail = "Skipped (no CURRENT_MEASUREMENT)";
                report.channelResults.push_back(std::move(chRes));
                continue;
            }
            FuncVerifyPointSummary pt;
            pt.measuredV = psb::reg::voltageToV(ci.voltageRaw, liveSys.voltageUnitExp);
            pt.measuredCurrentA = psb::reg::currentToA(ci.currentRaw, liveSys.currentUnitExp);
            if (ci.activeFault != 0) {
                pt.pass = false;
                pt.detail = "Active fault=" + std::to_string(ci.activeFault);
            } else if ((ci.status & ChStatus::MEASUREMENT_STALE) != 0) {
                pt.pass = false;
                pt.detail = "MEASUREMENT_STALE set";
            } else if (std::abs(pt.measuredCurrentA) > cfg.maxLvbZeroCurrentA) {
                pt.pass = false;
                pt.detail = "Zero-load current " + formatDoubleFixed(pt.measuredCurrentA * 1000.0, 1) +
                            " mA exceeds +/-" + formatDoubleFixed(cfg.maxLvbZeroCurrentA * 1000.0, 1) + " mA";
            } else {
                pt.pass = true;
                pt.detail = "OK";
            }
            chRes.pass = pt.pass;
            chRes.detail = pt.detail;
            chRes.points.push_back(std::move(pt));
            if (!chRes.pass) {
                allFuncOk = false;
            }
            report.channelResults.push_back(std::move(chRes));
        }
    }

    report.functionalOk = allFuncOk;
    report.checkItems.push_back({
        "Functional Verification",
        report.functionalOk,
        report.functionalOk ? "All checked channels passed" : "Channel verification failure"
    });

    // 4. Safe Zero Discharge Verification (HVB outputs disabled and <= safeDischargeMaxV)
    notifyStage("safe_discharge", "Verifying all outputs disabled and discharged");
    if (cfg.onBeforeSafeDischargeCheck) {
        cfg.onBeforeSafeDischargeCheck();
    }

    if (cfg.isHvb) {
        const auto dischargeDeadline = std::chrono::steady_clock::now() +
                                       std::chrono::milliseconds(std::max(0, cfg.rampWaitTimeoutMs));
        bool dischargeOk = false;
        std::string lastDischargeMsg = "Unknown discharge state";
        while (true) {
            dischargeOk = true;
            for (int ch : channelsToCheck) {
                ChannelInfo ci;
                if (!session.readChannelInfoChecked(ch, ci)) {
                    dischargeOk = false;
                    lastDischargeMsg = "CH" + std::to_string(ch) + ": status read failed";
                    break;
                }
                const double mv = psb::reg::voltageToV(ci.voltageRaw, liveSys.voltageUnitExp);
                if ((ci.status & ChStatus::OUTPUT_ENABLE_ACTIVE) != 0) {
                    dischargeOk = false;
                    lastDischargeMsg = "CH" + std::to_string(ch) + ": output still active";
                    break;
                }
                if (std::abs(mv) > cfg.safeDischargeMaxV) {
                    dischargeOk = false;
                    lastDischargeMsg = "CH" + std::to_string(ch) + ": voltage " +
                                       formatDoubleFixed(mv, 1) + " V > " +
                                       formatDoubleFixed(cfg.safeDischargeMaxV, 1) + " V";
                    break;
                }
            }
            if (dischargeOk) {
                break;
            }
            if (std::chrono::steady_clock::now() >= dischargeDeadline) {
                if (report.aborted) {
                    for (int ch : channelsToCheck) {
                        (void)session.sendOutputAction(ch, OutputAction::DisableImmediate);
                        (void)session.writeConfiguredTargetVoltage(ch, 0);
                    }
                }
                break;
            }
            if (!interruptibleSleepMs(cfg.rampPollMs, report.aborted ? nullptr : abortFlag)) {
                report.aborted = true;
                for (int ch : channelsToCheck) {
                    if (!session.sendOutputAction(ch, OutputAction::DisableGraceful)) {
                        (void)session.sendOutputAction(ch, OutputAction::DisableImmediate);
                    }
                    (void)session.writeConfiguredTargetVoltage(ch, 0);
                }
                break;
            }
        }
        report.safeDischargeOk = dischargeOk;
        report.safeDischargeDetail = dischargeOk ? "All HV channels disabled & discharged" : lastDischargeMsg;
    } else {
        report.safeDischargeOk = true;
        report.safeDischargeDetail = "jw_lvb fixed-voltage relays remain safely governed";
    }
    report.checkItems.push_back({"Safe Discharge", report.safeDischargeOk, report.safeDischargeDetail});

    if (report.aborted) {
        report.overallPass = false;
        report.error = report.safeDischargeOk
                           ? "Aborted during functional verification"
                           : ("Aborted during functional verification; safe discharge unconfirmed: " +
                              report.safeDischargeDetail);
        return report;
    }

    report.overallPass = report.rebootOk && report.nvsReadbackOk &&
                         report.functionalOk && report.safeDischargeOk;
    if (!report.overallPass && report.error.empty()) {
        for (const auto& item : report.checkItems) {
            if (!item.pass) {
                report.error = item.name + ": " + item.detail;
                break;
            }
        }
    }
    return report;
}

} // namespace psb::cal
