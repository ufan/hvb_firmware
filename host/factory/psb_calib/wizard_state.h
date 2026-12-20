#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "batch_ledger.h"
#include "cal_report_exporter.h"
#include "cal_station_config.h"
#include "calibration_workflow.h"
#include "dmm_client.h"
#include "types.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace psb::cal::app {

inline int inferDmmKindIdx(const std::string& uri) {
    if (uri == "usb" || uri.rfind("usbtmc://", 0) == 0) return 1;
    if (uri.rfind("serial://", 0) == 0) return 2;
    if (uri == "manual") return 3;
    return 0;
}

inline std::string formatCoeffCompact(const AxisCoeffRegisters& a) {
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

inline void syncConfigFromWizardInputs(WizardState& st, bool syncSn) {
    st.cfg.port = st.portStr;
    try {
        st.cfg.baud = std::max(1200, std::stoi(st.baudStr));
    } catch (...) {
    }
    try {
        st.cfg.slaveId = std::max(1, std::min(247, std::stoi(st.slaveStr)));
    } catch (...) {
    }
    st.cfg.dmmUri = st.dmmUriStr;
    st.cfg.operatorId = st.operatorStr;
    st.cfg.reviewerId = st.reviewerStr;
    st.cfg.fixtureId = st.fixtureStr;
    if (!st.reportDirStr.empty()) {
        st.cfg.reportDir = st.reportDirStr;
    }
    if (syncSn && !st.snStr.empty()) {
        st.cfg.syncSnFromInput(st.snStr);
    }
}

inline std::string buildFixtureDiagramText(const CalStationConfig& cfg,
                                           RunPhase phase,
                                           int activeCh) {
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

} // namespace psb::cal::app
