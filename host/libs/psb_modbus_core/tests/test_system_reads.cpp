#include "psb_modbus_client.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"
#include "types.h"
#include "register_map.h"
#include "board_catalog.h"
#include "virtual_board.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

static void fillDefaultInputRegs(uint16_t* regs) {
    regs[0] = 3;    // Protocol Major
    regs[1] = 0;    // Protocol Minor
    regs[2] = 1;    // Variant ID
    regs[16] = 0;   // Board HW revision
    regs[3] = SYS_CAP_AUTOMATIC_MODE | SYS_CAP_ENV_SENSOR; // Capability flags (Auto + Env)
    regs[4] = 2;    // Supported channels
    regs[5] = 0x0003; // Active channel mask
    regs[6] = 254;  // Board temp (25.4C)
    regs[7] = 452;  // Board humidity (45.2%)
    regs[12] = 0;   // Operating mode = Normal
}

static void fillDefaultHoldingRegs(uint16_t* regs) {
    regs[0] = 0;    // OpMode = Normal
    regs[1] = 0;    // StartupChannelPolicy = 0
    regs[2] = 1;    // Slave address
    regs[3] = 0;    // BaudRateCode = 0

    for (int ch = 0; ch < 2; ++ch) {
        uint16_t base = 40 + ch * 40;
        regs[base + 15] = 32767; // I limit threshold (CH_CURRENT_LIMIT_THRESHOLD)
        regs[base + 20] = 10000; // Out cal K (CH_OUTPUT_CAL_K)
        regs[base + 22] = 10000; // Meas V cal K (CH_MEASURED_V_CAL_K)
        regs[base + 24] = 10000; // Meas I cal K (CH_MEASURED_I_CAL_K)
    }
}

TEST_CASE("SystemInfo — defaults", "[system-reads]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultInputRegs(inputRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 280);

    auto info = client.readSystemInfo();
    CHECK(info.protoMajor == 3);
    CHECK(info.protoMinor == 0);
    CHECK(info.variantId == 1);
    CHECK(info.boardHwRevision == 0);
    CHECK(info.supportedChannels == 2);
    CHECK(info.activeChMask == 0x0003);
    CHECK(info.boardTempRaw == 254);
    CHECK(info.boardHumidityRaw == 452);
    CHECK(info.activeOpMode == psb::OpMode::Normal);
    CHECK(info.sysStatus == 0);
    CHECK(info.faultCause == 0);
}

TEST_CASE("readSystemInfo merge-on-success — failed read preserves prior value", "[system-reads][merge]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultInputRegs(inputRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 280);

    psb::SystemInfo info;
    client.readSystemInfo(info);
    REQUIRE(info.protoMajor == 3);
    REQUIRE(info.supportedChannels == 2);

    // Shrink the addressable window below the 17-register system info batch
    // so the read fails outright.
    client.attachTestArrays(inputRegs, holdingRegs, 10);
    client.readSystemInfo(info);

    // Read failed this time — merge-on-success must retain the previous
    // good values instead of resetting to the zero default a fresh struct
    // (or the old value-returning readSystemInfo()) would have.
    CHECK(info.protoMajor == 3);
    CHECK(info.supportedChannels == 2);
}

TEST_CASE("SystemConfig — defaults", "[system-reads]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultHoldingRegs(holdingRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 280);

    auto cfg = client.readSystemConfig();
    CHECK(cfg.operatingMode == psb::OpMode::Normal);
    CHECK(cfg.startupChannelPolicy == 0);
    CHECK(cfg.slaveAddr == 1);
    CHECK(cfg.baudRateCode == 0);
}

TEST_CASE("SystemInfo — capability flags decoded", "[system-reads]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultInputRegs(inputRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 280);

    auto info = client.readSystemInfo();
    CHECK((info.sysCapFlags & psb::SysCap::AUTOMATIC_MODE) != 0);
    CHECK((info.sysCapFlags & psb::SysCap::ENV_SENSOR) != 0);
}

TEST_CASE("SystemInfo — board hardware revision decoded", "[system-reads]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultInputRegs(inputRegs);
    inputRegs[SYS_PROTOCOL_MINOR] = 3; // BOARD_HW_REVISION introduced in v3.3
    inputRegs[16] = 2;  // Board HW revision (offset 16, "rev C")

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 280);

    auto info = client.readSystemInfo();
    CHECK(info.boardHwRevision == 2);
}

TEST_CASE("board_catalog — variant/family/revision lookup", "[system-reads]") {
    CHECK(psb::catalog::variantName(1) == "jw_hvb");
    CHECK(psb::catalog::variantName(2) == "jw_lvb");
    CHECK(psb::catalog::variantName(99) == "unknown (id=99)");

    CHECK(psb::catalog::variantFamily(1) == "HVB family");
    CHECK(psb::catalog::variantFamily(2) == "LVB family");
    CHECK(psb::catalog::variantFamily(99) == "unknown family");

    CHECK(psb::catalog::hwRevisionLabel(0) == "rev A");
    CHECK(psb::catalog::hwRevisionLabel(1) == "rev B");
    CHECK(psb::catalog::hwRevisionLabel(2) == "rev C");
}

TEST_CASE("reg::formatFwVersion — decodes packed major/minor/patch", "[system-reads]") {
    CHECK(psb::reg::formatFwVersion(0x00000000u) == "v0.0.0");
    // major=1, minor=2, patch=3: 0x01 << 24 | 0x02 << 16 | 0x0003
    CHECK(psb::reg::formatFwVersion(0x01020003u) == "v1.2.3");
}

TEST_CASE("reg::protocolCompatible — exact major match, any non-negative minor", "[system-reads]") {
    // Higher-minor host tools support all lower-minor firmwares in the same
    // major series (additive minor bumps) as well as future minor versions.
    CHECK(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, 0));
    CHECK(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, VC_PROTOCOL_MINOR - 1));
    CHECK(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, VC_PROTOCOL_MINOR));
    CHECK(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, VC_PROTOCOL_MINOR + 1));
    CHECK_FALSE(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, -1));
    CHECK_FALSE(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR + 1, VC_PROTOCOL_MINOR));
    CHECK_FALSE(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR - 1, 99));

    CHECK(psb::reg::protocolAtLeast(3, 4, 3, 4));
    CHECK(psb::reg::protocolAtLeast(3, 5, 3, 4));
    CHECK_FALSE(psb::reg::protocolAtLeast(3, 3, 3, 4));
    CHECK(psb::reg::protocolAtLeast(4, 0, 3, 99));
    CHECK_FALSE(psb::reg::protocolAtLeast(2, 99, 3, 0));
}

TEST_CASE("SystemInfo v3.4 — external environment sensor telemetry, status, and poll interval", "[system-reads][ext-env]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultInputRegs(inputRegs);
    fillDefaultHoldingRegs(holdingRegs);

    inputRegs[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    inputRegs[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    inputRegs[SYS_BOARD_HW_REVISION] = 1;
    inputRegs[SYS_CAPABILITY_FLAGS] |= SYS_CAP_EXT_ENV_SENSOR;
    inputRegs[SYS_EXT_ENV_TEMPERATURE] = static_cast<uint16_t>(static_cast<int16_t>(234));
    inputRegs[SYS_EXT_ENV_HUMIDITY] = 452;
    inputRegs[SYS_EXT_ENV_PRESSURE] = 10132;
    inputRegs[SYS_EXT_ENV_STATUS] = EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID;
    holdingRegs[SYS_EXT_ENV_POLL_INTERVAL] = 5;

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 280);

    auto info = client.readSystemInfo();
    REQUIRE(info.hasExtEnvSensor());
    REQUIRE(info.hasExtEnvValidData());
    CHECK(info.extEnvTempRaw == 234);
    CHECK(info.extEnvHumidityRaw == 452);
    CHECK(info.extEnvPressureRaw == 10132);
    CHECK(info.extEnvStatus == (psb::ExtEnvStatus::PRESENT | psb::ExtEnvStatus::VALID));
    CHECK(info.extEnvPollIntervalSec == 5);
    REQUIRE(info.extEnvTempC().has_value());
    REQUIRE(info.extEnvHumidityPct().has_value());
    REQUIRE(info.extEnvPressureHpa().has_value());
    CHECK(*info.extEnvTempC() == Catch::Approx(23.4));
    CHECK(*info.extEnvHumidityPct() == Catch::Approx(45.2));
    CHECK(*info.extEnvPressureHpa() == Catch::Approx(1013.2));
    CHECK(psb::formatExtEnvStatus(info.extEnvStatus) == "PRESENT,VALID");

    // Live realtime poll refreshes EXT_ENV_* in a single contiguous batch
    inputRegs[SYS_EXT_ENV_TEMPERATURE] = static_cast<uint16_t>(static_cast<int16_t>(-52));
    inputRegs[SYS_EXT_ENV_HUMIDITY] = 618;
    inputRegs[SYS_EXT_ENV_PRESSURE] = 9985;
    inputRegs[SYS_EXT_ENV_STATUS] = EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID | EXT_ENV_STATUS_STALE;
    REQUIRE(client.readSystemStatus(info));
    CHECK(info.extEnvTempRaw == -52);
    CHECK(*info.extEnvTempC() == Catch::Approx(-5.2));
    CHECK(*info.extEnvHumidityPct() == Catch::Approx(61.8));
    CHECK(*info.extEnvPressureHpa() == Catch::Approx(998.5));
    CHECK(psb::formatExtEnvStatus(info.extEnvStatus) == "PRESENT,VALID,STALE");

    // Invalid sentinels return nullopt and report invalid
    inputRegs[SYS_EXT_ENV_TEMPERATURE] = static_cast<uint16_t>(ENV_TEMP_INVALID_RAW);
    inputRegs[SYS_EXT_ENV_HUMIDITY] = ENV_HUMIDITY_INVALID_RAW;
    inputRegs[SYS_EXT_ENV_PRESSURE] = ENV_PRESSURE_INVALID_RAW;
    inputRegs[SYS_EXT_ENV_STATUS] = EXT_ENV_STATUS_FAULT;
    REQUIRE(client.readSystemStatus(info));
    CHECK_FALSE(psb::isExtEnvTempValid(info.extEnvTempRaw));
    CHECK_FALSE(psb::isExtEnvHumidityValid(info.extEnvHumidityRaw));
    CHECK_FALSE(psb::isExtEnvPressureValid(info.extEnvPressureRaw));
    CHECK_FALSE(info.hasExtEnvValidData());
    CHECK_FALSE(info.extEnvTempC().has_value());
    CHECK_FALSE(info.extEnvHumidityPct().has_value());
    CHECK_FALSE(info.extEnvPressureHpa().has_value());
    CHECK(psb::formatExtEnvStatus(info.extEnvStatus) == "FAULT");
    CHECK(psb::formatExtEnvStatus(0) == "ABSENT");

    // SystemConfig reads EXT_ENV_POLL_INTERVAL and setExtEnvPollInterval validates bounds
    auto cfg = client.readSystemConfig();
    CHECK(cfg.extEnvPollIntervalSec == 5);

    CHECK(client.setExtEnvPollInterval(0));
    CHECK(holdingRegs[SYS_EXT_ENV_POLL_INTERVAL] == 0);
    CHECK(client.setExtEnvPollInterval(5));
    CHECK(holdingRegs[SYS_EXT_ENV_POLL_INTERVAL] == 5);
    CHECK(client.setExtEnvPollInterval(3600));
    CHECK(holdingRegs[SYS_EXT_ENV_POLL_INTERVAL] == 3600);
    CHECK_FALSE(client.setExtEnvPollInterval(3601));
    CHECK(holdingRegs[SYS_EXT_ENV_POLL_INTERVAL] == 3600);
    CHECK(client.lastError().find("0..3600") != std::string::npos);
}

TEST_CASE("SystemInfo backward compatibility — v3.3 or v3.4 without SYS_CAP_EXT_ENV_SENSOR", "[system-reads][ext-env]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultInputRegs(inputRegs);
    fillDefaultHoldingRegs(holdingRegs);
    inputRegs[SYS_PROTOCOL_MAJOR] = 3;
    inputRegs[SYS_PROTOCOL_MINOR] = 3;
    // Reserved offsets 17..20 read 0 on v3.3 boards (must NOT be mistaken for 0.0 C / 0.0 %RH / 0.0 hPa)
    inputRegs[SYS_EXT_ENV_TEMPERATURE] = 0;
    inputRegs[SYS_EXT_ENV_HUMIDITY] = 0;
    inputRegs[SYS_EXT_ENV_PRESSURE] = 0;
    inputRegs[SYS_EXT_ENV_STATUS] = 0;
    holdingRegs[SYS_EXT_ENV_POLL_INTERVAL] = 99;

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 280);

    auto info = client.readSystemInfo();
    CHECK_FALSE(info.hasExtEnvSensor());
    CHECK_FALSE(info.hasExtEnvValidData());
    CHECK(info.extEnvTempRaw == ENV_TEMP_INVALID_RAW);
    CHECK(info.extEnvHumidityRaw == ENV_HUMIDITY_INVALID_RAW);
    CHECK(info.extEnvPressureRaw == ENV_PRESSURE_INVALID_RAW);
    CHECK(info.extEnvStatus == 0);
    CHECK(info.extEnvPollIntervalSec == 0);
    CHECK_FALSE(info.extEnvTempC().has_value());
    CHECK_FALSE(info.extEnvHumidityPct().has_value());
    CHECK_FALSE(info.extEnvPressureHpa().has_value());

    // SystemConfig ignores offset 4 when SYS_CAP_EXT_ENV_SENSOR is known absent
    auto cfg = client.readSystemConfig();
    CHECK(cfg.extEnvPollIntervalSec == 0);

    // Writing poll interval is refused on pre-v3.4 firmware
    CHECK_FALSE(client.setExtEnvPollInterval(5));
    CHECK(client.lastError().find("v3.4+") != std::string::npos);

    // Realtime status poll only reads offsets 6..14 and leaves invalid sentinels intact
    inputRegs[SYS_BOARD_TEMPERATURE] = 268;
    REQUIRE(client.readSystemStatus(info));
    CHECK(info.boardTempRaw == 268);
    CHECK(info.extEnvTempRaw == ENV_TEMP_INVALID_RAW);
}

TEST_CASE("Protocol v3.0..v3.5 additive compatibility — higher minor host supports lower minor firmware", "[system-reads][compat]") {
    uint16_t inputRegs[280] = {};
    uint16_t holdingRegs[280] = {};
    fillDefaultInputRegs(inputRegs);
    fillDefaultHoldingRegs(holdingRegs);

    const uint16_t ch0Caps = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                             CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
    inputRegs[psb::reg::chAddr(0, CH_CAPABILITY_FLAGS)] = ch0Caps;
    holdingRegs[psb::reg::chAddr(0, CH_OUTPUT_CAL_K)]     = 32768;
    holdingRegs[psb::reg::chAddr(0, CH_OUTPUT_CAL_B)]     = 0;
    holdingRegs[psb::reg::chAddr(0, CH_MEASURED_V_CAL_K)] = 2387;
    holdingRegs[psb::reg::chAddr(0, CH_MEASURED_V_CAL_B)] = 0;
    holdingRegs[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K)] = 14901;
    holdingRegs[psb::reg::chAddr(0, CH_MEASURED_I_CAL_B)] = 0;

    SECTION("v3.0 firmware: connects, falls back to legacy cal divisors (-4/-6/-6) and -10 current exp") {
        inputRegs[SYS_PROTOCOL_MAJOR] = 3;
        inputRegs[SYS_PROTOCOL_MINOR] = 0;
        inputRegs[SYS_CURRENT_UNIT_EXP] = 0;   // reserved on v3.0
        inputRegs[SYS_BOARD_HW_REVISION] = 7;  // reserved on v3.0
        // Reserved K_EXP offsets read 0 on v3.0 — must NOT overwrite legacy divisors
        holdingRegs[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_EXP)]     = 0;
        holdingRegs[psb::reg::chAddr(0, CH_MEASURED_V_CAL_K_EXP)] = 0;
        holdingRegs[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K_EXP)] = 0;

        auto bus = std::make_shared<psb::PsbSerialBus>();
        bus->attachTestArrays(1, inputRegs, holdingRegs, 280);
        psb::PsbBoardSession session(bus, 1);
        REQUIRE(session.verifyProtocol());

        auto info = session.readSystemInfo();
        CHECK(info.protoMajor == 3);
        CHECK(info.protoMinor == 0);
        CHECK(info.currentUnitExp == -10);
        CHECK(info.boardHwRevision == 0);
        CHECK(info.extEnvTempRaw == ENV_TEMP_INVALID_RAW);

        auto cal = session.readChannelCalConfig(0, ch0Caps);
        CHECK(cal.outCalK == 32768);
        CHECK(cal.outCalKExp == -4);
        CHECK(cal.measVCalK == 2387);
        CHECK(cal.measVCalKExp == -6);
        CHECK(cal.measICalK == 14901);
        CHECK(cal.measICalKExp == -6);

        // v3.1+ and v3.4+ writes are rejected cleanly on v3.0
        CHECK_FALSE(session.writeCalibrationOutputExp(0, -4));
        CHECK(session.lastError().find("v3.1+") != std::string::npos);
        CHECK_FALSE(session.writeCalibrationMeasVExp(0, -6));
        CHECK_FALSE(session.writeCalibrationMeasIExp(0, -6));
        CHECK_FALSE(session.setExtEnvPollInterval(5));
        CHECK(session.lastError().find("v3.4+") != std::string::npos);
    }

    SECTION("v3.1 firmware: reads K_EXP registers, keeps v3.0/v3.1 -10 current unit exp") {
        inputRegs[SYS_PROTOCOL_MAJOR] = 3;
        inputRegs[SYS_PROTOCOL_MINOR] = 1;
        inputRegs[SYS_CURRENT_UNIT_EXP] = 0;   // reserved on v3.1
        holdingRegs[psb::reg::chAddr(0, CH_OUTPUT_CAL_K_EXP)]     = static_cast<uint16_t>(static_cast<int16_t>(-3));
        holdingRegs[psb::reg::chAddr(0, CH_MEASURED_V_CAL_K_EXP)] = static_cast<uint16_t>(static_cast<int16_t>(-5));
        holdingRegs[psb::reg::chAddr(0, CH_MEASURED_I_CAL_K_EXP)] = static_cast<uint16_t>(static_cast<int16_t>(-7));

        auto bus = std::make_shared<psb::PsbSerialBus>();
        bus->attachTestArrays(1, inputRegs, holdingRegs, 280);
        psb::PsbBoardSession session(bus, 1);
        REQUIRE(session.verifyProtocol());

        auto info = session.readSystemInfo();
        CHECK(info.currentUnitExp == -10);
        CHECK(info.boardHwRevision == 0);

        auto cal = session.readChannelCalConfig(0, ch0Caps);
        CHECK(cal.outCalKExp == -3);
        CHECK(cal.measVCalKExp == -5);
        CHECK(cal.measICalKExp == -7);
        CHECK(session.writeCalibrationOutputExp(0, -4));
    }

    SECTION("v3.3 firmware: connects cleanly to v3.4 host, reads hw rev, ignores ext_env") {
        inputRegs[SYS_PROTOCOL_MAJOR] = 3;
        inputRegs[SYS_PROTOCOL_MINOR] = 3;
        inputRegs[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-1));
        inputRegs[SYS_BOARD_HW_REVISION] = 0;

        auto bus = std::make_shared<psb::PsbSerialBus>();
        bus->attachTestArrays(1, inputRegs, holdingRegs, 280);
        psb::PsbBoardSession session(bus, 1);
        REQUIRE(session.verifyProtocol());

        auto info = session.readSystemInfo();
        CHECK(info.currentUnitExp == -1);
        CHECK(info.boardHwRevision == 0);
        CHECK_FALSE(info.hasExtEnvSensor());
    }

    SECTION("v3.4 without EXT_ENV_SENSOR and future v3.5 firmware: both compatible") {
        inputRegs[SYS_PROTOCOL_MAJOR] = 3;
        inputRegs[SYS_PROTOCOL_MINOR] = 4;
        inputRegs[SYS_CAPABILITY_FLAGS] &= static_cast<uint16_t>(~SYS_CAP_EXT_ENV_SENSOR);

        auto bus = std::make_shared<psb::PsbSerialBus>();
        bus->attachTestArrays(1, inputRegs, holdingRegs, 280);
        psb::PsbBoardSession session(bus, 1);
        REQUIRE(session.verifyProtocol());
        (void)session.readSystemInfo();
        CHECK_FALSE(session.setExtEnvPollInterval(5));
        CHECK(session.lastError().find("not supported") != std::string::npos);

        // Future v3.5 board connects seamlessly
        inputRegs[SYS_PROTOCOL_MINOR] = 5;
        session.rebind(1);
        REQUIRE(session.verifyProtocol());
    }
}

TEST_CASE("VirtualBoard — EXT_ENV capability and poll interval validation", "[system-reads][ext-env]") {
    psb::test::VirtualBoard vb;
    // Disabled by default on v3.0 defaults
    CHECK((vb.readInputReg(SYS_CAPABILITY_FLAGS) & SYS_CAP_EXT_ENV_SENSOR) == 0);
    CHECK_FALSE(vb.simulateWriteHolding(SYS_EXT_ENV_POLL_INTERVAL, 5));

    vb.enableExtEnvSensor(241, 512, 10115, EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID, 5);
    CHECK((vb.readInputReg(SYS_CAPABILITY_FLAGS) & SYS_CAP_EXT_ENV_SENSOR) != 0);
    CHECK(vb.readInputReg(SYS_EXT_ENV_TEMPERATURE) == 241);
    CHECK(vb.readInputReg(SYS_EXT_ENV_HUMIDITY) == 512);
    CHECK(vb.readInputReg(SYS_EXT_ENV_PRESSURE) == 10115);
    CHECK(vb.readHoldingReg(SYS_EXT_ENV_POLL_INTERVAL) == 5);

    CHECK(vb.simulateWriteHolding(SYS_EXT_ENV_POLL_INTERVAL, 0));
    CHECK((vb.readInputReg(SYS_EXT_ENV_STATUS) & EXT_ENV_STATUS_PAUSED) != 0);
    CHECK(vb.simulateWriteHolding(SYS_EXT_ENV_POLL_INTERVAL, 3600));
    CHECK((vb.readInputReg(SYS_EXT_ENV_STATUS) & EXT_ENV_STATUS_PAUSED) == 0);
    CHECK_FALSE(vb.simulateWriteHolding(SYS_EXT_ENV_POLL_INTERVAL, 3601));
    CHECK(vb.readHoldingReg(SYS_EXT_ENV_POLL_INTERVAL) == 3600);
}
