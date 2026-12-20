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
#include <sstream>
#include <thread>

namespace psb::cal {

using namespace detail;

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
