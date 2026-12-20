#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "calibration_safety.h"
#include "psb_board_session.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace psb::cal::detail {

constexpr int kMinCalKExp = -12;
constexpr int kMaxCalKExp = 4;
constexpr long long kMaxCalK = 999999999LL;
constexpr uint16_t kVariantJwLvb = 2;

inline void setErr(std::string* errorOut, const std::string& msg) {
    if (errorOut) {
        *errorOut = msg;
    }
}

inline bool interruptibleSleepMs(int ms, const std::atomic<bool>* abortFlag) {
    if (abortFlag && abortFlag->load()) {
        return false;
    }
    if (ms <= 0) {
        return true;
    }
    if (!abortFlag) {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        return true;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!abortFlag->load()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return true;
        }
        const auto sliceEnd = std::min(deadline, now + std::chrono::milliseconds(20));
        std::this_thread::sleep_until(sliceEnd);
    }
    return false;
}

inline bool ensureCalibrationModeActive(psb::PsbBoardSession& session, std::string* errorOut) {
    SystemInfo sysInfo;
    if (!session.readSystemInfoChecked(sysInfo)) {
        setErr(errorOut, session.lastError().empty()
                             ? "Failed to read system info before entering Calibration Mode"
                             : session.lastError());
        return false;
    }
    if (sysInfo.activeOpMode == OpMode::Calibration) {
        return true;
    }
    return unlockAndEnterCalibration(session, errorOut);
}

inline double vectorMean(const std::vector<double>& v) {
    if (v.empty()) {
        return 0.0;
    }
    return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
}

inline std::vector<int> samplesForPoints(const std::vector<double>& fractions,
                                         const std::vector<int>& configured) {
    std::vector<int> out;
    out.reserve(fractions.size());
    for (size_t i = 0; i < fractions.size(); ++i) {
        if (i < configured.size()) {
            out.push_back(std::max(1, configured[i]));
        } else if (!configured.empty()) {
            out.push_back(std::max(1, configured.back()));
        } else {
            out.push_back(5);
        }
    }
    return out;
}

inline std::string formatDoubleFixed(double v, int decimals) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

} // namespace psb::cal::detail
