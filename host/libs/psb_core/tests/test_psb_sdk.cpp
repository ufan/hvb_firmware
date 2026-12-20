// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "psb/psb.h"

#include "bus_scanner.h"
#include "psb_board_session.h"
#include "register_map.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Mock stephane/libmodbus v3.1.x C API for testing LibmodbusTransport hardening
// without opening hardware ports or linking system libmodbus into psb_sdk_tests.
#define PSB_NO_AUTO_MODBUS_INCLUDE 1
#define PSB_LIBMODBUS_V31_TIMEOUT 1
#define PSB_LIBMODBUS_HAS_GET_SLAVE 1

struct _modbus {
    int slave = 5;
    uint32_t respSec = 1;
    uint32_t respUsec = 500000;
    int lastFc = 0;
    int lastAddr = -1;
    int lastCount = 0;
    uint16_t lastSingleVal = 0;
    std::vector<uint16_t> lastMultiVals;
    bool failNextIo = false;
    int failErrno = EIO;
    int setSlaveCalls = 0;
    int setTimeoutCalls = 0;
};
using modbus_t = struct _modbus;

inline int modbus_get_slave(modbus_t* ctx) { return ctx ? ctx->slave : -1; }
inline int modbus_set_slave(modbus_t* ctx, int slave) {
    if (!ctx || slave < 0 || slave > 247) {
        errno = EINVAL;
        return -1;
    }
    ctx->slave = slave;
    ++ctx->setSlaveCalls;
    return 0;
}
inline int modbus_get_response_timeout(modbus_t* ctx, uint32_t* sec, uint32_t* usec) {
    if (!ctx || !sec || !usec) {
        errno = EINVAL;
        return -1;
    }
    *sec = ctx->respSec;
    *usec = ctx->respUsec;
    return 0;
}
inline int modbus_set_response_timeout(modbus_t* ctx, uint32_t sec, uint32_t usec) {
    if (!ctx || usec >= 1000000u || (sec == 0 && usec == 0)) {
        errno = EINVAL;
        return -1;
    }
    ctx->respSec = sec;
    ctx->respUsec = usec;
    ++ctx->setTimeoutCalls;
    return 0;
}
inline int modbus_read_input_registers(modbus_t* ctx, int addr, int nb, uint16_t* dest) {
    ctx->lastFc = 4;
    ctx->lastAddr = addr;
    ctx->lastCount = nb;
    if (ctx->failNextIo) {
        ctx->failNextIo = false;
        errno = ctx->failErrno;
        return -1;
    }
    for (int i = 0; i < nb; ++i) {
        dest[i] = static_cast<uint16_t>(0x1000u + addr + i);
    }
    return nb;
}
inline int modbus_read_registers(modbus_t* ctx, int addr, int nb, uint16_t* dest) {
    ctx->lastFc = 3;
    ctx->lastAddr = addr;
    ctx->lastCount = nb;
    if (ctx->failNextIo) {
        ctx->failNextIo = false;
        errno = ctx->failErrno;
        return -1;
    }
    for (int i = 0; i < nb; ++i) {
        dest[i] = static_cast<uint16_t>(0x2000u + addr + i);
    }
    return nb;
}
inline int modbus_write_register(modbus_t* ctx, int addr, const uint16_t value) {
    ctx->lastFc = 6;
    ctx->lastAddr = addr;
    ctx->lastCount = 1;
    ctx->lastSingleVal = value;
    if (ctx->failNextIo) {
        ctx->failNextIo = false;
        errno = ctx->failErrno;
        return -1;
    }
    return 1;
}
inline int modbus_write_registers(modbus_t* ctx, int addr, int nb, const uint16_t* src) {
    ctx->lastFc = 16;
    ctx->lastAddr = addr;
    ctx->lastCount = nb;
    ctx->lastMultiVals.assign(src, src + nb);
    if (ctx->failNextIo) {
        ctx->failNextIo = false;
        errno = ctx->failErrno;
        return -1;
    }
    return nb;
}
inline const char* modbus_strerror(int errnum) {
    return std::strerror(errnum);
}

#include "psb/transport/libmodbus_transport.h"

namespace {

// Ensure libmodbus_transport.h does not leak global OFF/ON/FALSE/TRUE macros.
enum MacroHygieneCheck { OFF = 0, ON = 1, FALSE = 0, TRUE = 1 };

void populateHvbSlave(psb::MemoryModbusTransport& mem, int slaveId, psb::OpMode mode = psb::OpMode::Normal) {
    mem.addSlave(slaveId);
    const uint16_t s = psb::reg::sysAddr(0);
    mem.setInputReg(slaveId, s + SYS_PROTOCOL_MAJOR, VC_PROTOCOL_MAJOR);
    mem.setInputReg(slaveId, s + SYS_PROTOCOL_MINOR, VC_PROTOCOL_MINOR);
    mem.setInputReg(slaveId, s + SYS_VARIANT_ID, 1); // jw_hvb
    mem.setInputReg(slaveId, s + SYS_BOARD_HW_REVISION, 1); // rev B
    mem.setInputReg(slaveId, s + SYS_CAPABILITY_FLAGS,
                    SYS_CAP_AUTOMATIC_MODE | SYS_CAP_ENV_SENSOR |
                    SYS_CAP_CALIBRATION_MODE | SYS_CAP_EXT_ENV_SENSOR);
    mem.setInputReg(slaveId, s + SYS_SUPPORTED_CHANNELS, 2);
    mem.setInputReg(slaveId, s + SYS_ACTIVE_CHANNEL_MASK, 0x0003);
    mem.setInputReg(slaveId, s + SYS_BOARD_TEMPERATURE, static_cast<uint16_t>(254)); // 25.4 C
    mem.setInputReg(slaveId, s + SYS_BOARD_HUMIDITY, 412); // 41.2 %RH
    mem.setInputReg32(slaveId, s + SYS_UPTIME_HI, 12345u);
    mem.setInputReg32(slaveId, s + SYS_FW_VERSION_HI, (4u << 24) | (0u << 16) | 7u);
    mem.setInputReg(slaveId, s + SYS_ACTIVE_OPERATING_MODE, static_cast<uint16_t>(mode));
    mem.setInputReg(slaveId, s + SYS_CURRENT_UNIT_EXP, static_cast<uint16_t>(static_cast<int16_t>(-12)));
    mem.setInputReg(slaveId, s + SYS_VOLTAGE_UNIT_EXP, static_cast<uint16_t>(static_cast<int16_t>(-3)));
    mem.setInputReg(slaveId, s + SYS_EXT_ENV_TEMPERATURE, static_cast<uint16_t>(221)); // 22.1 C
    mem.setInputReg(slaveId, s + SYS_EXT_ENV_HUMIDITY, 385); // 38.5 %RH
    mem.setInputReg(slaveId, s + SYS_EXT_ENV_PRESSURE, 10132); // 1013.2 hPa
    mem.setInputReg(slaveId, s + SYS_EXT_ENV_STATUS, EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID);
    mem.setHoldingReg(slaveId, s + SYS_EXT_ENV_POLL_INTERVAL, 5);

    const uint16_t hvbCaps = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                             CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT |
                             CH_CAP_HARDWARE_STATUS;
    for (int ch = 0; ch < 2; ++ch) {
        const uint16_t c = psb::reg::chAddr(ch, 0);
        mem.setInputReg(slaveId, c + CH_CAPABILITY_FLAGS, hvbCaps);
        mem.setInputReg(slaveId, c + CH_STATUS_BITS,
                        CH_STATUS_OUTPUT_ENABLE_ACTIVE | CH_STATUS_OUTPUT_DRIVE_NONZERO);
        mem.setInputReg32Signed(slaveId, c + CH_OPER_TARGET_VOLTAGE_HI, 800000); // 800.000 V
        mem.setInputReg32Signed(slaveId, c + CH_MEASURED_VOLTAGE_HI, ch == 0 ? 799950 : 400125);
        mem.setInputReg32Signed(slaveId, c + CH_RAW_ADC_VOLTAGE_HI, 123456);
        mem.setInputReg32Signed(slaveId, c + CH_MEASURED_CURRENT_HI, ch == 0 ? 800000 : 200000); // 800 nA / 200 nA
        mem.setInputReg32Signed(slaveId, c + CH_RAW_ADC_CURRENT_HI, -654321);
        mem.setHoldingReg32Signed(slaveId, c + CH_CFG_TARGET_VOLTAGE_HI, 800000);
        mem.setHoldingReg32(slaveId, c + CH_RAMP_UP_STEP_HI, 25000u); // 25.0 V
        mem.setHoldingReg(slaveId, c + CH_RAMP_UP_INTERVAL, 2); // 2 s
        mem.setHoldingReg(slaveId, c + CH_RAMP_DOWN_INTERVAL, 3); // 3 s
        mem.setHoldingReg32(slaveId, c + CH_RAMP_DOWN_STEP_HI, 50000u); // 50.0 V
        mem.setHoldingReg(slaveId, c + CH_CURRENT_SAFE_BAND_PCT, 15);
    }
}

void populateMixedLvbSlave(psb::MemoryModbusTransport& mem, int slaveId) {
    mem.addSlave(slaveId);
    const uint16_t s = psb::reg::sysAddr(0);
    mem.setInputReg(slaveId, s + SYS_PROTOCOL_MAJOR, VC_PROTOCOL_MAJOR);
    mem.setInputReg(slaveId, s + SYS_PROTOCOL_MINOR, VC_PROTOCOL_MINOR);
    mem.setInputReg(slaveId, s + SYS_VARIANT_ID, 2); // jw_lvb
    mem.setInputReg(slaveId, s + SYS_CAPABILITY_FLAGS, SYS_CAP_CALIBRATION_MODE);
    mem.setInputReg(slaveId, s + SYS_SUPPORTED_CHANNELS, 2);
    mem.setInputReg(slaveId, s + SYS_CURRENT_UNIT_EXP, static_cast<uint16_t>(static_cast<int16_t>(-6))); // 1 uA
    mem.setInputReg(slaveId, s + SYS_VOLTAGE_UNIT_EXP, static_cast<uint16_t>(static_cast<int16_t>(-3))); // 1 mV

    // CH0 fixed-voltage output (no CH_CAP_RAW_OUTPUT_DRIVE)
    const uint16_t c0 = psb::reg::chAddr(0, 0);
    mem.setInputReg(slaveId, c0 + CH_CAPABILITY_FLAGS, CH_CAP_OUTPUT_ENABLE | CH_CAP_VOLTAGE_MEASUREMENT);
    mem.setInputReg(slaveId, c0 + CH_STATUS_BITS, CH_STATUS_OUTPUT_ENABLE_ACTIVE);
    mem.setHoldingReg(slaveId, c0 + CH_CFG_OUTPUT_ENABLED, 1);

    // CH1 adjustable output
    const uint16_t c1 = psb::reg::chAddr(1, 0);
    mem.setInputReg(slaveId, c1 + CH_CAPABILITY_FLAGS,
                    CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE | CH_CAP_VOLTAGE_MEASUREMENT);
    mem.setInputReg(slaveId, c1 + CH_STATUS_BITS, 0);
}

} // namespace

TEST_CASE("PsbBoard SI read/write parity on Protocol v4.0 jw_hvb@B and mixed jw_lvb", "[psb_sdk]") {
    auto mem = std::make_shared<psb::MemoryModbusTransport>();
    populateHvbSlave(*mem, 1);
    populateMixedLvbSlave(*mem, 2);

    auto hvb = psb::PsbBoard::fromModbus(mem, 1);
    REQUIRE(hvb->connectAndVerify());
    REQUIRE(hvb->isConnected());
    CHECK(hvb->slaveId() == 1);

    psb::BoardPollSi poll;
    REQUIRE(hvb->poll(poll));
    CHECK(poll.board.variantName == "jw_hvb");
    CHECK(poll.board.hwRevisionLabel == "rev B");
    CHECK(poll.board.fwVersionString == "v4.0.7");
    CHECK(poll.board.voltageUnitExp == -3);
    CHECK(poll.board.currentUnitExp == -12);
    REQUIRE(poll.environment.onboardTempC.has_value());
    CHECK(*poll.environment.onboardTempC == Catch::Approx(25.4));
    REQUIRE(poll.environment.extTempC.has_value());
    CHECK(*poll.environment.extTempC == Catch::Approx(22.1));
    REQUIRE(poll.environment.extHumidityPct.has_value());
    CHECK(*poll.environment.extHumidityPct == Catch::Approx(38.5));
    REQUIRE(poll.environment.extPressureHpa.has_value());
    CHECK(*poll.environment.extPressureHpa == Catch::Approx(1013.2));

    REQUIRE(poll.channels.size() == 2);
    CHECK(poll.channels[0].isOutputOn);
    CHECK(poll.channels[0].measuredVoltageV == Catch::Approx(799.950));
    CHECK(poll.channels[0].measuredCurrentA == Catch::Approx(800e-9));
    REQUIRE(poll.channels[0].rawAdcVoltage.has_value());
    CHECK(*poll.channels[0].rawAdcVoltage == 123456);
    REQUIRE(poll.channels[0].rawAdcCurrent.has_value());
    CHECK(*poll.channels[0].rawAdcCurrent == -654321);

    psb::ChannelConfigSi cfg;
    REQUIRE(hvb->readChannelConfig(0, cfg));
    CHECK(cfg.configuredTargetVoltageV == Catch::Approx(800.0));
    CHECK(cfg.rampUpStepV == Catch::Approx(25.0));
    CHECK(cfg.rampUpIntervalSec == 2);
    CHECK(cfg.rampDownStepV == Catch::Approx(50.0));
    CHECK(cfg.rampDownIntervalSec == 3);
    CHECK(cfg.currentSafeBandPct == 15);

    // SI writes convert using cached board exponents (-3 V, -12 A).
    REQUIRE(hvb->setTargetVoltageV(0, 650.25));
    CHECK(mem->getHoldingReg32Signed(1, psb::reg::chAddr(0, CH_CFG_TARGET_VOLTAGE_HI)) == 650250);

    REQUIRE(hvb->setRampConfig(0, 10.5, 4, 20.0, 5));
    CHECK(mem->getHoldingReg32(1, psb::reg::chAddr(0, CH_RAMP_UP_STEP_HI)) == 10500u);
    CHECK(mem->getHoldingReg(1, psb::reg::chAddr(0, CH_RAMP_UP_INTERVAL)) == 4);
    CHECK(mem->getHoldingReg32(1, psb::reg::chAddr(0, CH_RAMP_DOWN_STEP_HI)) == 20000u);
    CHECK(mem->getHoldingReg(1, psb::reg::chAddr(0, CH_RAMP_DOWN_INTERVAL)) == 5);

    REQUIRE(hvb->setOvercurrentProtection(0,
                                          psb::ProtectionMode::ApplyOutputAction,
                                          psb::OutputAction::DisableImmediate,
                                          2.5e-6,
                                          12,
                                          5.0));
    CHECK(mem->getHoldingReg32Signed(1, psb::reg::chAddr(0, CH_CURRENT_LIMIT_THRESHOLD_HI)) == 2500000);
    CHECK(mem->getHoldingReg(1, psb::reg::chAddr(0, CH_CURRENT_SAFE_BAND_PCT)) == 12);
    CHECK(mem->getHoldingReg32(1, psb::reg::chAddr(0, CH_AUTO_DERATE_STEP_HI)) == 5000u);

    REQUIRE(hvb->setRecoveryConfig(0, psb::RecoveryPolicy::AutoRetry, 10, 3, 60));
    CHECK(mem->getHoldingReg(1, psb::reg::chAddr(0, CH_AUTO_RETRY_DELAY)) == 10);

    REQUIRE(hvb->setExtEnvPollIntervalSec(15));
    CHECK(mem->getHoldingReg(1, psb::reg::sysAddr(SYS_EXT_ENV_POLL_INTERVAL)) == 15);

    REQUIRE(hvb->emergencyShutdownBoard());
    CHECK(mem->getHoldingReg(1, psb::reg::chAddr(0, CH_OUTPUT_ACTION)) ==
          static_cast<uint16_t>(psb::OutputAction::DisableImmediate));
    CHECK(mem->getHoldingReg(1, psb::reg::chAddr(1, CH_OUTPUT_ACTION)) ==
          static_cast<uint16_t>(psb::OutputAction::DisableImmediate));

    // Operational API blocks Calibration mode transitions.
    auto calAttempt = hvb->setOperatingMode(psb::OpMode::Calibration);
    CHECK_FALSE(calAttempt.ok());
    CHECK(calAttempt.code == psb::SdkErrorCode::CalibrationModeBlocked);

    // Escape hatch to raw PsbBoardSession works directly.
    CHECK(hvb->session().slaveId() == 1);
    uint16_t protoMajor = 0;
    REQUIRE(hvb->session().readInputRegs(psb::reg::sysAddr(SYS_PROTOCOL_MAJOR), 1, &protoMajor));
    CHECK(protoMajor == VC_PROTOCOL_MAJOR);

    // Mixed-capability jw_lvb: CH0 fixed (isOutputOn from enable alone, no target write).
    auto lvb = psb::PsbBoard::fromModbus(mem, 2);
    REQUIRE(lvb->connectAndVerify());
    psb::BoardPollSi lvbPoll;
    REQUIRE(lvb->poll(lvbPoll));
    CHECK(lvbPoll.channels[0].isOutputOn);
    CHECK_FALSE(lvbPoll.channels[0].hasAdjustableVoltage);
    CHECK(lvbPoll.channels[1].hasAdjustableVoltage);

    auto fixedWrite = lvb->setTargetVoltageV(0, 12.0);
    CHECK_FALSE(fixedWrite.ok());
    CHECK(fixedWrite.code == psb::SdkErrorCode::UnsupportedCapability);
    REQUIRE(lvb->setTargetVoltageV(1, 12.345));
    CHECK(mem->getHoldingReg32Signed(2, psb::reg::chAddr(1, CH_CFG_TARGET_VOLTAGE_HI)) == 12345);
}

TEST_CASE("PsbBoard blocks operational writes when firmware is in Calibration mode", "[psb_sdk]") {
    auto mem = std::make_shared<psb::MemoryModbusTransport>();
    populateHvbSlave(*mem, 1, psb::OpMode::Calibration);

    auto board = psb::PsbBoard::fromModbus(mem, 1);
    auto conn = board->connectAndVerify();
    CHECK_FALSE(conn.ok());
    CHECK(conn.code == psb::SdkErrorCode::CalibrationModeBlocked);
    CHECK(board->isConnected()); // read diagnostics still allowed

    psb::BoardInfoSi info;
    REQUIRE(board->readBoardInfo(info));
    CHECK(info.activeOpMode == psb::OpMode::Calibration);

    auto w = board->setTargetVoltageV(0, 100.0);
    CHECK_FALSE(w.ok());
    CHECK(w.code == psb::SdkErrorCode::CalibrationModeBlocked);
}

TEST_CASE("CallbackModbusTransport + LockingModbusTransport multiplex shared RS-485 bus", "[psb_sdk]") {
    auto mem = std::make_shared<psb::MemoryModbusTransport>();
    populateHvbSlave(*mem, 1);

    std::atomic<int> nonPsbSensorHits{0};
    auto cb = std::make_shared<psb::CallbackModbusTransport>(
        [&](int slave, uint16_t addr, uint16_t count, uint16_t* out, int timeoutMs, std::string& err) {
            if (slave == 5) {
                ++nonPsbSensorHits;
                for (uint16_t i = 0; i < count; ++i) out[i] = 0x55AAu;
                return true;
            }
            const bool ok = mem->readInputRegs(slave, addr, count, out, timeoutMs);
            if (!ok) err = mem->lastError();
            return ok;
        },
        [&](int slave, uint16_t addr, uint16_t count, uint16_t* out, int timeoutMs, std::string& err) {
            const bool ok = mem->readHoldingRegs(slave, addr, count, out, timeoutMs);
            if (!ok) err = mem->lastError();
            return ok;
        },
        [&](int slave, uint16_t addr, uint16_t count, const uint16_t* vals, int timeoutMs, std::string& err) {
            const bool ok = mem->writeRegs(slave, addr, count, vals, timeoutMs);
            if (!ok) err = mem->lastError();
            return ok;
        });

    auto sharedMutex = std::make_shared<std::mutex>();
    auto locked = std::make_shared<psb::LockingModbusTransport>(cb, sharedMutex);

    // Concurrent polling of PSB slave 1 and non-PSB sensor slave 5 must succeed cleanly.
    std::atomic<bool> okPsb{true};
    std::atomic<bool> okSensor{true};
    std::thread t1([&] {
        auto board = psb::PsbBoard::fromModbus(locked, 1);
        if (!board->connectAndVerify()) {
            okPsb = false;
            return;
        }
        for (int i = 0; i < 20; ++i) {
            psb::BoardPollSi p;
            if (!board->poll(p)) {
                okPsb = false;
                return;
            }
        }
    });
    std::thread t2([&] {
        for (int i = 0; i < 20; ++i) {
            uint16_t val = 0;
            if (!locked->readInputRegs(5, 0, 1, &val) || val != 0x55AAu) {
                okSensor = false;
                return;
            }
        }
    });
    t1.join();
    t2.join();
    CHECK(okPsb.load());
    CHECK(okSensor.load());
    CHECK(nonPsbSensorHits.load() == 20);

    // scanBus works directly on any IModbusTransport.
    const auto found = psb::scanBus(locked, 1, 8);
    REQUIRE(found.size() == 1);
    CHECK(found[0].slaveId == 1);
    CHECK(found[0].variantName == "jw_hvb");
}

TEST_CASE("LibmodbusTransport restores slaveId/timeout on error and dispatches FC06/FC16", "[psb_sdk]") {
    MacroHygieneCheck check = MacroHygieneCheck::ON;
    CHECK(check == MacroHygieneCheck::TRUE);
    CHECK(static_cast<int>(MacroHygieneCheck::OFF) == static_cast<int>(MacroHygieneCheck::FALSE));

    modbus_t ctx{};
    ctx.slave = 5;
    ctx.respSec = 1;
    ctx.respUsec = 500000;

    psb::LibmodbusTransport tr(&ctx);
    REQUIRE(tr.isConnected());

    uint16_t regBuf[2] = {};
    REQUIRE(tr.readInputRegs(1, 0, 2, regBuf, 200));
    CHECK(ctx.lastFc == 4);
    CHECK(ctx.slave == 5); // restored
    CHECK(ctx.respSec == 1);
    CHECK(ctx.respUsec == 500000);
    CHECK(regBuf[0] == 0x1000u);

    // Force I/O error with timeout override — both slaveId and timeout must restore.
    ctx.failNextIo = true;
    ctx.failErrno = ETIMEDOUT;
    CHECK_FALSE(tr.readHoldingRegs(2, 10, 2, regBuf, 350));
    CHECK(ctx.slave == 5);
    CHECK(ctx.respSec == 1);
    CHECK(ctx.respUsec == 500000);
    CHECK(tr.lastError() == std::strerror(ETIMEDOUT));

    // Single-word write uses FC06; multi-word write uses atomic FC16.
    const uint16_t singleVal = 0x0042u;
    REQUIRE(tr.writeRegs(1, 40, 1, &singleVal));
    CHECK(ctx.lastFc == 6);
    CHECK(ctx.lastSingleVal == 0x0042u);
    CHECK(ctx.slave == 5);

    const uint16_t multiVals[2] = {0x000Cu, 0x3500u};
    REQUIRE(tr.writeRegs(1, 44, 2, multiVals));
    CHECK(ctx.lastFc == 16);
    CHECK(ctx.lastCount == 2);
    CHECK(ctx.lastMultiVals == std::vector<uint16_t>({0x000Cu, 0x3500u}));
    CHECK(ctx.slave == 5);
}
