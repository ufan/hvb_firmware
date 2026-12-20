// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "calibration_safety.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

#include "register_map.h"

namespace psb::cal {

namespace {

void assignError(std::string* errorOut, const psb::PsbBoardSession& session, const char* fallback) {
    if (!errorOut || !errorOut->empty()) {
        return;
    }
    const std::string err = session.lastError();
    *errorOut = err.empty() ? fallback : err;
}

bool interruptibleSleepMs(int ms, const std::atomic<bool>* abortFlag) {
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

} // namespace

bool safeRampDownDac(psb::PsbBoardSession& session,
                     int channelIndex,
                     uint16_t currentDacCode,
                     uint16_t stepDac,
                     int stepIntervalMs,
                     std::string* errorOut) {
    if (errorOut) {
        errorOut->clear();
    }
    if (channelIndex < 0) {
        if (errorOut) {
            *errorOut = "invalid channel index";
        }
        return false;
    }

    bool ok = true;

    if (stepDac == 0 || currentDacCode == 0) {
        if (!session.writeRawDacCode(channelIndex, 0)) {
            ok = false;
            assignError(errorOut, session, "failed to zero raw DAC code");
        }
    } else {
        uint16_t code = currentDacCode;
        while (code > 0) {
            code = (code > stepDac) ? static_cast<uint16_t>(code - stepDac) : 0;
            if (!session.writeRawDacCode(channelIndex, code)) {
                ok = false;
                assignError(errorOut, session, "failed to step down raw DAC code");
                if (code != 0) {
                    (void)session.writeRawDacCode(channelIndex, 0);
                }
                break;
            }
            if (code > 0 && stepIntervalMs > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(stepIntervalMs));
            }
        }
    }

    if (!session.writeCalibrationOutputEnable(channelIndex, false)) {
        ok = false;
        assignError(errorOut, session, "failed to disable calibration output");
    }

    return ok;
}

int safeAllCalibrationChannels(psb::PsbBoardSession& session,
                               int numChannels,
                               uint16_t stepDac,
                               int stepIntervalMs) {
    if (numChannels <= 0) {
        return 0;
    }

    int securedCount = 0;
    for (int ch = 0; ch < numChannels; ++ch) {
        psb::ChannelInfo info;
        if (!session.readChannelInfoChecked(ch, info)) {
            continue;
        }
        if ((info.chCapFlags & CH_CAP_RAW_OUTPUT_DRIVE) == 0) {
            continue;
        }
        psb::CalibrationSnapshot snap;
        if (!session.readCalibrationSnapshotChecked(ch, snap)) {
            (void)session.writeRawDacCode(ch, 0);
            (void)session.writeCalibrationOutputEnable(ch, false);
            continue;
        }
        if (safeRampDownDac(session, ch, snap.rawDacCode, stepDac, stepIntervalMs)) {
            ++securedCount;
        }
    }
    return securedCount;
}

bool unlockAndEnterCalibration(psb::PsbBoardSession& session,
                               std::string* errorOut) {
    if (errorOut) {
        errorOut->clear();
    }
    if (!session.unlockCalibrationStep(CAL_UNLOCK_STEP1)) {
        assignError(errorOut, session, "calibration unlock step 1 failed");
        return false;
    }
    if (!session.unlockCalibrationStep(CAL_UNLOCK_STEP2)) {
        assignError(errorOut, session, "calibration unlock step 2 failed");
        return false;
    }
    if (!session.enterCalibrationMode()) {
        assignError(errorOut, session, "failed to enter calibration mode");
        return false;
    }
    return true;
}

CalibrationSessionGuard::CalibrationSessionGuard(psb::PsbBoardSession& session,
                                                 int numChannels,
                                                 bool active,
                                                 uint16_t stepDac,
                                                 int stepIntervalMs)
    : m_session(session)
    , m_numChannels(numChannels)
    , m_active(active)
    , m_stepDac(stepDac)
    , m_stepIntervalMs(stepIntervalMs) {}

CalibrationSessionGuard::~CalibrationSessionGuard() {
    try {
        (void)exitNow();
    } catch (...) {
    }
}

bool CalibrationSessionGuard::isActive() const noexcept {
    return m_active;
}

void CalibrationSessionGuard::arm() noexcept {
    m_active = true;
}

void CalibrationSessionGuard::disarm() noexcept {
    m_active = false;
}

void CalibrationSessionGuard::release() noexcept {
    m_active = false;
}

bool CalibrationSessionGuard::exitNow() {
    if (!m_active) {
        return true;
    }
    m_active = false;
    (void)safeAllCalibrationChannels(m_session, m_numChannels, m_stepDac, m_stepIntervalMs);
    return m_session.exitCalibrationMode();
}

FuncVerifyResult runFunctionalVerification(
    psb::PsbBoardSession& session,
    const FuncVerifyConfig& cfg,
    const std::atomic<bool>* abortFlag) {
    FuncVerifyResult result;

    if (abortFlag && abortFlag->load()) {
        result.aborted = true;
        return result;
    }
    if (cfg.channels.empty() || cfg.targetVolts.empty() || cfg.tolerancePct < 0.0) {
        return result;
    }

    SystemInfo sysInfo;
    const int16_t voltageUnitExp = session.readSystemInfo(sysInfo)
        ? sysInfo.voltageUnitExp
        : session.voltageUnitExp();
    const int maxRetries = std::max(0, cfg.retriesOnFault);

    for (int ch : cfg.channels) {
        if (abortFlag && abortFlag->load()) {
            result.aborted = true;
            break;
        }
        if (ch < 0) {
            for (double target : cfg.targetVolts) {
                FuncPointResult pt;
                pt.ch = ch;
                pt.targetV = target;
                pt.tolerancePct = cfg.tolerancePct;
                pt.pass = false;
                pt.detail = "invalid channel index";
                result.points.push_back(std::move(pt));
            }
            continue;
        }

        for (double target : cfg.targetVolts) {
            if (abortFlag && abortFlag->load()) {
                result.aborted = true;
                break;
            }

            bool pointOk = false;
            double measured = 0.0;
            double errPct = 0.0;
            std::string detail;
            int attempt = 0;

            while (attempt <= maxRetries) {
                if (abortFlag && abortFlag->load()) {
                    result.aborted = true;
                    break;
                }

                const int32_t rawTarget = psb::reg::voltageFromV(target, voltageUnitExp);
                if (!session.writeConfiguredTargetVoltage(ch, rawTarget) ||
                    !session.sendOutputAction(ch, OutputAction::Enable)) {
                    detail = "attempt " + std::to_string(attempt + 1) + ": write/enable failed";
                    if (!session.lastError().empty()) {
                        detail += ": " + session.lastError();
                    }
                    (void)session.sendOutputAction(ch, OutputAction::DisableGraceful);
                    ++attempt;
                    continue;
                }

                const int rampTimeoutMs = std::max(2000, cfg.settleMs * 10);
                const auto rampDeadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(rampTimeoutMs);
                bool rampOk = true;
                ChannelInfo ci;
                while (true) {
                    if (abortFlag && abortFlag->load()) {
                        result.aborted = true;
                        rampOk = false;
                        break;
                    }
                    if (!session.readChannelInfoChecked(ch, ci)) {
                        rampOk = false;
                        break;
                    }
                    if ((ci.status & ChStatus::RAMPING_ACTIVE) == 0 ||
                        std::chrono::steady_clock::now() >= rampDeadline) {
                        break;
                    }
                    if (!interruptibleSleepMs(std::min(50, std::max(1, cfg.settleMs)), abortFlag)) {
                        result.aborted = true;
                        rampOk = false;
                        break;
                    }
                }

                const bool settled = rampOk && interruptibleSleepMs(cfg.settleMs, abortFlag);
                bool readOk = false;
                if (settled) {
                    readOk = session.readChannelInfoChecked(ch, ci);
                }

                (void)session.sendOutputAction(ch, OutputAction::DisableGraceful);

                if (!settled) {
                    result.aborted = true;
                    detail = "aborted";
                    break;
                }
                if (!readOk) {
                    detail = "attempt " + std::to_string(attempt + 1) + ": read failed";
                    if (!session.lastError().empty()) {
                        detail += ": " + session.lastError();
                    }
                    ++attempt;
                    continue;
                }
                if (ci.activeFault != 0) {
                    detail = "Fault on attempt " + std::to_string(attempt + 1);
                    ++attempt;
                    if (attempt <= maxRetries) {
                        const int retryDelayMs = (cfg.settleMs > 0) ? std::min(cfg.settleMs, 200) : 0;
                        if (!interruptibleSleepMs(retryDelayMs, abortFlag)) {
                            result.aborted = true;
                            detail = "aborted";
                            break;
                        }
                    }
                    continue;
                }

                measured = psb::reg::voltageToV(ci.voltageRaw, voltageUnitExp);
                errPct = (std::abs(target) > 0.001)
                    ? ((measured - target) / target * 100.0)
                    : ((std::abs(measured) <= 0.001) ? 0.0 : 100.0);

                if (std::abs(errPct) <= cfg.tolerancePct) {
                    pointOk = true;
                    detail = "attempt " + std::to_string(attempt + 1);
                    break;
                }

                char errBuf[32];
                std::snprintf(errBuf, sizeof(errBuf), "%.2f", errPct);
                detail = "attempt " + std::to_string(attempt + 1) + ": err " + errBuf + "%";
                ++attempt;
            }

            if (result.aborted) {
                break;
            }

            FuncPointResult pt;
            pt.ch = ch;
            pt.targetV = target;
            pt.measuredV = measured;
            pt.errorPct = errPct;
            pt.tolerancePct = cfg.tolerancePct;
            pt.pass = pointOk;
            pt.detail = std::move(detail);
            result.points.push_back(std::move(pt));
        }

        if (result.aborted) {
            break;
        }
    }

    result.pass = !result.aborted && !result.points.empty();
    for (const auto& pt : result.points) {
        if (!pt.pass) {
            result.pass = false;
            break;
        }
    }
    return result;
}

} // namespace psb::cal
