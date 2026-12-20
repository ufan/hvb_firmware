#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "wizard_state.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace psb::cal::app {

struct WizardCalibrationJobArgs {
    CalStationConfig snapCfg;
    std::string snapSn;
    bool snapInst = true;
    std::string toolVersion = "dev";
    std::vector<int> channelsToRun;
    psb::SystemInfo snapSys{};
    std::map<int, ChannelCalTriplet> snapBeforeCal;
    std::map<int, ChannelCalTriplet> snapAfterCal;
    std::map<int, std::vector<HvbPointRecord>> snapPointsPerCh;
    std::map<int, double> snapMaxResPerCh;
};

// Executes hardware probe (DUT + USB DMM discovery + active DMM *IDN?) on worker thread.
void runWizardProbeJob(WizardState& st,
                       const CalStationConfig& snapCfg,
                       const std::function<void()>& postUiRefresh);

// Executes full interactive calibration + closed-loop self-test + report/ledger export on worker thread.
void runWizardCalibrationJob(WizardState& st,
                             WizardCalibrationJobArgs args,
                             const std::function<void()>& postUiRefresh);

} // namespace psb::cal::app
