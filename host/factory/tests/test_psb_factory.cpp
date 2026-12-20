// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_test_macros.hpp>

#include "FactoryCommands.h"
#include "FactorySession.h"
#include "cli_verbs.h"
#include "factory_dispatch.h"
#include "channel_policy.h"
#include "psb_modbus_client.h"
#include "register_map.h"
#include "virtual_board.h"

#include <cli/cli.h>

#include <atomic>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace {

constexpr int kMaxRegs = EXT_BLOCK_BASE + EXT_BLOCK_SIZE;

void initTestBoardArrays(uint16_t* input, uint16_t* holding, int numChannels = 3) {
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
    holding[SYS_SLAVE_ADDRESS] = 1;
    holding[SYS_BAUD_RATE_CODE] = 0;

    // CH0: DAC + Vmeas + Imeas + OutEn
    {
        const uint16_t b0 = psb::reg::chAddr(0, 0);
        input[b0 + CH_CAPABILITY_FLAGS] = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                                          CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
        psb::reg::uint32ToRegs(100000000U, holding[b0 + CH_OUTPUT_CAL_K_HI], holding[b0 + CH_OUTPUT_CAL_K_LO]);
        holding[b0 + CH_OUTPUT_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[b0 + CH_MEASURED_V_CAL_K_HI], holding[b0 + CH_MEASURED_V_CAL_K_LO]);
        holding[b0 + CH_MEASURED_V_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holding[b0 + CH_MEASURED_I_CAL_K_HI], holding[b0 + CH_MEASURED_I_CAL_K_LO]);
        holding[b0 + CH_MEASURED_I_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
    }

    // CH1: switchable fixed-voltage (no DAC)
    if (numChannels > 1) {
        const uint16_t b1 = psb::reg::chAddr(1, 0);
        input[b1 + CH_CAPABILITY_FLAGS] = CH_CAP_OUTPUT_ENABLE | CH_CAP_VOLTAGE_MEASUREMENT;
        holding[b1 + CH_CFG_OUTPUT_ENABLED] = 1;
    }

    // CH2: locked always-on (no DAC, no OutEn)
    if (numChannels > 2) {
        const uint16_t b2 = psb::reg::chAddr(2, 0);
        input[b2 + CH_CAPABILITY_FLAGS] = CH_CAP_VOLTAGE_MEASUREMENT;
    }
}

struct ScopedStreamCapture {
    std::ostringstream out;
    std::ostringstream err;
    std::streambuf* oldOut = nullptr;
    std::streambuf* oldErr = nullptr;

    ScopedStreamCapture()
        : oldOut(std::cout.rdbuf(out.rdbuf())),
          oldErr(std::cerr.rdbuf(err.rdbuf())) {}

    ~ScopedStreamCapture() {
        std::cout.rdbuf(oldOut);
        std::cerr.rdbuf(oldErr);
    }
};

int invokeCli(const std::vector<std::string>& args,
              const std::string& label,
              psb::PsbModbusClient* client) {
    std::vector<std::string> copy = args;
    std::vector<char*> ptrs;
    ptrs.reserve(copy.size());
    for (auto& s : copy) {
        ptrs.push_back(s.data());
    }
    return psb::factory::runCliVerbs(static_cast<int>(ptrs.size()), ptrs.data(), label, client);
}

psb::factory::DispatchDecision dispatchVec(const std::vector<std::string>& args) {
    std::vector<const char*> ptrs;
    ptrs.reserve(args.size());
    for (const auto& s : args) {
        ptrs.push_back(s.c_str());
    }
    return psb::factory::decideFactoryDispatch(static_cast<int>(ptrs.size()), ptrs.data());
}

class TestCliSession final : public cli::CliSession {
public:
    TestCliSession(cli::Cli& c, std::ostream& o)
        : cli::CliSession(c, o, 32) {
        Enter();
    }
};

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

class PtyVirtualBoardServer {
public:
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

    std::vector<uint16_t> dacWritesForChannel(int ch) const {
        const uint16_t targetAddr = psb::reg::chAddr(ch, CH_CAL_DAC_CODE);
        std::lock_guard<std::mutex> lk(m_mu);
        std::vector<uint16_t> out;
        for (const auto& w : m_writes) {
            if (w.first == targetAddr) {
                out.push_back(w.second);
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
    std::vector<std::pair<uint16_t, uint16_t>> m_writes;
    uint16_t m_extHolding[EXT_BLOCK_SIZE] = {};
    int32_t m_adcV[2] = {};
    int32_t m_adcI[2] = {};

    uint16_t readInput(uint16_t addr) {
        for (int ch = 0; ch < 2; ++ch) {
            const uint16_t base = psb::reg::chAddr(ch, 0);
            if (addr == base + CH_RAW_ADC_VOLTAGE_HI) return static_cast<uint16_t>(static_cast<uint32_t>(m_adcV[ch]) >> 16);
            if (addr == base + CH_RAW_ADC_VOLTAGE_LO) return static_cast<uint16_t>(static_cast<uint32_t>(m_adcV[ch]) & 0xFFFFu);
            if (addr == base + CH_RAW_ADC_CURRENT_HI) return static_cast<uint16_t>(static_cast<uint32_t>(m_adcI[ch]) >> 16);
            if (addr == base + CH_RAW_ADC_CURRENT_LO) return static_cast<uint16_t>(static_cast<uint32_t>(m_adcI[ch]) & 0xFFFFu);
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
            m_writes.emplace_back(addr, val);
            if (addr >= EXT_BLOCK_BASE && addr < EXT_BLOCK_BASE + EXT_BLOCK_SIZE) {
                m_extHolding[addr - EXT_BLOCK_BASE] = val;
                return true;
            }
        }
        if (!m_board.simulateWriteHolding(addr, val)) {
            return false;
        }
        for (int ch = 0; ch < 2; ++ch) {
            const uint16_t base = psb::reg::chAddr(ch, 0);
            if (addr == base + CH_CAL_SAMPLE_CMD && val == CAL_COMMAND_EXECUTE) {
                const uint16_t dac = m_board.readHoldingReg(base + CH_CAL_DAC_CODE);
                m_adcV[ch] = static_cast<int32_t>(dac) * 1200 + 150;
                m_adcI[ch] = static_cast<int32_t>(dac) * 10 - 20;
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
            bool allowed = true;
            for (uint16_t i = 0; i < count; ++i) {
                const uint16_t regAddr = static_cast<uint16_t>(addr + i);
                if (regAddr >= CH_BLOCK_BASE(0) && regAddr < EXT_BLOCK_BASE) {
                    const uint16_t ch = (regAddr - CH_BLOCK_BASE(0)) / CH_BLOCK_SIZE;
                    const uint16_t chOff = (regAddr - CH_BLOCK_BASE(0)) % CH_BLOCK_SIZE;
                    const uint16_t caps = m_board.readInputReg(psb::reg::chAddr(ch, CH_CAPABILITY_FLAGS));
                    const bool ok = (fc == 0x03)
                        ? psb::ChannelPolicy::supportsHoldingOffset(chOff, caps)
                        : psb::ChannelPolicy::supportsInputOffset(chOff, caps);
                    if (!ok) {
                        allowed = false;
                        break;
                    }
                }
            }
            if (!allowed) {
                resp = {slave, static_cast<uint8_t>(fc | 0x80u), 0x02};
            } else {
                resp.reserve(5 + count * 2);
                resp.push_back(slave);
                resp.push_back(fc);
                resp.push_back(static_cast<uint8_t>(count * 2));
                for (uint16_t i = 0; i < count; ++i) {
                    const uint16_t v = (fc == 0x03) ? readHolding(addr + i) : readInput(addr + i);
                    resp.push_back(static_cast<uint8_t>(v >> 8));
                    resp.push_back(static_cast<uint8_t>(v & 0xFFu));
                }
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
#endif

} // namespace

TEST_CASE("psb-factory dispatch routing", "[psb_factory][dispatch]") {
    SECTION("psb-factory routes repl and no-verb invocations to Repl") {
        auto d1 = dispatchVec({"psb-factory", "repl", "-p", "/dev/ttyUSB0"});
        CHECK(d1.role == psb::factory::FactoryBinaryRole::Unified);
        CHECK(d1.mode == psb::factory::FactoryEntryMode::Repl);
        CHECK(d1.forwardedArgs == std::vector<std::string>{"psb-factory", "-p", "/dev/ttyUSB0"});

        auto d2 = dispatchVec({"psb-factory", "-p", "/dev/ttyUSB0", "-b", "115200", "--slave", "2"});
        CHECK(d2.mode == psb::factory::FactoryEntryMode::Repl);
        CHECK(d2.forwardedArgs == std::vector<std::string>{"psb-factory", "-p", "/dev/ttyUSB0", "-b", "115200", "--slave", "2"});

        auto d3 = dispatchVec({"psb-factory"});
        CHECK(d3.mode == psb::factory::FactoryEntryMode::Repl);
    }

    SECTION("psb-factory routes cli subcommand and verbs to Cli") {
        auto d1 = dispatchVec({"psb-factory", "info", "-p", "/dev/ttyUSB0"});
        CHECK(d1.mode == psb::factory::FactoryEntryMode::Cli);

        auto d2 = dispatchVec({"psb-factory", "-p", "/dev/ttyUSB0", "ports"});
        CHECK(d2.mode == psb::factory::FactoryEntryMode::Cli);

        auto d3 = dispatchVec({"psb-factory", "-p", "/dev/ttyUSB0", "set-voltage", "0", "1234"});
        CHECK(d3.mode == psb::factory::FactoryEntryMode::Cli);

        auto d4 = dispatchVec({"psb-factory", "cli", "--help"});
        CHECK(d4.mode == psb::factory::FactoryEntryMode::Cli);
        CHECK(d4.forwardedArgs == std::vector<std::string>{"psb-factory", "--help"});
    }

    SECTION("psb-factory top-level help and version") {
        auto dHelp = dispatchVec({"psb-factory", "--help"});
        CHECK(dHelp.mode == psb::factory::FactoryEntryMode::TopLevelHelp);

        auto dVer = dispatchVec({"psb-factory", "--version"});
        CHECK(dVer.mode == psb::factory::FactoryEntryMode::TopLevelVersion);
    }
}

TEST_CASE("psb-factory cli verb parsing and stdout compatibility without hardware",
          "[psb_factory][cli]") {
    SECTION("version and help flags") {
        ScopedStreamCapture cap;
        CHECK(invokeCli({"psb-factory", "--version"}, "psb-factory", nullptr) == 0);
        CHECK(cap.out.str().find("psb-factory ") != std::string::npos);

        cap.out.str("");
        CHECK(invokeCli({"psb-factory", "--help"}, "psb-factory", nullptr) == 0);
        CHECK(cap.out.str().find("PSB Factory") != std::string::npos);

        cap.out.str("");
        CHECK(invokeCli({"psb-factory", "ports"}, "psb-factory", nullptr) == 0);
        // Either lists serial ports or prints "No serial ports found."
        CHECK_FALSE(cap.out.str().empty());
    }

    SECTION("board_test.sh and stress_test_native.sh register & capability semantics") {
        uint16_t input[kMaxRegs];
        uint16_t holding[kMaxRegs];
        initTestBoardArrays(input, holding, 3);

        psb::PsbModbusClient client;
        client.attachTestArrays(input, holding, kMaxRegs);

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "info"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str().find("psb-factory ") != std::string::npos);
            CHECK(cap.out.str().find("Protocol:") != std::string::npos);
            CHECK(cap.out.str().find("4.0") != std::string::npos);
            CHECK(cap.out.str().find("Variant:") != std::string::npos);
            CHECK(cap.out.str().find("Channels:") != std::string::npos);
            CHECK(cap.out.str().find("3 ") != std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "status"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str().find("=== Channel 0 ===") != std::string::npos);
            CHECK(cap.out.str().find("=== Channel 1 ===") != std::string::npos);
            CHECK(cap.out.str().find("=== Channel 2 ===") != std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "system", "config"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str().find("Slave Address:") != std::string::npos);
            CHECK(cap.out.str().find("Baud Rate:") != std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "channel", "99", "info"}, "psb-factory", &client) != 0);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "channel", "0", "config"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str().find("Configured Target:") != std::string::npos);
            CHECK(cap.out.str().find("no DAC") == std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "channel", "1", "config"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str().find("no DAC") != std::string::npos);
            CHECK(cap.out.str().find("Output Enabled (cfg):") != std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "channel", "2", "config"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str().find("locked always-on") != std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "channel", "0", "enable-cfg", "1"}, "psb-factory", &client) != 0);
            CHECK(cap.err.str().find("has a DAC") != std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "channel", "1", "voltage", "0"}, "psb-factory", &client) != 0);
            CHECK(cap.err.str().find("has no DAC") != std::string::npos);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "set-voltage", "0", "2500"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str() == "OK\n");
            CHECK(psb::reg::int32FromRegs(
                      holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)],
                      holding[psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_LO)]) == 2500);
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "on", "0"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str() == "OK\n");
            CHECK(holding[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
                  static_cast<uint16_t>(psb::OutputAction::Enable));
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "off", "0"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str() == "OK\n");
            CHECK(holding[psb::reg::chAddr(0, CH_OUTPUT_ACTION)] ==
                  static_cast<uint16_t>(psb::OutputAction::DisableGraceful));
        }

        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "raw", "fc06", "71", "1234"}, "psb-factory", &client) == 0);
            CHECK(cap.out.str() == "OK\n");
            CHECK(holding[71] == 1234);
        }
        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "raw", "fc03", "71", "1"}, "psb-factory", &client) == 0);
            INFO("raw fc03 out='" << cap.out.str() << "' err='" << cap.err.str() << "'");
            CHECK(cap.out.str().find("04D2") != std::string::npos);
        }
        {
            ScopedStreamCapture cap;
            CHECK(invokeCli({"psb-factory", "raw", "fc04", "0", "2"}, "psb-factory", &client) == 0);
            INFO("raw fc04 out='" << cap.out.str() << "' err='" << cap.err.str() << "'");
            CHECK(cap.out.str().find("0004 0000") != std::string::npos);
        }

        client.detachTestArrays();
    }
}

TEST_CASE("Factory REPL calibration commands backed by Psb::Calibration", "[psb_factory][repl]") {
    uint16_t input[kMaxRegs];
    uint16_t holding[kMaxRegs];
    initTestBoardArrays(input, holding, 3);

    // Give CH0 deterministic linear raw ADC samples for cal sweep / fit / verify
    const uint16_t base0 = psb::reg::chAddr(0, 0);
    input[base0 + CH_RAW_ADC_VOLTAGE_HI] = 0x0000;
    input[base0 + CH_RAW_ADC_VOLTAGE_LO] = 0x0100;
    input[base0 + CH_RAW_ADC_CURRENT_HI] = 0x0000;
    input[base0 + CH_RAW_ADC_CURRENT_LO] = 0x0020;

    psb::factory::FactorySession session;
    session.setSafeRampConfig(512, 0);
    session.setSweepTimingDefaults(0, 0);
    session.attachTestArrays(input, holding, kMaxRegs);
    REQUIRE(session.isConnected());

    std::ostringstream out;
    auto rootMenu = psb::factory::buildRootMenu(session, "psb-factory");
    cli::Cli app(std::move(rootMenu));
    TestCliSession repl(app, out);

    SECTION("cal unlock, dac tracking, safe ramp-down on disable/safe/exit-cal") {
        repl.Feed("cal unlock");
        CHECK(holding[psb::reg::extAddr(EXT_CAL_UNLOCK)] == CAL_UNLOCK_STEP2);
        CHECK(holding[psb::reg::sysAddr(SYS_OPERATING_MODE)] ==
              static_cast<uint16_t>(psb::OpMode::Calibration));

        repl.Feed("cal ch 0");
        CHECK(session.activeChannel() == 0);

        repl.Feed("cal enable");
        CHECK(holding[base0 + CH_CAL_OUTPUT_ENABLE] == 1);

        repl.Feed("cal dac 2048");
        CHECK(session.trackedDacCode(0) == 2048);
        CHECK(holding[base0 + CH_CAL_DAC_CODE] == 2048);

        repl.Feed("cal disable");
        CHECK(session.trackedDacCode(0) == 0);
        CHECK(holding[base0 + CH_CAL_DAC_CODE] == 0);
        CHECK(holding[base0 + CH_CAL_OUTPUT_ENABLE] == 0);

        // Make CH0 active again and exit-cal — must ramp down & disable CH0 first
        repl.Feed("cal enable");
        repl.Feed("cal dac 1500");
        REQUIRE(session.trackedDacCode(0) == 1500);

        repl.Feed("cal exit-cal");
        CHECK(session.trackedDacCode(0) == 0);
        CHECK(holding[base0 + CH_CAL_DAC_CODE] == 0);
        CHECK(holding[base0 + CH_CAL_OUTPUT_ENABLE] == 0);
        CHECK(holding[psb::reg::extAddr(EXT_CAL_EXIT)] == 1);
    }

    SECTION("cal safe secures all DAC channels") {
        // Give CH2 DAC capability as well to verify safeAllCalibrationChannels covers multiple channels
        input[psb::reg::chAddr(2, CH_CAPABILITY_FLAGS)] |= CH_CAP_RAW_OUTPUT_DRIVE;
        holding[base0 + CH_CAL_OUTPUT_ENABLE] = 1;
        holding[base0 + CH_CAL_DAC_CODE] = 1600;
        holding[psb::reg::chAddr(2, CH_CAL_OUTPUT_ENABLE)] = 1;
        holding[psb::reg::chAddr(2, CH_CAL_DAC_CODE)] = 900;

        out.str("");
        repl.Feed("cal safe");
        CHECK(out.str().find("2 DAC channel(s) disabled and zeroed") != std::string::npos);
        CHECK(holding[base0 + CH_CAL_DAC_CODE] == 0);
        CHECK(holding[base0 + CH_CAL_OUTPUT_ENABLE] == 0);
        CHECK(holding[psb::reg::chAddr(2, CH_CAL_DAC_CODE)] == 0);
        CHECK(holding[psb::reg::chAddr(2, CH_CAL_OUTPUT_ENABLE)] == 0);
    }

    SECTION("cal sweep / fit / verify reject non-DAC channels cleanly") {
        repl.Feed("cal ch 1");
        out.str("");
        repl.Feed("cal sweep 0 1000 250 0");
        CHECK(out.str().find("has no DAC") != std::string::npos);
    }

    SECTION("cal sweep / fit / verify exercise both meas-v and meas-i axes and residual gate") {
        repl.Feed("cal unlock");
        repl.Feed("cal ch 0");
        out.str("");
        repl.Feed("cal sweep 0 1024 256 0");
        CHECK(out.str().find("CH0 sweep complete: 5 point(s)") != std::string::npos);
        REQUIRE(session.sweepPoints(0).size() == 5);

        out.str("");
        repl.Feed("cal fit");
        CHECK(out.str().find("CH0 meas-v fit") != std::string::npos);
        CHECK(out.str().find("CH0 meas-i fit") != std::string::npos);
        REQUIRE(session.measVFit(0).has_value());
        REQUIRE(session.measIFit(0).has_value());

        out.str("");
        repl.Feed("cal verify");
        CHECK(out.str().find("CH0 meas-v verify: PASS") != std::string::npos);
        CHECK(out.str().find("CH0 meas-i verify: PASS") != std::string::npos);
        CHECK(out.str().find("CH0 verification PASS") != std::string::npos);

        // Inject synthetic non-linear sweep points to verify verifyFitResiduals failure path
        std::vector<psb::cal::CalibrationPoint> noisy = {
            {0, 0, 0, 0.0, 0.0, false, false},
            {256, 1000, 100, 0.0, 0.0, false, false},
            {512, 500, 200, 0.0, 0.0, false, false},
            {768, 3000, 300, 0.0, 0.0, false, false},
        };
        session.setSweepPoints(0, std::move(noisy));
        out.str("");
        repl.Feed("cal verify 10.0 0.99");
        CHECK(out.str().find("CH0 meas-v verify: FAIL") != std::string::npos);
        CHECK(out.str().find("CH0 verification FAIL") != std::string::npos);
    }

    session.detachTestArrays();
}

#if !defined(_WIN32)
TEST_CASE("Factory REPL cal sweep, fit, verify, and stepped ramp-down over PTY VirtualBoard",
          "[psb_factory][repl][pty]") {
    psb::test::VirtualBoard vb;
    PtyVirtualBoardServer server(vb);
    REQUIRE(server.start());

    psb::factory::FactorySession session;
    session.setSafeRampConfig(512, 0);
    session.setSweepTimingDefaults(0, 0);
    REQUIRE(session.connect(server.slavePort(), 115200, 1, 500));

    std::ostringstream out;
    auto rootMenu = psb::factory::buildRootMenu(session, "psb-factory");
    cli::Cli app(std::move(rootMenu));
    TestCliSession repl(app, out);

    repl.Feed("cal unlock");
    repl.Feed("cal ch 0");
    out.str("");
    repl.Feed("cal sweep 0 1024 256 0");

    CHECK(out.str().find("CH0 sweep complete: 5 point(s)") != std::string::npos);
    REQUIRE(session.sweepPoints(0).size() == 5);
    CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_DAC_CODE)) == 0);
    CHECK(vb.readHoldingReg(psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)) == 0);
    CHECK(server.dacWritesForChannel(0) == std::vector<uint16_t>{0, 256, 512, 768, 1024, 512, 0});

    out.str("");
    repl.Feed("cal fit");
    CHECK(out.str().find("CH0 meas-v fit") != std::string::npos);
    CHECK(out.str().find("R2=1.000000") != std::string::npos);
    CHECK(out.str().find("suggested coeff") == std::string::npos);
    REQUIRE(session.measVFit(0).has_value());
    CHECK(session.measVFit(0)->valid);

    out.str("");
    repl.Feed("cal verify");
    CHECK(out.str().find("CH0 meas-v verify: PASS") != std::string::npos);
    CHECK(out.str().find("CH0 verification PASS") != std::string::npos);

    out.str("");
    repl.Feed("cal exit-cal");
    CHECK(server.readExtHolding(EXT_CAL_EXIT) == 1);

    psb::ChannelConfig dacCfg;
    CHECK(session.session().readChannelConfigChecked(
        0, vb.readInputReg(psb::reg::chAddr(0, CH_CAPABILITY_FLAGS)), dacCfg));

    session.disconnect();
    server.stop();
}

TEST_CASE("psb-factory cli propagates non-zero exit codes and supports raw fc16", "[psb_factory][cli]") {
    psb::test::VirtualBoard vb;
    vb.setVariantDefaults();
    PtyVirtualBoardServer server(vb);
    REQUIRE(server.start());

    // 1. Device verb without port/topology returns non-zero (using non-existent topology path)
    CHECK(invokeCli({"psb-factory", "-T", "/tmp/psb_nonexistent_topo_12345.toml", "info"},
                    "psb-factory", nullptr) != 0);

    // 2. Write multi-word block via raw fc16 and verify register updates
    const uint16_t startAddr = psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI);
    CHECK(invokeCli({"psb-factory", "-p", server.slavePort(), "-b", "115200", "-i", "1",
                     "raw", "fc16", std::to_string(startAddr),
                     "0x05F5", "0xE100", "0x0000", "0x002A", "0xFFF8"},
                    "psb-factory", nullptr) == 0);
    CHECK(vb.readHoldingReg(startAddr) == 0x05F5u);
    CHECK(vb.readHoldingReg(startAddr + 1) == 0xE100u);
    CHECK(vb.readHoldingReg(startAddr + 3) == 0x002Au);
    CHECK(vb.readHoldingReg(startAddr + 4) == 0xFFF8u);

    // 3. Invalid raw fc16 value (>0xFFFF) returns non-zero
    CHECK(invokeCli({"psb-factory", "-p", server.slavePort(), "-b", "115200", "-i", "1",
                     "raw", "fc16", std::to_string(startAddr), "70000"},
                    "psb-factory", nullptr) != 0);

    // 4. Invalid enum argument returns non-zero
    CHECK(invokeCli({"psb-factory", "-p", server.slavePort(), "-b", "115200", "-i", "1",
                     "system", "mode", "BOGUS"},
                    "psb-factory", nullptr) != 0);

    // 5. Write failure (channel-scoped SoftwareReset / illegal reg) returns non-zero
    const uint16_t chParamActionAddr = psb::reg::chAddr(0, CH_PARAM_ACTION);
    CHECK(invokeCli({"psb-factory", "-p", server.slavePort(), "-b", "115200", "-i", "1",
                     "raw", "fc06", std::to_string(chParamActionAddr),
                     std::to_string(SYS_PARAM_ACTION_SOFTWARE_RESET)},
                    "psb-factory", nullptr) != 0);

    server.stop();
}
#endif
