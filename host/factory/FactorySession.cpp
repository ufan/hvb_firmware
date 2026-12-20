// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "FactorySession.h"
#include "calibration_safety.h"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#include <conio.h>
#else
#include <termios.h>
#include <unistd.h>
#include <sys/select.h>
#endif

namespace psb::factory {

namespace {

class KeyWatcher {
public:
    KeyWatcher() {
#if !defined(_WIN32)
        m_isTty = ::isatty(STDIN_FILENO) != 0;
        if (m_isTty) {
            ::tcgetattr(STDIN_FILENO, &m_old);
            termios raw = m_old;
            raw.c_lflag &= ~(ICANON | ECHO);
            raw.c_cc[VMIN] = 0;
            raw.c_cc[VTIME] = 0;
            ::tcsetattr(STDIN_FILENO, TCSANOW, &raw);
            ::tcflush(STDIN_FILENO, TCIFLUSH);
        }
#endif
    }

    ~KeyWatcher() {
#if !defined(_WIN32)
        if (m_isTty) ::tcsetattr(STDIN_FILENO, TCSANOW, &m_old);
#endif
    }

    bool isTty() const {
#if defined(_WIN32)
        return true;
#else
        return m_isTty;
#endif
    }

    bool waitKey(int timeoutMs) {
#if defined(_WIN32)
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < deadline) {
            if (_kbhit()) {
                (void)_getch();
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
#else
        if (!m_isTty) {
            std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
            return false;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(STDIN_FILENO, &rfds);
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        int r = ::select(STDIN_FILENO + 1, &rfds, nullptr, nullptr, &tv);
        if (r > 0 && FD_ISSET(STDIN_FILENO, &rfds)) {
            char c = 0;
            const ssize_t nr = ::read(STDIN_FILENO, &c, 1);
            (void)nr;
            return true;
        }
        return false;
#endif
    }

private:
#if !defined(_WIN32)
    bool m_isTty = false;
    termios m_old{};
#endif
};

const std::vector<psb::cal::CalibrationPoint>& emptySweepPoints() {
    static const std::vector<psb::cal::CalibrationPoint> kEmpty;
    return kEmpty;
}

const std::optional<psb::cal::LinearFitResult>& emptyFitResult() {
    static const std::optional<psb::cal::LinearFitResult> kEmpty;
    return kEmpty;
}

bool validChannelIndex(int ch) {
    return ch >= 0 && ch < static_cast<int>(psb::reg::MAX_CHANNELS);
}

} // namespace

FactorySession::FactorySession()
    : m_bus(std::make_shared<PsbSerialBus>()),
      m_session(std::make_unique<PsbBoardSession>(m_bus, 1)) {}

FactorySession::~FactorySession() {
    disconnect();
}

bool FactorySession::connect(const std::string& port, int baud, int slaveId, int timeoutMs) {
    disconnect();
    m_sweepAbort.store(false);
    if (!m_bus->connect(port, baud, timeoutMs)) {
        m_session = std::make_unique<PsbBoardSession>(m_bus, slaveId);
        return false;
    }
    m_session = std::make_unique<PsbBoardSession>(m_bus, slaveId);
    if (!m_session->verifyProtocol()) {
        m_bus->disconnect();
        return false;
    }
    // Warm currentUnitExp() cache immediately so watch/measure commands
    // reflect the connected board's actual current exponent.
    m_session->readSystemInfo();
    return true;
}

void FactorySession::disconnect() {
    m_sweepAbort.store(true);
    if (m_session && m_session->isConnected()) {
        SystemInfo sys;
        if (m_session->readSystemInfoChecked(sys, 300) && sys.activeOpMode == OpMode::Calibration) {
            const int nCh = sys.supportedChannels > 0 ? sys.supportedChannels : 0;
            psb::cal::safeAllCalibrationChannels(
                *m_session, nCh, m_safeRampStepDac, m_safeRampIntervalMs);
            (void)m_session->exitCalibrationMode();
        }
    }
    if (m_session) {
        m_session->disconnect();
    }
    if (m_bus) {
        m_bus->disconnect();
    }
    m_activeChannel = -1;
    clearAllTrackedDacCodes();
    for (auto& cache : m_sweepCache) {
        cache = ChannelSweepCache{};
    }
}

bool FactorySession::isConnected() const {
    return m_session && m_session->isConnected();
}

void FactorySession::attachTestArrays(uint16_t* inputRegs, uint16_t* holdingRegs, int maxAddr) {
    m_session->attachTestArrays(inputRegs, holdingRegs, maxAddr);
    m_session->readSystemInfo();
}

void FactorySession::detachTestArrays() {
    m_session->detachTestArrays();
}

PsbBoardSession& FactorySession::session() {
    return *m_session;
}

const PsbBoardSession& FactorySession::session() const {
    return *m_session;
}

int FactorySession::activeChannel() const {
    return m_activeChannel;
}

void FactorySession::setActiveChannel(int ch) {
    m_activeChannel = ch;
}

uint16_t FactorySession::trackedDacCode(int ch) const {
    if (!validChannelIndex(ch)) {
        return 0;
    }
    return m_trackedDac[static_cast<size_t>(ch)];
}

void FactorySession::setTrackedDacCode(int ch, uint16_t code) {
    if (validChannelIndex(ch)) {
        m_trackedDac[static_cast<size_t>(ch)] = code;
    }
}

void FactorySession::clearAllTrackedDacCodes() {
    m_trackedDac.fill(0);
}

void FactorySession::setSweepPoints(int ch, std::vector<psb::cal::CalibrationPoint> points) {
    if (!validChannelIndex(ch)) {
        return;
    }
    auto& cache = m_sweepCache[static_cast<size_t>(ch)];
    cache.points = std::move(points);
    cache.measVFit.reset();
    cache.measIFit.reset();
}

const std::vector<psb::cal::CalibrationPoint>& FactorySession::sweepPoints(int ch) const {
    if (!validChannelIndex(ch)) {
        return emptySweepPoints();
    }
    return m_sweepCache[static_cast<size_t>(ch)].points;
}

void FactorySession::setMeasVFit(int ch, const psb::cal::LinearFitResult& fit) {
    if (validChannelIndex(ch)) {
        m_sweepCache[static_cast<size_t>(ch)].measVFit = fit;
    }
}

void FactorySession::setMeasIFit(int ch, const psb::cal::LinearFitResult& fit) {
    if (validChannelIndex(ch)) {
        m_sweepCache[static_cast<size_t>(ch)].measIFit = fit;
    }
}

const std::optional<psb::cal::LinearFitResult>& FactorySession::measVFit(int ch) const {
    if (!validChannelIndex(ch)) {
        return emptyFitResult();
    }
    return m_sweepCache[static_cast<size_t>(ch)].measVFit;
}

const std::optional<psb::cal::LinearFitResult>& FactorySession::measIFit(int ch) const {
    if (!validChannelIndex(ch)) {
        return emptyFitResult();
    }
    return m_sweepCache[static_cast<size_t>(ch)].measIFit;
}

void FactorySession::setSafeRampConfig(uint16_t stepDac, int intervalMs) {
    m_safeRampStepDac = stepDac;
    m_safeRampIntervalMs = std::max(0, intervalMs);
}

void FactorySession::setSweepTimingDefaults(int defaultSettleMs, int cooldownMs) {
    m_defaultSweepSettleMs = std::max(0, defaultSettleMs);
    m_sweepCooldownMs = std::max(0, cooldownMs);
}

std::string FactorySession::lastError() const {
    if (m_bus && !m_bus->isConnected()) {
        const auto busErr = m_bus->lastError();
        if (!busErr.empty()) {
            return busErr;
        }
    }
    return m_session ? m_session->lastError() : std::string{};
}

std::mutex& FactorySession::clientMutex() {
    return m_clientMutex;
}

void FactorySession::runWatch(WatchMode mode, int intervalMs, std::ostream& out) {
    KeyWatcher keys;
    if (!keys.isTty()) {
        out << "Error: watch requires an interactive terminal\n";
        return;
    }

    const int ch = m_activeChannel;
    const int16_t vExp = m_session->voltageUnitExp();
    const int16_t iExp = m_session->currentUnitExp();
    out << "(any key stops)\n";
    while (m_session && m_session->isConnected()) {
        std::ostringstream ss;
        if (mode == WatchMode::Adc || mode == WatchMode::All) {
            if (!m_session->sendCalibrationSampleCommand(ch)) {
                out << "\r\nWatch stopped: " << m_session->lastError() << "\n";
                return;
            }
            auto snap = m_session->readCalibrationSnapshot(ch);
            ss << "  ADC V=" << snap.rawAdcVoltage
               << " I=" << snap.rawAdcCurrent
               << " DAC=" << snap.rawDacCode
               << " out=" << (snap.outputEnabled ? "ON" : "OFF");
        }
        if (mode == WatchMode::Measure || mode == WatchMode::All) {
            auto ci = m_session->readChannelInfo(ch);
            const double vMeas = reg::voltageToV(ci.voltageRaw, vExp);
            const double iMeas = reg::currentToA(ci.currentRaw, iExp);
            ss << "  V=" << std::fixed << std::setprecision(vExp <= -3 ? 3 : 1)
               << vMeas << "V"
               << "  I=" << reg::formatAmpsAuto(iMeas);
        }
        if (mode == WatchMode::Status || mode == WatchMode::All) {
            auto si = m_session->readSystemInfo();
            ss << "  mode=" << opModeName(si.activeOpMode)
               << " uptime=" << si.uptimeSec << "s";
        }

        out << "\r" << ss.str() << std::flush;

        for (int slept = 0; slept < intervalMs; ) {
            const int step = std::min(100, intervalMs - slept);
            if (keys.waitKey(step)) {
                out << "\nWatch stopped\n";
                return;
            }
            slept += step;
        }
    }
    out << "\nWatch stopped: device disconnected\n";
}

} // namespace psb::factory
