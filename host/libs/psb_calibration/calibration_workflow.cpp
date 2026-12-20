// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "calibration_workflow.h"

#include "calibration_safety.h"
#include "calibration_workflow_internal.h"
#include "register_map.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <numeric>

namespace psb::cal {

using namespace detail;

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

} // namespace psb::cal
