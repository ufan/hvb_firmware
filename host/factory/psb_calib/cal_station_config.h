// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>

namespace psb::cal::app {

struct CalStationConfig {
    // Hardware connections
#if defined(_WIN32)
    std::string port = "COM3";
#else
    std::string port = "/dev/ttyACM0";
#endif
    int baud = 115200;
    int slaveId = 1;
    std::string dmmUri = "scpi://192.168.101.9:5025";

    // Traceability & fixture identity
    std::string operatorId;
    std::string reviewerId;
    std::string fixtureId = "FIX-HVB-01";

    // Dedicated calibration fixture silkscreen labels (ref/jw_hvb/cal_fixture_design.md)
    std::string jackHi0 = "J_HI0";
    std::string jackGnd0 = "J_GND0";
    std::string swLoad0 = "SW_LOAD0";
    double loadOhmsCh0 = 1.0e9;

    std::string jackHi1 = "J_HI1";
    std::string jackGnd1 = "J_GND1";
    std::string swLoad1 = "SW_LOAD1";
    double loadOhmsCh1 = 2.0e9;

    // Report output & optional font overrides
    std::string reportDir;
    std::string fontRegularPath;
    std::string fontBoldPath;
    long fontRegularIndex = 0;
    long fontBoldIndex = 0;

    // Batch serial-number auto-increment state
    std::string snPrefix = "JW-HVB-";
    int snCounter = 1;
    int snDigits = 4;

    std::string formatCurrentSn() const;
    std::string advanceAndFormatNextSn();
    void syncSnFromInput(const std::string& enteredSn);
};

std::string defaultCalStationConfigPath();
std::string defaultCalReportDir();

CalStationConfig makeDefaultCalStationConfig();

bool loadCalStationConfig(const std::string& path,
                          CalStationConfig& out,
                          std::string* errorOut = nullptr);

bool saveCalStationConfig(const std::string& path,
                          const CalStationConfig& cfg,
                          std::string* errorOut = nullptr);

} // namespace psb::cal::app
