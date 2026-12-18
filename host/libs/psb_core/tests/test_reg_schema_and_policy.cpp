#include <catch2/catch_test_macros.hpp>

// Directly include portable firmware register identity & schema headers in C++17
// with zero Zephyr dependencies.
#include "reg_store/reg_ids.h"
#include "reg_store/reg_schema.h"

#include "channel_policy.h"
#include "register_map.h"

TEST_CASE("Portable reg_ids.h and reg_schema.h compile cleanly in C++17 and preserve canonical IDs",
          "[reg_schema][portable]") {
    constexpr reg_id_t sample = REG_ID(0x12U, 0x34U, 0x5678U);
    STATIC_REQUIRE(REG_ID_MODULE(sample) == 0x12U);
    STATIC_REQUIRE(REG_ID_INSTANCE(sample) == 0x34U);
    STATIC_REQUIRE(REG_ID_FIELD(sample) == 0x5678U);

    constexpr reg_id_t globalSample = REG_ID_GLOBAL(REG_MODULE_VOLTAGE_CONTROL, 0x0003U);
    STATIC_REQUIRE(globalSample == REG_VC_GLOBAL_SUPPORTED_CHANNELS_ID);
    STATIC_REQUIRE(REG_ID_MODULE(globalSample) == REG_MODULE_VOLTAGE_CONTROL);
    STATIC_REQUIRE(REG_ID_INSTANCE(globalSample) == REG_GLOBAL_INSTANCE);
    STATIC_REQUIRE(REG_ID_FIELD(globalSample) == REG_VC_GLOBAL_FIELD_SUPPORTED_CHANNELS);

    REQUIRE(REG_MODBUS_PROTOCOL_MAJOR_ID == REG_ID(3U, 0U, 0x0001U));
    REQUIRE(REG_SYS_STATUS_UPTIME_ID == REG_ID(1U, 0U, 0x0003U));
    REQUIRE(REG_VC_STATUS_BITS_ID(0U) == REG_ID(2U, 0U, 0x0001U));
    REQUIRE(REG_VC_STATUS_BITS_ID(15U) == REG_ID(2U, 15U, 0x0001U));
    REQUIRE(REG_VC_ID(10U, REG_VC_FIELD_CFG_OUTPUT_ENABLED) == REG_ID(2U, 10U, 0x010fU));
    REQUIRE(REG_MODULE_ENV_MONITOR == 4);
    REQUIRE(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_TEMPERATURE) == REG_ID(4U, 0U, 0x0001U));
    REQUIRE(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL) == REG_ID(4U, 0U, 0x0101U));
    STATIC_REQUIRE(SYS_EXT_ENV_TEMPERATURE == 17);
    STATIC_REQUIRE(SYS_EXT_ENV_HUMIDITY == 18);
    STATIC_REQUIRE(SYS_EXT_ENV_PRESSURE == 19);
    STATIC_REQUIRE(SYS_EXT_ENV_STATUS == 20);
    STATIC_REQUIRE(SYS_EXT_ENV_POLL_INTERVAL == 4);
    STATIC_REQUIRE(static_cast<psb::reg::PollCat>(psb::reg::SYS_EXT_ENV_TEMPERATURE_POLL) == psb::reg::PollCat::Realtime);
    STATIC_REQUIRE(static_cast<psb::reg::PollCat>(psb::reg::SYS_EXT_ENV_STATUS_POLL) == psb::reg::PollCat::Realtime);
    STATIC_REQUIRE(static_cast<psb::reg::PollCat>(psb::reg::SYS_EXT_ENV_POLL_INTERVAL_POLL) == psb::reg::PollCat::Config);
    REQUIRE(static_cast<int>(REG_VC_ORD_COUNT) == 44);
    REQUIRE(static_cast<int>(REG_VC_GLOBAL_ORD_COUNT) == 16);
}

TEST_CASE("ChannelPolicy single-sourced vc_regs.def gates match all board channel archetypes",
          "[channel_policy][capabilities]") {
    using psb::ChannelPolicy;

    SECTION("jw_hvb HV channel (0x000F: OUTPUT_ENABLE | RAW_OUTPUT_DRIVE | V | I)") {
        constexpr uint16_t caps = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                                  CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
        REQUIRE(ChannelPolicy::supportsMeasuredVoltage(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredCurrent(caps));
        REQUIRE(ChannelPolicy::supportsTargetVoltageConfig(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputEnabledConfig(caps)); // mutually exclusive with DAC
        REQUIRE(ChannelPolicy::supportsCurrentProtection(caps));
        REQUIRE(ChannelPolicy::supportsAutoDerate(caps));
        REQUIRE(ChannelPolicy::supportsOutputCal(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredVCal(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredICal(caps));
        REQUIRE(ChannelPolicy::supportsCalSample(caps));
        REQUIRE(ChannelPolicy::supportsCalCommit(caps));

        REQUIRE(ChannelPolicy::supportsHoldingOffset(CH_CFG_TARGET_VOLTAGE_HI, caps));
        REQUIRE(ChannelPolicy::supportsHoldingOffset(CH_CFG_TARGET_VOLTAGE_LO, caps));
        REQUIRE_FALSE(ChannelPolicy::supportsHoldingOffset(CH_CFG_OUTPUT_ENABLED, caps));
        REQUIRE(ChannelPolicy::supportsInputOffset(CH_RAW_ADC_VOLTAGE_HI, caps));
        REQUIRE(ChannelPolicy::supportsInputOffset(CH_RAW_ADC_CURRENT_LO, caps));
    }

    SECTION("Adjustable LV / DAC channel without current measurement (OUTPUT_ENABLE | RAW_OUTPUT_DRIVE | V)") {
        constexpr uint16_t caps = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                                  CH_CAP_VOLTAGE_MEASUREMENT;
        REQUIRE(ChannelPolicy::supportsMeasuredVoltage(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsMeasuredCurrent(caps));
        REQUIRE(ChannelPolicy::supportsTargetVoltageConfig(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputEnabledConfig(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsCurrentProtection(caps));
        REQUIRE(ChannelPolicy::supportsAutoDerate(caps));
        REQUIRE(ChannelPolicy::supportsOutputCal(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredVCal(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsMeasuredICal(caps));
        REQUIRE(ChannelPolicy::supportsCalSample(caps));
        REQUIRE(ChannelPolicy::supportsCalCommit(caps));

        // Drive-only without voltage sense cannot auto-derate or sample ADC, but can commit output cal
        constexpr uint16_t driveOnly = CH_CAP_RAW_OUTPUT_DRIVE;
        REQUIRE(ChannelPolicy::supportsTargetVoltageConfig(driveOnly));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputEnabledConfig(driveOnly));
        REQUIRE_FALSE(ChannelPolicy::supportsAutoDerate(driveOnly));
        REQUIRE_FALSE(ChannelPolicy::supportsCalSample(driveOnly));
        REQUIRE(ChannelPolicy::supportsCalCommit(driveOnly));
    }

    SECTION("jw_lvb CH1..CH9 fixed-rail enable-only channel (0x000D: OUTPUT_ENABLE | V | I)") {
        constexpr uint16_t caps = CH_CAP_OUTPUT_ENABLE |
                                  CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
        REQUIRE(ChannelPolicy::supportsMeasuredVoltage(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredCurrent(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsTargetVoltageConfig(caps));
        REQUIRE(ChannelPolicy::supportsOutputEnabledConfig(caps));
        REQUIRE(ChannelPolicy::supportsCurrentProtection(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsAutoDerate(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputCal(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredVCal(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredICal(caps));
        REQUIRE(ChannelPolicy::supportsCalSample(caps));
        REQUIRE(ChannelPolicy::supportsCalCommit(caps));

        REQUIRE_FALSE(ChannelPolicy::supportsHoldingOffset(CH_CFG_TARGET_VOLTAGE_HI, caps));
        REQUIRE_FALSE(ChannelPolicy::supportsHoldingOffset(CH_CFG_TARGET_VOLTAGE_LO, caps));
        REQUIRE(ChannelPolicy::supportsHoldingOffset(CH_CFG_OUTPUT_ENABLED, caps));
        REQUIRE_FALSE(ChannelPolicy::supportsHoldingOffset(CH_OUTPUT_CAL_K_EXP, caps));
        REQUIRE(ChannelPolicy::supportsHoldingOffset(CH_MEASURED_V_CAL_K_EXP, caps));
        REQUIRE(ChannelPolicy::supportsHoldingOffset(CH_MEASURED_I_CAL_K_EXP, caps));
    }

    SECTION("jw_lvb CH0 monitor-only / locked-always-on channel (0x000C: V | I)") {
        constexpr uint16_t caps = CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT;
        REQUIRE(ChannelPolicy::supportsMeasuredVoltage(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredCurrent(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsTargetVoltageConfig(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputEnabledConfig(caps)); // lacks OUTPUT_ENABLE
        REQUIRE(ChannelPolicy::supportsCurrentProtection(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsAutoDerate(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputCal(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredVCal(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredICal(caps));
        REQUIRE(ChannelPolicy::supportsCalSample(caps));
        REQUIRE(ChannelPolicy::supportsCalCommit(caps));
    }

    SECTION("Full-capability channel (0x001F including CH_CAP_HARDWARE_STATUS)") {
        constexpr uint16_t caps = CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
                                  CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT |
                                  CH_CAP_HARDWARE_STATUS;
        REQUIRE(ChannelPolicy::supportsMeasuredVoltage(caps));
        REQUIRE(ChannelPolicy::supportsMeasuredCurrent(caps));
        REQUIRE(ChannelPolicy::supportsTargetVoltageConfig(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputEnabledConfig(caps));
        REQUIRE(ChannelPolicy::supportsCurrentProtection(caps));
        REQUIRE(ChannelPolicy::supportsAutoDerate(caps));
        REQUIRE(ChannelPolicy::supportsCalSample(caps));
        REQUIRE(ChannelPolicy::supportsCalCommit(caps));
    }

    SECTION("Zero capabilities (caps = 0)") {
        constexpr uint16_t caps = 0U;
        // Unconditional runtime/command/recovery fields stay reachable
        REQUIRE(ChannelPolicy::supportsField(REG_VC_FIELD_STATUS_BITS, caps));
        REQUIRE(ChannelPolicy::supportsField(REG_VC_FIELD_CAPABILITY_FLAGS, caps));
        REQUIRE(ChannelPolicy::supportsField(REG_VC_FIELD_OUTPUT_ACTION, caps));
        REQUIRE(ChannelPolicy::supportsField(REG_VC_FIELD_FAULT_CMD, caps));
        REQUIRE(ChannelPolicy::supportsField(REG_VC_FIELD_PARAM_ACTION, caps));
        REQUIRE(ChannelPolicy::supportsField(REG_VC_FIELD_RECOVERY_POLICY_MODE, caps));
        REQUIRE(ChannelPolicy::supportsField(REG_VC_FIELD_CURRENT_SAFE_BAND_PCT, caps));

        // All capability-gated fields are rejected
        REQUIRE_FALSE(ChannelPolicy::supportsMeasuredVoltage(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsMeasuredCurrent(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsTargetVoltageConfig(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputEnabledConfig(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsCurrentProtection(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsAutoDerate(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsOutputCal(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsMeasuredVCal(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsMeasuredICal(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsCalSample(caps));
        REQUIRE_FALSE(ChannelPolicy::supportsCalCommit(caps));

        // Out-of-block wire offsets are rejected; reserved offsets < CH_BLOCK_SIZE stay valid
        REQUIRE_FALSE(ChannelPolicy::supportsInputOffset(CH_BLOCK_SIZE, caps));
        REQUIRE_FALSE(ChannelPolicy::supportsHoldingOffset(CH_BLOCK_SIZE, caps));
        REQUIRE(ChannelPolicy::supportsInputOffset(39U, caps));
        REQUIRE(ChannelPolicy::supportsHoldingOffset(25U, caps));
    }
}
