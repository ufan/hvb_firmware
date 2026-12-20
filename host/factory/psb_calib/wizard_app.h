// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>

#include "cal_station_config.h"

namespace psb::cal::app {

struct WizardLaunchOptions {
    std::string stationConfigPath;
    CalStationConfig config;
    std::string initialBoardSn;
    std::string toolVersion = "dev";
};

// Non-interactive read-only probe (`psb-calib --probe`). Returns 0 if DUT (and DMM,
// unless manual/none) respond cleanly, non-zero otherwise.
int runNonInteractiveProbe(const CalStationConfig& cfg, bool probeDmm);

// Full-screen interactive FTXUI 3-screen factory calibration wizard.
int runCalWizard(const WizardLaunchOptions& launch);

} // namespace psb::cal::app
