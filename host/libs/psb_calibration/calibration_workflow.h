// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "calibration_math.h"
#include "dmm_client.h"
#include "psb_board_session.h"

namespace psb::cal {

struct ChannelCalTriplet {
    AxisCoeffRegisters out{};
    AxisCoeffRegisters measV{};
    AxisCoeffRegisters measI{};
    bool valid = false;
};

struct HvbFitResult {
    bool ok = false;
    AxisCoeffRegisters coeffs{};
    double maxResidualV = 0.0;
    std::vector<double> residualsV;
    std::string error;
};

struct HvbCurrentOffsetResult {
    bool ok = false;
    int32_t iB = 0;
    std::vector<int32_t> impliedBPerPoint;
    double spreadRaw = 0.0;
    std::string error;
};

struct HvbPointRecord {
    double nominalV = 0.0;
    uint16_t dacCode = 0;
    bool settled = false;
    int nSamples = 0;
    double rawVMean = 0.0;
    double rawIMean = 0.0;
    double refVolts = 0.0; // DMM reading in Step 1, or true unloaded V in Step 2 / self-cal
    double residualV = 0.0;
};

struct HvbProgressEvent {
    int ch = 0;
    int stepIndex = 0;
    int totalSteps = 0;
    double nominalV = 0.0;
    uint16_t dacCode = 0;
    std::string phase;
};

struct HvbCalibrationConfig {
    std::vector<double> fractions = {0.10, 0.30, 0.50, 0.70, 0.90};
    std::vector<int> samplesPerPoint = {20, 15, 10, 8, 5};
    double maxVoltageRaw = 2000000.0; // 2000.0 V (1 mV/LSB)
    double dmmRangeV = 2000.0;
    double dmmNplc = 10.0;
    int settleTimeoutMs = 15000;
    int settlePollMs = 200;
    double settleToleranceFrac = 0.002;
    double settleToleranceFloor = 500.0;
    int settleStableCount = 3;
    int interSampleMs = 50;
    int rampDownStepMs = 500;
    double maxResidualV = 5.0;
    double loadSuspectFraction = 0.05;
    double dmmDisconnectMaxV = 5.0;
    bool requireUnloadedCurrentCheck = true;

    // Optional hooks for live UI progress and deterministic unit-test simulation.
    std::function<void(const HvbProgressEvent&)> onProgress{};
    std::function<void(int ch, int stepIdx, uint16_t dacCode)> onBeforeSample{};
};

struct HvbStep1Outcome {
    bool ok = false;
    bool aborted = false;
    bool committed = false;
    ChannelCalTriplet beforeCal{};
    HvbFitResult fit{};
    std::vector<HvbPointRecord> points;
    std::vector<uint16_t> visitedDacCodes;
    std::vector<uint16_t> rampDownDacCodes;
    std::string error;
};

struct HvbStep2Outcome {
    bool ok = false;
    bool aborted = false;
    bool committedOut = false;
    bool committedIB = false;
    ChannelCalTriplet beforeCal{};
    ChannelCalTriplet afterCal{};
    HvbFitResult outFit{};
    HvbCurrentOffsetResult iFit{};
    std::vector<HvbPointRecord> points;
    std::vector<uint16_t> visitedDacCodes;
    std::vector<uint16_t> rampDownDacCodes;
    std::string error;
};

struct HvbSelfCalOutcome {
    bool ok = false;
    bool aborted = false;
    bool committedMeasV = false;
    bool committedIB = false;
    ChannelCalTriplet beforeCal{};
    ChannelCalTriplet afterCal{};
    HvbFitResult vFit{};
    HvbCurrentOffsetResult iFit{};
    std::vector<HvbPointRecord> points;
    std::vector<uint16_t> visitedDacCodes;
    std::vector<uint16_t> rampDownDacCodes;
    std::string error;
};

struct LvbCalibrationConfig {
    std::vector<int> channels; // empty = all supported channels
    int samplesPerChannel = 6;
    int interSampleMs = 2000;
    double absLoadMeanThresholdMa = 150.0;
    double maxLoadRelNoise = 0.2;
    bool forceLoaded = false;

    std::function<void(int ch, int sampleIdx, int totalSamples)> onProgress{};
    std::function<void(int ch, int sampleIdx)> onBeforeSample{};
    std::function<void(int ch, int32_t committedB)> onAfterCommit{};
};

struct LvbZeroOffsetChannelResult {
    int ch = 0;
    bool skipped = false;
    std::string skipReason;
    int sampleCount = 0;
    double meanMa = 0.0;
    double stdevMa = 0.0;
    int32_t bOld = 0;
    int32_t bNew = 0;
    bool committed = false;
    bool postCalOutputEnabled = false;
};

struct LvbSelfCalOutcome {
    bool ok = false;
    bool aborted = false;
    std::vector<LvbZeroOffsetChannelResult> channels;
    std::string error;
};

struct SelfTestCheckItem {
    std::string name;
    bool pass = false;
    std::string detail;
};

struct FuncVerifyPointSummary {
    double targetV = 0.0;
    double measuredV = 0.0;
    double measuredCurrentA = 0.0;
    double expectedCurrentA = 0.0;
    double currentRelErr = 0.0;
    double voltErrV = 0.0;
    bool pass = false;
    std::string detail;
};

struct FuncChannelVerifyResult {
    int ch = 0;
    bool pass = false;
    double loadOhms = 0.0;
    std::vector<FuncVerifyPointSummary> points;
    std::string detail;
};

struct ClosedLoopSelfTestConfig {
    bool isHvb = true;
    bool instrumentalMode = true;
    std::vector<int> channels;
    std::map<int, ChannelCalTriplet> expectedCal;
    std::map<int, double> loadOhmsPerChannel;
    std::vector<double> verifyVoltagesV = {600.0, 1200.0, 1800.0};
    double maxVoltErrorV = 5.0;
    double maxCurrentRelError = 0.07;
    double maxUnloadedHvbCurrentA = 5e-8;
    double maxLvbZeroCurrentA = 0.050;
    double safeDischargeMaxV = 20.0;
    int rampWaitTimeoutMs = 30000;
    int rampPollMs = 200;
    int verifySettleMs = 2000;
    int rebootPollTimeoutMs = 10000;
    int rebootPollMs = 200;
    uint32_t maxPostRebootUptimeSec = 30;
    bool skipSoftReboot = false;

    // Optional hooks for unit tests and live UI progress.
    std::function<void(const std::string& stage, const std::string& detail)> onStage{};
    std::function<bool(psb::PsbBoardSession&)> onTriggerReboot{};
    std::function<void(int ch, double targetV)> onNormalStep{};
    std::function<void()> onBeforeSafeDischargeCheck{};
};

struct ClosedLoopSelfTestReport {
    bool overallPass = false;
    bool aborted = false;

    bool rebootOk = false;
    uint32_t preRebootUptimeSec = 0;
    uint32_t postRebootUptimeSec = 0;
    std::string rebootDetail;

    bool nvsReadbackOk = false;
    int nvsFieldsChecked = 0;
    int nvsFieldsMatched = 0;
    std::vector<std::string> nvsMismatches;

    bool functionalOk = false;
    std::vector<FuncChannelVerifyResult> channelResults;

    bool safeDischargeOk = false;
    std::string safeDischargeDetail;

    std::vector<SelfTestCheckItem> checkItems;
    std::string error;
};

// Coefficient math helpers (consistent with jw_hvb_cal.py & jw_lvb_calibrate.py)
bool readChannelCalTriplet(psb::PsbBoardSession& session,
                           int ch,
                           ChannelCalTriplet& out,
                           std::string* errorOut = nullptr);

double applyCalGain(double raw, uint32_t k, int16_t kExp);

uint16_t dacCodeForVoltageRaw(double targetVRaw,
                              uint32_t outK,
                              int16_t outKExp,
                              int32_t outB);

AxisCoeffRegisters encodeGainWithExpHint(double gain, int16_t kExpHint);

HvbFitResult fitHvbMeasV(const std::vector<double>& rawVMeans,
                         const std::vector<double>& dmmVoltsMeans,
                         int16_t vKExpHint,
                         double maxAllowedResidualV = 5.0,
                         int16_t voltageUnitExp = -3);

HvbFitResult fitHvbOutCal(const std::vector<double>& unloadedTrueVRaw,
                          const std::vector<int>& dacCodes,
                          int16_t outKExpHint,
                          double maxAllowedResidualV = 5.0,
                          int16_t voltageUnitExp = -3);

HvbCurrentOffsetResult evaluateHvbUnloadedIOffset(const std::vector<double>& rawIMeans,
                                                  uint32_t iK,
                                                  int16_t iKExp,
                                                  int32_t iBOld,
                                                  double loadSuspectFraction = 0.05,
                                                  int16_t currentUnitExp = -12);

bool looksLikeLvbRealLoad(double meanMa,
                          double stdevMa,
                          double absMeanThresholdMa = 150.0,
                          double maxRelNoise = 0.2);

LvbZeroOffsetChannelResult evaluateLvbZeroCurrentOffset(
    int ch,
    const std::vector<double>& measCurrentSamplesRaw,
    int32_t bOld,
    int16_t currentUnitExp = -3,
    double absLoadMeanThresholdMa = 150.0,
    double maxLoadRelNoise = 0.2,
    bool forceLoaded = false);

// Hardware workflow functions
HvbStep1Outcome runHvbStep1MeasV(psb::PsbBoardSession& session,
                                 IDmmClient& dmm,
                                 int ch,
                                 const HvbCalibrationConfig& cfg = {},
                                 const std::atomic<bool>* abortFlag = nullptr);

bool verifyDmmDisconnected(IDmmClient& dmm,
                           double maxVolts,
                           double& actualVoltsOut,
                           std::string* errorOut = nullptr);

HvbStep2Outcome runHvbStep2UnloadedOutAndIOffset(psb::PsbBoardSession& session,
                                                   int ch,
                                                   const HvbCalibrationConfig& cfg = {},
                                                   const AxisCoeffRegisters* measVCoeffsOverride = nullptr,
                                                   const std::atomic<bool>* abortFlag = nullptr);

HvbSelfCalOutcome runHvbSelfCalChannel(psb::PsbBoardSession& session,
                                       int ch,
                                       const HvbCalibrationConfig& cfg = {},
                                       const std::atomic<bool>* abortFlag = nullptr);

LvbSelfCalOutcome runLvbSelfCalWorkflow(psb::PsbBoardSession& session,
                                        const LvbCalibrationConfig& cfg = {},
                                        const std::atomic<bool>* abortFlag = nullptr);

ClosedLoopSelfTestReport runClosedLoopSelfTest(psb::PsbBoardSession& session,
                                               const ClosedLoopSelfTestConfig& cfg,
                                               const std::atomic<bool>* abortFlag = nullptr);

} // namespace psb::cal
