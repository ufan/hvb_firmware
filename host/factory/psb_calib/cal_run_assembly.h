// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "batch_ledger.h"
#include "cal_report_exporter.h"
#include "cal_station_config.h"
#include "calibration_workflow.h"
#include "types.h"

#include <map>
#include <string>
#include <vector>

namespace psb::cal::app {

std::string formatDoubleFixed(double v, int prec);

std::string formatTimestampNow(std::string& displayOut,
                               std::string& compactOut,
                               std::string& dateOnlyOut,
                               std::string& isoOut);

std::string formatAmbientSummary(const psb::SystemInfo& sys);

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
    const std::vector<std::string>& extraFailures,
    const std::vector<int>* selectedChannels = nullptr,
    bool selfTestSkipped = false,
    bool verifyLoadsEnabled = true,
    bool abortedRun = false);

BatchLedgerRow makeLedgerRowFromCert(const CalCertificateRecord& rec,
                                     const CalExportOutcome& exp,
                                     const psb::SystemInfo& sys);

} // namespace psb::cal::app
