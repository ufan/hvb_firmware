// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "wizard_app.h"

#include "cal_report_exporter.h"
#include "cal_run_assembly.h"
#include "wizard_state.h"
#include "wizard_workers.h"

#include <ftxui/component/component.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace psb::cal::app {

namespace {

struct WizardRenderSnapshot {
    WizardScreen screen = WizardScreen::StationEntry;
    RunPhase runPhase = RunPhase::Idle;
    bool probeBusy = false;
    bool boardProbedOk = false;
    uint16_t probedVariantId = 0;
    bool dmmProbedOk = false;
    std::string boardVariantLabel;
    std::string boardStatusMsg;
    std::string ambientSummary;
    std::string dmmStatusMsg;
    std::vector<UsbDmmDeviceInfo> usbDmmList;
    int activeChannel = 0;
    double progressFrac = 0.0;
    std::string statusBanner;
    std::string wireWarning;
    std::vector<LivePointRow> liveRows;
    bool manualDmmWait = false;
    CalCertificateRecord lastCert{};
    std::string exportStatusLine;
    std::string ledgerPath;
    CalStationConfig cfg;
    int modeIdx = 0;
};

ftxui::Element renderStationEntryScreen(const WizardRenderSnapshot& snap,
                                        const ftxui::Element& titleBar,
                                        ftxui::Component& inpSn,
                                        ftxui::Component& btnNextSn,
                                        ftxui::Component& rbMode,
                                        ftxui::Component& inpOperator,
                                        ftxui::Component& inpReviewer,
                                        ftxui::Component& inpFixture,
                                        ftxui::Component& inpReportDir,
                                        ftxui::Component& inpPort,
                                        ftxui::Component& inpBaud,
                                        ftxui::Component& inpSlave,
                                        ftxui::Component& rbDmmKind,
                                        ftxui::Component& inpDmmUri,
                                        ftxui::Component& btnProbe,
                                        ftxui::Component& btnStartCal,
                                        ftxui::Component& btnQuit1) {
    using namespace ftxui;

    auto dutBox = vbox({
        text("被测板卡 (DUT)") | bold | color(snap.boardProbedOk ? Color::GreenLight : Color::Yellow),
        separator(),
        hbox({text("板型: ") | bold, text(snap.boardVariantLabel)}),
        hbox({text("状态: ") | bold, text(snap.boardStatusMsg) | color(snap.boardProbedOk ? Color::GreenLight : Color::RedLight)}),
        hbox({text("环境: ") | bold, text(snap.ambientSummary)}),
    }) | border | flex;

    Elements dmmExtra;
    dmmExtra.push_back(text("基准仪表 (HDM3065)") | bold | color(snap.dmmProbedOk ? Color::GreenLight : Color::Yellow));
    dmmExtra.push_back(separator());
    dmmExtra.push_back(hbox({text("状态: ") | bold, text(snap.dmmStatusMsg) | color(snap.dmmProbedOk ? Color::GreenLight : Color::RedLight)}));
    if (!snap.usbDmmList.empty()) {
        dmmExtra.push_back(text("USB 检测: " + snap.usbDmmList.front().uri + " (" + snap.usbDmmList.front().description + ")") | color(Color::Cyan));
    } else {
        dmmExtra.push_back(text("USB 检测: 无 USBTMC 设备") | dim);
    }
    auto dmmBox = vbox(std::move(dmmExtra)) | border | flex;

    return vbox({
        titleBar,
        hbox({
            vbox({
                text("一、批量扫码与校准模式") | bold,
                hbox({text("板卡 SN (扫码): "), inpSn->Render() | flex, btnNextSn->Render()}),
                separatorLight(),
                text("校准模式:") | bold,
                rbMode->Render(),
                (snap.boardProbedOk && snap.probedVariantId == 2)
                    ? text("提示: 检测到 jw_lvb，已自动锁定为 10 通道空载自校准") | color(Color::Cyan)
                    : text("提示: jw_hvb 出厂请优先使用仪器校准；无外部表时可选自校准") | dim,
                separatorLight(),
                hbox({text("操作员: "), inpOperator->Render() | flex, text(" 复核员: "), inpReviewer->Render() | flex}),
                hbox({text("工装号: "), inpFixture->Render() | flex, text(" 报告目录: "), inpReportDir->Render() | flex}),
            }) | border | flex,
            vbox({
                text("二、串口与万用表接口") | bold,
                hbox({text("RS-485 串口: "), inpPort->Render() | flex, text(" 波特率: "), inpBaud->Render() | size(WIDTH, EQUAL, 10), text(" 从站: "), inpSlave->Render() | size(WIDTH, EQUAL, 6)}),
                separatorLight(),
                text("万用表通道:") | bold,
                rbDmmKind->Render(),
                hbox({text("DMM URI: "), inpDmmUri->Render() | flex}),
            }) | border | flex,
        }),
        hbox({dutBox, dmmBox}),
        hbox({
            snap.probeBusy ? text(" 正在探测硬件状态，请稍候... ") | color(Color::Yellow) : text(""),
            btnProbe->Render(),
            text(" "),
            btnStartCal->Render(),
            filler(),
            btnQuit1->Render(),
        }) | border,
    });
}

ftxui::Element renderGuidedRunScreen(const WizardRenderSnapshot& snap,
                                     const ftxui::Element& titleBar,
                                     ftxui::Component& inpManualDmm,
                                     ftxui::Component& btnConfirmStep,
                                     ftxui::Component& btnSubmitManualDmm,
                                     ftxui::Component& btnAbortRun) {
    using namespace ftxui;

    const bool hvDanger = (snap.modeIdx == 0 || !snap.boardProbedOk || snap.probedVariantId != 2) &&
                          (snap.runPhase == RunPhase::RunningStep1 ||
                           snap.runPhase == RunPhase::RunningStep2 ||
                           snap.runPhase == RunPhase::RunningHvbSelfCal ||
                           snap.runPhase == RunPhase::RunningClosedLoopSelfTest ||
                           snap.runPhase == RunPhase::AbortedWaitRampDown);
    const bool needConfirm = (snap.runPhase == RunPhase::WaitStep1Wiring ||
                              snap.runPhase == RunPhase::WaitUnplugDmm ||
                              snap.runPhase == RunPhase::WaitSelfCalConfirm ||
                              snap.runPhase == RunPhase::WaitLoadSwitchForSelfTest);

    Element topAlert = hvDanger
        ? (text(" ⚡ 高压输出运行中 HIGH VOLTAGE ACTIVE — 请勿触碰板卡或拔插表笔！(Esc 紧急安全降压) ") |
           bold | color(Color::White) | bgcolor(Color::Red) | center)
        : (text(" 提示: 严禁将万用表 LO 接至 TP6 (Vout-)！必须插在工装黑色插孔 J_GND0 / J_GND1 (隔离 GND1) ") |
           bold | color(Color::Black) | bgcolor(Color::Yellow) | center);

    std::string diagramStr = buildFixtureDiagramText(snap.cfg, snap.runPhase, snap.activeChannel);
    Elements diagLines;
    std::istringstream dss(diagramStr);
    std::string dl;
    while (std::getline(dss, dl)) {
        diagLines.push_back(text(dl));
    }

    Elements tableEls;
    tableEls.push_back(hbox({
        text("步骤") | bold | size(WIDTH, EQUAL, 14),
        text("目标设定") | bold | size(WIDTH, EQUAL, 12),
        text("控制码") | bold | size(WIDTH, EQUAL, 14),
        text("实测/真值") | bold | size(WIDTH, EQUAL, 20),
        text("残差/状态") | bold | flex,
    }));
    tableEls.push_back(separatorLight());
    for (const auto& r : snap.liveRows) {
        tableEls.push_back(hbox({
            text(r.col1) | size(WIDTH, EQUAL, 14),
            text(r.col2) | size(WIDTH, EQUAL, 12),
            text(r.col3) | size(WIDTH, EQUAL, 14),
            text(r.col4) | size(WIDTH, EQUAL, 20),
            text(r.col5) | flex,
        }));
    }

    Elements bottomControls;
    if (needConfirm) {
        bottomControls.push_back(btnConfirmStep->Render());
        bottomControls.push_back(text("  "));
    }
    if (snap.manualDmmWait) {
        bottomControls.push_back(text("手动输入当前 DMM 电压(V): ") | bold | color(Color::Yellow));
        bottomControls.push_back(inpManualDmm->Render() | size(WIDTH, EQUAL, 16) | border);
        bottomControls.push_back(btnSubmitManualDmm->Render());
        bottomControls.push_back(text("  "));
    }
    bottomControls.push_back(filler());
    bottomControls.push_back(btnAbortRun->Render());

    Elements body;
    body.push_back(titleBar);
    body.push_back(topAlert);
    body.push_back(vbox(std::move(diagLines)) | border);
    body.push_back(vbox({
        text("当前状态: " + snap.statusBanner) | bold | color(needConfirm ? Color::Yellow : Color::Cyan),
        snap.wireWarning.empty() ? text("") : (text(snap.wireWarning) | bold | color(Color::RedLight)),
        hbox({text("进度: "), gauge(static_cast<float>(snap.progressFrac)) | flex,
              text(" " + std::to_string(static_cast<int>(std::llround(snap.progressFrac * 100.0))) + "%")}),
    }) | border);
    body.push_back(vbox(std::move(tableEls)) | border | flex);
    body.push_back(hbox(std::move(bottomControls)) | border);
    return vbox(std::move(body));
}

ftxui::Element renderVerdictReportScreen(const WizardRenderSnapshot& snap,
                                         const ftxui::Element& titleBar,
                                         ftxui::Component& btnNextBoard,
                                         ftxui::Component& btnRetryCh0,
                                         ftxui::Component& btnRetryCh1,
                                         ftxui::Component& btnRetryAll,
                                         ftxui::Component& btnReexport,
                                         ftxui::Component& btnQuit3) {
    using namespace ftxui;

    const CalCertificateRecord& cert = snap.lastCert;
    Element verdictBanner = cert.overallPass
        ? (text("   ✓   合 格   ( PASS — 准予出厂盖章留档 )   ") | bold | color(Color::White) | bgcolor(Color::DarkGreen) | center)
        : (text("   ✗   不 合 格   ( FAIL — 请按提示复测或转维修 )   ") | bold | color(Color::White) | bgcolor(Color::DarkRed) | center);

    Elements checks;
    checks.push_back(text("闭环自检 4 项门禁 (Closed-Loop Self-Test):") | bold);
    checks.push_back(text(std::string(cert.selfTest.rebootOk ? " [✓] " : " [✗] ") +
                          "1. 软重启与运行时间复位: " + cert.selfTest.rebootDetail) |
                     color(cert.selfTest.rebootOk ? Color::GreenLight : Color::RedLight));
    checks.push_back(text(std::string(cert.selfTest.nvsReadbackOk ? " [✓] " : " [✗] ") +
                          "2. Flash Bank 2 NVS 系数逐位回读: " +
                          std::to_string(cert.selfTest.nvsFieldsMatched) + "/" +
                          std::to_string(cert.selfTest.nvsFieldsChecked)) |
                     color(cert.selfTest.nvsReadbackOk ? Color::GreenLight : Color::RedLight));
    checks.push_back(text(std::string(cert.selfTest.functionalOk ? " [✓] " : " [✗] ") +
                          "3. 正常模式功能与负载复检") |
                     color(cert.selfTest.functionalOk ? Color::GreenLight : Color::RedLight));
    checks.push_back(text(std::string(cert.selfTest.safeDischargeOk ? " [✓] " : " [✗] ") +
                          "4. 安全放电确认 (< 20 V OFF): " + cert.selfTest.safeDischargeDetail) |
                     color(cert.selfTest.safeDischargeOk ? Color::GreenLight : Color::RedLight));

    if (!cert.failureReasons.empty()) {
        checks.push_back(separatorLight());
        for (const auto& f : cert.failureReasons) {
            checks.push_back(text(" 失败原因: " + f) | bold | color(Color::RedLight));
        }
    }

    Elements chTable;
    if (cert.isHvb) {
        chTable.push_back(text("通道系数与负载复检汇总:") | bold);
        for (const auto& c : cert.hvbChannels) {
            chTable.push_back(hbox({
                text("CH" + std::to_string(c.ch) + " ") | bold,
                text("out=" + formatCoeffCompact(c.afterCal.out) + " ") | size(WIDTH, EQUAL, 19),
                text("mv=" + formatCoeffCompact(c.afterCal.measV) + " ") | size(WIDTH, EQUAL, 19),
                text("mi=" + formatCoeffCompact(c.afterCal.measI) + " ") | size(WIDTH, EQUAL, 20),
                text("残差=±" + formatDoubleFixed(c.maxResidualV, 3) + "V ") | size(WIDTH, EQUAL, 14),
                text(c.loadVerifySummary + " ") | flex,
                text(c.channelPass ? "[合格]" : "[不合格]") | bold | color(c.channelPass ? Color::GreenLight : Color::RedLight),
            }));
        }
    } else {
        chTable.push_back(text("10 通道零偏与自检复测:") | bold);
        for (size_t i = 0; i < cert.lvbChannels.size(); ++i) {
            const auto& c = cert.lvbChannels[i];
            const bool ok = i < cert.lvbPostVerifyPass.size() ? cert.lvbPostVerifyPass[i] : c.committed;
            chTable.push_back(text("CH" + std::to_string(c.ch) +
                                   ": b_old=" + std::to_string(c.bOld) +
                                   " -> b_new=" + std::to_string(c.bNew) +
                                   " (均值 " + formatDoubleFixed(c.meanMa, 1) + " mA) " +
                                   (ok ? "[合格]" : "[不合格]")) |
                              color(ok ? Color::GreenLight : Color::RedLight));
        }
    }

    Elements vBody;
    vBody.push_back(titleBar);
    vBody.push_back(verdictBanner);
    vBody.push_back(hbox({
        text("板卡 SN: " + cert.boardSn + " | 模式: " + (cert.instrumentalMode ? "仪器校准" : "自校准")) | bold,
        filler(),
        text("环境: " + cert.ambientLabel),
    }) | border);
    vBody.push_back(vbox(std::move(checks)) | border);
    vBody.push_back(vbox(std::move(chTable)) | border | flex);
    if (cert.instrumentalMode) {
        vBody.push_back(text("提示: 拆板前请将 " + snap.cfg.swLoad0 + " / " + snap.cfg.swLoad1 +
                             " 拨回 [断开 OPEN] 状态，为下一块板做好准备。") |
                        bold | color(Color::Yellow) | border);
    }
    vBody.push_back(vbox({
        text(snap.exportStatusLine) | bold | color(Color::Cyan),
        text("批量台账 CSV: " + snap.ledgerPath) | dim,
    }) | border);
    vBody.push_back(hbox({
        btnNextBoard->Render(),
        text(" "),
        cert.isHvb ? btnRetryCh0->Render() : text(""),
        cert.isHvb ? text(" ") : text(""),
        cert.isHvb ? btnRetryCh1->Render() : text(""),
        cert.isHvb ? text(" ") : text(""),
        btnRetryAll->Render(),
        text(" "),
        btnReexport->Render(),
        filler(),
        btnQuit3->Render(),
    }) | border);
    return vbox(std::move(vBody));
}

} // namespace

int runCalWizard(const WizardLaunchOptions& launch) {
    using namespace ftxui;

    auto st = std::make_shared<WizardState>();
    st->stationConfigPath = launch.stationConfigPath.empty()
                                ? defaultCalStationConfigPath()
                                : launch.stationConfigPath;
    st->cfg = launch.config;
    st->portStr = st->cfg.port;
    st->baudStr = std::to_string(st->cfg.baud);
    st->slaveStr = std::to_string(st->cfg.slaveId);
    st->dmmUriStr = st->cfg.dmmUri;
    st->operatorStr = st->cfg.operatorId;
    st->reviewerStr = st->cfg.reviewerId;
    st->fixtureStr = st->cfg.fixtureId;
    st->reportDirStr = st->cfg.reportDir;
    st->snStr = launch.initialBoardSn.empty() ? st->cfg.formatCurrentSn() : launch.initialBoardSn;
    st->dmmKindIdx = inferDmmKindIdx(st->dmmUriStr);

    auto screen = ScreenInteractive::Fullscreen();
    auto postRefresh = [&screen]() { screen.PostEvent(Event::Custom); };
    std::thread workerThread;

    auto joinWorkerIfJoinable = [&]() {
        if (workerThread.joinable()) {
            workerThread.join();
        }
    };

    auto startProbeAsync = [&]() {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->probeBusy || st->screen != WizardScreen::StationEntry) {
                return;
            }
            st->probeBusy = true;
            st->runPhase = RunPhase::ProbingHardware;
            st->boardStatusMsg = "正在探测板卡与万用表...";
            st->dmmStatusMsg = "正在探测...";
        }
        joinWorkerIfJoinable();
        syncConfigFromWizardInputs(*st, false);
        const CalStationConfig snapCfg = st->cfg;

        workerThread = std::thread([st, snapCfg, postRefresh]() {
            runWizardProbeJob(*st, snapCfg, postRefresh);
        });
    };

    auto startCalibrationAsync = [&](std::vector<int> channelsToRun) {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->probeBusy) return;
        }
        joinWorkerIfJoinable();
        syncConfigFromWizardInputs(*st, true);
        {
            std::string saveErr;
            (void)saveCalStationConfig(st->stationConfigPath, st->cfg, &saveErr);
        }

        WizardCalibrationJobArgs args;
        args.snapCfg = st->cfg;
        args.snapSn = st->snStr.empty() ? args.snapCfg.formatCurrentSn() : st->snStr;
        args.snapInst = (st->modeIdx == 0);
        args.toolVersion = launch.toolVersion;
        args.channelsToRun = std::move(channelsToRun);
        {
            std::lock_guard<std::mutex> lk(st->mu);
            args.snapSys = st->probedSys;
            args.snapBeforeCal = st->cachedBeforeCal;
            args.snapAfterCal = st->cachedAfterCal;
            args.snapPointsPerCh = st->cachedStepPoints;
            args.snapMaxResPerCh = st->cachedMaxResidualV;
            st->abortFlag.store(false);
            st->screen = WizardScreen::GuidedRun;
            st->runPhase = RunPhase::RunningStep1;
            st->channelsToCal = args.channelsToRun;
            st->liveRows.clear();
            st->progressFrac = 0.0;
            st->wireWarning.clear();
            st->manualDmmWait = false;
            st->statusBanner = "正在连接板卡并初始化校准会话...";
        }

        workerThread = std::thread([st, jobArgs = std::move(args), postRefresh]() mutable {
            runWizardCalibrationJob(*st, std::move(jobArgs), postRefresh);
        });
    };

    // --- Interactive Controls ---
    const std::vector<std::string> dmmKindLabels = {
        "LAN TCP (scpi://<ip>:5025)",
        "USB 自动识别 (USBTMC/VISA/WinUSB)",
        "串口 SCPI (serial://<port>)",
        "手动输入读数 (Manual)",
    };
    const std::vector<std::string> calModeLabels = {
        "仪器校准 (Instrumental — HDM3065 闭环 + 负载自检)",
        "自校准 (Self-Calibration — 空载快速零偏/回环)",
    };

    auto inpPort = Input(&st->portStr, "/dev/ttyACM0 或 COM3");
    auto inpBaud = Input(&st->baudStr, "115200");
    auto inpSlave = Input(&st->slaveStr, "1");
    auto rbDmmKind = Radiobox(&dmmKindLabels, &st->dmmKindIdx);
    auto inpDmmUri = Input(&st->dmmUriStr, "scpi://192.168.101.9:5025");
    auto rbMode = Radiobox(&calModeLabels, &st->modeIdx);
    auto inpOperator = Input(&st->operatorStr, "工号/姓名");
    auto inpReviewer = Input(&st->reviewerStr, "复核员");
    auto inpFixture = Input(&st->fixtureStr, "FIX-HVB-01");
    auto inpReportDir = Input(&st->reportDirStr, "报告保存目录");
    auto inpSn = Input(&st->snStr, "扫码或输入板卡 SN");

    auto btnNextSn = Button("自动递增 SN", [&] {
        syncConfigFromWizardInputs(*st, true);
        st->snStr = st->cfg.advanceAndFormatNextSn();
    });
    auto btnProbe = Button("探测板卡与万用表", [&] { startProbeAsync(); });
    auto btnStartCal = Button("开始校准向导 ->", [&] { startCalibrationAsync({}); });
    auto btnQuit1 = Button("退出", [&] { screen.Exit(); });

    // Apply DMM preset whenever radio button changes
    auto screen1WithLogic = CatchEvent(
        Container::Vertical({
            inpSn,
            btnNextSn,
            inpPort,
            inpBaud,
            inpSlave,
            rbDmmKind,
            inpDmmUri,
            rbMode,
            inpOperator,
            inpReviewer,
            inpFixture,
            inpReportDir,
            Container::Horizontal({btnProbe, btnStartCal, btnQuit1}),
        }),
        [&, prevKind = st->dmmKindIdx](Event) mutable {
            if (prevKind != st->dmmKindIdx) {
                prevKind = st->dmmKindIdx;
                if (st->dmmKindIdx == 0 && st->dmmUriStr.rfind("scpi://", 0) != 0) {
                    st->dmmUriStr = "scpi://192.168.101.9:5025";
                } else if (st->dmmKindIdx == 1) {
                    st->dmmUriStr = "usbtmc://auto";
                } else if (st->dmmKindIdx == 2 && st->dmmUriStr.rfind("serial://", 0) != 0) {
                    st->dmmUriStr = "serial:///dev/ttyUSB1?baud=115200";
                } else if (st->dmmKindIdx == 3) {
                    st->dmmUriStr = "manual";
                }
            }
            bool isLvb = false;
            {
                std::lock_guard<std::mutex> lk(st->mu);
                isLvb = st->boardProbedOk && st->probedSys.variantId == 2;
            }
            if (isLvb) {
                st->modeIdx = 1;
            }
            return false;
        });

    auto inpManualDmm = Input(&st->manualDmmInputStr, "输入万用表当前电压(V)");
    auto btnConfirmStep = Button("✓ 已按图完成接线，继续下一步 (Enter)", [&] {
        std::lock_guard<std::mutex> lk(st->mu);
        ++st->confirmCounter;
        st->stepCv.notify_all();
    });
    auto btnSubmitManualDmm = Button("提交读数", [&] {
        std::lock_guard<std::mutex> lk(st->mu);
        if (!st->manualDmmWait) return;
        try {
            st->manualDmmValueV = std::stod(st->manualDmmInputStr);
            st->manualDmmSubmitted = true;
            st->wireWarning.clear();
            st->stepCv.notify_all();
        } catch (...) {
            st->wireWarning = "请输入有效的数字电压值 (例如 600.12)";
        }
    });
    auto btnAbortRun = Button("紧急安全降压中止 (Esc)", [&] {
        std::lock_guard<std::mutex> lk(st->mu);
        st->abortFlag.store(true);
        st->runPhase = RunPhase::AbortedWaitRampDown;
        st->statusBanner = "正在安全分步降压至 0 V OFF，请勿触碰板卡...";
        st->stepCv.notify_all();
    });

    auto screen2Container = CatchEvent(
        Container::Vertical({
            inpManualDmm,
            Container::Horizontal({btnConfirmStep, btnSubmitManualDmm, btnAbortRun}),
        }),
        [&](Event e) {
            if (e == Event::Escape) {
                std::lock_guard<std::mutex> lk(st->mu);
                st->abortFlag.store(true);
                st->runPhase = RunPhase::AbortedWaitRampDown;
                st->statusBanner = "正在安全分步降压至 0 V OFF，请勿触碰板卡...";
                st->stepCv.notify_all();
                return true;
            }
            return false;
        });

    auto btnNextBoard = Button("下一块板 (Next Board) ->", [&] {
        joinWorkerIfJoinable();
        {
            std::lock_guard<std::mutex> lk(st->mu);
            st->cachedBeforeCal.clear();
            st->cachedAfterCal.clear();
            st->cachedStepPoints.clear();
            st->cachedMaxResidualV.clear();
            st->cfg.syncSnFromInput(st->snStr);
            st->snStr = st->cfg.advanceAndFormatNextSn();
            (void)saveCalStationConfig(st->stationConfigPath, st->cfg);
            st->screen = WizardScreen::StationEntry;
            st->runPhase = RunPhase::Idle;
        }
        startProbeAsync();
    });
    auto btnRetryCh0 = Button("重测 CH0", [&] { startCalibrationAsync({0}); });
    auto btnRetryCh1 = Button("重测 CH1", [&] { startCalibrationAsync({1}); });
    auto btnRetryAll = Button("整板重测", [&] { startCalibrationAsync({}); });
    auto btnReexport = Button("重新导出 PDF", [&] {
        CalCertificateRecord certCopy;
        CalStationConfig cfgCopy;
        {
            std::lock_guard<std::mutex> lk(st->mu);
            certCopy = st->lastCert;
            cfgCopy = st->cfg;
        }
        PdfWriterReportExporter exporter;
        CalExportOptions eopts;
        eopts.outputDir = cfgCopy.reportDir.empty() ? defaultCalReportDir() : cfgCopy.reportDir;
        eopts.fontRegularPath = cfgCopy.fontRegularPath;
        eopts.fontBoldPath = cfgCopy.fontBoldPath;
        eopts.fontRegularIndex = cfgCopy.fontRegularIndex;
        eopts.fontBoldIndex = cfgCopy.fontBoldIndex;
        CalExportOutcome res = exporter.exportReport(certCopy, eopts);
        std::lock_guard<std::mutex> lk(st->mu);
        st->lastExport = std::move(res);
        st->exportStatusLine = st->lastExport.pdfGenerated
                                   ? ("已重新导出 PDF: " + st->lastExport.pdfPath)
                                   : ("导出状态: " + st->lastExport.warningOrError);
    });
    auto btnQuit3 = Button("退出", [&] { screen.Exit(); });

    auto isHvbCertFn = [&] {
        std::lock_guard<std::mutex> lk(st->mu);
        return st->lastCert.isHvb;
    };
    auto screen3Container = Container::Horizontal({
        btnNextBoard,
        Maybe(btnRetryCh0, isHvbCertFn),
        Maybe(btnRetryCh1, isHvbCertFn),
        btnRetryAll,
        btnReexport,
        btnQuit3,
    });

    int tabIdx = 0;
    auto rootTabs = Container::Tab({screen1WithLogic, screen2Container, screen3Container}, &tabIdx);

    auto mainRenderer = Renderer(rootTabs, [&]() -> Element {
        WizardRenderSnapshot snap;
        {
            std::lock_guard<std::mutex> lk(st->mu);
            snap.screen = st->screen;
            tabIdx = static_cast<int>(snap.screen);
            snap.runPhase = st->runPhase;
            snap.probeBusy = st->probeBusy;
            snap.boardProbedOk = st->boardProbedOk;
            snap.probedVariantId = st->probedSys.variantId;
            snap.dmmProbedOk = st->dmmProbedOk;
            snap.boardVariantLabel = st->boardVariantLabel;
            snap.boardStatusMsg = st->boardStatusMsg;
            snap.ambientSummary = st->ambientSummary;
            snap.dmmStatusMsg = st->dmmStatusMsg;
            snap.usbDmmList = st->usbDmmList;
            snap.activeChannel = st->activeChannel;
            snap.progressFrac = st->progressFrac;
            snap.statusBanner = st->statusBanner;
            snap.wireWarning = st->wireWarning;
            snap.liveRows = st->liveRows;
            snap.manualDmmWait = st->manualDmmWait;
            snap.lastCert = st->lastCert;
            snap.exportStatusLine = st->exportStatusLine;
            snap.ledgerPath = st->ledgerPath;
            snap.cfg = st->cfg;
            snap.modeIdx = st->modeIdx;
        }

        auto titleBar = hbox({
            text(" 健为 PSB 出厂生产校准向导  psb-calib " + launch.toolVersion + " ") | bold | color(Color::White) | bgcolor(Color::Blue),
            filler(),
            text(" [1] 工位接入  >  [2] 接线与校准  >  [3] 闭环自检与报告 ") | color(Color::GrayLight),
        });

        if (snap.screen == WizardScreen::StationEntry) {
            return renderStationEntryScreen(
                snap, titleBar, inpSn, btnNextSn, rbMode, inpOperator, inpReviewer, inpFixture,
                inpReportDir, inpPort, inpBaud, inpSlave, rbDmmKind, inpDmmUri,
                btnProbe, btnStartCal, btnQuit1);
        }
        if (snap.screen == WizardScreen::GuidedRun) {
            return renderGuidedRunScreen(
                snap, titleBar, inpManualDmm, btnConfirmStep, btnSubmitManualDmm, btnAbortRun);
        }
        return renderVerdictReportScreen(
            snap, titleBar, btnNextBoard, btnRetryCh0, btnRetryCh1, btnRetryAll, btnReexport, btnQuit3);
    });

    // Kick off initial background hardware probe at startup.
    startProbeAsync();

    screen.Loop(mainRenderer);
    {
        std::lock_guard<std::mutex> lk(st->mu);
        st->abortFlag.store(true);
        st->stepCv.notify_all();
    }
    joinWorkerIfJoinable();
    return 0;
}

} // namespace psb::cal::app
