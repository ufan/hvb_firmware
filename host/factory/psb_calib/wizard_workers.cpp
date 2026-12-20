// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "wizard_workers.h"

#include "board_catalog.h"
#include "cal_run_assembly.h"
#include "calibration_safety.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"
#include "register_map.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <memory>

namespace fs = std::filesystem;

namespace psb::cal::app {

namespace {

bool waitOperatorConfirm(WizardState& st,
                         RunPhase phase,
                         int activeCh,
                         const std::string& banner,
                         const std::function<void()>& postUiRefresh) {
    uint64_t baseline = 0;
    {
        std::lock_guard<std::mutex> lk(st.mu);
        st.runPhase = phase;
        st.activeChannel = activeCh;
        st.statusBanner = banner;
        st.wireWarning.clear();
        st.manualDisconnectConfirmed = false;
        baseline = st.confirmCounter;
    }
    if (postUiRefresh) postUiRefresh();

    std::unique_lock<std::mutex> lk(st.mu);
    st.stepCv.wait(lk, [&] { return st.abortFlag.load() || st.confirmCounter > baseline; });
    if (st.abortFlag.load()) {
        return false;
    }
    st.consumedConfirm = st.confirmCounter;
    return true;
}

} // namespace

int runNonInteractiveProbe(const CalStationConfig& cfg, bool probeDmm) {
    std::cout << "=== psb-calib --probe ===\n";
    std::cout << "Serial Port : " << cfg.port << " @ " << cfg.baud << " bps, Slave ID " << cfg.slaveId << "\n";
    std::cout << "DMM URI     : " << cfg.dmmUri << "\n\n";

    auto usbDevs = discoverUsbDmmDevices(1000);
    if (!usbDevs.empty()) {
        std::cout << "Detected USB DMM devices (" << usbDevs.size() << "):\n";
        for (const auto& d : usbDevs) {
            std::cout << "  - " << d.uri << " [" << d.backend << "] " << d.description
                      << (d.idn.empty() ? "" : (" | IDN=" + d.idn)) << "\n";
        }
        std::cout << "\n";
    } else {
        std::cout << "Detected USB DMM devices: (none)\n\n";
    }

    auto bus = std::make_shared<psb::PsbSerialBus>();
    bool overallOk = true;

    if (!bus->connect(cfg.port, cfg.baud, 1000)) {
        std::cout << "DUT Status  : FAILED (" << bus->lastError() << ")\n";
        overallOk = false;
    } else {
        psb::PsbBoardSession session(bus, cfg.slaveId);
        if (!session.verifyProtocol(1000)) {
            std::cout << "DUT Status  : FAILED (protocol verify failed: " << session.lastError() << ")\n";
            overallOk = false;
        } else {
            psb::SystemInfo sys;
            if (!session.readSystemInfoChecked(sys, 1000)) {
                std::cout << "DUT Status  : FAILED (" << session.lastError() << ")\n";
                overallOk = false;
            } else {
                std::cout << "DUT Status  : CONNECTED\n"
                          << "  Board     : " << psb::catalog::variantName(sys.variantId)
                          << " (" << psb::catalog::hwRevisionLabel(sys.boardHwRevision) << ")\n"
                          << "  Firmware  : " << psb::reg::formatFwVersion(sys.fwVersion)
                          << " (Protocol " << sys.protoMajor << "." << sys.protoMinor << ")\n"
                          << "  Channels  : " << sys.supportedChannels
                          << " | OpMode=" << psb::opModeName(sys.activeOpMode)
                          << " | Uptime=" << sys.uptimeSec << " s\n"
                          << "  Ambient   : " << formatAmbientSummary(sys) << "\n";
            }
        }
        bus->disconnect();
    }

    if (probeDmm && cfg.dmmUri != "manual" && cfg.dmmUri != "none") {
        std::string err;
        auto dmm = createDmmClient(cfg.dmmUri, {}, {}, &err);
        if (!dmm || !dmm->connect(&err)) {
            std::cout << "DMM Status  : FAILED (" << err << ")\n";
            overallOk = false;
        } else {
            std::string idn;
            if (!dmm->queryIdn(idn, &err)) {
                std::cout << "DMM Status  : FAILED (*IDN? failed: " << err << ")\n";
                overallOk = false;
            } else {
                std::cout << "DMM Status  : CONNECTED (" << dmmTransportKindName(dmm->transportKind())
                          << ", uri=" << dmm->uri() << ")\n"
                          << "  *IDN?     : " << idn << "\n";
            }
            dmm->close();
        }
    } else {
        std::cout << "DMM Status  : SKIPPED (" << cfg.dmmUri << ")\n";
    }

    return overallOk ? 0 : 1;
}

void runWizardProbeJob(WizardState& st,
                       const CalStationConfig& snapCfg,
                       const std::function<void()>& postUiRefresh) {
    auto usbDevs = discoverUsbDmmDevices(800);

    auto bus = std::make_shared<psb::PsbSerialBus>();
    bool boardOk = false;
    psb::SystemInfo sys{};
    std::string bMsg;
    std::string bLabel = "未连接";
    std::string amb = "-";

    if (!bus->connect(snapCfg.port, snapCfg.baud, 800)) {
        bMsg = "串口打开失败: " + bus->lastError();
    } else {
        psb::PsbBoardSession session(bus, snapCfg.slaveId);
        if (!session.verifyProtocol(800)) {
            bMsg = "协议握手失败: " + session.lastError();
        } else if (!session.readSystemInfoChecked(sys, 800)) {
            bMsg = "读取系统信息失败: " + session.lastError();
        } else {
            boardOk = true;
            bLabel = psb::catalog::variantName(sys.variantId) + " (" +
                     psb::catalog::hwRevisionLabel(sys.boardHwRevision) + ", " +
                     std::to_string(sys.supportedChannels) + "-CH)";
            amb = formatAmbientSummary(sys);
            bMsg = "在线 | FW " + psb::reg::formatFwVersion(sys.fwVersion) +
                   " (Proto " + std::to_string(sys.protoMajor) + "." +
                   std::to_string(sys.protoMinor) + ") | 模式 " +
                   psb::opModeName(sys.activeOpMode);
        }
        bus->disconnect();
    }

    bool dmmOk = false;
    std::string idn;
    std::string dMsg;
    if (snapCfg.dmmUri == "manual") {
        dmmOk = true;
        idn = "Manual DMM Entry";
        dMsg = "已选择手动输入万用表读数 (Manual Fallback)";
    } else {
        std::string err;
        DmmClientConfig dcfg;
        dcfg.timeoutMs = 1500;
        auto dmm = createDmmClient(snapCfg.dmmUri, dcfg, {}, &err);
        if (!dmm || !dmm->connect(&err)) {
            dMsg = "万用表连接失败: " + err;
        } else if (!dmm->queryIdn(idn, &err)) {
            dMsg = "万用表 *IDN? 无响应: " + err;
        } else {
            dmmOk = true;
            dMsg = std::string("已连接 [") + dmmTransportKindName(dmm->transportKind()) + "] " + idn;
        }
        if (dmm) dmm->close();
    }

    {
        std::lock_guard<std::mutex> lk(st.mu);
        st.usbDmmList = std::move(usbDevs);
        st.boardProbedOk = boardOk;
        st.probedSys = sys;
        st.boardVariantLabel = bLabel;
        st.boardStatusMsg = bMsg;
        st.ambientSummary = amb;
        st.dmmProbedOk = dmmOk;
        st.dmmIdn = idn;
        st.dmmStatusMsg = dMsg;
        if (boardOk && sys.variantId == 2) {
            st.modeIdx = 1; // jw_lvb always runs official 10-ch self-calibration
        }
        st.probeBusy = false;
        st.runPhase = RunPhase::Idle;
    }
    if (postUiRefresh) postUiRefresh();
}

void runWizardCalibrationJob(WizardState& st,
                             WizardCalibrationJobArgs args,
                             const std::function<void()>& postUiRefresh) {
    const CalStationConfig& snapCfg = args.snapCfg;
    const std::string& snapSn = args.snapSn;
    const bool snapInst = args.snapInst;
    const std::vector<int>& channelsToRun = args.channelsToRun;

    auto notifyUi = [&]() {
        if (postUiRefresh) postUiRefresh();
    };

    std::vector<std::string> failures;
    psb::SystemInfo sys = std::move(args.snapSys);
    std::string dmmIdn;
    std::map<int, ChannelCalTriplet> beforeCal = std::move(args.snapBeforeCal);
    std::map<int, ChannelCalTriplet> afterCal = std::move(args.snapAfterCal);
    std::map<int, std::vector<HvbPointRecord>> pointsPerCh = std::move(args.snapPointsPerCh);
    std::map<int, double> maxResPerCh = std::move(args.snapMaxResPerCh);
    std::vector<LvbZeroOffsetChannelResult> lvbResults;
    ClosedLoopSelfTestReport selfTestReport;

    auto bus = std::make_shared<psb::PsbSerialBus>();
    if (!bus->connect(snapCfg.port, snapCfg.baud, 1200)) {
        failures.push_back("串口连接失败 (" + snapCfg.port + "): " + bus->lastError());
    } else {
        psb::PsbBoardSession session(bus, snapCfg.slaveId);
        if (!session.verifyProtocol(1200) || !session.readSystemInfoChecked(sys, 1200)) {
            failures.push_back("被测板卡通讯失败: " + session.lastError());
        } else {
            const bool isHvb = (sys.variantId != 2);
            const bool useInstrumental = isHvb && snapInst;
            const int nAllCh = std::max(1, sys.supportedChannels);
            CalibrationSessionGuard hvbGuard(session, nAllCh, /*active=*/false);

            // Snapshot existing calibration triplets for all channels (supports single-channel retry!)
            for (int ch = 0; ch < nAllCh; ++ch) {
                ChannelCalTriplet t;
                if (readChannelCalTriplet(session, ch, t)) {
                    if (beforeCal.find(ch) == beforeCal.end()) {
                        beforeCal[ch] = t;
                    }
                    if (afterCal.find(ch) == afterCal.end()) {
                        afterCal[ch] = t;
                    }
                }
            }

            if (useInstrumental) {
                hvbGuard.arm();
                std::string dmmErr;
                auto manualFn = [&st, notifyUi](double& voltsOut, std::string* errOut) -> bool {
                    {
                        std::lock_guard<std::mutex> lk(st.mu);
                        st.manualDmmWait = true;
                        st.manualDmmSubmitted = false;
                        st.manualDmmInputStr.clear();
                        st.manualDmmTargetV = 0.0;
                    }
                    notifyUi();
                    std::unique_lock<std::mutex> lk(st.mu);
                    st.stepCv.wait(lk, [&] { return st.abortFlag.load() || st.manualDmmSubmitted; });
                    st.manualDmmWait = false;
                    if (st.abortFlag.load()) {
                        if (errOut) *errOut = "Aborted during manual DMM input";
                        return false;
                    }
                    voltsOut = st.manualDmmValueV;
                    return true;
                };

                auto dmm = createDmmClient(snapCfg.dmmUri, {}, manualFn, &dmmErr);
                if (!dmm || !dmm->connect(&dmmErr)) {
                    failures.push_back("基准万用表连接失败 (" + snapCfg.dmmUri + "): " + dmmErr);
                } else {
                    (void)dmm->queryIdn(dmmIdn, &dmmErr);

                    std::vector<int> effectiveChs = channelsToRun;
                    if (effectiveChs.empty()) {
                        for (int c = 0; c < std::min(2, nAllCh); ++c) effectiveChs.push_back(c);
                    }

                    HvbCalibrationConfig hcfg;
                    hcfg.onProgress = [&st, notifyUi](const HvbProgressEvent& ev) {
                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            if (ev.totalSteps > 0) {
                                st.progressFrac = static_cast<double>(ev.stepIndex + 1) /
                                                  static_cast<double>(ev.totalSteps);
                            }
                            st.statusBanner = "CH" + std::to_string(ev.ch) + " [" + ev.phase +
                                              "] 目标 " + formatDoubleFixed(ev.nominalV, 0) +
                                              " V (DAC=" + std::to_string(ev.dacCode) + ")";
                        }
                        notifyUi();
                    };

                    for (int ch : effectiveChs) {
                        if (ch < 0 || ch >= nAllCh) continue;

                        const std::string jackHi = (ch == 0) ? snapCfg.jackHi0 : snapCfg.jackHi1;
                        const std::string jackGnd = (ch == 0) ? snapCfg.jackGnd0 : snapCfg.jackGnd1;

                        if (!waitOperatorConfirm(
                                st, RunPhase::WaitStep1Wiring, ch,
                                "CH" + std::to_string(ch) + " Step 1: 确认 " + snapCfg.swLoad0 + "/" +
                                    snapCfg.swLoad1 + " 已断开 (OPEN)，将 HDM3065 红表笔插入 " + jackHi +
                                    "、黑表笔插入 " + jackGnd + " (严禁接 TP6!)",
                                postUiRefresh)) {
                            failures.push_back("操作员在 CH" + std::to_string(ch) + " 接线前中止");
                            break;
                        }

                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            st.runPhase = RunPhase::RunningStep1;
                            st.activeChannel = ch;
                            st.progressFrac = 0.0;
                            st.liveRows.clear();
                            st.statusBanner = "CH" + std::to_string(ch) + " Step 1 (meas-v) 自动升压扫点中...";
                        }
                        notifyUi();

                        HvbStep1Outcome s1 = runHvbStep1MeasV(session, *dmm, ch, hcfg, &st.abortFlag);
                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            st.liveRows.clear();
                            for (const auto& pt : s1.points) {
                                st.liveRows.push_back({
                                    "CH" + std::to_string(ch) + " Step1",
                                    formatDoubleFixed(pt.nominalV, 0) + " V",
                                    "DAC=" + std::to_string(pt.dacCode),
                                    "DMM=" + formatDoubleFixed(pt.refVolts, 3) + " V",
                                    "残差=" + formatDoubleFixed(pt.residualV, 3) + " V",
                                });
                            }
                        }
                        notifyUi();

                        if (s1.aborted) {
                            failures.push_back("CH" + std::to_string(ch) + " Step 1 已人工中止并安全降压");
                            break;
                        }
                        if (!s1.ok) {
                            failures.push_back("CH" + std::to_string(ch) + " Step 1 失败: " + s1.error);
                            break;
                        }

                        pointsPerCh[ch] = s1.points;
                        maxResPerCh[ch] = s1.fit.maxResidualV;
                        if (s1.beforeCal.valid && beforeCal.find(ch) == beforeCal.end()) {
                            beforeCal[ch] = s1.beforeCal;
                        }
                        afterCal[ch].measV = s1.fit.coeffs;

                        // Unplug prompt + < 5 V DMM disconnect software barrier
                        bool unplugVerified = false;
                        while (!unplugVerified) {
                            if (!waitOperatorConfirm(
                                    st, RunPhase::WaitUnplugDmm, ch,
                                    "CH" + std::to_string(ch) +
                                        " 输出已归零 (0 V OFF)。请从 " + jackHi + " / " + jackGnd +
                                        " 拔出万用表红黑表笔并保持 " + snapCfg.swLoad0 + "/" +
                                        snapCfg.swLoad1 + " 断开空载！",
                                    postUiRefresh)) {
                                failures.push_back("操作员在拔线确认步骤中止");
                                break;
                            }
                            if (dmm->transportKind() == DmmTransportKind::Manual) {
                                unplugVerified = true;
                            } else {
                                double remV = 0.0;
                                std::string vErr;
                                if (verifyDmmDisconnected(*dmm, hcfg.dmmDisconnectMaxV, remV, &vErr)) {
                                    unplugVerified = true;
                                } else {
                                    std::lock_guard<std::mutex> lk(st.mu);
                                    st.wireWarning = "⚠ 检测到表笔未拔除或残余电压异常: " + vErr;
                                }
                            }
                        }
                        if (!failures.empty()) break;

                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            st.runPhase = RunPhase::RunningStep2;
                            st.activeChannel = ch;
                            st.progressFrac = 0.0;
                            st.statusBanner = "CH" + std::to_string(ch) + " Step 2 空载输出与电流零偏校准中...";
                        }
                        notifyUi();

                        HvbStep2Outcome s2 = runHvbStep2UnloadedOutAndIOffset(
                            session, ch, hcfg, &s1.fit.coeffs, &st.abortFlag);
                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            st.liveRows.clear();
                            for (const auto& pt : s2.points) {
                                st.liveRows.push_back({
                                    "CH" + std::to_string(ch) + " Step2",
                                    formatDoubleFixed(pt.nominalV, 0) + " V",
                                    "DAC=" + std::to_string(pt.dacCode),
                                    "Vtrue=" + formatDoubleFixed(pt.refVolts, 2) + " V",
                                    "残差=" + formatDoubleFixed(pt.residualV, 3) + " V",
                                });
                            }
                        }
                        notifyUi();

                        if (s2.aborted) {
                            failures.push_back("CH" + std::to_string(ch) + " Step 2 已人工中止并安全降压");
                            break;
                        }
                        if (!s2.ok) {
                            failures.push_back("CH" + std::to_string(ch) + " Step 2 失败: " + s2.error);
                            break;
                        }
                        afterCal[ch] = s2.afterCal;
                        maxResPerCh[ch] = std::max(maxResPerCh[ch], s2.outFit.maxResidualV);
                    }
                    dmm->close();
                }

                if (failures.empty()) {
                    if (!waitOperatorConfirm(
                            st, RunPhase::WaitLoadSwitchForSelfTest, 0,
                            "校准写入 NVS 成功！请确认万用表仍已拔出，并将工装负载开关 " +
                                snapCfg.swLoad0 + " (1 GΩ) 与 " + snapCfg.swLoad1 +
                                " (2 GΩ) 切换至 [接入 ON]，准备软重启与闭环带载自检。",
                            postUiRefresh)) {
                        failures.push_back("操作员在闭环自检前中止");
                    }
                }
            } else if (isHvb) {
                // jw_hvb fallback unloaded self-calibration
                hvbGuard.arm();
                if (!waitOperatorConfirm(
                        st, RunPhase::WaitSelfCalConfirm, 0,
                        "jw_hvb 自校准模式: 请确认万用表已拔除且 " + snapCfg.swLoad0 + " / " +
                            snapCfg.swLoad1 + " 处于 [断开 OPEN] 完全空载状态！",
                        postUiRefresh)) {
                    failures.push_back("操作员在 jw_hvb 自校准开始前中止");
                } else {
                    std::vector<int> effectiveChs = channelsToRun;
                    if (effectiveChs.empty()) {
                        for (int c = 0; c < std::min(2, nAllCh); ++c) effectiveChs.push_back(c);
                    }
                    HvbCalibrationConfig hcfg;
                    hcfg.onProgress = [&st, notifyUi](const HvbProgressEvent& ev) {
                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            if (ev.totalSteps > 0) {
                                st.progressFrac = static_cast<double>(ev.stepIndex + 1) /
                                                  static_cast<double>(ev.totalSteps);
                            }
                            st.statusBanner = "CH" + std::to_string(ev.ch) + " 空载自校准 目标 " +
                                              formatDoubleFixed(ev.nominalV, 0) + " V";
                        }
                        notifyUi();
                    };
                    for (int ch : effectiveChs) {
                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            st.runPhase = RunPhase::RunningHvbSelfCal;
                            st.activeChannel = ch;
                            st.liveRows.clear();
                        }
                        notifyUi();

                        HvbSelfCalOutcome sc = runHvbSelfCalChannel(session, ch, hcfg, &st.abortFlag);
                        if (sc.aborted) {
                            failures.push_back("CH" + std::to_string(ch) + " 空载自校准被中止");
                            break;
                        }
                        if (!sc.ok) {
                            failures.push_back("CH" + std::to_string(ch) + " 空载自校准失败: " + sc.error);
                            break;
                        }
                        pointsPerCh[ch] = sc.points;
                        maxResPerCh[ch] = sc.vFit.maxResidualV;
                        afterCal[ch] = sc.afterCal;
                    }
                }
            } else {
                // jw_lvb official 10-channel relay-ON unloaded Hall zero-offset calibration
                if (!waitOperatorConfirm(
                        st, RunPhase::WaitSelfCalConfirm, 0,
                        "jw_lvb 10通道自校准: 请确认所有输出端口已完全空载 (无外部负载)。"
                        "校准期间固件将依次吸合每路继电器采集 ACS712 霍尔零点。",
                        postUiRefresh)) {
                    failures.push_back("操作员在 jw_lvb 自校准开始前中止");
                } else {
                    {
                        std::lock_guard<std::mutex> lk(st.mu);
                        st.runPhase = RunPhase::RunningLvbSelfCal;
                        st.statusBanner = "正在采集 jw_lvb 10通道继电器吸合零点偏移...";
                        st.liveRows.clear();
                    }
                    notifyUi();

                    LvbCalibrationConfig lcfg;
                    lcfg.onProgress = [&st, nAllCh, notifyUi](int ch, int sIdx, int tot) {
                        {
                            std::lock_guard<std::mutex> lk(st.mu);
                            const double chFrac = tot > 0 ? static_cast<double>(sIdx + 1) / tot : 1.0;
                            st.progressFrac = (static_cast<double>(ch) + chFrac) /
                                              static_cast<double>(std::max(1, nAllCh));
                            st.activeChannel = ch;
                            st.statusBanner = "CH" + std::to_string(ch) + " 采样 " +
                                              std::to_string(sIdx + 1) + "/" + std::to_string(tot);
                        }
                        notifyUi();
                    };
                    LvbSelfCalOutcome lvb = runLvbSelfCalWorkflow(session, lcfg, &st.abortFlag);
                    lvbResults = lvb.channels;
                    {
                        std::lock_guard<std::mutex> lk(st.mu);
                        st.liveRows.clear();
                        for (const auto& c : lvb.channels) {
                            st.liveRows.push_back({
                                "CH" + std::to_string(c.ch),
                                "b_old=" + std::to_string(c.bOld),
                                "均值=" + formatDoubleFixed(c.meanMa, 1) + " mA",
                                "b_new=" + std::to_string(c.bNew),
                                c.skipped ? ("跳过:" + c.skipReason) : "已提交",
                            });
                        }
                    }
                    notifyUi();

                    if (lvb.aborted) {
                        failures.push_back("jw_lvb 自校准被中止");
                    } else if (!lvb.ok) {
                        failures.push_back("jw_lvb 自校准失败: " + lvb.error);
                    } else {
                        for (int ch = 0; ch < nAllCh; ++ch) {
                            ChannelCalTriplet rb;
                            if (readChannelCalTriplet(session, ch, rb)) {
                                afterCal[ch] = rb;
                            }
                        }
                    }
                }
            }

            // Ensure Calibration Mode is exited cleanly before rebooting into Normal mode
            if (hvbGuard.isArmed()) {
                if (!hvbGuard.exitNow() && failures.empty()) {
                    failures.push_back("退出校准模式失败: " + session.lastError());
                }
            }

            // Closed-loop self-test (reboot + NVS bit-for-bit + Normal mode + safe discharge)
            if (failures.empty() && !st.abortFlag.load()) {
                {
                    std::lock_guard<std::mutex> lk(st.mu);
                    st.runPhase = RunPhase::RunningClosedLoopSelfTest;
                    st.progressFrac = 0.0;
                    st.statusBanner = "正在执行软重启、Flash NVS 回读、正常模式输出复检与安全放电确认...";
                }
                notifyUi();

                ClosedLoopSelfTestConfig scfg;
                scfg.isHvb = isHvb;
                scfg.instrumentalMode = useInstrumental;
                for (int ch = 0; ch < nAllCh; ++ch) {
                    scfg.channels.push_back(ch);
                }
                scfg.expectedCal = afterCal;
                scfg.loadOhmsPerChannel[0] = snapCfg.loadOhmsCh0;
                scfg.loadOhmsPerChannel[1] = snapCfg.loadOhmsCh1;
                scfg.onStage = [&st, notifyUi](const std::string& stage, const std::string& detail) {
                    {
                        std::lock_guard<std::mutex> lk(st.mu);
                        st.statusBanner = "[" + stage + "] " + detail;
                        if (stage == "reboot") st.progressFrac = 0.25;
                        else if (stage == "nvs_readback") st.progressFrac = 0.50;
                        else if (stage == "functional") st.progressFrac = 0.75;
                        else if (stage == "safe_discharge") st.progressFrac = 0.95;
                    }
                    notifyUi();
                };
                selfTestReport = runClosedLoopSelfTest(session, scfg, &st.abortFlag);
            }
        }
        bus->disconnect();
    }

    CalCertificateRecord cert = buildCertificateFromRun(
        snapCfg, sys, snapSn, snapInst, dmmIdn,
        beforeCal, afterCal, pointsPerCh, maxResPerCh,
        lvbResults, selfTestReport, failures);

    PdfWriterReportExporter exporter;
    CalExportOptions eopts;
    eopts.outputDir = snapCfg.reportDir.empty() ? defaultCalReportDir() : snapCfg.reportDir;
    eopts.fontRegularPath = snapCfg.fontRegularPath;
    eopts.fontBoldPath = snapCfg.fontBoldPath;
    eopts.fontRegularIndex = snapCfg.fontRegularIndex;
    eopts.fontBoldIndex = snapCfg.fontBoldIndex;
    CalExportOutcome expOut = exporter.exportReport(cert, eopts);

    const std::string ledgerFile = (fs::path(eopts.outputDir) / "batch_ledger.csv").string();
    std::string ledgerErr;
    const bool ledgerOk = appendBatchLedgerCsv(
        ledgerFile, makeLedgerRowFromCert(cert, expOut, sys), &ledgerErr);

    std::lock_guard<std::mutex> lk(st.mu);
    st.cachedBeforeCal = std::move(beforeCal);
    st.cachedAfterCal = std::move(afterCal);
    st.cachedStepPoints = std::move(pointsPerCh);
    st.cachedMaxResidualV = std::move(maxResPerCh);
    st.lastCert = std::move(cert);
    st.lastExport = std::move(expOut);
    st.ledgerWrittenOk = ledgerOk;
    st.ledgerPath = ledgerFile;
    if (st.lastExport.pdfGenerated) {
        st.exportStatusLine = "已自动导出单页 A4 PDF: " + st.lastExport.pdfPath;
    } else if (st.lastExport.usedFallbackMd) {
        st.exportStatusLine = "未找到可用 CJK 字体，已降级导出 Markdown+JSON: " +
                              st.lastExport.fallbackMdPath;
    } else {
        st.exportStatusLine = "报告导出警告: " + st.lastExport.warningOrError;
    }
    if (!ledgerOk) {
        st.exportStatusLine += " | 台账写入失败: " + ledgerErr;
    }
    st.runPhase = RunPhase::Finished;
    st.screen = WizardScreen::VerdictReport;
    notifyUi();
}

} // namespace psb::cal::app
