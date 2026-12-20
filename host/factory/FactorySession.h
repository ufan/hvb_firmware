// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "calibration_math.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"
#include "register_map.h"
#include "types.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace psb::factory {

enum class WatchMode { Off, Adc, Measure, Status, All };

struct ChannelSweepCache {
    std::vector<psb::cal::CalibrationPoint> points;
    std::optional<psb::cal::LinearFitResult> measVFit;
    std::optional<psb::cal::LinearFitResult> measIFit;
};

class FactorySession {
public:
    FactorySession();
    ~FactorySession();

    bool connect(const std::string& port, int baud = 115200, int slaveId = 1, int timeoutMs = 500);
    void disconnect();
    bool isConnected() const;

    void attachTestArrays(uint16_t* inputRegs, uint16_t* holdingRegs, int maxAddr);
    void detachTestArrays();

    PsbBoardSession& session();
    const PsbBoardSession& session() const;
    PsbBoardSession& client() { return session(); }

    int activeChannel() const;
    void setActiveChannel(int ch);

    uint16_t trackedDacCode(int ch) const;
    void setTrackedDacCode(int ch, uint16_t code);
    void clearAllTrackedDacCodes();

    void setSweepPoints(int ch, std::vector<psb::cal::CalibrationPoint> points);
    const std::vector<psb::cal::CalibrationPoint>& sweepPoints(int ch) const;
    void setMeasVFit(int ch, const psb::cal::LinearFitResult& fit);
    void setMeasIFit(int ch, const psb::cal::LinearFitResult& fit);
    const std::optional<psb::cal::LinearFitResult>& measVFit(int ch) const;
    const std::optional<psb::cal::LinearFitResult>& measIFit(int ch) const;

    void setSafeRampConfig(uint16_t stepDac, int intervalMs);
    uint16_t safeRampStepDac() const { return m_safeRampStepDac; }
    int safeRampIntervalMs() const { return m_safeRampIntervalMs; }

    void setSweepTimingDefaults(int defaultSettleMs, int cooldownMs);
    int defaultSweepSettleMs() const { return m_defaultSweepSettleMs; }
    int sweepCooldownMs() const { return m_sweepCooldownMs; }

    std::atomic<bool>& sweepAbortFlag() { return m_sweepAbort; }
    void requestSweepAbort() noexcept { m_sweepAbort.store(true); }
    void clearSweepAbort() noexcept { m_sweepAbort.store(false); }

    // Blocking: prints periodic updates until any key is pressed or the
    // connection drops, then returns. Exclusively owns terminal input for
    // its duration — safe because the cli library deactivates its own
    // keyboard reader around command execution.
    void runWatch(WatchMode mode, int intervalMs, std::ostream& out);

    std::string lastError() const;
    std::mutex& clientMutex();

private:
    std::shared_ptr<PsbSerialBus> m_bus;
    std::unique_ptr<PsbBoardSession> m_session;
    std::atomic<int> m_activeChannel{-1};
    std::array<uint16_t, psb::reg::MAX_CHANNELS> m_trackedDac{};
    std::array<ChannelSweepCache, psb::reg::MAX_CHANNELS> m_sweepCache{};
    uint16_t m_safeRampStepDac = 512;
    int m_safeRampIntervalMs = 20;
    int m_defaultSweepSettleMs = 300;
    int m_sweepCooldownMs = 50;
    std::atomic<bool> m_sweepAbort{false};
    std::mutex m_clientMutex;
};

} // namespace psb::factory
