#include "psb_modbus_client.h"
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

TEST_CASE("reg::protocolCompatible — major must match, minor must be >=", "[system-reads]") {
    // Client built against VC_PROTOCOL_MAJOR.VC_PROTOCOL_MINOR (currently 3.4).
    CHECK(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, VC_PROTOCOL_MINOR));
    CHECK(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, VC_PROTOCOL_MINOR + 1));
    CHECK_FALSE(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR, VC_PROTOCOL_MINOR - 1));
    CHECK_FALSE(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR + 1, VC_PROTOCOL_MINOR));
    CHECK_FALSE(psb::reg::protocolCompatible(VC_PROTOCOL_MAJOR - 1, 99));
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

    // Writing poll interval is refused when board lacks SYS_CAP_EXT_ENV_SENSOR
    CHECK_FALSE(client.setExtEnvPollInterval(5));
    CHECK(client.lastError().find("not supported") != std::string::npos);

    // Realtime status poll only reads offsets 6..14 and leaves invalid sentinels intact
    inputRegs[SYS_BOARD_TEMPERATURE] = 268;
    REQUIRE(client.readSystemStatus(info));
    CHECK(info.boardTempRaw == 268);
    CHECK(info.extEnvTempRaw == ENV_TEMP_INVALID_RAW);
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
