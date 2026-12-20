// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "calibration_math.h"
#include "calibration_safety.h"
#include "calibration_workflow.h"
#include "psb_serial_bus.h"
#include "register_map.h"
#include "virtual_board.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {

constexpr int kMaxRegs = EXT_BLOCK_BASE + EXT_BLOCK_SIZE;

void initTestArrays(uint16_t* input, uint16_t* holding, int numChannels = 2) {
    std::memset(input, 0, kMaxRegs * sizeof(uint16_t));
    std::memset(holding, 0, kMaxRegs * sizeof(uint16_t));

    input[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input[SYS_VARIANT_ID] = 1;
    input[SYS_CAPABILITY_FLAGS] = SYS_CAP_AUTOMATIC_MODE | SYS_CAP_ENV_SENSOR | SYS_CAP_CALIBRATION_MODE;
    input[SYS_SUPPORTED_CHANNELS] = static_cast<uint16_t>(numChannels);
    input[SYS_ACTIVE_CHANNEL_MASK] = static_cast<uint16_t>((1u << numChannels) - 1u);
    input[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-12));
    input[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));

    for (int ch = 0; ch < numChannels; ++ch) {
        const uint16_t base = psb::reg::chAddr(ch, 0);
        input[base + CH_CAPABILITY_FLAGS] = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                                            CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_OUTPUT_CAL_K_HI], holding[base + CH_OUTPUT_CAL_K_LO]);
        holding[base + CH_OUTPUT_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_MEASURED_V_CAL_K_HI], holding[base + CH_MEASURED_V_CAL_K_LO]);
        holding[base + CH_MEASURED_V_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_MEASURED_I_CAL_K_HI], holding[base + CH_MEASURED_I_CAL_K_LO]);
        holding[base + CH_MEASURED_I_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
    }
}

#if !defined(_WIN32)

uint16_t modbusCrc16(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x0001u) {
                crc = static_cast<uint16_t>((crc >> 1) ^ 0xA001u);
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

void writeAllFd(int fd, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::write(fd, buf + sent, len - sent);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else {
            break;
        }
    }
}

// Bridges a Linux PTY master FD to a psb::test::VirtualBoard instance so real
// Modbus RTU transactions from PsbSerialBus/PsbBoardSession exercise
// VirtualBoard registers and record exact write sequences deterministically.
class PtyVirtualBoardServer {
public:
    struct WriteEvent {
        uint16_t addr = 0;
        uint16_t value = 0;
    };

    explicit PtyVirtualBoardServer(psb::test::VirtualBoard& board)
        : m_board(board) {}

    ~PtyVirtualBoardServer() { stop(); }

    bool start() {
        m_masterFd = ::posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (m_masterFd < 0) return false;
        if (::grantpt(m_masterFd) != 0 || ::unlockpt(m_masterFd) != 0) {
            ::close(m_masterFd);
            m_masterFd = -1;
            return false;
        }
        const char* slaveName = ::ptsname(m_masterFd);
        if (!slaveName) {
            ::close(m_masterFd);
            m_masterFd = -1;
            return false;
        }
        m_slavePort = slaveName;

        struct termios tio {};
        if (::tcgetattr(m_masterFd, &tio) == 0) {
            ::cfmakeraw(&tio);
            ::tcsetattr(m_masterFd, TCSANOW, &tio);
        }

        m_running = true;
        m_thread = std::thread([this]() { runLoop(); });
        return true;
    }

    void stop() {
        m_running = false;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_masterFd >= 0) {
            ::close(m_masterFd);
            m_masterFd = -1;
        }
    }

    const std::string& slavePort() const { return m_slavePort; }

    std::vector<WriteEvent> writes() const {
        std::lock_guard<std::mutex> lk(m_mu);
        return m_writes;
    }

    std::vector<uint16_t> dacWritesForChannel(int ch) const {
        const uint16_t targetAddr = psb::reg::chAddr(ch, CH_CAL_DAC_CODE);
        std::lock_guard<std::mutex> lk(m_mu);
        std::vector<uint16_t> out;
        for (const auto& w : m_writes) {
            if (w.addr == targetAddr) {
                out.push_back(w.value);
            }
        }
        return out;
    }

    uint16_t readExtHolding(uint16_t offset) const {
        std::lock_guard<std::mutex> lk(m_mu);
        return (offset < EXT_BLOCK_SIZE) ? m_extHolding[offset] : 0;
    }

private:
    psb::test::VirtualBoard& m_board;
    int m_masterFd = -1;
    std::string m_slavePort;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
    mutable std::mutex m_mu;
    std::vector<WriteEvent> m_writes;
    uint16_t m_extHolding[EXT_BLOCK_SIZE] = {};
    int32_t m_adcV[2] = {};
    int32_t m_adcI[2] = {};

    uint16_t readInput(uint16_t addr) {
        for (int ch = 0; ch < 2; ++ch) {
            const uint16_t base = psb::reg::chAddr(ch, 0);
            if (addr == base + CH_RAW_ADC_VOLTAGE_HI) {
                return static_cast<uint16_t>(static_cast<uint32_t>(m_adcV[ch]) >> 16);
            }
            if (addr == base + CH_RAW_ADC_VOLTAGE_LO) {
                return static_cast<uint16_t>(static_cast<uint32_t>(m_adcV[ch]) & 0xFFFFu);
            }
            if (addr == base + CH_RAW_ADC_CURRENT_HI) {
                return static_cast<uint16_t>(static_cast<uint32_t>(m_adcI[ch]) >> 16);
            }
            if (addr == base + CH_RAW_ADC_CURRENT_LO) {
                return static_cast<uint16_t>(static_cast<uint32_t>(m_adcI[ch]) & 0xFFFFu);
            }
        }
        return m_board.readInputReg(addr);
    }

    uint16_t readHolding(uint16_t addr) {
        if (addr >= EXT_BLOCK_BASE && addr < EXT_BLOCK_BASE + EXT_BLOCK_SIZE) {
            return m_extHolding[addr - EXT_BLOCK_BASE];
        }
        return m_board.readHoldingReg(addr);
    }

    bool writeHolding(uint16_t addr, uint16_t val) {
        {
            std::lock_guard<std::mutex> lk(m_mu);
            m_writes.push_back(WriteEvent{addr, val});
            if (addr >= EXT_BLOCK_BASE && addr < EXT_BLOCK_BASE + EXT_BLOCK_SIZE) {
                m_extHolding[addr - EXT_BLOCK_BASE] = val;
                return true;
            }
        }

        if (!m_board.simulateWriteHolding(addr, val)) {
            return false;
        }

        // Update simulated raw ADC readings when a calibration sample is triggered.
        for (int ch = 0; ch < 2; ++ch) {
            const uint16_t base = psb::reg::chAddr(ch, 0);
            if (addr == base + CH_CAL_SAMPLE_CMD && val == CAL_COMMAND_EXECUTE) {
                const uint16_t dac = m_board.readHoldingReg(base + CH_CAL_DAC_CODE);
                m_adcV[ch] = static_cast<int32_t>(dac) * 1500 + 250;
                m_adcI[ch] = static_cast<int32_t>(dac) * 20 - 40;
            }
        }
        return true;
    }

    void handleFrame(const uint8_t* frame, size_t frameLen) {
        const uint8_t slave = frame[0];
        const uint8_t fc = frame[1];
        const uint16_t addr = static_cast<uint16_t>((frame[2] << 8) | frame[3]);
        const uint16_t arg = static_cast<uint16_t>((frame[4] << 8) | frame[5]);

        std::vector<uint8_t> resp;
        if (fc == 0x03 || fc == 0x04) {
            const uint16_t count = arg;
            resp.reserve(5 + count * 2);
            resp.push_back(slave);
            resp.push_back(fc);
            resp.push_back(static_cast<uint8_t>(count * 2));
            for (uint16_t i = 0; i < count; ++i) {
                const uint16_t v = (fc == 0x03) ? readHolding(addr + i) : readInput(addr + i);
                resp.push_back(static_cast<uint8_t>(v >> 8));
                resp.push_back(static_cast<uint8_t>(v & 0xFFu));
            }
        } else if (fc == 0x06) {
            if (writeHolding(addr, arg)) {
                resp.assign(frame, frame + 6);
            } else {
                resp = {slave, static_cast<uint8_t>(fc | 0x80u), 0x02};
            }
        } else if (fc == 0x10 && frameLen >= 9) {
            const uint16_t count = arg;
            const uint8_t byteCount = frame[6];
            bool ok = (count > 0 && count <= 123 && byteCount == count * 2 &&
                       frameLen == static_cast<size_t>(9 + byteCount));
            for (uint16_t i = 0; ok && i < count; ++i) {
                const size_t off = 7 + static_cast<size_t>(i) * 2;
                const uint16_t word = static_cast<uint16_t>((frame[off] << 8) | frame[off + 1]);
                if (!writeHolding(static_cast<uint16_t>(addr + i), word)) {
                    ok = false;
                }
            }
            if (ok) {
                resp.assign(frame, frame + 6);
            } else {
                resp = {slave, static_cast<uint8_t>(fc | 0x80u), 0x02};
            }
        } else {
            resp = {slave, static_cast<uint8_t>(fc | 0x80u), 0x01};
        }

        const uint16_t crc = modbusCrc16(resp.data(), resp.size());
        resp.push_back(static_cast<uint8_t>(crc & 0xFFu));
        resp.push_back(static_cast<uint8_t>(crc >> 8));
        writeAllFd(m_masterFd, resp.data(), resp.size());
    }

    void runLoop() {
        std::vector<uint8_t> rxBuf;
        uint8_t chunk[512];
        while (m_running) {
            struct pollfd pfd{m_masterFd, POLLIN, 0};
            const int rc = ::poll(&pfd, 1, 5);
            if (rc > 0 && (pfd.revents & POLLIN)) {
                const ssize_t n = ::read(m_masterFd, chunk, sizeof(chunk));
                if (n > 0) {
                    rxBuf.insert(rxBuf.end(), chunk, chunk + n);
                }
            }
            while (!rxBuf.empty()) {
                size_t frameLen = 8;
                if (rxBuf.size() < 2) {
                    break;
                }
                if (rxBuf[1] == 0x10) {
                    if (rxBuf.size() < 7) {
                        break;
                    }
                    const uint16_t count = static_cast<uint16_t>((rxBuf[4] << 8) | rxBuf[5]);
                    const uint8_t byteCount = rxBuf[6];
                    if (count == 0 || count > 123 || byteCount != count * 2) {
                        rxBuf.erase(rxBuf.begin());
                        continue;
                    }
                    frameLen = 9u + byteCount;
                }
                if (rxBuf.size() < frameLen) {
                    break;
                }
                const uint16_t gotCrc =
                    static_cast<uint16_t>(rxBuf[frameLen - 2] | (rxBuf[frameLen - 1] << 8));
                const uint16_t expCrc = modbusCrc16(rxBuf.data(), frameLen - 2);
                if (gotCrc != expCrc) {
                    rxBuf.erase(rxBuf.begin());
                    continue;
                }
                handleFrame(rxBuf.data(), frameLen);
                rxBuf.erase(rxBuf.begin(), rxBuf.begin() + static_cast<std::ptrdiff_t>(frameLen));
            }
        }
    }
};

#endif // !defined(_WIN32)

} // namespace

// ============================================================================
//  Linear fit math tests
// ============================================================================

TEST_CASE("computeLinearFit — exact linear fit", "[psb_calibration][math]") {
    const std::vector<double> x = {0.0, 100.0, 200.0, 300.0, 400.0};
    const std::vector<double> y = {-12.5, 237.5, 487.5, 737.5, 987.5};

    const auto fit = psb::cal::computeLinearFit(x, y);
    REQUIRE(fit.valid);
    CHECK(fit.pointCount == 5);
    CHECK(fit.slope == Catch::Approx(2.5).margin(1e-12));
    CHECK(fit.intercept == Catch::Approx(-12.5).margin(1e-12));
    CHECK(fit.r2 == Catch::Approx(1.0).margin(1e-12));
    CHECK(fit.maxAbsResidual == Catch::Approx(0.0).margin(1e-11));
    CHECK(fit.rmsResidual == Catch::Approx(0.0).margin(1e-11));
}

TEST_CASE("computeLinearFit — noisy linear fit residuals", "[psb_calibration][math]") {
    // True line y = 2*x + 1, symmetric residuals {-1, +1, +1, -1} at x = {0, 1, 2, 3}
    // Wait: at x = {0, 1, 2, 3}, y = {0, 4, 6, 6} -> OLS line:
    // meanX = 1.5, meanY = 4.0, dx = {-1.5, -0.5, 0.5, 1.5}, dy = {-4, 0, 2, 2}
    // sxx = 5.0, sxy = 6 + 0 + 1 + 3 = 10.0 => slope = 2.0, intercept = 1.0!
    // Residuals: y - (2x + 1) = {-1, +1, +1, -1} -> maxAbs = 1.0, rms = 1.0,
    // ssTot = 16 + 0 + 4 + 4 = 24, ssRes = 4 -> r2 = 1 - 4/24 = 5/6.
    const std::vector<double> x = {0.0, 1.0, 2.0, 3.0};
    const std::vector<double> y = {0.0, 4.0, 6.0, 6.0};

    const auto fit = psb::cal::computeLinearFit(x, y);
    REQUIRE(fit.valid);
    CHECK(fit.pointCount == 4);
    CHECK(fit.slope == Catch::Approx(2.0).margin(1e-12));
    CHECK(fit.intercept == Catch::Approx(1.0).margin(1e-12));
    CHECK(fit.maxAbsResidual == Catch::Approx(1.0).margin(1e-12));
    CHECK(fit.rmsResidual == Catch::Approx(1.0).margin(1e-12));
    CHECK(fit.r2 == Catch::Approx(5.0 / 6.0).margin(1e-12));

    CHECK(psb::cal::verifyFitResiduals(fit, 1.0, 0.80));
    CHECK_FALSE(psb::cal::verifyFitResiduals(fit, 0.99, 0.80));
    CHECK_FALSE(psb::cal::verifyFitResiduals(fit, 1.0, 0.99));
}

TEST_CASE("computeLinearFit — rejects degenerate and non-finite inputs", "[psb_calibration][math]") {
    SECTION("empty and single-point inputs") {
        CHECK_FALSE(psb::cal::computeLinearFit({}, {}).valid);
        CHECK_FALSE(psb::cal::computeLinearFit({1.0}, {2.0}).valid);
    }

    SECTION("mismatched sizes") {
        CHECK_FALSE(psb::cal::computeLinearFit({1.0, 2.0}, {1.0}).valid);
    }

    SECTION("NaN and Inf inputs") {
        const double qnan = std::numeric_limits<double>::quiet_NaN();
        const double inf = std::numeric_limits<double>::infinity();
        CHECK_FALSE(psb::cal::computeLinearFit({1.0, qnan, 3.0}, {1.0, 2.0, 3.0}).valid);
        CHECK_FALSE(psb::cal::computeLinearFit({1.0, 2.0, 3.0}, {1.0, inf, 3.0}).valid);
    }

    SECTION("constant X and near-zero X variance") {
        CHECK_FALSE(psb::cal::computeLinearFit({42.0, 42.0, 42.0}, {1.0, 2.0, 3.0}).valid);
        CHECK_FALSE(psb::cal::computeLinearFit({1.0, 1.0 + 1e-9}, {1.0, 2.0}).valid);
    }

    SECTION("constant Y with distinct X is valid with r2 = 1.0") {
        const auto fit = psb::cal::computeLinearFit({1.0, 2.0, 3.0}, {5.0, 5.0, 5.0});
        REQUIRE(fit.valid);
        CHECK(fit.slope == Catch::Approx(0.0).margin(1e-12));
        CHECK(fit.intercept == Catch::Approx(5.0).margin(1e-12));
        CHECK(fit.r2 == Catch::Approx(1.0).margin(1e-12));
        CHECK(fit.maxAbsResidual == Catch::Approx(0.0).margin(1e-12));
    }
}

// ============================================================================
//  Coefficient encoding & residual gate tests
// ============================================================================

TEST_CASE("encodeAxisFixedDivisor — valid encoding, clamping, and out-of-range rejection",
          "[psb_calibration][encode]") {
    psb::cal::LinearFitResult fit;
    fit.valid = true;
    fit.slope = 3.3108;
    fit.intercept = -174.4;

    const auto out = psb::cal::encodeAxisFixedDivisor(fit, psb::reg::scale::OUTPUT_CAL_DIVISOR);
    REQUIRE(out.valid);
    CHECK(out.k == 33108);
    CHECK(out.kExp == -4);
    CHECK(out.b == -174);

    fit.slope = 0.002397;
    fit.intercept = 26.6;
    const auto meas = psb::cal::encodeAxisFixedDivisor(fit, psb::reg::scale::MEAS_CAL_DIVISOR);
    REQUIRE(meas.valid);
    CHECK(meas.k == 2397);
    CHECK(meas.kExp == -6);
    CHECK(meas.b == 27);

    // Negative k rejected
    fit.slope = -0.5;
    fit.intercept = 0.0;
    const auto negK = psb::cal::encodeAxisFixedDivisor(fit, 10000.0);
    CHECK_FALSE(negK.valid);

    // Overflow k (> 999999999) rejected and safely clamped
    fit.slope = 1.5e5;
    fit.intercept = 10.0;
    const auto overK = psb::cal::encodeAxisFixedDivisor(fit, 10000.0);
    CHECK_FALSE(overK.valid);
    CHECK(overK.k == 999999999U);
    CHECK(overK.b == 10);

    // Overflow b (> INT32_MAX or < INT32_MIN) rejected and safely clamped
    fit.slope = 1.0;
    fit.intercept = 3e9;
    const auto overBHigh = psb::cal::encodeAxisFixedDivisor(fit, 10000.0);
    CHECK_FALSE(overBHigh.valid);
    CHECK(overBHigh.b == 2147483647);

    fit.intercept = -3e9;
    const auto overBLow = psb::cal::encodeAxisFixedDivisor(fit, 10000.0);
    CHECK_FALSE(overBLow.valid);
    CHECK(overBLow.b == std::numeric_limits<int32_t>::min());

    // Invalid fit or divisor
    fit.intercept = 0.0;
    CHECK_FALSE(psb::cal::encodeAxisFixedDivisor(fit, 0.0).valid);
    CHECK_FALSE(psb::cal::encodeAxisFixedDivisor(fit, -100.0).valid);
    fit.valid = false;
    CHECK_FALSE(psb::cal::encodeAxisFixedDivisor(fit, 10000.0).valid);
}

TEST_CASE("encodeAxisWithAutoExp — selects optimal 9-digit exponent in [-12, 4] without overflow",
          "[psb_calibration][encode]") {
    psb::cal::LinearFitResult fit;
    fit.valid = true;
    fit.intercept = -5.0;

    // 0.002397 -> 239700000 * 10^-11 (normalized 9 digits [1e8..9.99999999e8])
    fit.slope = 0.002397;
    auto c1 = psb::cal::encodeAxisWithAutoExp(fit);
    REQUIRE(c1.valid);
    CHECK(c1.k == 239700000U);
    CHECK(c1.kExp == -11);
    CHECK(c1.b == -5);

    // Small gain at min exp (-12): 0.000999999999 -> 999999999 * 10^-12
    fit.slope = 0.000999999999;
    auto cBoundary1 = psb::cal::encodeAxisWithAutoExp(fit);
    REQUIRE(cBoundary1.valid);
    CHECK(cBoundary1.k == 999999999U);
    CHECK(cBoundary1.kExp == -12);

    // Just above boundary 1.0 -> 100000000 * 10^-11? No, fit.slope = 1.0: 1.0*1e9 is out of range at -12, fits at -9 -> 1000000000 > 999999999 -> -8 -> 100000000
    fit.slope = 1.000000001;
    auto cBoundary2 = psb::cal::encodeAxisWithAutoExp(fit);
    REQUIRE(cBoundary2.valid);
    CHECK(cBoundary2.k == 100000000U);
    CHECK(cBoundary2.kExp == -8);

    // Super-unity gain 23.97 -> 239700000 * 10^-7
    fit.slope = 23.97;
    auto cSuper = psb::cal::encodeAxisWithAutoExp(fit);
    REQUIRE(cSuper.valid);
    CHECK(cSuper.k == 239700000U);
    CHECK(cSuper.kExp == -7);

    // Large gain at max exp (+4): 5e12 -> 500000000 * 10^4
    fit.slope = 5e12;
    auto cHigh = psb::cal::encodeAxisWithAutoExp(fit);
    REQUIRE(cHigh.valid);
    CHECK(cHigh.k == 500000000U);
    CHECK(cHigh.kExp == 4);

    // Too large even at exp = +4 (> 999999999 * 10^4)
    fit.slope = 1e14;
    CHECK_FALSE(psb::cal::encodeAxisWithAutoExp(fit).valid);

    // Too small even at exp = -12 (< 1 * 10^-12)
    fit.slope = 1e-13;
    CHECK_FALSE(psb::cal::encodeAxisWithAutoExp(fit).valid);

    // Non-positive slope
    fit.slope = 0.0;
    CHECK_FALSE(psb::cal::encodeAxisWithAutoExp(fit).valid);
    fit.slope = -1.0;
    CHECK_FALSE(psb::cal::encodeAxisWithAutoExp(fit).valid);

    // Out-of-range b (> INT32_MAX)
    fit.slope = 1.0;
    fit.intercept = 3e9;
    CHECK_FALSE(psb::cal::encodeAxisWithAutoExp(fit).valid);
}

TEST_CASE("verifyFitResiduals — checks validity, residual bound, and R^2 threshold",
          "[psb_calibration][math]") {
    psb::cal::LinearFitResult fit;
    fit.valid = true;
    fit.maxAbsResidual = 0.25;
    fit.r2 = 0.995;

    CHECK(psb::cal::verifyFitResiduals(fit, 0.25, 0.99));
    CHECK(psb::cal::verifyFitResiduals(fit, 0.50, 0.995));
    CHECK_FALSE(psb::cal::verifyFitResiduals(fit, 0.24, 0.99));
    CHECK_FALSE(psb::cal::verifyFitResiduals(fit, 0.50, 0.999));
    CHECK_FALSE(psb::cal::verifyFitResiduals(fit, -0.1, 0.99));

    fit.valid = false;
    CHECK_FALSE(psb::cal::verifyFitResiduals(fit, 10.0, 0.0));
}

// ============================================================================
//  Hardware / VirtualBoard safety, sweep, and verification tests
// ============================================================================

#if !defined(_WIN32)
TEST_CASE("VirtualBoard over PTY — stepped HV DAC ramp-down steps monotonically to 0 and disables cal output",
          "[psb_calibration][safety][pty]") {
    psb::test::VirtualBoard vb;
    PtyVirtualBoardServer server(vb);
    REQUIRE(server.start());

    auto bus = std::make_shared<psb::PsbSerialBus>();
    REQUIRE(bus->connect(server.slavePort(), 115200, 500));
    psb::PsbBoardSession session(bus, 1);
    REQUIRE(session.verifyProtocol());

    REQUIRE(session.writeCalibrationOutputEnable(0, true));
    REQUIRE(session.writeRawDacCode(0, 2048));
    REQUIRE(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)) == 1);
    REQUIRE(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_DAC_CODE)) == 2048);

    std::string err;
    REQUIRE(psb::cal::safeRampDownDac(session, 0, 2048, 512, 1, &err));
    CHECK(err.empty());

    CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_DAC_CODE)) == 0);
    CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)) == 0);

    const auto dacSeq = server.dacWritesForChannel(0);
    // Initial write was 2048; ramp-down steps: 1536 -> 1024 -> 512 -> 0
    REQUIRE(dacSeq == std::vector<uint16_t>{2048, 1536, 1024, 512, 0});

    // Verify CAL_OUTPUT_ENABLE = 0 occurred AFTER the final DAC = 0 write
    const auto allWrites = server.writes();
    size_t lastZeroDacIdx = 0;
    size_t lastDisableIdx = 0;
    for (size_t i = 0; i < allWrites.size(); ++i) {
        if (allWrites[i].addr == psb::reg::chAddr(0, CH_CAL_DAC_CODE) && allWrites[i].value == 0) {
            lastZeroDacIdx = i;
        }
        if (allWrites[i].addr == psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE) && allWrites[i].value == 0) {
            lastDisableIdx = i;
        }
    }
    CHECK(lastDisableIdx > lastZeroDacIdx);

    bus->disconnect();
    server.stop();
}

TEST_CASE("VirtualBoard over PTY — runCalibrationSweep, abort safety, and CalibrationSessionGuard RAII",
          "[psb_calibration][sweep][pty]") {
    psb::test::VirtualBoard vb;
    PtyVirtualBoardServer server(vb);
    REQUIRE(server.start());

    auto bus = std::make_shared<psb::PsbSerialBus>();
    REQUIRE(bus->connect(server.slavePort(), 115200, 500));
    psb::PsbBoardSession session(bus, 1);
    REQUIRE(session.verifyProtocol());

    SECTION("normal sweep collects linear points and safely ramps down to 0") {
        REQUIRE(psb::cal::unlockAndEnterCalibration(session));
        CHECK(server.readExtHolding(EXT_CAL_UNLOCK) == CAL_UNLOCK_STEP2);
        CHECK(vb.readHoldingReg(psb::reg::sysAddr(SYS_OPERATING_MODE)) ==
              static_cast<uint16_t>(psb::OpMode::Calibration));

        {
            psb::cal::CalibrationSessionGuard guard(session, 2, true, 512, 1);
            CHECK(guard.isActive());

            psb::cal::CalibrationSweepConfig cfg;
            cfg.dacMin = 0;
            cfg.dacMax = 1024;
            cfg.stepSize = 256;
            cfg.settlementMs = 1;
            cfg.cooldownMs = 1;
            cfg.safeRampDownStepDac = 512;
            cfg.safeRampDownIntervalMs = 1;

            std::vector<psb::cal::SweepProgress> progressEvents;
            const auto outcome = psb::cal::runCalibrationSweep(
                session, 0, cfg, nullptr,
                [&](const psb::cal::SweepProgress& p) { progressEvents.push_back(p); });

            REQUIRE(outcome.ok);
            CHECK_FALSE(outcome.aborted);
            CHECK(outcome.error.empty());
            REQUIRE(outcome.points.size() == 5);
            REQUIRE(progressEvents.size() == 5);

            std::vector<double> xs, ys;
            for (size_t i = 0; i < outcome.points.size(); ++i) {
                CHECK(outcome.points[i].dacCode == static_cast<int>(i * 256));
                CHECK(progressEvents[i].stepIndex == static_cast<int>(i));
                CHECK(progressEvents[i].totalSteps == 5);
                xs.push_back(static_cast<double>(outcome.points[i].dacCode));
                ys.push_back(static_cast<double>(outcome.points[i].adcV));
            }

            const auto fit = psb::cal::computeLinearFit(xs, ys);
            REQUIRE(fit.valid);
            CHECK(fit.slope == Catch::Approx(1500.0).margin(1e-6));
            CHECK(fit.intercept == Catch::Approx(250.0).margin(1e-6));
            CHECK(fit.r2 == Catch::Approx(1.0).margin(1e-12));

            // Verify post-sweep DAC ramped down monotonically from 1024 (512 -> 0) and output disabled
            CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_DAC_CODE)) == 0);
            CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)) == 0);
            const auto dacWrites = server.dacWritesForChannel(0);
            REQUIRE(dacWrites == std::vector<uint16_t>{0, 256, 512, 768, 1024, 512, 0});

            // Guard exit on scope end clears calibration mode
            CHECK(server.readExtHolding(EXT_CAL_EXIT) == 0);
        }
        CHECK(server.readExtHolding(EXT_CAL_EXIT) == 1);
    }

    SECTION("aborted sweep stops early and still ramps DAC down safely to 0") {
        psb::cal::CalibrationSweepConfig cfg;
        cfg.dacMin = 0;
        cfg.dacMax = 4095;
        cfg.stepSize = 256;
        cfg.settlementMs = 1;
        cfg.cooldownMs = 1;
        cfg.safeRampDownStepDac = 256;
        cfg.safeRampDownIntervalMs = 1;

        std::atomic<bool> abortFlag{false};
        const auto outcome = psb::cal::runCalibrationSweep(
            session, 0, cfg, &abortFlag,
            [&](const psb::cal::SweepProgress& p) {
                if (p.dacCode >= 512) {
                    abortFlag = true;
                }
            });

        CHECK_FALSE(outcome.ok);
        CHECK(outcome.aborted);
        REQUIRE(outcome.points.size() == 3); // 0, 256, 512
        CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_DAC_CODE)) == 0);
        CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)) == 0);

        const auto dacWrites = server.dacWritesForChannel(0);
        // 0, 256, 512 (abort) -> ramp down 256, 0
        REQUIRE(dacWrites == std::vector<uint16_t>{0, 256, 512, 256, 0});
    }

    bus->disconnect();
    server.stop();
}
#endif // !defined(_WIN32)

TEST_CASE("safeRampDownDac & safeAllCalibrationChannels — test-array safety coverage",
          "[psb_calibration][safety]") {
    uint16_t input[kMaxRegs];
    uint16_t holding[kMaxRegs];
    initTestArrays(input, holding, 3);

    // Make CH1 a fixed-voltage channel (no CH_CAP_RAW_OUTPUT_DRIVE)
    input[psb::reg::chAddr(1, CH_CAPABILITY_FLAGS)] = CH_CAP_OUTPUT_ENABLE | CH_CAP_VOLTAGE_MEASUREMENT;

    // Arm CH0 and CH2 with active DAC drive
    holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] = 1;
    holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] = 1200;
    holding[psb::reg::chAddr(2, CH_CAL_OUTPUT_ENABLE)] = 1;
    holding[psb::reg::chAddr(2, CH_CAL_DAC_CODE)] = 800;

    auto bus = std::make_shared<psb::PsbSerialBus>();
    psb::PsbBoardSession session(bus, 1);
    session.attachTestArrays(input, holding, kMaxRegs);
    REQUIRE(session.isConnected());

    const int secured = psb::cal::safeAllCalibrationChannels(session, 3, 512, 0);
    CHECK(secured == 2); // Only CH0 and CH2 have CH_CAP_RAW_OUTPUT_DRIVE
    CHECK(holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] == 0);
    CHECK(holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] == 0);
    CHECK(holding[psb::reg::chAddr(2, CH_CAL_DAC_CODE)] == 0);
    CHECK(holding[psb::reg::chAddr(2, CH_CAL_OUTPUT_ENABLE)] == 0);

    // stepDac == 0 immediately zeros DAC and disables output
    holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] = 1;
    holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] = 3000;
    std::string err;
    REQUIRE(psb::cal::safeRampDownDac(session, 0, 3000, 0, 0, &err));
    CHECK(err.empty());
    CHECK(holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] == 0);
    CHECK(holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] == 0);

    // Invalid channel index fails cleanly
    CHECK_FALSE(psb::cal::safeRampDownDac(session, -1, 100, 512, 0, &err));
    CHECK_FALSE(err.empty());
}

TEST_CASE("CalibrationSessionGuard — release/disarm suppresses exit, active guard exits on destruction",
          "[psb_calibration][safety]") {
    uint16_t input[kMaxRegs];
    uint16_t holding[kMaxRegs];
    initTestArrays(input, holding, 2);

    auto bus = std::make_shared<psb::PsbSerialBus>();
    psb::PsbBoardSession session(bus, 1);
    session.attachTestArrays(input, holding, kMaxRegs);

    REQUIRE(psb::cal::unlockAndEnterCalibration(session));
    CHECK(holding[psb::reg::extAddr(EXT_CAL_UNLOCK)] == CAL_UNLOCK_STEP2);
    CHECK(holding[psb::reg::sysAddr(SYS_OPERATING_MODE)] ==
          static_cast<uint16_t>(psb::OpMode::Calibration));

    SECTION("disarm prevents exitCalibrationMode on scope exit") {
        {
            psb::cal::CalibrationSessionGuard guard(session, 2, true, 512, 0);
            guard.disarm();
            CHECK_FALSE(guard.isActive());
        }
        CHECK(holding[psb::reg::extAddr(EXT_CAL_EXIT)] == 0);
    }

    SECTION("release prevents exitCalibrationMode on scope exit") {
        {
            psb::cal::CalibrationSessionGuard guard(session, 2, true, 512, 0);
            guard.release();
            CHECK_FALSE(guard.isActive());
        }
        CHECK(holding[psb::reg::extAddr(EXT_CAL_EXIT)] == 0);
    }

    SECTION("exitNow runs cleanup once and marks guard inactive") {
        psb::cal::CalibrationSessionGuard guard(session, 2, false, 512, 0);
        CHECK_FALSE(guard.isActive());
        guard.arm();
        CHECK(guard.isActive());
        holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] = 1;
        holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] = 700;

        REQUIRE(guard.exitNow());
        CHECK_FALSE(guard.isActive());
        CHECK(holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] == 0);
        CHECK(holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] == 0);
        CHECK(holding[psb::reg::extAddr(EXT_CAL_EXIT)] == 1);
    }
}

TEST_CASE("runFunctionalVerification — pass, tolerance fail, fault handling, and abort",
          "[psb_calibration][verify]") {
    uint16_t input[kMaxRegs];
    uint16_t holding[kMaxRegs];
    initTestArrays(input, holding, 2);

    auto bus = std::make_shared<psb::PsbSerialBus>();
    psb::PsbBoardSession session(bus, 1);
    session.attachTestArrays(input, holding, kMaxRegs);

    psb::cal::FuncVerifyConfig cfg;
    cfg.channels = {0};
    cfg.targetVolts = {100.0};
    cfg.tolerancePct = 2.0;
    cfg.settleMs = 0;
    cfg.retriesOnFault = 1;

    SECTION("passes when measured voltage is within tolerance and disables output") {
        // 100.0 V -> raw 100000 (1 mV/LSB)
        psb::reg::int32ToRegs(100500, input[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_HI)],
                              input[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_LO)]); // 100.5 V (+0.5% error)
        const auto res = psb::cal::runFunctionalVerification(session, cfg);
        CHECK(res.pass);
        CHECK_FALSE(res.aborted);
        REQUIRE(res.points.size() == 1);
        CHECK(res.points[0].pass);
        CHECK(res.points[0].measuredV == Catch::Approx(100.5).margin(1e-6));
        CHECK(res.points[0].errorPct == Catch::Approx(0.5).margin(1e-6));
        CHECK(psb::reg::int32FromRegs(holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)],
                                      holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_LO)]) == 100000);
        CHECK(holding[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
              static_cast<uint16_t>(psb::OutputAction::DisableGraceful));
    }

    SECTION("fails when measured voltage exceeds tolerance") {
        psb::reg::int32ToRegs(105000, input[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_HI)],
                              input[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_LO)]); // +5% error > 2%
        const auto res = psb::cal::runFunctionalVerification(session, cfg);
        CHECK_FALSE(res.pass);
        CHECK_FALSE(res.aborted);
        REQUIRE(res.points.size() == 1);
        CHECK_FALSE(res.points[0].pass);
        CHECK(res.points[0].errorPct == Catch::Approx(5.0).margin(1e-6));
    }

    SECTION("fails when channel reports active fault") {
        psb::reg::int32ToRegs(100000, input[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_HI)],
                              input[psb::reg::chAddr(0, CH_MEASURED_VOLTAGE_LO)]);
        input[psb::reg::chAddr(0, CH_ACTIVE_FAULT_CAUSE)] = psb::FaultCause::CURRENT;
        const auto res = psb::cal::runFunctionalVerification(session, cfg);
        CHECK_FALSE(res.pass);
        REQUIRE(res.points.size() == 1);
        CHECK_FALSE(res.points[0].pass);
        CHECK(res.points[0].detail.find("Fault") != std::string::npos);
    }

    SECTION("aborts cleanly when abortFlag is set") {
        std::atomic<bool> abortFlag{true};
        const auto res = psb::cal::runFunctionalVerification(session, cfg, &abortFlag);
        CHECK_FALSE(res.pass);
        CHECK(res.aborted);
        CHECK(res.points.empty());
    }
}

#if !defined(_WIN32)
TEST_CASE("PtyVirtualBoardServer — atomic FC16 axis write and default SYS_PARAM_ACTION soft reboot",
          "[psb_calibration][fc16]") {
    psb::test::VirtualBoard vb;
    vb.setVariantDefaults();
    vb.writeHoldingReg(psb::reg::sysAddr(SYS_OPERATING_MODE),
                       static_cast<uint16_t>(psb::OpMode::Automatic));
    PtyVirtualBoardServer server(vb);
    REQUIRE(server.start());

    auto bus = std::make_shared<psb::PsbSerialBus>();
    REQUIRE(bus->connect(server.slavePort(), 115200, 500));
    psb::PsbBoardSession session(bus, 1);
    REQUIRE(session.verifyProtocol());

    // Atomic 5-word FC16 calibration write
    REQUIRE(session.writeCalibrationOutputAxis(0, 123456789U, -42, -7));
    psb::ChannelCalConfig cal{};
    REQUIRE(session.readChannelCalConfigChecked(
        0, vb.readInputReg(psb::reg::chAddr(0, CH_CAPABILITY_FLAGS)), cal));
    CHECK(cal.outCalK == 123456789U);
    CHECK(cal.outCalB == -42);
    CHECK(cal.outCalKExp == -7);

    // Channel-scoped SoftwareReset must be rejected by VirtualBoard
    CHECK_FALSE(session.sendParamAction(0, psb::ParamAction::SoftwareReset));

    // Default onTriggerReboot == nullptr uses SYS_PARAM_ACTION=255 and accepts OpMode::Automatic
    psb::cal::ChannelCalTriplet ch0{};
    REQUIRE(psb::cal::readChannelCalTriplet(session, 0, ch0));
    psb::cal::ClosedLoopSelfTestConfig stCfg;
    stCfg.isHvb = false;
    stCfg.instrumentalMode = false;
    stCfg.channels = {0};
    stCfg.expectedCal[0] = ch0;
    stCfg.rebootPollTimeoutMs = 1000;
    stCfg.rebootPollMs = 20;
    stCfg.rampWaitTimeoutMs = 100;
    stCfg.rampPollMs = 10;
    stCfg.verifySettleMs = 0;

    // Seed pre-reboot uptime = 120s and active mode = Calibration
    auto board = std::ref(vb);
    (void)board;
    // Note: VirtualBoard exposes inputRegs via setVariantDefaults; SYS_UPTIME starts at 0,
    // so verify default reboot sends SYS_PARAM_ACTION=255 and succeeds on Automatic mode readback.
    auto report = psb::cal::runClosedLoopSelfTest(session, stCfg);
    CHECK(report.rebootOk);
    CHECK(report.nvsReadbackOk);

    // Verify SYS_PARAM_ACTION=255 was actually written
    bool sawSysReset = false;
    for (const auto& w : server.writes()) {
        if (w.addr == psb::reg::sysAddr(SYS_PARAM_ACTION) &&
            w.value == static_cast<uint16_t>(psb::ParamAction::SoftwareReset)) {
            sawSysReset = true;
        }
    }
    CHECK(sawSysReset);

    bus->disconnect();
    server.stop();
}
#endif

TEST_CASE("encodeGainWithExpHint rejects out-of-range gains instead of clamping", "[psb_calibration][encode]") {
    CHECK_FALSE(psb::cal::encodeGainWithExpHint(1e15, 4).valid);
    CHECK_FALSE(psb::cal::encodeGainWithExpHint(1e-14, -12).valid);
    CHECK_FALSE(psb::cal::encodeGainWithExpHint(std::numeric_limits<double>::quiet_NaN(), -9).valid);
    const auto ok = psb::cal::encodeGainWithExpHint(0.239869926, -9);
    REQUIRE(ok.valid);
    CHECK(ok.k == 239869926U);
    CHECK(ok.kExp == -9);
}
