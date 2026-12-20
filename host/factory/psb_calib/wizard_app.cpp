// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "wizard_app.h"

#include "batch_ledger.h"
#include "cal_report_exporter.h"
#include "calibration_safety.h"
#include "calibration_workflow.h"
#include "dmm_client.h"
#include "board_catalog.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"
#include "register_map.h"

#include <ftxui/component/component.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace psb::cal::app {

namespace {

std::string formatDoubleFixed(double v, int prec) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(prec) << v;
    return oss.str();
}

std::string formatTimestampNow(std::string& displayOut,
                               std::string& compactOut,
                               std::string& dateOnlyOut,
                               std::string& isoOut) {
    const std::time_t t = std::time(nullptr);
    std::tm tmBuf{};
#if defined(_WIN32)
    localtime_s(&tmBuf, &t);
#else
    localtime_r(&t, &tmBuf);
#endif
    char disp[32], comp[32], dateBuf[16], isoBuf[32];
    std::strftime(disp, sizeof(disp), "%Y-%m-%d %H:%M:%S", &tmBuf);
    std::strftime(comp, sizeof(comp), "%Y%m%d_%H%M%S", &tmBuf);
    std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &tmBuf);
    std::strftime(isoBuf, sizeof(isoBuf), "%Y-%m-%dT%H:%M:%S", &tmBuf);
    displayOut = disp;
    compactOut = comp;
    dateOnlyOut = dateBuf;
    isoOut = isoBuf;
    return displayOut;
}

std::string formatAmbientSummary(const psb::SystemInfo& sys) {
    std::ostringstream oss;
    bool hasAny = false;
    if ((sys.sysCapFlags & psb::SysCap::ENV_SENSOR) != 0) {
        oss << formatDoubleFixed(static_cast<double>(sys.boardTempRaw) * 0.1, 1) << " °C / "
            << formatDoubleFixed(static_cast<double>(sys.boardHumidityRaw) * 0.1, 1) << " %RH";
        hasAny = true;
    }
    if (sys.hasExtEnvValidData()) {
        if (hasAny) oss << " | 外设 ";
        if (auto tc = sys.extEnvTempC()) oss << formatDoubleFixed(*tc, 1) << " °C / ";
        if (auto rh = sys.extEnvHumidityPct()) oss << formatDoubleFixed(*rh, 1) << " %RH / ";
        if (auto hp = sys.extEnvPressureHpa()) oss << formatDoubleFixed(*hp, 1) << " hPa";
        hasAny = true;
    }
    return hasAny ? oss.str() : "未装配温湿度传感器 (N/A)";
}

int inferDmmKindIdx(const std::string& uri) {
    if (uri == "usb" || uri.rfind("usbtmc://", 0) == 0) return 1;
    if (uri.rfind("serial://", 0) == 0) return 2;
    if (uri == "manual") return 3;
    return 0;
}

std::string formatCoeffCompact(const AxisCoeffRegisters& a) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "(%u,%d,%+d)",
                  static_cast<unsigned>(a.k), static_cast<int>(a.kExp), static_cast<int>(a.b));
    return buf;
}

enum class WizardScreen {
    StationEntry = 0,
    GuidedRun = 1,
    VerdictReport = 2,
};

enum class RunPhase {
    Idle = 0,
    ProbingHardware,
    WaitStep1Wiring,
    RunningStep1,
    WaitUnplugDmm,
    RunningStep2,
    WaitSelfCalConfirm,
    RunningHvbSelfCal,
    RunningLvbSelfCal,
    WaitLoadSwitchForSelfTest,
    RunningClosedLoopSelfTest,
    AbortedWaitRampDown,
    Finished,
};

struct LivePointRow {
    std::string col1;
    std::string col2;
    std::string col3;
    std::string col4;
    std::string col5;
};

struct WizardState {
    std::mutex mu;
    std::condition_variable stepCv;

    WizardScreen screen = WizardScreen::StationEntry;
    RunPhase runPhase = RunPhase::Idle;
    std::atomic<bool> abortFlag{false};

    // Screen 1 editable inputs (accessed from UI thread while worker idle, snapshotted when starting)
    std::string stationConfigPath;
    CalStationConfig cfg;
    std::string portStr;
    std::string baudStr;
    std::string slaveStr;
    std::string dmmUriStr;
    std::string operatorStr;
    std::string reviewerStr;
    std::string fixtureStr;
    std::string reportDirStr;
    std::string snStr;
    int dmmKindIdx = 0; // 0=LAN, 1=USB, 2=Serial, 3=Manual
    int modeIdx = 0;    // 0=仪器校准, 1=自校准

    // Probe status
    bool probeBusy = false;
    bool boardProbedOk = false;
    psb::SystemInfo probedSys{};
    std::string boardVariantLabel = "未探测 (Not probed)";
    std::string boardStatusMsg = "点击 [探测] 读取被测板卡与万用表状态";
    std::string ambientSummary = "-";
    bool dmmProbedOk = false;
    std::string dmmIdn;
    std::string dmmStatusMsg = "-";
    std::vector<UsbDmmDeviceInfo> usbDmmList;

    // Screen 2 interactive flow control
    uint64_t confirmCounter = 0;
    uint64_t consumedConfirm = 0;
    bool manualDisconnectConfirmed = false;
    int activeChannel = 0;
    std::vector<int> channelsToCal = {0, 1};
    double progressFrac = 0.0;
    std::string statusBanner = "准备就绪";
    std::string wireWarning;
    std::vector<LivePointRow> liveRows;

    // Manual DMM reading popup (when dmmUri == "manual")
    bool manualDmmWait = false;
    double manualDmmTargetV = 0.0;
    std::string manualDmmInputStr;
    bool manualDmmSubmitted = false;
    double manualDmmValueV = 0.0;

    // Screen 3 outputs & persistence
    CalCertificateRecord lastCert{};
    CalExportOutcome lastExport{};
    bool ledgerWrittenOk = false;
    std::string ledgerPath;
    std::string exportStatusLine;
    std::vector<int> retryChannels = {0, 1};
    std::map<int, ChannelCalTriplet> cachedBeforeCal;
    std::map<int, ChannelCalTriplet> cachedAfterCal;
    std::map<int, std::vector<HvbPointRecord>> cachedStepPoints;
    std::map<int, double> cachedMaxResidualV;
};

CalCertificateRecord buildCertificateFromRun(
    const CalStationConfig& cfg,
    const psb::SystemInfo& sys,
    const std::string& boardSn,
    bool instrumentalMode,
    const std::string& dmmIdn,
    const std::map<int, ChannelCalTriplet>& beforeCal,
    const std::map<int, ChannelCalTriplet>& afterCal,
    const std::map<int, std::vector<HvbPointRecord>>& pointsPerCh,
    const std::map<int, double>& maxResPerCh,
    const std::vector<LvbZeroOffsetChannelResult>& lvbResults,
    const ClosedLoopSelfTestReport& selfTest,
    const std::vector<std::string>& extraFailures) {

    CalCertificateRecord rec;
    std::string disp, comp, dateOnly, iso;
    formatTimestampNow(disp, comp, dateOnly, iso);
    rec.boardSn = boardSn;
    rec.timestampDisplay = disp;
    rec.timestampCompact = comp;
    rec.dateOnly = dateOnly;
    rec.isHvb = (sys.variantId != 2);
    rec.instrumentalMode = rec.isHvb && instrumentalMode;
    rec.boardLabel = psb::catalog::variantName(sys.variantId) + " (" +
                     psb::catalog::hwRevisionLabel(sys.boardHwRevision) + ")";
    rec.fwProtoLabel = "FW " + psb::reg::formatFwVersion(sys.fwVersion) + " (Proto " +
                       std::to_string(sys.protoMajor) + "." + std::to_string(sys.protoMinor) + ")";
    rec.fixtureId = rec.instrumentalMode ? cfg.fixtureId : (rec.isHvb ? "UNLOADED" : "LVB-OPEN-BENCH");
    rec.operatorId = cfg.operatorId.empty() ? "operator" : cfg.operatorId;
    rec.reviewerId = cfg.reviewerId;
    rec.dmmIdn = rec.instrumentalMode ? dmmIdn : "";
    rec.dmmUri = rec.instrumentalMode ? cfg.dmmUri : "manual";
    rec.ambientLabel = formatAmbientSummary(sys);
    rec.selfTest = selfTest;

    if (rec.isHvb) {
        rec.specCriteriaLabel = rec.instrumentalMode
                                    ? "残差 ≤ ±5.0 V | 负载 1 GΩ / 2 GΩ | ±7%"
                                    : "空载线性度 ≤ ±5.0 V | NVS 回读校验";
    } else {
        rec.specCriteriaLabel = "10通道继电器吸合空载 | ≤ ±50 mA | NVS 校验";
    }

    rec.failureReasons = extraFailures;
    if (!selfTest.error.empty() && extraFailures.empty()) {
        rec.failureReasons.push_back(selfTest.error);
    }
    for (const auto& m : selfTest.nvsMismatches) {
        rec.failureReasons.push_back(m);
    }
    for (const auto& chRes : selfTest.channelResults) {
        if (!chRes.pass && !chRes.detail.empty()) {
            rec.failureReasons.push_back("CH" + std::to_string(chRes.ch) + ": " + chRes.detail);
        }
    }

    if (rec.isHvb) {
        const int nCh = std::max(1, std::min(2, sys.supportedChannels > 0 ? sys.supportedChannels : 2));
        for (int ch = 0; ch < nCh; ++ch) {
            HvbChannelCertSummary cs;
            cs.ch = ch;
            auto itB = beforeCal.find(ch);
            if (itB != beforeCal.end()) cs.beforeCal = itB->second;
            auto itA = afterCal.find(ch);
            if (itA != afterCal.end()) cs.afterCal = itA->second;
            else cs.afterCal = cs.beforeCal;

            auto itP = pointsPerCh.find(ch);
            if (itP != pointsPerCh.end()) cs.points = itP->second;
            auto itR = maxResPerCh.find(ch);
            if (itR != maxResPerCh.end()) cs.maxResidualV = itR->second;

            bool stFound = false;
            for (const auto& fc : selfTest.channelResults) {
                if (fc.ch == ch) {
                    stFound = true;
                    cs.channelPass = fc.pass;
                    if (!fc.points.empty()) {
                        const auto& lastPt = fc.points.back();
                        if (rec.instrumentalMode) {
                            const double nA = lastPt.measuredCurrentA * 1e9;
                            const double pct = lastPt.currentRelErr * 100.0;
                            char buf[64];
                            std::snprintf(buf, sizeof(buf), "%.1f nA (%+.2f%%)", nA, pct);
                            cs.loadVerifySummary = buf;
                        } else {
                            char buf[64];
                            std::snprintf(buf, sizeof(buf), "%.1f V (空载%s)",
                                          lastPt.measuredV, fc.pass ? "OK" : "FAIL");
                            cs.loadVerifySummary = buf;
                        }
                    } else {
                        cs.loadVerifySummary = fc.detail;
                    }
                    break;
                }
            }
            if (!stFound) {
                cs.channelPass = false;
                cs.loadVerifySummary = "未完成自检";
            }
            rec.hvbChannels.push_back(std::move(cs));
        }
    } else {
        rec.lvbChannels = lvbResults;
        for (const auto& chRes : rec.lvbChannels) {
            bool found = false;
            double postMa = 0.0;
            bool pass = false;
            for (const auto& fc : selfTest.channelResults) {
                if (fc.ch == chRes.ch) {
                    found = true;
                    pass = fc.pass;
                    if (!fc.points.empty()) {
                        postMa = fc.points.front().measuredCurrentA * 1000.0;
                    }
                    break;
                }
            }
            if (!found) pass = chRes.committed && !chRes.skipped;
            rec.lvbPostVerifyCurrentMa.push_back(postMa);
            rec.lvbPostVerifyPass.push_back(pass);
        }
    }

    rec.overallPass = extraFailures.empty() && !selfTest.aborted && selfTest.overallPass;
    if (rec.overallPass) {
        rec.overallSummary = rec.isHvb
                                 ? "全部通过 (NVS 重启 + " +
                                       std::string(rec.instrumentalMode ? "负载验证)" : "空载验证)")
                                 : "全部通过 (NVS 重启 + 10CH 复检)";
    } else if (selfTest.aborted || (!extraFailures.empty() && extraFailures.front().find("中止") != std::string::npos)) {
        if (!selfTest.safeDischargeOk) {
            rec.overallSummary = "已人工中止 (Aborted — ⚠ 安全放电未确认，请先确认 0 V!)";
        } else {
            rec.overallSummary = "已人工中止 (Aborted — 已安全降压至 0 V OFF)";
        }
    } else {
        rec.overallSummary = "不合格 (存在超差或故障项，请复测/维修)";
    }
    return rec;
}

BatchLedgerRow makeLedgerRowFromCert(const CalCertificateRecord& rec,
                                     const CalExportOutcome& exp,
                                     const psb::SystemInfo& sys) {
    BatchLedgerRow row;
    std::string disp, comp, dateOnly, iso;
    formatTimestampNow(disp, comp, dateOnly, iso);
    row.timestampIso = iso;
    row.boardSn = rec.boardSn;
    row.boardVariant = psb::catalog::variantName(sys.variantId);
    row.hwRevision = psb::catalog::hwRevisionLabel(sys.boardHwRevision);
    row.fwVersion = psb::reg::formatFwVersion(sys.fwVersion);
    row.protocolVersion = std::to_string(sys.protoMajor) + "." + std::to_string(sys.protoMinor);
    row.calMode = rec.instrumentalMode ? "仪器校准" : "自校准";
    row.operatorId = rec.operatorId;
    row.fixtureId = rec.fixtureId;
    row.dmmUri = rec.dmmUri;
    row.dmmIdn = rec.dmmIdn;
    row.ambientSummary = rec.ambientLabel;
    row.nvsCheckPass = rec.selfTest.nvsReadbackOk;
    row.functionalCheckPass = rec.selfTest.functionalOk;
    row.safeDischargePass = rec.selfTest.safeDischargeOk;

    if (rec.isHvb) {
        double maxRes = 0.0;
        std::string loads;
        for (size_t i = 0; i < rec.hvbChannels.size(); ++i) {
            maxRes = std::max(maxRes, rec.hvbChannels[i].maxResidualV);
            if (i > 0) loads += " | ";
            loads += "CH" + std::to_string(rec.hvbChannels[i].ch) + ":" + rec.hvbChannels[i].loadVerifySummary;
        }
        row.maxResidualOrOffset = "±" + formatDoubleFixed(maxRes, 3) + " V";
        row.loadErrorSummary = loads;
    } else {
        double maxOff = 0.0;
        for (const auto& c : rec.lvbChannels) {
            maxOff = std::max(maxOff, std::fabs(c.meanMa));
        }
        row.maxResidualOrOffset = formatDoubleFixed(maxOff, 1) + " mA";
        row.loadErrorSummary = rec.overallPass ? "10CH <=50mA" : "See reasons";
    }

    row.overallVerdict = rec.overallPass ? "PASS" : "FAIL";
    row.pdfPath = exp.pdfPath;
    row.jsonPath = exp.jsonPath;
    for (size_t i = 0; i < rec.failureReasons.size(); ++i) {
        if (i > 0) row.failureReason += "; ";
        row.failureReason += rec.failureReasons[i];
    }
    return row;
}

bool waitOperatorConfirm(WizardState& st,
                         RunPhase phase,
                         int activeCh,
                         const std::string& banner,
                         ftxui::ScreenInteractive& screen) {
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
    screen.PostEvent(ftxui::Event::Custom);

    std::unique_lock<std::mutex> lk(st.mu);
    st.stepCv.wait(lk, [&] { return st.abortFlag.load() || st.confirmCounter > baseline; });
    if (st.abortFlag.load()) {
        return false;
    }
    st.consumedConfirm = st.confirmCounter;
    return true;
}

std::string buildFixtureDiagramText(const CalStationConfig& cfg, RunPhase phase, int activeCh) {
    auto mark = [](bool active, const std::string& label) {
        return active ? ("▶[" + label + "]◀") : (" [" + label + "] ");
    };
    const bool step1Ch0 = (phase == RunPhase::WaitStep1Wiring && activeCh == 0);
    const bool step1Ch1 = (phase == RunPhase::WaitStep1Wiring && activeCh == 1);
    const bool loadOn = (phase == RunPhase::WaitLoadSwitchForSelfTest ||
                         phase == RunPhase::RunningClosedLoopSelfTest);
    const bool loadOpenPrompt =
        (phase == RunPhase::WaitStep1Wiring || phase == RunPhase::WaitUnplugDmm ||
         phase == RunPhase::WaitSelfCalConfirm);

    std::ostringstream oss;
    oss << "  工装面板俯视示意图 (" << cfg.fixtureId << "):\n"
        << "  ┌─────────────────────────────────────────────────────────────────────┐\n"
        << "  │  CH0 隔离域 (HV1):  " << mark(step1Ch0, cfg.jackHi0 + " 高压+ 红")
        << "   " << mark(step1Ch0, cfg.jackGnd0 + " 校准地 黑")
        << "   " << mark(loadOn || loadOpenPrompt,
                         cfg.swLoad0 + (loadOn ? " 1GΩ 接入ON" : " 1GΩ 断开OPEN")) << "\n"
        << "  │  CH1 隔离域 (HV2):  " << mark(step1Ch1, cfg.jackHi1 + " 高压+ 红")
        << "   " << mark(step1Ch1, cfg.jackGnd1 + " 校准地 黑")
        << "   " << mark(loadOn || loadOpenPrompt,
                         cfg.swLoad1 + (loadOn ? " 2GΩ 接入ON" : " 2GΩ 断开OPEN")) << "\n"
        << "  └─────────────────────────────────────────────────────────────────────┘";
    return oss.str();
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

int runCalWizard(const WizardLaunchOptions& launch) {
    using namespace ftxui;

    auto st = std::make_shared<WizardState>();
    st->stationConfigPath = launch.stationConfigPath.empty()
                                ? defaultCalStationConfigPath()
                                : launch.stationConfigPath;
    st->cfg = launch.config;
    if (st->cfg.reportDir.empty()) {
        st->cfg.reportDir = defaultCalReportDir();
    }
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
    std::thread workerThread;

    auto joinWorkerIfJoinable = [&]() {
        if (workerThread.joinable()) {
            workerThread.join();
        }
    };

    auto syncConfigFromInputs = [&](bool syncSn) {
        st->cfg.port = st->portStr;
        try {
            st->cfg.baud = std::max(1200, std::stoi(st->baudStr));
        } catch (...) {
        }
        try {
            st->cfg.slaveId = std::max(1, std::min(247, std::stoi(st->slaveStr)));
        } catch (...) {
        }
        st->cfg.dmmUri = st->dmmUriStr;
        st->cfg.operatorId = st->operatorStr;
        st->cfg.reviewerId = st->reviewerStr;
        st->cfg.fixtureId = st->fixtureStr;
        if (!st->reportDirStr.empty()) {
            st->cfg.reportDir = st->reportDirStr;
        }
        if (syncSn && !st->snStr.empty()) {
            st->cfg.syncSnFromInput(st->snStr);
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
        syncConfigFromInputs(false);
        const CalStationConfig snapCfg = st->cfg;

        workerThread = std::thread([st, snapCfg, &screen]() {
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
                std::lock_guard<std::mutex> lk(st->mu);
                st->usbDmmList = std::move(usbDevs);
                st->boardProbedOk = boardOk;
                st->probedSys = sys;
                st->boardVariantLabel = bLabel;
                st->boardStatusMsg = bMsg;
                st->ambientSummary = amb;
                st->dmmProbedOk = dmmOk;
                st->dmmIdn = idn;
                st->dmmStatusMsg = dMsg;
                if (boardOk && sys.variantId == 2) {
                    st->modeIdx = 1; // jw_lvb always runs official 10-ch self-calibration
                }
                st->probeBusy = false;
                st->runPhase = RunPhase::Idle;
            }
            screen.PostEvent(Event::Custom);
        });
    };

    auto startCalibrationAsync = [&](std::vector<int> channelsToRun) {
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->probeBusy) return;
        }
        joinWorkerIfJoinable();
        syncConfigFromInputs(true);
        {
            std::string saveErr;
            (void)saveCalStationConfig(st->stationConfigPath, st->cfg, &saveErr);
        }

        CalStationConfig snapCfg = st->cfg;
        std::string snapSn = st->snStr.empty() ? snapCfg.formatCurrentSn() : st->snStr;
        bool snapInst = (st->modeIdx == 0);

        psb::SystemInfo snapSys{};
        std::map<int, ChannelCalTriplet> snapBeforeCal;
        std::map<int, ChannelCalTriplet> snapAfterCal;
        std::map<int, std::vector<HvbPointRecord>> snapPointsPerCh;
        std::map<int, double> snapMaxResPerCh;
        {
            std::lock_guard<std::mutex> lk(st->mu);
            snapSys = st->probedSys;
            snapBeforeCal = st->cachedBeforeCal;
            snapAfterCal = st->cachedAfterCal;
            snapPointsPerCh = st->cachedStepPoints;
            snapMaxResPerCh = st->cachedMaxResidualV;
            st->abortFlag.store(false);
            st->screen = WizardScreen::GuidedRun;
            st->runPhase = RunPhase::RunningStep1;
            st->channelsToCal = channelsToRun;
            st->liveRows.clear();
            st->progressFrac = 0.0;
            st->wireWarning.clear();
            st->manualDmmWait = false;
            st->statusBanner = "正在连接板卡并初始化校准会话...";
        }

        workerThread = std::thread([st, snapCfg, snapSn, snapInst, channelsToRun, &screen,
                                    snapSys, snapBeforeCal, snapAfterCal, snapPointsPerCh, snapMaxResPerCh]() mutable {
            std::vector<std::string> failures;
            psb::SystemInfo sys = std::move(snapSys);
            std::string dmmIdn;
            std::map<int, ChannelCalTriplet> beforeCal = std::move(snapBeforeCal);
            std::map<int, ChannelCalTriplet> afterCal = std::move(snapAfterCal);
            std::map<int, std::vector<HvbPointRecord>> pointsPerCh = std::move(snapPointsPerCh);
            std::map<int, double> maxResPerCh = std::move(snapMaxResPerCh);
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
                        auto manualFn = [st, &screen](double& voltsOut, std::string* errOut) -> bool {
                            {
                                std::lock_guard<std::mutex> lk(st->mu);
                                st->manualDmmWait = true;
                                st->manualDmmSubmitted = false;
                                st->manualDmmInputStr.clear();
                                st->manualDmmTargetV = 0.0;
                            }
                            screen.PostEvent(Event::Custom);
                            std::unique_lock<std::mutex> lk(st->mu);
                            st->stepCv.wait(lk, [&] { return st->abortFlag.load() || st->manualDmmSubmitted; });
                            st->manualDmmWait = false;
                            if (st->abortFlag.load()) {
                                if (errOut) *errOut = "Aborted during manual DMM input";
                                return false;
                            }
                            voltsOut = st->manualDmmValueV;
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
                            hcfg.onProgress = [st, &screen](const HvbProgressEvent& ev) {
                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    if (ev.totalSteps > 0) {
                                        st->progressFrac = static_cast<double>(ev.stepIndex + 1) /
                                                           static_cast<double>(ev.totalSteps);
                                    }
                                    st->statusBanner = "CH" + std::to_string(ev.ch) + " [" + ev.phase +
                                                       "] 目标 " + formatDoubleFixed(ev.nominalV, 0) +
                                                       " V (DAC=" + std::to_string(ev.dacCode) + ")";
                                }
                                screen.PostEvent(Event::Custom);
                            };

                            for (int ch : effectiveChs) {
                                if (ch < 0 || ch >= nAllCh) continue;

                                const std::string jackHi = (ch == 0) ? snapCfg.jackHi0 : snapCfg.jackHi1;
                                const std::string jackGnd = (ch == 0) ? snapCfg.jackGnd0 : snapCfg.jackGnd1;

                                if (!waitOperatorConfirm(
                                        *st, RunPhase::WaitStep1Wiring, ch,
                                        "CH" + std::to_string(ch) + " Step 1: 确认 " + snapCfg.swLoad0 + "/" +
                                            snapCfg.swLoad1 + " 已断开 (OPEN)，将 HDM3065 红表笔插入 " + jackHi +
                                            "、黑表笔插入 " + jackGnd + " (严禁接 TP6!)",
                                        screen)) {
                                    failures.push_back("操作员在 CH" + std::to_string(ch) + " 接线前中止");
                                    break;
                                }

                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    st->runPhase = RunPhase::RunningStep1;
                                    st->activeChannel = ch;
                                    st->progressFrac = 0.0;
                                    st->liveRows.clear();
                                    st->statusBanner = "CH" + std::to_string(ch) + " Step 1 (meas-v) 自动升压扫点中...";
                                }
                                screen.PostEvent(Event::Custom);

                                HvbStep1Outcome s1 = runHvbStep1MeasV(session, *dmm, ch, hcfg, &st->abortFlag);
                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    st->liveRows.clear();
                                    for (const auto& pt : s1.points) {
                                        st->liveRows.push_back({
                                            "CH" + std::to_string(ch) + " Step1",
                                            formatDoubleFixed(pt.nominalV, 0) + " V",
                                            "DAC=" + std::to_string(pt.dacCode),
                                            "DMM=" + formatDoubleFixed(pt.refVolts, 3) + " V",
                                            "残差=" + formatDoubleFixed(pt.residualV, 3) + " V",
                                        });
                                    }
                                }
                                screen.PostEvent(Event::Custom);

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
                                            *st, RunPhase::WaitUnplugDmm, ch,
                                            "CH" + std::to_string(ch) +
                                                " 输出已归零 (0 V OFF)。请从 " + jackHi + " / " + jackGnd +
                                                " 拔出万用表红黑表笔并保持 " + snapCfg.swLoad0 + "/" +
                                                snapCfg.swLoad1 + " 断开空载！",
                                            screen)) {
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
                                            std::lock_guard<std::mutex> lk(st->mu);
                                            st->wireWarning = "⚠ 检测到表笔未拔除或残余电压异常: " + vErr;
                                        }
                                    }
                                }
                                if (!failures.empty()) break;

                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    st->runPhase = RunPhase::RunningStep2;
                                    st->activeChannel = ch;
                                    st->progressFrac = 0.0;
                                    st->statusBanner = "CH" + std::to_string(ch) + " Step 2 空载输出与电流零偏校准中...";
                                }
                                screen.PostEvent(Event::Custom);

                                HvbStep2Outcome s2 = runHvbStep2UnloadedOutAndIOffset(
                                    session, ch, hcfg, &s1.fit.coeffs, &st->abortFlag);
                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    st->liveRows.clear();
                                    for (const auto& pt : s2.points) {
                                        st->liveRows.push_back({
                                            "CH" + std::to_string(ch) + " Step2",
                                            formatDoubleFixed(pt.nominalV, 0) + " V",
                                            "DAC=" + std::to_string(pt.dacCode),
                                            "Vtrue=" + formatDoubleFixed(pt.refVolts, 2) + " V",
                                            "残差=" + formatDoubleFixed(pt.residualV, 3) + " V",
                                        });
                                    }
                                }
                                screen.PostEvent(Event::Custom);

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
                                    *st, RunPhase::WaitLoadSwitchForSelfTest, 0,
                                    "校准写入 NVS 成功！请确认万用表仍已拔出，并将工装负载开关 " +
                                        snapCfg.swLoad0 + " (1 GΩ) 与 " + snapCfg.swLoad1 +
                                        " (2 GΩ) 切换至 [接入 ON]，准备软重启与闭环带载自检。",
                                    screen)) {
                                failures.push_back("操作员在闭环自检前中止");
                            }
                        }
                    } else if (isHvb) {
                        // jw_hvb fallback unloaded self-calibration
                        hvbGuard.arm();
                        if (!waitOperatorConfirm(
                                *st, RunPhase::WaitSelfCalConfirm, 0,
                                "jw_hvb 自校准模式: 请确认万用表已拔除且 " + snapCfg.swLoad0 + " / " +
                                    snapCfg.swLoad1 + " 处于 [断开 OPEN] 完全空载状态！",
                                screen)) {
                            failures.push_back("操作员在 jw_hvb 自校准开始前中止");
                        } else {
                            std::vector<int> effectiveChs = channelsToRun;
                            if (effectiveChs.empty()) {
                                for (int c = 0; c < std::min(2, nAllCh); ++c) effectiveChs.push_back(c);
                            }
                            HvbCalibrationConfig hcfg;
                            hcfg.onProgress = [st, &screen](const HvbProgressEvent& ev) {
                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    if (ev.totalSteps > 0) {
                                        st->progressFrac = static_cast<double>(ev.stepIndex + 1) /
                                                           static_cast<double>(ev.totalSteps);
                                    }
                                    st->statusBanner = "CH" + std::to_string(ev.ch) + " 空载自校准 目标 " +
                                                       formatDoubleFixed(ev.nominalV, 0) + " V";
                                }
                                screen.PostEvent(Event::Custom);
                            };
                            for (int ch : effectiveChs) {
                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    st->runPhase = RunPhase::RunningHvbSelfCal;
                                    st->activeChannel = ch;
                                    st->liveRows.clear();
                                }
                                screen.PostEvent(Event::Custom);

                                HvbSelfCalOutcome sc = runHvbSelfCalChannel(session, ch, hcfg, &st->abortFlag);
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
                                *st, RunPhase::WaitSelfCalConfirm, 0,
                                "jw_lvb 10通道自校准: 请确认所有输出端口已完全空载 (无外部负载)。"
                                "校准期间固件将依次吸合每路继电器采集 ACS712 霍尔零点。",
                                screen)) {
                            failures.push_back("操作员在 jw_lvb 自校准开始前中止");
                        } else {
                            {
                                std::lock_guard<std::mutex> lk(st->mu);
                                st->runPhase = RunPhase::RunningLvbSelfCal;
                                st->statusBanner = "正在采集 jw_lvb 10通道继电器吸合零点偏移...";
                                st->liveRows.clear();
                            }
                            screen.PostEvent(Event::Custom);

                            LvbCalibrationConfig lcfg;
                            lcfg.onProgress = [st, nAllCh, &screen](int ch, int sIdx, int tot) {
                                {
                                    std::lock_guard<std::mutex> lk(st->mu);
                                    const double chFrac = tot > 0 ? static_cast<double>(sIdx + 1) / tot : 1.0;
                                    st->progressFrac = (static_cast<double>(ch) + chFrac) /
                                                       static_cast<double>(std::max(1, nAllCh));
                                    st->activeChannel = ch;
                                    st->statusBanner = "CH" + std::to_string(ch) + " 采样 " +
                                                       std::to_string(sIdx + 1) + "/" + std::to_string(tot);
                                }
                                screen.PostEvent(Event::Custom);
                            };
                            LvbSelfCalOutcome lvb = runLvbSelfCalWorkflow(session, lcfg, &st->abortFlag);
                            lvbResults = lvb.channels;
                            {
                                std::lock_guard<std::mutex> lk(st->mu);
                                st->liveRows.clear();
                                for (const auto& c : lvb.channels) {
                                    st->liveRows.push_back({
                                        "CH" + std::to_string(c.ch),
                                        "b_old=" + std::to_string(c.bOld),
                                        "均值=" + formatDoubleFixed(c.meanMa, 1) + " mA",
                                        "b_new=" + std::to_string(c.bNew),
                                        c.skipped ? ("跳过:" + c.skipReason) : "已提交",
                                    });
                                }
                            }
                            screen.PostEvent(Event::Custom);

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
                    if (failures.empty() && !st->abortFlag.load()) {
                        {
                            std::lock_guard<std::mutex> lk(st->mu);
                            st->runPhase = RunPhase::RunningClosedLoopSelfTest;
                            st->progressFrac = 0.0;
                            st->statusBanner = "正在执行软重启、Flash NVS 回读、正常模式输出复检与安全放电确认...";
                        }
                        screen.PostEvent(Event::Custom);

                        ClosedLoopSelfTestConfig scfg;
                        scfg.isHvb = isHvb;
                        scfg.instrumentalMode = useInstrumental;
                        for (int ch = 0; ch < nAllCh; ++ch) {
                            scfg.channels.push_back(ch);
                        }
                        scfg.expectedCal = afterCal;
                        scfg.loadOhmsPerChannel[0] = snapCfg.loadOhmsCh0;
                        scfg.loadOhmsPerChannel[1] = snapCfg.loadOhmsCh1;
                        scfg.onStage = [st, &screen](const std::string& stage, const std::string& detail) {
                            {
                                std::lock_guard<std::mutex> lk(st->mu);
                                st->statusBanner = "[" + stage + "] " + detail;
                                if (stage == "reboot") st->progressFrac = 0.25;
                                else if (stage == "nvs_readback") st->progressFrac = 0.50;
                                else if (stage == "functional") st->progressFrac = 0.75;
                                else if (stage == "safe_discharge") st->progressFrac = 0.95;
                            }
                            screen.PostEvent(Event::Custom);
                        };
                        selfTestReport = runClosedLoopSelfTest(session, scfg, &st->abortFlag);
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

            std::lock_guard<std::mutex> lk(st->mu);
            st->cachedBeforeCal = std::move(beforeCal);
            st->cachedAfterCal = std::move(afterCal);
            st->cachedStepPoints = std::move(pointsPerCh);
            st->cachedMaxResidualV = std::move(maxResPerCh);
            st->lastCert = std::move(cert);
            st->lastExport = std::move(expOut);
            st->ledgerWrittenOk = ledgerOk;
            st->ledgerPath = ledgerFile;
            if (st->lastExport.pdfGenerated) {
                st->exportStatusLine = "已自动导出单页 A4 PDF: " + st->lastExport.pdfPath;
            } else if (st->lastExport.usedFallbackMd) {
                st->exportStatusLine = "未找到可用 CJK 字体，已降级导出 Markdown+JSON: " +
                                       st->lastExport.fallbackMdPath;
            } else {
                st->exportStatusLine = "报告导出警告: " + st->lastExport.warningOrError;
            }
            if (!ledgerOk) {
                st->exportStatusLine += " | 台账写入失败: " + ledgerErr;
            }
            st->runPhase = RunPhase::Finished;
            st->screen = WizardScreen::VerdictReport;
            screen.PostEvent(Event::Custom);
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
        syncConfigFromInputs(true);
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
            if (st->boardProbedOk && st->probedSys.variantId == 2) {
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
        WizardScreen curScreen;
        RunPhase curPhase;
        bool busy = false;
        bool bOk = false;
        bool dOk = false;
        std::string bLabel, bMsg, amb, dMsg;
        std::vector<UsbDmmDeviceInfo> usbs;
        int actCh = 0;
        double prog = 0.0;
        std::string banner, warn;
        std::vector<LivePointRow> rows;
        bool manWait = false;
        CalCertificateRecord cert;
        std::string expLine, ledgerP;
        CalStationConfig snapCfg;
        int curMode = 0;

        {
            std::lock_guard<std::mutex> lk(st->mu);
            curScreen = st->screen;
            tabIdx = static_cast<int>(curScreen);
            curPhase = st->runPhase;
            busy = st->probeBusy;
            bOk = st->boardProbedOk;
            dOk = st->dmmProbedOk;
            bLabel = st->boardVariantLabel;
            bMsg = st->boardStatusMsg;
            amb = st->ambientSummary;
            dMsg = st->dmmStatusMsg;
            usbs = st->usbDmmList;
            actCh = st->activeChannel;
            prog = st->progressFrac;
            banner = st->statusBanner;
            warn = st->wireWarning;
            rows = st->liveRows;
            manWait = st->manualDmmWait;
            cert = st->lastCert;
            expLine = st->exportStatusLine;
            ledgerP = st->ledgerPath;
            snapCfg = st->cfg;
            curMode = st->modeIdx;
        }

        auto titleBar = hbox({
            text(" 健为 PSB 出厂生产校准向导  psb-calib " + launch.toolVersion + " ") | bold | color(Color::White) | bgcolor(Color::Blue),
            filler(),
            text(" [1] 工位接入  >  [2] 接线与校准  >  [3] 闭环自检与报告 ") | color(Color::GrayLight),
        });

        if (curScreen == WizardScreen::StationEntry) {
            auto dutBox = vbox({
                text("被测板卡 (DUT)") | bold | color(bOk ? Color::GreenLight : Color::Yellow),
                separator(),
                hbox({text("板型: ") | bold, text(bLabel)}),
                hbox({text("状态: ") | bold, text(bMsg) | color(bOk ? Color::GreenLight : Color::RedLight)}),
                hbox({text("环境: ") | bold, text(amb)}),
            }) | border | flex;

            Elements dmmExtra;
            dmmExtra.push_back(text("基准仪表 (HDM3065)") | bold | color(dOk ? Color::GreenLight : Color::Yellow));
            dmmExtra.push_back(separator());
            dmmExtra.push_back(hbox({text("状态: ") | bold, text(dMsg) | color(dOk ? Color::GreenLight : Color::RedLight)}));
            if (!usbs.empty()) {
                dmmExtra.push_back(text("USB 检测: " + usbs.front().uri + " (" + usbs.front().description + ")") | color(Color::Cyan));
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
                        (bOk && st->probedSys.variantId == 2)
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
                    busy ? text(" 正在探测硬件状态，请稍候... ") | color(Color::Yellow) : text(""),
                    btnProbe->Render(),
                    text(" "),
                    btnStartCal->Render(),
                    filler(),
                    btnQuit1->Render(),
                }) | border,
            });
        }

        if (curScreen == WizardScreen::GuidedRun) {
            const bool hvDanger = (curMode == 0 || !bOk || st->probedSys.variantId != 2) &&
                                  (curPhase == RunPhase::RunningStep1 ||
                                   curPhase == RunPhase::RunningStep2 ||
                                   curPhase == RunPhase::RunningHvbSelfCal ||
                                   curPhase == RunPhase::RunningClosedLoopSelfTest ||
                                   curPhase == RunPhase::AbortedWaitRampDown);
            const bool needConfirm = (curPhase == RunPhase::WaitStep1Wiring ||
                                      curPhase == RunPhase::WaitUnplugDmm ||
                                      curPhase == RunPhase::WaitSelfCalConfirm ||
                                      curPhase == RunPhase::WaitLoadSwitchForSelfTest);

            Element topAlert = hvDanger
                ? (text(" ⚡ 高压输出运行中 HIGH VOLTAGE ACTIVE — 请勿触碰板卡或拔插表笔！(Esc 紧急安全降压) ") |
                   bold | color(Color::White) | bgcolor(Color::Red) | center)
                : (text(" 提示: 严禁将万用表 LO 接至 TP6 (Vout-)！必须插在工装黑色插孔 J_GND0 / J_GND1 (隔离 GND1) ") |
                   bold | color(Color::Black) | bgcolor(Color::Yellow) | center);

            std::string diagramStr = buildFixtureDiagramText(snapCfg, curPhase, actCh);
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
            for (const auto& r : rows) {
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
            if (manWait) {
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
                text("当前状态: " + banner) | bold | color(needConfirm ? Color::Yellow : Color::Cyan),
                warn.empty() ? text("") : (text(warn) | bold | color(Color::RedLight)),
                hbox({text("进度: "), gauge(static_cast<float>(prog)) | flex,
                      text(" " + std::to_string(static_cast<int>(std::llround(prog * 100.0))) + "%")}),
            }) | border);
            body.push_back(vbox(std::move(tableEls)) | border | flex);
            body.push_back(hbox(std::move(bottomControls)) | border);
            return vbox(std::move(body));
        }

        // Screen 3 — Verdict & PDF Report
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
            vBody.push_back(text("提示: 拆板前请将 " + snapCfg.swLoad0 + " / " + snapCfg.swLoad1 +
                                 " 拨回 [断开 OPEN] 状态，为下一块板做好准备。") |
                            bold | color(Color::Yellow) | border);
        }
        vBody.push_back(vbox({
            text(expLine) | bold | color(Color::Cyan),
            text("批量台账 CSV: " + ledgerP) | dim,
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
