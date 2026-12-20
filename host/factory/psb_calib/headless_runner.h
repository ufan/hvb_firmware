// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "cal_station_config.h"
#include "calibration_workflow.h"
#include "dmm_client.h"
#include "psb/transport/modbus_transport.h"

#include <atomic>
#include <functional>
#include <iosfwd>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace psb::cal::app {

enum class HeadlessCalMode {
    Auto = 0,
    Instrumental = 1,
    Self = 2,
};

enum class HeadlessExpectBoard {
    Any = 0,
    Hvb = 1,
    Lvb = 2,
};

enum class HeadlessBarrierKind {
    Step1Wiring = 0,
    UnplugDmm = 1,
    SelfTestLoad = 2,
    SelfCalUnloaded = 3,
};

const char* headlessBarrierKindName(HeadlessBarrierKind kind) noexcept;

struct HeadlessCalOptions {
    // Station & traceability metadata
    CalStationConfig station;
    std::string stationConfigPath;
    bool saveStationConfig = false;
    std::string boardSn;

    // Mode & scope
    HeadlessCalMode mode = HeadlessCalMode::Auto;
    HeadlessExpectBoard expectBoard = HeadlessExpectBoard::Any;
    std::vector<int> channels; // empty = all channels (up to 2 on jw_hvb, all on jw_lvb)

    // Execution controls
    bool dryRun = false;
    bool verifyOnly = false;
    bool skipSelfTest = false;
    bool skipSoftReboot = false;
    bool yes = false;
    std::string barrierCmd;
    int step1CountdownSec = 0;

    // Load verification config
    bool verifyLoadsEnabled = true;
    std::map<int, double> verifyLoadsOhms;
    double uniformVerifyLoadOhms = 0.0;
    std::vector<double> verifyVoltagesV = {600.0, 1200.0, 1800.0};
    double verifyTolPct = 7.0;

    // Sweep configs
    double maxVoltageV = 2000.0;
    HvbCalibrationConfig hvbCfg{};
    LvbCalibrationConfig lvbCfg{};

    // Export controls
    std::string explicitPdfPath;
    bool noReport = false;
    bool noLedger = false;

    // Dependency-injection seams for deterministic in-process unit testing
    std::shared_ptr<psb::IModbusTransport> transportOverride{};
    std::shared_ptr<psb::cal::IDmmClient> dmmOverride{};
    std::function<bool(HeadlessBarrierKind, int ch, const std::string& prompt)> barrierCallback{};
    std::function<bool(psb::PsbBoardSession&)> onTriggerReboot{};
    std::function<void(int ch, double targetV)> onNormalStep{};
    bool hasStdinTtyOverride = false;
    bool stdinIsTtyOverride = false;
    std::istream* inStream = nullptr;
    std::ostream* outStream = nullptr;
    std::ostream* errStream = nullptr;
    std::atomic<bool>* externalAbortFlag = nullptr;
};

// Strict CLI parsing helpers (exposed for unit tests and main.cpp)
bool parseHeadlessMode(const std::string& text,
                       HeadlessCalMode& out,
                       std::string* errorOut = nullptr);

bool parseExpectBoard(const std::string& text,
                      HeadlessExpectBoard& out,
                      std::string* errorOut = nullptr);

bool parseCsvInts(const std::string& csv,
                  std::vector<int>& out,
                  std::string* errorOut = nullptr);

bool parseCsvDoubles(const std::string& csv,
                     std::vector<double>& out,
                     std::string* errorOut = nullptr);

bool parseVerifyLoadsSpec(const std::string& spec,
                          bool& enabledOut,
                          std::map<int, double>& perChOut,
                          double& uniformOhmsOut,
                          std::string* errorOut = nullptr);

// Non-interactive / scriptable production calibration runner.
// Exit codes:
//   0   = PASS (or --dry-run OK)
//   1   = hardware / DMM / fit / verification FAIL
//   2   = CLI / pre-flight safety validation error (zero outputs energized)
//   130 = aborted via SIGINT/SIGTERM or barrier cancel (after safe ramp-down & exit Cal Mode)
int runHeadlessCalibration(const HeadlessCalOptions& opts);

} // namespace psb::cal::app
