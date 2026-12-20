// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "calibration_math.h"
#include "calibration_safety.h"
#include "calibration_workflow.h"
#include "dmm_client.h"
#include "psb_serial_bus.h"
#include "register_map.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

constexpr int kMaxRegs = EXT_BLOCK_BASE + EXT_BLOCK_SIZE;

void initHvbArrays(uint16_t* input, uint16_t* holding, int numChannels = 2) {
    std::memset(input, 0, kMaxRegs * sizeof(uint16_t));
    std::memset(holding, 0, kMaxRegs * sizeof(uint16_t));

    input[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input[SYS_VARIANT_ID] = 1; // jw_hvb
    input[SYS_CAPABILITY_FLAGS] = SYS_CAP_AUTOMATIC_MODE | SYS_CAP_ENV_SENSOR | SYS_CAP_CALIBRATION_MODE;
    input[SYS_SUPPORTED_CHANNELS] = static_cast<uint16_t>(numChannels);
    input[SYS_ACTIVE_CHANNEL_MASK] = static_cast<uint16_t>((1u << numChannels) - 1u);
    input[SYS_UPTIME_HI] = 0;
    input[SYS_UPTIME_LO] = 120;
    input[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-12));
    input[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));

    for (int ch = 0; ch < numChannels; ++ch) {
        const uint16_t base = psb::reg::chAddr(ch, 0);
        input[base + CH_CAPABILITY_FLAGS] = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                                            CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
        // Nominal prior coefficients in v4: out ~ 0.03242 DAC/mV, v ~ 0.2400 mV/count, i ~ 1.4901 pA/count.
        psb::reg::uint32ToRegs(32420000U, holding[base + CH_OUTPUT_CAL_K_HI], holding[base + CH_OUTPUT_CAL_K_LO]);
        holding[base + CH_OUTPUT_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-9));
        psb::reg::int32ToRegs(0, holding[base + CH_OUTPUT_CAL_B_HI], holding[base + CH_OUTPUT_CAL_B_LO]);

        psb::reg::uint32ToRegs(240000000U, holding[base + CH_MEASURED_V_CAL_K_HI], holding[base + CH_MEASURED_V_CAL_K_LO]);
        holding[base + CH_MEASURED_V_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-9));
        psb::reg::int32ToRegs(0, holding[base + CH_MEASURED_V_CAL_B_HI], holding[base + CH_MEASURED_V_CAL_B_LO]);

        psb::reg::uint32ToRegs(149010000U, holding[base + CH_MEASURED_I_CAL_K_HI], holding[base + CH_MEASURED_I_CAL_K_LO]);
        holding[base + CH_MEASURED_I_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::int32ToRegs(-1000, holding[base + CH_MEASURED_I_CAL_B_HI], holding[base + CH_MEASURED_I_CAL_B_LO]);
    }
}

void initLvbArrays(uint16_t* input, uint16_t* holding, int numChannels = 10) {
    std::memset(input, 0, kMaxRegs * sizeof(uint16_t));
    std::memset(holding, 0, kMaxRegs * sizeof(uint16_t));

    input[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    input[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    input[SYS_VARIANT_ID] = 2; // jw_lvb
    input[SYS_CAPABILITY_FLAGS] = SYS_CAP_AUTOMATIC_MODE | SYS_CAP_CALIBRATION_MODE;
    input[SYS_SUPPORTED_CHANNELS] = static_cast<uint16_t>(numChannels);
    input[SYS_ACTIVE_CHANNEL_MASK] = static_cast<uint16_t>((1u << numChannels) - 1u);
    input[SYS_UPTIME_HI] = 0;
    input[SYS_UPTIME_LO] = 80;
    input[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3)); // 1 mA/LSB
    input[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));

    for (int ch = 0; ch < numChannels; ++ch) {
        const uint16_t base = psb::reg::chAddr(ch, 0);
        input[base + CH_CAPABILITY_FLAGS] = CH_CAP_OUTPUT_ENABLE | CH_CAP_CURRENT_MEASUREMENT;
        input[base + CH_STATUS_BITS] = psb::ChStatus::OUTPUT_ENABLE_ACTIVE;
        psb::reg::uint32ToRegs(100000000U, holding[base + CH_MEASURED_I_CAL_K_HI], holding[base + CH_MEASURED_I_CAL_K_LO]);
        holding[base + CH_MEASURED_I_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::int32ToRegs(-5, holding[base + CH_MEASURED_I_CAL_B_HI], holding[base + CH_MEASURED_I_CAL_B_LO]);
    }
}

void setInputInt32(uint16_t* input, uint16_t hiAddr, int32_t val) {
    const uint32_t u = static_cast<uint32_t>(val);
    input[hiAddr] = static_cast<uint16_t>((u >> 16) & 0xFFFFu);
    input[hiAddr + 1] = static_cast<uint16_t>(u & 0xFFFFu);
}

class FakeScriptedDmm final : public psb::cal::IDmmClient {
public:
    psb::cal::DmmTransportKind transportKind() const override { return psb::cal::DmmTransportKind::TcpScpi; }
    std::string uri() const override { return "scpi://mock:5025"; }
    bool connect(std::string*) override { m_connected = true; return true; }
    void close() override { m_connected = false; }
    bool isConnected() const override { return m_connected; }
    bool queryIdn(std::string& idnOut, std::string*) override {
        idnOut = "Hantek, HDM3065_2000V_50A, MOCK12345, 2.0.0.6";
        return true;
    }
    bool configureDcVolts(double rangeV, double nplc, std::string*) override {
        configuredRangeV = rangeV;
        configuredNplc = nplc;
        return true;
    }
    bool readDcVolts(double& voltsOut, std::string* err) override {
        if (!nextReadingOk) {
            if (err) *err = "injected DMM error";
            return false;
        }
        voltsOut = nextVolts;
        return true;
    }

    double configuredRangeV = 0.0;
    double configuredNplc = 0.0;
    double nextVolts = 0.0;
    bool nextReadingOk = true;
    bool m_connected = true;
};

#if !defined(_WIN32)
class LocalScpiMockServer {
public:
    double reportedRange = 2000.0;
    bool confQuirk1000V = true;
    std::string errReply = "+0,\"No error\"";
    std::string readReply = "+1.000000E+03";
    std::vector<std::string> rxCmds;

    bool start() {
        m_listenFd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (m_listenFd < 0) return false;
        int yes = 1;
        ::setsockopt(m_listenFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(m_listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }
        socklen_t alen = sizeof(addr);
        ::getsockname(m_listenFd, reinterpret_cast<sockaddr*>(&addr), &alen);
        m_port = ntohs(addr.sin_port);
        if (::listen(m_listenFd, 4) != 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
            return false;
        }
        m_running = true;
        m_thread = std::thread([this]() { run(); });
        return true;
    }

    void stop() {
        m_running = false;
        if (m_listenFd >= 0) {
            ::shutdown(m_listenFd, SHUT_RDWR);
            ::close(m_listenFd);
            m_listenFd = -1;
        }
        if (m_thread.joinable()) m_thread.join();
    }

    ~LocalScpiMockServer() { stop(); }

    uint16_t port() const { return m_port; }

private:
    int m_listenFd = -1;
    uint16_t m_port = 0;
    std::atomic<bool> m_running{false};
    std::thread m_thread;

    void run() {
        while (m_running) {
            struct pollfd pfd{m_listenFd, POLLIN, 0};
            if (::poll(&pfd, 1, 50) <= 0) continue;
            int cli = ::accept(m_listenFd, nullptr, nullptr);
            if (cli < 0) continue;
            std::string buf;
            char tmp[512];
            while (m_running) {
                struct pollfd cp{cli, POLLIN, 0};
                if (::poll(&cp, 1, 50) <= 0) continue;
                const ssize_t n = ::recv(cli, tmp, sizeof(tmp), 0);
                if (n <= 0) break;
                buf.append(tmp, static_cast<size_t>(n));
                size_t nl;
                while ((nl = buf.find('\n')) != std::string::npos) {
                    std::string cmd = buf.substr(0, nl);
                    if (!cmd.empty() && cmd.back() == '\r') cmd.pop_back();
                    buf.erase(0, nl + 1);
                    rxCmds.push_back(cmd);

                    std::string reply;
                    if (cmd == "*IDN?") {
                        reply = "Hantek, HDM3065_2000V_50A, CN2515013002455, 2.0.0.6\n";
                    } else if (cmd == "SYST:ERR?") {
                        reply = errReply + "\n";
                    } else if (cmd == "CONF?") {
                        reply = confQuirk1000V ? "\"VOLT +1.000000E+03,+1.000000E-03\"\n"
                                               : "\"VOLT +2.000000E+03,+1.000000E-03\"\n";
                    } else if (cmd == "SENS:VOLT:DC:RANG?") {
                        char rbuf[64];
                        std::snprintf(rbuf, sizeof(rbuf), "%+.6E\n", reportedRange);
                        reply = rbuf;
                    } else if (cmd == "READ?") {
                        reply = readReply + "\n";
                    }
                    if (!reply.empty()) {
                        (void)::send(cli, reply.data(), reply.size(), 0);
                    }
                }
            }
            ::close(cli);
        }
    }
};
#endif

} // namespace

TEST_CASE("USBTMC IVI-6.2 header encoding, padding, and validation", "[psb_calibration][usbtmc]") {
    SECTION("DEV_DEP_MSG_OUT header and 4-byte alignment padding") {
        auto pkt = psb::cal::buildUsbtmcDevDepMsgOut(0x05, "*IDN?\n");
        REQUIRE(pkt.size() == 20); // 12 header + 6 bytes + 2 pad bytes
        CHECK(pkt[0] == 0x01);
        CHECK(pkt[1] == 0x05);
        CHECK(pkt[2] == static_cast<uint8_t>(~0x05));
        CHECK(pkt[3] == 0x00);
        CHECK(pkt[4] == 6);
        CHECK(pkt[5] == 0);
        CHECK(pkt[6] == 0);
        CHECK(pkt[7] == 0);
        CHECK(pkt[8] == 0x01); // EOM
        CHECK(std::memcmp(pkt.data() + 12, "*IDN?\n", 6) == 0);
        CHECK(pkt[18] == 0);
        CHECK(pkt[19] == 0);
    }

    SECTION("REQUEST_DEV_DEP_MSG_IN header") {
        auto req = psb::cal::buildUsbtmcReqDevDepMsgIn(0x2A, 4096, '\n', true);
        REQUIRE(req.size() == 12);
        CHECK(req[0] == 0x02);
        CHECK(req[1] == 0x2A);
        CHECK(req[2] == static_cast<uint8_t>(~0x2A));
        CHECK(req[4] == 0x00);
        CHECK(req[5] == 0x10); // 4096 = 0x1000
        CHECK(req[8] == 0x02);
        CHECK(req[9] == '\n');
    }

    SECTION("DEV_DEP_MSG_IN multi-chunk reassembly and error rejection") {
        // Chunk 1 (EOM=0)
        std::vector<uint8_t> c1 = {0x02, 0x01, 0xFE, 0x00, 7, 0, 0, 0, 0x00, 0, 0, 0};
        const std::string p1 = "Hantek,";
        c1.insert(c1.end(), p1.begin(), p1.end());
        std::string out1;
        bool eom1 = true;
        REQUIRE(psb::cal::parseUsbtmcDevDepMsgIn(c1.data(), c1.size(), 0x01, out1, eom1));
        CHECK(out1 == "Hantek,");
        CHECK_FALSE(eom1);

        // Chunk 2 (EOM=1)
        std::vector<uint8_t> c2 = {0x02, 0x02, 0xFD, 0x00, 9, 0, 0, 0, 0x01, 0, 0, 0};
        const std::string p2 = " HDM3065\n";
        c2.insert(c2.end(), p2.begin(), p2.end());
        c2.resize(24, 0x00); // 4-byte USB pad ignored via TransferSize
        std::string out2;
        bool eom2 = false;
        REQUIRE(psb::cal::parseUsbtmcDevDepMsgIn(c2.data(), c2.size(), 0x02, out2, eom2));
        CHECK(out2 == " HDM3065\n");
        CHECK(eom2);
        CHECK(out1 + out2 == "Hantek, HDM3065\n");

        // Reject bTagInverse mismatch
        c2[2] = 0x00;
        std::string err;
        CHECK_FALSE(psb::cal::parseUsbtmcDevDepMsgIn(c2.data(), c2.size(), 0x02, out2, eom2, &err));

        // Reject truncated payload (TransferSize > len - 12)
        c2[2] = 0xFD;
        c2[4] = 99;
        CHECK_FALSE(psb::cal::parseUsbtmcDevDepMsgIn(c2.data(), c2.size(), 0x02, out2, eom2, &err));
    }
}

#if !defined(_WIN32)
TEST_CASE("ScpiTcpDmmClient verifies HDM3065 2000V range quirk and overload guards", "[psb_calibration][dmm]") {
    LocalScpiMockServer srv;
    REQUIRE(srv.start());

    psb::cal::DmmClientConfig cfg;
    cfg.timeoutMs = 2000;
    cfg.writeSettleMs = 0;

    std::string err;
    auto dmm = psb::cal::createDmmClient("scpi://127.0.0.1:" + std::to_string(srv.port()), cfg, {}, &err);
    REQUIRE(dmm != nullptr);
    REQUIRE(dmm->connect(&err));

    std::string idn;
    REQUIRE(dmm->queryIdn(idn, &err));
    CHECK(idn.find("HDM3065_2000V_50A") != std::string::npos);

    SECTION("Happy path with CONF? 1000V quirk and SENS:VOLT:DC:RANG? == 2000V") {
        srv.reportedRange = 2000.0;
        REQUIRE(dmm->configureDcVolts(2000.0, 10.0, &err));
        srv.readReply = "+1.234560E+03";
        double v = 0.0;
        REQUIRE(dmm->readDcVolts(v, &err));
        CHECK(v == Catch::Approx(1234.56));
    }

    SECTION("Rejects 1000 V range when 2000 V was requested") {
        srv.reportedRange = 1000.0;
        CHECK_FALSE(dmm->configureDcVolts(2000.0, 10.0, &err));
        CHECK(err.find("2000") != std::string::npos);
    }

    SECTION("Rejects non-zero SYST:ERR? and overload READ?") {
        srv.errReply = "-113,\"Undefined header\"";
        CHECK_FALSE(dmm->configureDcVolts(2000.0, 10.0, &err));
        srv.errReply = "+0,\"No error\"";
        srv.reportedRange = 2000.0;
        REQUIRE(dmm->configureDcVolts(2000.0, 10.0, &err));
        srv.readReply = "+9.900000E+37";
        double v = 0.0;
        CHECK_FALSE(dmm->readDcVolts(v, &err));
    }

    dmm->close();
    srv.stop();
}
#endif

TEST_CASE("jw_hvb 2-step instrumental workflow cancels 25.12 MOhm droop cleanly", "[psb_calibration][hvb]") {
    uint16_t input[kMaxRegs];
    uint16_t holding[kMaxRegs];
    initHvbArrays(input, holding, 2);
    // Start in Normal mode (uptime 120 s) so Step 1 exercises Calibration Mode unlock.
    input[SYS_ACTIVE_OPERATING_MODE] = static_cast<uint16_t>(psb::OpMode::Normal);

    auto bus = std::make_shared<psb::PsbSerialBus>();
    psb::PsbBoardSession session(bus, 1);
    session.attachTestArrays(input, holding, kMaxRegs);

    // Physical plant model:
    //   Unloaded V(DAC) = DAC * 0.03084 V + 0.2 V (so 1000 V -> DAC ~32420)
    //   Step 1 with HDM3065 25.12 MOhm / 400 kOhm droop: V_TP4 = V_unloaded * (25.12 / 25.52) = -1.5674%
    //   ADC V_raw = V_TP4 / (2.400e-4 V/count) + 1500 (since v_cal_k=2400, exp=-6 -> 2.4e-3 in 0.1 V/count = 2.4e-4 V/count)
    //   ADC I_raw(unloaded) = 23 LSB / 1.4901e-2 ~ +1543 raw -> true i_cal_b should be -23!
    constexpr double kDmmDroop = 25.12 / 25.52;
    constexpr double kTrueAdcSlopeVPerCount = 2.400e-4; // 0.24 mV/count -> ~7.5e6 raw at 1800 V
    constexpr double kAdcOffset = 1500.0;

    FakeScriptedDmm dmm;
    dmm.nextVolts = 0.0;

    psb::cal::HvbCalibrationConfig cfg;
    cfg.samplesPerPoint = {3, 3, 3, 3, 3};
    cfg.settleTimeoutMs = 0;
    cfg.settlePollMs = 0;
    cfg.settleStableCount = 0;
    cfg.interSampleMs = 0;
    cfg.rampDownStepMs = 0;

    bool dmmAttached = true;
    bool realLoadInStep2 = false;
    cfg.onBeforeSample = [&](int ch, int, uint16_t dacCode) {
        input[SYS_ACTIVE_OPERATING_MODE] = static_cast<uint16_t>(psb::OpMode::Calibration);
        const double vUnloaded = dacCode * 0.03084 + 0.2;
        const double vTp4 = dmmAttached ? (vUnloaded * kDmmDroop) : vUnloaded;
        const int32_t rawV = static_cast<int32_t>(std::llround((vTp4 - 0.0) / kTrueAdcSlopeVPerCount + kAdcOffset));
        // Unloaded zero current offset gives calibrated +2300 pA (+2.3 nA) -> i_cal_b = -2300.
        const int32_t rawI = realLoadInStep2 ? 5000000 : static_cast<int32_t>(std::llround(2300.0 / 1.4901));
        setInputInt32(input, psb::reg::chAddr(ch, CH_RAW_ADC_VOLTAGE_HI), rawV);
        setInputInt32(input, psb::reg::chAddr(ch, CH_RAW_ADC_CURRENT_HI), rawI);
        dmm.nextVolts = vTp4;
    };

    SECTION("Full CH0 2-step calibration preserves i_cal_k and verifies disconnect guard") {
        // Step 1 with 25.12 MOhm DMM attached
        dmmAttached = true;
        auto s1 = psb::cal::runHvbStep1MeasV(session, dmm, 0, cfg);
        INFO("s1.error=" << s1.error);
        REQUIRE(s1.ok);
        REQUIRE(s1.committed);
        CHECK(s1.fit.maxResidualV < 0.05);
        CHECK(dmm.configuredRangeV == Catch::Approx(2000.0));
        CHECK(dmm.configuredNplc == Catch::Approx(10.0));
        // DAC should be stepped back down to 0 and disabled after Step 1
        CHECK(holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] == 0);
        CHECK(holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] == 0);
        REQUIRE(s1.rampDownDacCodes.size() >= 4);
        CHECK(s1.rampDownDacCodes.back() == 0);

        // Disconnect guard rejects if probe is still live (> 5 V)
        dmm.nextVolts = 12.4;
        double actualV = 0.0;
        std::string barErr;
        CHECK_FALSE(psb::cal::verifyDmmDisconnected(dmm, cfg.dmmDisconnectMaxV, actualV, &barErr));
        CHECK(actualV == Catch::Approx(12.4));

        // Probe removed
        dmm.nextVolts = 0.02;
        REQUIRE(psb::cal::verifyDmmDisconnected(dmm, cfg.dmmDisconnectMaxV, actualV, &barErr));

        // Step 2 unloaded
        dmmAttached = false;
        realLoadInStep2 = false;
        auto s2 = psb::cal::runHvbStep2UnloadedOutAndIOffset(session, 0, cfg);
        INFO("s2.error=" << s2.error);
        REQUIRE(s2.ok);
        REQUIRE(s2.committedOut);
        REQUIRE(s2.committedIB);
        CHECK(s2.outFit.maxResidualV < 0.05);
        CHECK(s2.iFit.iB == -2301);
        // i_cal_k MUST remain untouched at 149010000e-8!
        CHECK(psb::reg::uint32FromRegs(holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K_HI)],
                                       holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K_LO)]) == 149010000U);
        CHECK(static_cast<int16_t>(holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K_EXP)]) == -8);
        CHECK(psb::reg::int32FromRegs(holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_HI)],
                                      holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_LO)]) == -2301);

        // Verify droop cancellation: new out_cal converts 1000.0 V (1000000 mV) unloaded without -1.57% error!
        const uint16_t code1000 = psb::cal::dacCodeForVoltageRaw(
            1000000.0, s2.outFit.coeffs.k, s2.outFit.coeffs.kExp, s2.outFit.coeffs.b);
        const double vPredictedUnloaded = code1000 * 0.03084 + 0.2;
        CHECK(vPredictedUnloaded == Catch::Approx(1000.0).margin(0.5));
    }

    SECTION("Step 2 rejects attached real load without overwriting out_cal or i_cal_b") {
        dmmAttached = true;
        auto s1Check = psb::cal::runHvbStep1MeasV(session, dmm, 0, cfg);
        INFO("s1Check.error=" << s1Check.error);
        REQUIRE(s1Check.ok);

        const uint32_t prevOutK = psb::reg::uint32FromRegs(
            holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI)],
            holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)]);
        const int32_t prevIB = psb::reg::int32FromRegs(
            holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_HI)],
            holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_LO)]);

        dmmAttached = false;
        realLoadInStep2 = true;
        auto s2 = psb::cal::runHvbStep2UnloadedOutAndIOffset(session, 0, cfg);
        CHECK_FALSE(s2.ok);
        CHECK_FALSE(s2.committedOut);
        CHECK_FALSE(s2.committedIB);
        CHECK(s2.error.find("real load suspected") != std::string::npos);
        CHECK(psb::reg::uint32FromRegs(holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI)],
                                       holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)]) == prevOutK);
        CHECK(psb::reg::int32FromRegs(holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_HI)],
                                      holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_LO)]) == prevIB);
    }

    SECTION("Mid-sweep abortFlag executes stepped reverse ramp-down to 0 V OFF") {
        std::atomic<bool> abortFlag{false};
        cfg.onBeforeSample = [&](int ch, int stepIdx, uint16_t dacCode) {
            input[SYS_ACTIVE_OPERATING_MODE] = static_cast<uint16_t>(psb::OpMode::Calibration);
            setInputInt32(input, psb::reg::chAddr(ch, CH_RAW_ADC_VOLTAGE_HI), dacCode * 100);
            setInputInt32(input, psb::reg::chAddr(ch, CH_RAW_ADC_CURRENT_HI), 0);
            dmm.nextVolts = dacCode * 0.03084;
            if (stepIdx == 2) {
                abortFlag.store(true);
            }
        };
        auto s1 = psb::cal::runHvbStep1MeasV(session, dmm, 0, cfg, &abortFlag);
        CHECK_FALSE(s1.ok);
        CHECK(s1.aborted);
        CHECK_FALSE(s1.committed);
        REQUIRE(s1.visitedDacCodes.size() == 3);
        REQUIRE(s1.rampDownDacCodes.size() == 3); // visited[1], visited[0], 0
        CHECK(s1.rampDownDacCodes[0] == s1.visitedDacCodes[1]);
        CHECK(s1.rampDownDacCodes[1] == s1.visitedDacCodes[0]);
        CHECK(s1.rampDownDacCodes[2] == 0);
        CHECK(holding[psb::reg::chAddr(0, CH_CAL_DAC_CODE)] == 0);
        CHECK(holding[psb::reg::chAddr(0, CH_CAL_OUTPUT_ENABLE)] == 0);
    }

    SECTION("Unloaded jw_hvb fallback self-cal updates meas-v and i_cal_b while preserving out_cal and i_cal_k") {
        const uint32_t origOutK = psb::reg::uint32FromRegs(
            holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI)],
            holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)]);
        dmmAttached = false;
        realLoadInStep2 = false;
        auto sc = psb::cal::runHvbSelfCalChannel(session, 0, cfg);
        INFO("sc.error=" << sc.error);
        REQUIRE(sc.ok);
        CHECK(sc.committedMeasV);
        CHECK(sc.committedIB);
        CHECK(sc.iFit.iB == -2301);
        CHECK(psb::reg::uint32FromRegs(holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_HI)],
                                       holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)]) == origOutK);
        CHECK(psb::reg::uint32FromRegs(holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K_HI)],
                                       holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K_LO)]) == 149010000U);

        realLoadInStep2 = true;
        auto scFail = psb::cal::runHvbSelfCalChannel(session, 0, cfg);
        CHECK_FALSE(scFail.ok);
        CHECK_FALSE(scFail.committedMeasV);
        CHECK_FALSE(scFail.committedIB);
    }
}

TEST_CASE("jw_lvb 10-channel relay-ON zero-offset workflow and real-load guard", "[psb_calibration][lvb]") {
    uint16_t input[kMaxRegs];
    uint16_t holding[kMaxRegs];
    initLvbArrays(input, holding, 10);

    auto bus = std::make_shared<psb::PsbSerialBus>();
    psb::PsbBoardSession session(bus, 2);
    session.attachTestArrays(input, holding, kMaxRegs);

    psb::cal::LvbCalibrationConfig cfg;
    cfg.samplesPerChannel = 6;
    cfg.interSampleMs = 0;

    SECTION("Happy path calibrates all 10 unloaded channels and exits Cal mode") {
        cfg.onBeforeSample = [&](int ch, int s) {
            // Simulate zero-load ACS712 offset of +(ch + 2) mA with +-1 mA noise
            const int32_t sampleMa = static_cast<int32_t>((ch + 2) + ((s % 2 == 0) ? 1 : -1));
            setInputInt32(input, psb::reg::chAddr(ch, CH_MEASURED_CURRENT_HI), sampleMa);
        };
        auto out = psb::cal::runLvbSelfCalWorkflow(session, cfg);
        REQUIRE(out.ok);
        REQUIRE(out.channels.size() == 10);
        for (int ch = 0; ch < 10; ++ch) {
            CHECK_FALSE(out.channels[ch].skipped);
            CHECK(out.channels[ch].committed);
            // bOld = -5, mean = +(ch + 2) -> bNew = -5 - (ch + 2)
            CHECK(out.channels[ch].bNew == static_cast<int32_t>(-5 - (ch + 2)));
            CHECK(psb::reg::int32FromRegs(holding[psb::reg::chAddr(ch, CH_MEASURED_I_CAL_B_HI)],
                                          holding[psb::reg::chAddr(ch, CH_MEASURED_I_CAL_B_LO)]) ==
                  static_cast<int32_t>(-5 - (ch + 2)));
        }
        CHECK(holding[EXT_BLOCK_BASE + EXT_CAL_EXIT] == 1);
    }

    SECTION("Real load guard rejects steady >= 150 mA low-noise current") {
        cfg.channels = {0, 1};
        cfg.onBeforeSample = [&](int ch, int s) {
            if (ch == 0) {
                // Steady 280 mA real load (+-2 mA noise, relNoise < 0.01) -> SKIP!
                setInputInt32(input, psb::reg::chAddr(ch, CH_MEASURED_CURRENT_HI), 280 + (s % 3));
            } else {
                setInputInt32(input, psb::reg::chAddr(ch, CH_MEASURED_CURRENT_HI), 4);
            }
        };
        auto out = psb::cal::runLvbSelfCalWorkflow(session, cfg);
        REQUIRE(out.ok);
        REQUIRE(out.channels.size() == 2);
        CHECK(out.channels[0].skipped);
        CHECK_FALSE(out.channels[0].committed);
        CHECK(out.channels[0].skipReason.find("real load") != std::string::npos);
        CHECK(psb::reg::int32FromRegs(holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_HI)],
                                      holding[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B_LO)]) == -5);
        CHECK_FALSE(out.channels[1].skipped);
        CHECK(out.channels[1].committed);
    }
}

TEST_CASE("Closed-loop self-test verifies soft reboot, NVS readback, 1G/2G load, and FAIL capture", "[psb_calibration][selftest]") {
    uint16_t input[kMaxRegs];
    uint16_t holding[kMaxRegs];
    initHvbArrays(input, holding, 2);

    auto bus = std::make_shared<psb::PsbSerialBus>();
    psb::PsbBoardSession session(bus, 1);
    session.attachTestArrays(input, holding, kMaxRegs);

    psb::cal::ChannelCalTriplet ch0{}, ch1{};
    REQUIRE(psb::cal::readChannelCalTriplet(session, 0, ch0));
    REQUIRE(psb::cal::readChannelCalTriplet(session, 1, ch1));

    psb::cal::ClosedLoopSelfTestConfig cfg;
    cfg.isHvb = true;
    cfg.instrumentalMode = true;
    cfg.channels = {0, 1};
    cfg.expectedCal[0] = ch0;
    cfg.expectedCal[1] = ch1;
    cfg.loadOhmsPerChannel[0] = 1e9;
    cfg.loadOhmsPerChannel[1] = 2e9;
    cfg.verifyVoltagesV = {600.0, 1200.0, 1800.0};
    cfg.rampWaitTimeoutMs = 50;
    cfg.rampPollMs = 0;
    cfg.verifySettleMs = 0;
    cfg.rebootPollTimeoutMs = 200;
    cfg.rebootPollMs = 0;

    cfg.onTriggerReboot = [&](psb::PsbBoardSession&) {
        input[SYS_UPTIME_HI] = 0;
        input[SYS_UPTIME_LO] = 2; // Reset from 120s -> 2s
        input[SYS_ACTIVE_OPERATING_MODE] = static_cast<uint16_t>(psb::OpMode::Normal);
        return true;
    };

    SECTION("Happy path: 18/18 NVS match, 1G/2G load within +-7%, safe 0V discharge") {
        cfg.onNormalStep = [&](int ch, double targetV) {
            const double rLoad = cfg.loadOhmsPerChannel[ch];
            const double measV = targetV + ((ch == 0) ? 0.5 : -0.4);
            const double measIA = (measV / rLoad) * 1.02; // +2% within +-7%
            const uint16_t base = psb::reg::chAddr(ch, 0);
            setInputInt32(input, base + CH_MEASURED_VOLTAGE_HI, psb::reg::voltageFromV(measV, -3));
            setInputInt32(input, base + CH_MEASURED_CURRENT_HI, psb::reg::currentFromA(measIA, -12));
            input[base + CH_STATUS_BITS] = psb::ChStatus::OUTPUT_ENABLE_ACTIVE;
        };
        cfg.onBeforeSafeDischargeCheck = [&]() {
            for (int ch : {0, 1}) {
                const uint16_t base = psb::reg::chAddr(ch, 0);
                input[base + CH_STATUS_BITS] = 0;
                setInputInt32(input, base + CH_MEASURED_VOLTAGE_HI, 0);
                setInputInt32(input, base + CH_MEASURED_CURRENT_HI, 0);
            }
        };

        auto report = psb::cal::runClosedLoopSelfTest(session, cfg);
        CHECK(report.overallPass);
        CHECK(report.rebootOk);
        CHECK(report.nvsReadbackOk);
        CHECK(report.nvsFieldsChecked == 18);
        CHECK(report.nvsFieldsMatched == 18);
        CHECK(report.functionalOk);
        CHECK(report.safeDischargeOk);
        CHECK(report.channelResults.size() == 2);
    }

    SECTION("Failure path captures NVS mismatch and out-of-spec load current cleanly") {
        // Corrupt CH0 NVS output K after "reboot" and inject +15% load current error on CH1
        cfg.onTriggerReboot = [&](psb::PsbBoardSession&) {
            input[SYS_UPTIME_LO] = 2;
            input[SYS_ACTIVE_OPERATING_MODE] = static_cast<uint16_t>(psb::OpMode::Normal);
            holding[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_LO)] += 7;
            return true;
        };
        cfg.onNormalStep = [&](int ch, double targetV) {
            const double rLoad = cfg.loadOhmsPerChannel[ch];
            const double factor = (ch == 1) ? 1.15 : 1.01;
            const double measIA = (targetV / rLoad) * factor;
            const uint16_t base = psb::reg::chAddr(ch, 0);
            setInputInt32(input, base + CH_MEASURED_VOLTAGE_HI, psb::reg::voltageFromV(targetV, -3));
            setInputInt32(input, base + CH_MEASURED_CURRENT_HI, psb::reg::currentFromA(measIA, -12));
            input[base + CH_STATUS_BITS] = psb::ChStatus::OUTPUT_ENABLE_ACTIVE;
        };
        cfg.onBeforeSafeDischargeCheck = [&]() {
            for (int ch : {0, 1}) {
                const uint16_t base = psb::reg::chAddr(ch, 0);
                input[base + CH_STATUS_BITS] = 0;
                setInputInt32(input, base + CH_MEASURED_VOLTAGE_HI, 0);
            }
        };

        auto report = psb::cal::runClosedLoopSelfTest(session, cfg);
        CHECK_FALSE(report.overallPass);
        CHECK(report.rebootOk);
        CHECK_FALSE(report.nvsReadbackOk);
        CHECK_FALSE(report.nvsMismatches.empty());
        CHECK_FALSE(report.functionalOk);
        REQUIRE(report.channelResults.size() == 2);
        CHECK(report.channelResults[0].pass);
        CHECK_FALSE(report.channelResults[1].pass);
        CHECK(report.safeDischargeOk);
    }

    SECTION("Abort during functional verify still executes safe discharge") {
        std::atomic<bool> abortFlag{false};
        cfg.onNormalStep = [&](int ch, double targetV) {
            const uint16_t base = psb::reg::chAddr(ch, 0);
            setInputInt32(input, base + CH_MEASURED_VOLTAGE_HI, psb::reg::voltageFromV(targetV, -3));
            input[base + CH_STATUS_BITS] = psb::ChStatus::OUTPUT_ENABLE_ACTIVE;
            abortFlag.store(true);
        };
        cfg.onBeforeSafeDischargeCheck = [&]() {
            for (int ch : {0, 1}) {
                const uint16_t base = psb::reg::chAddr(ch, 0);
                input[base + CH_STATUS_BITS] = 0;
                setInputInt32(input, base + CH_MEASURED_VOLTAGE_HI, 0);
                setInputInt32(input, base + CH_MEASURED_CURRENT_HI, 0);
            }
        };

        auto report = psb::cal::runClosedLoopSelfTest(session, cfg, &abortFlag);
        CHECK(report.aborted);
        CHECK_FALSE(report.overallPass);
        CHECK(report.safeDischargeOk);
    }
}
