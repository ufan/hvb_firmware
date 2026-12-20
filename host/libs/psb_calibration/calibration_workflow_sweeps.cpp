// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "calibration_workflow.h"

#include "calibration_safety.h"
#include "calibration_workflow_internal.h"
#include "register_map.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace psb::cal {

using namespace detail;

namespace {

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

} // namespace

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

} // namespace psb::cal
