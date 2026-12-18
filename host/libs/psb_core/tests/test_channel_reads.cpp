#include "psb_modbus_client.h"
#include "register_map.h"
#include "service_snapshot.h"
#include "types.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

static void fillChannelDefaults(uint16_t* inputRegs, uint16_t* holdingRegs) {
    inputRegs[SYS_PROTOCOL_MAJOR] = VC_PROTOCOL_MAJOR;
    inputRegs[SYS_PROTOCOL_MINOR] = VC_PROTOCOL_MINOR;
    inputRegs[SYS_CURRENT_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-12));
    inputRegs[SYS_VOLTAGE_UNIT_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-3));

    for (int ch = 0; ch < 2; ++ch) {
        uint16_t base = psb::reg::chAddr(ch, 0);
        inputRegs[base + CH_CAPABILITY_FLAGS] = 0x000F; // OutEn + RawDrive + VMeas + IMeas
        holdingRegs[base + CH_CURRENT_SAFE_BAND_PCT] = 10;
        psb::reg::int32ToRegs(3276700, holdingRegs[base + CH_CURRENT_LIMIT_THRESHOLD_HI],
                              holdingRegs[base + CH_CURRENT_LIMIT_THRESHOLD_LO]);
        psb::reg::uint32ToRegs(100000000U, holdingRegs[base + CH_OUTPUT_CAL_K_HI],
                               holdingRegs[base + CH_OUTPUT_CAL_K_LO]);
        holdingRegs[base + CH_OUTPUT_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holdingRegs[base + CH_MEASURED_V_CAL_K_HI],
                               holdingRegs[base + CH_MEASURED_V_CAL_K_LO]);
        holdingRegs[base + CH_MEASURED_V_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
        psb::reg::uint32ToRegs(100000000U, holdingRegs[base + CH_MEASURED_I_CAL_K_HI],
                               holdingRegs[base + CH_MEASURED_I_CAL_K_LO]);
        holdingRegs[base + CH_MEASURED_I_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-8));
    }
}

TEST_CASE("readChannelCapabilities reads the capability-flags register directly", "[channel-reads]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    uint16_t caps = 0;
    REQUIRE(client.readChannelCapabilities(0, caps));
    CHECK(caps == 0x000F);
}

TEST_CASE("readChannelCapabilities fails without clobbering caller's value", "[channel-reads]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    psb::PsbModbusClient client;
    // Window too small to reach CH_CAPABILITY_FLAGS (offset 10) for ch0 (base 40).
    client.attachTestArrays(inputRegs, holdingRegs, 40 + CH_CAPABILITY_FLAGS);

    uint16_t caps = 0x1234;
    CHECK_FALSE(client.readChannelCapabilities(0, caps));
    CHECK(caps == 0x1234);
}

TEST_CASE("ChannelInfo — defaults both channels", "[channel-reads]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    for (int ch = 0; ch < 2; ++ch) {
        DYNAMIC_SECTION("Channel " << ch) {
            auto ci = client.readChannelInfo(ch);
            CHECK(ci.voltageRaw == 0);
            CHECK(ci.currentRaw == 0);
            CHECK(ci.status == 0);
            CHECK(ci.chCapFlags == 0x000F);
        }
    }
}

TEST_CASE("ChannelInfo — enabled channel has measurements", "[channel-reads]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    // CH0 enabled: Vmeas=500000 (500.000 V), Imeas=123400 (123.400 nA), target=500000, status=0x0003
    psb::reg::int32ToRegs(500000, inputRegs[40 + CH_MEASURED_VOLTAGE_HI], inputRegs[40 + CH_MEASURED_VOLTAGE_LO]);
    psb::reg::int32ToRegs(123400, inputRegs[40 + CH_MEASURED_CURRENT_HI], inputRegs[40 + CH_MEASURED_CURRENT_LO]);
    psb::reg::int32ToRegs(500000, inputRegs[40 + CH_OPER_TARGET_VOLTAGE_HI], inputRegs[40 + CH_OPER_TARGET_VOLTAGE_LO]);
    inputRegs[40 + CH_STATUS_BITS] = 0x0003;

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    auto ci = client.readChannelInfo(0);
    CHECK(ci.voltageRaw == 500000);
    CHECK(ci.currentRaw == 123400);
    CHECK(ci.operationalTargetVoltageRaw == 500000);
    CHECK(ci.status == 0x0003);
}

TEST_CASE("readChannelInfo merge-on-success — failed measurement read preserves prior value", "[channel-reads][merge]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);
    psb::reg::int32ToRegs(500000, inputRegs[40 + CH_MEASURED_VOLTAGE_HI], inputRegs[40 + CH_MEASURED_VOLTAGE_LO]);
    psb::reg::int32ToRegs(123400, inputRegs[40 + CH_MEASURED_CURRENT_HI], inputRegs[40 + CH_MEASURED_CURRENT_LO]);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    psb::ChannelInfo info;
    REQUIRE(client.readChannelInfo(0, 0x000F, info));
    REQUIRE(info.voltageRaw == 500000);
    REQUIRE(info.currentRaw == 123400);
    REQUIRE(info.chCapFlags == 0x000F);

    // Shrink the addressable window so the 20-register channel input batch fails.
    client.attachTestArrays(inputRegs, holdingRegs, 40 + CH_MEASURED_VOLTAGE_HI);
    CHECK_FALSE(client.readChannelInfo(0, 0x000F, info));

    // Merge-on-success must retain the previous good values.
    CHECK(info.voltageRaw == 500000);
    CHECK(info.currentRaw == 123400);
    CHECK(info.chCapFlags == 0x000F);
}

TEST_CASE("readChannelInfo merge-on-success — failed capability probe leaves caps untouched", "[channel-reads][merge]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    psb::PsbModbusClient client;
    // Window too small for the 11-register caps==0 connect-time batch (0..10).
    client.attachTestArrays(inputRegs, holdingRegs, 40 + 5);

    psb::ChannelInfo info;  // chCapFlags starts at its default, 0
    CHECK_FALSE(client.readChannelInfo(0, 0, info));

    CHECK(info.chCapFlags == 0);
    CHECK(info.voltageRaw == 0);
}

TEST_CASE("readChannelInfo — failed measurement read does not leave torn status with 0 LSB voltage", "[channel-reads][merge]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);
    inputRegs[40 + CH_STATUS_BITS] = 0x0003;
    psb::reg::int32ToRegs(123400, inputRegs[40 + CH_MEASURED_VOLTAGE_HI], inputRegs[40 + CH_MEASURED_VOLTAGE_LO]);
    psb::reg::int32ToRegs(9700, inputRegs[40 + CH_MEASURED_CURRENT_HI], inputRegs[40 + CH_MEASURED_CURRENT_LO]);

    psb::PsbModbusClient client;
    // Allow offsets 0..10 (status + caps) to succeed while 12..19 (V/I) fail.
    client.attachTestArrays(inputRegs, holdingRegs, 40 + CH_MEASURED_VOLTAGE_HI);

    psb::ChannelInfo info;
    CHECK_FALSE(client.readChannelInfo(0, 0, info));

    // Must NOT commit a torn ChannelInfo (status=0x0003 with 0 LSB voltage).
    CHECK(info.status == 0);
    CHECK(info.voltageRaw == 0);
    CHECK(info.chCapFlags == 0);
}

TEST_CASE("readChannelStatus — single-axis measurement failure returns false without tearing status", "[channel-reads][merge]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);
    inputRegs[40 + CH_STATUS_BITS] = 0x0003;
    psb::reg::int32ToRegs(12300, inputRegs[40 + CH_MEASURED_VOLTAGE_HI], inputRegs[40 + CH_MEASURED_VOLTAGE_LO]);

    psb::PsbModbusClient client;
    // Allow offsets 0..9 to succeed while 12..15 (VMeas + RawAdcV) fails.
    client.attachTestArrays(inputRegs, holdingRegs, 40 + CH_MEASURED_VOLTAGE_HI);

    psb::ChannelInfo info;
    info.status = 0x0001;
    info.voltageRaw = 12000;
    const uint16_t vOnlyCaps = 0x0004;  // CH_CAP_VOLTAGE_MEASUREMENT only
    CHECK_FALSE(client.readChannelStatus(0, vOnlyCaps, info));
    CHECK(info.status == 0x0001);
    CHECK(info.voltageRaw == 12000);
}

TEST_CASE("readChannelStatus/readSystemStatus accept an explicit poll timeout override", "[channel-reads]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);
    psb::reg::int32ToRegs(500000, inputRegs[40 + CH_MEASURED_VOLTAGE_HI], inputRegs[40 + CH_MEASURED_VOLTAGE_LO]);
    psb::reg::int32ToRegs(123400, inputRegs[40 + CH_MEASURED_CURRENT_HI], inputRegs[40 + CH_MEASURED_CURRENT_LO]);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    psb::ChannelInfo ci;
    REQUIRE(client.readChannelStatus(0, 0x000F, ci, /*timeoutOverrideMs=*/300));
    CHECK(ci.voltageRaw == 500000);
    CHECK(ci.currentRaw == 123400);

    psb::SystemInfo si;
    CHECK(client.readSystemStatus(si, /*timeoutOverrideMs=*/300));

    uint16_t caps = 0;
    REQUIRE(client.readChannelCapabilities(0, caps, /*timeoutOverrideMs=*/300));
    CHECK(caps == 0x000F);
}

TEST_CASE("ChannelConfig — defaults", "[channel-reads]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    auto cfg = client.readChannelConfig(0);
    CHECK(cfg.configuredTargetVRaw == 0);
    CHECK(cfg.outputAction == psb::OutputAction::None);
    CHECK(cfg.recoveryPolicyMode == psb::RecoveryPolicy::ManualLatch);
    CHECK(cfg.currentSafeBandPct == 10);

    auto cal = client.readChannelCalConfig(0);
    CHECK(cal.outCalK == 100000000U);
    CHECK(cal.outCalB == 0);
    CHECK(cal.outCalKExp == -8);
}

TEST_CASE("readChannelConfig merge-on-success — failed sub-block preserves prior value", "[channel-reads][merge]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    psb::ChannelConfig cfg;
    client.readChannelConfig(0, 0x000F, cfg);
    REQUIRE(cfg.iLimitThresholdRaw == 3276700);
    REQUIRE(cfg.currentSafeBandPct == 10);

    // Shrink the addressable window so protection (18..21) fails while output (0..11)
    // and recovery (12..16) still succeed.
    client.attachTestArrays(inputRegs, holdingRegs, 40 + CH_CURRENT_PROTECTION_MODE);
    client.readChannelConfig(0, 0x000F, cfg);

    CHECK(cfg.iLimitThresholdRaw == 3276700);
    CHECK(cfg.currentSafeBandPct == 10);
}

TEST_CASE("readChannelConfig per-block methods combined match the monolithic read", "[channel-reads][merge]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    psb::ChannelConfig viaMonolithic;
    client.readChannelConfig(0, 0x000F, viaMonolithic);

    psb::ChannelConfig viaBlocks;
    client.readChannelOutputBlock(0, 0x000F, viaBlocks);
    client.readChannelRecoveryBlock(0, viaBlocks);
    client.readChannelProtectionBlock(0, 0x000F, viaBlocks);
    client.readChannelDerateBlock(0, 0x000F, viaBlocks);
    client.readChannelOutputEnabledBlock(0, 0x000F, viaBlocks);

    CHECK(viaBlocks.outputAction == viaMonolithic.outputAction);
    CHECK(viaBlocks.currentSafeBandPct == viaMonolithic.currentSafeBandPct);
    CHECK(viaBlocks.iLimitThresholdRaw == viaMonolithic.iLimitThresholdRaw);
    CHECK(viaBlocks.recoveryPolicyMode == viaMonolithic.recoveryPolicyMode);
}

TEST_CASE("readChannelCalConfig merge-on-success — partial axis failure preserves prior values", "[channel-reads][merge]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);
    holdingRegs[40 + CH_OUTPUT_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-9));
    holdingRegs[40 + CH_MEASURED_V_CAL_K_EXP] = static_cast<uint16_t>(static_cast<int16_t>(-9));

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    const uint16_t caps = 0x0002 /* RAW_OUTPUT_DRIVE */ | 0x0004 /* VOLTAGE_MEASUREMENT */;

    psb::ChannelCalConfig cal;
    client.readChannelCalConfig(0, caps, cal);
    REQUIRE(cal.outCalK == 100000000U);
    REQUIRE(cal.outCalKExp == -9);
    REQUIRE(cal.measVCalKExp == -9);

    // Mutate output K in backing store and shrink window before measV triple (offsets 36..40).
    // Staged rollback must leave cal untouched when readChannelCalConfig fails mid-way.
    psb::reg::uint32ToRegs(200000000U, holdingRegs[40 + CH_OUTPUT_CAL_K_HI], holdingRegs[40 + CH_OUTPUT_CAL_K_LO]);
    client.attachTestArrays(inputRegs, holdingRegs, 40 + CH_MEASURED_V_CAL_K_HI);
    client.readChannelCalConfig(0, caps, cal);

    CHECK(cal.outCalK == 100000000U);
    CHECK(cal.measVCalKExp == -9);
}

TEST_CASE("readChannelStatus/readChannelInfo decode 32-bit V/I and 24-bit raw ADC atomically", "[channel-reads][raw-adc]") {
    uint16_t inputRegs[1200] = {};
    uint16_t holdingRegs[1200] = {};
    fillChannelDefaults(inputRegs, holdingRegs);
    psb::reg::int32ToRegs(800037, inputRegs[40 + CH_MEASURED_VOLTAGE_HI], inputRegs[40 + CH_MEASURED_VOLTAGE_LO]);   // 800.037 V
    psb::reg::int32ToRegs(814246, inputRegs[40 + CH_MEASURED_CURRENT_HI], inputRegs[40 + CH_MEASURED_CURRENT_LO]);   // 814.246 nA
    psb::reg::int32ToRegs(3349123, inputRegs[40 + CH_RAW_ADC_VOLTAGE_HI], inputRegs[40 + CH_RAW_ADC_VOLTAGE_LO]);
    psb::reg::int32ToRegs(546123, inputRegs[40 + CH_RAW_ADC_CURRENT_HI], inputRegs[40 + CH_RAW_ADC_CURRENT_LO]);

    psb::PsbModbusClient client;
    client.attachTestArrays(inputRegs, holdingRegs, 1200);

    psb::ChannelInfo ci;
    REQUIRE(client.readChannelStatus(0, 0x000F, ci));
    CHECK(ci.voltageRaw == 800037);
    CHECK(ci.currentRaw == 814246);
    CHECK(ci.hasRawAdcVoltage);
    CHECK(ci.hasRawAdcCurrent);
    CHECK(ci.rawAdcVoltage == 3349123);
    CHECK(ci.rawAdcCurrent == 546123);

    // Truncated window before offset 19 must reject atomically without mutating prior state
    psb::PsbModbusClient shortClient;
    shortClient.attachTestArrays(inputRegs, holdingRegs, 40 + 19);
    psb::ChannelInfo prior = ci;
    CHECK_FALSE(shortClient.readChannelStatus(0, 0x000F, prior));
    CHECK(prior.voltageRaw == 800037);
    CHECK(prior.currentRaw == 814246);
}

TEST_CASE("Protocol v4.0 native 32-bit voltage/current unit exponent conversion", "[channel-reads][v4]") {
    psb::svc::ChannelSnapshot ch;
    ch.live.voltageRaw = 800037;   // 800.037 V at voltageUnitExp = -3
    ch.live.currentRaw = 814246;   // 814.246 nA = 8.14246e-7 A at currentUnitExp = -12

    CHECK(ch.measuredVoltageV(-3) == Catch::Approx(800.037).epsilon(1e-9));
    CHECK(ch.measuredCurrentA(-12) == Catch::Approx(814.246e-9).epsilon(1e-12));

    // jw_lvb variant exponents: 0.001 V/LSB (-3) or 0.1 V/LSB (-1) and 0.1 A/LSB (-1) or 1 mA/LSB (-3)
    CHECK(psb::reg::voltageToV(12050, -3) == Catch::Approx(12.050).epsilon(1e-9));
    CHECK(psb::reg::voltageToV(121, -1) == Catch::Approx(12.1).epsilon(1e-9));
    CHECK(psb::reg::currentToA(-2500, -3) == Catch::Approx(-2.5).epsilon(1e-9));
    CHECK(psb::reg::currentFromA(1.234e-6, -12) == 1234000);
    CHECK(psb::reg::voltageFromV(800.037, -3) == 800037);
}
