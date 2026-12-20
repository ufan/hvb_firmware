#include <catch2/catch_test_macros.hpp>
#include "tui_format.h"

using namespace psb::tui;
using namespace psb;

TEST_CASE("faultStr") {
    CHECK(faultStr(0) == "--");
    CHECK(faultStr(FaultCause::CURRENT) == "CL");
    CHECK(faultStr(FaultCause::CURRENT | FaultCause::MEASUREMENT) == "CL MI");
    CHECK(faultStr(FaultCause::HARDWARE) == "HW");
}

TEST_CASE("protCompact") {
    CHECK(protCompact(ProtectionMode::Disabled,          OutputAction::None)             == "Disabled");
    CHECK(protCompact(ProtectionMode::FlagOnly,          OutputAction::None)             == "FlagOnly");
    CHECK(protCompact(ProtectionMode::ApplyOutputAction, OutputAction::DisableGraceful)  == "Apply/Dis-Gr");
    CHECK(protCompact(ProtectionMode::ApplyOutputAction, OutputAction::DisableImmediate) == "Apply/Dis-Im");
    CHECK(protCompact(ProtectionMode::ApplyOutputAction, OutputAction::ForceOutputZero)  == "Apply/Force0");
    CHECK(protCompact(ProtectionMode::ApplyOutputAction, OutputAction::ForceOutputZero)  == "Apply/Force0");
}

TEST_CASE("fmtVoltage") {
    CHECK(fmtVoltage(500000)     == "+500.000 V");
    CHECK(fmtVoltage(0)          == "+0.000 V");
    CHECK(fmtVoltage(-100000)    == "-100.000 V");
    CHECK(fmtVoltage(5000, -1)   == "+500.0 V");
    CHECK(fmtVoltage(-1000, -1)  == "-100.0 V");
}

TEST_CASE("fmtCurrentAuto is variant-aware via the unitExp parameter") {
    // jw_hvb-style (unitExp=-10, 0.1nA/LSB): auto-selects uA/nA by magnitude.
    CHECK(fmtCurrentAuto(32767, -10) == "+3.277 uA");
    CHECK(fmtCurrentAuto(0, -10)     == "+0.000 nA");
    CHECK(fmtCurrentAuto(1000, -10)  == "+100.000 nA");
    CHECK(fmtCurrentAuto(-1000, -10) == "-100.000 nA");

    // jw_lvb-style (unitExp=-1, 0.1A/LSB): the same raw magnitudes that read
    // as nA/uA above now correctly read as whole amps/milliamps — this is
    // exactly the case a hardcoded "nA" label got wrong before.
    CHECK(fmtCurrentAuto(500, -1) == "+50.000 A");
    CHECK(fmtCurrentAuto(5, -1)   == "+500.000 mA");
}

TEST_CASE("currentUnitFor and fmtCurrentBare use exact integer thresholds and v4 decimals") {
    CHECK(std::string(currentUnitFor(-12).label) == "nA");
    CHECK(fmtCurrentBare(1234, -12) == "+1.234");
    CHECK(fmtCurrentBare(-5, -12) == "-0.005");

    CHECK(std::string(currentUnitFor(-10).label) == "nA");
    CHECK(fmtCurrentBare(1234, -10) == "+123.4");

    CHECK(std::string(currentUnitFor(-6).label) == "uA");
    CHECK(fmtCurrentBare(42, -6) == "+42");

    CHECK(std::string(currentUnitFor(-3).label) == "mA");
    CHECK(fmtCurrentBare(150, -3) == "+150");

    CHECK(std::string(currentUnitFor(0).label) == "A");
    CHECK(fmtCurrentBare(2, 0) == "+2");
}

TEST_CASE("fmtInterval") {
    CHECK(fmtInterval(0)   == "0.0 s");
    CHECK(fmtInterval(10)  == "1.0 s");
    CHECK(fmtInterval(100) == "10.0 s");
}

TEST_CASE("fmtUptime is compact and human-readable") {
    CHECK(fmtUptime(0) == "0s");
    CHECK(fmtUptime(59) == "59s");
    CHECK(fmtUptime(60) == "1m 00s");
    CHECK(fmtUptime(65) == "1m 05s");
    CHECK(fmtUptime(3600) == "1h 00m");
    CHECK(fmtUptime(7380) == "2h 03m");
    CHECK(fmtUptime(86400) == "1d 00h");
    CHECK(fmtUptime(273600) == "3d 04h");
}

TEST_CASE("fmtExtEnvTelemetry gates on SYS_CAP_EXT_ENV_SENSOR and renders badges") {
    SystemInfo si;
    CHECK(fmtExtEnvTelemetry(si).empty());

    si.sysCapFlags = SysCap::EXT_ENV_SENSOR;
    si.extEnvTempRaw = 234;
    si.extEnvHumidityRaw = 452;
    si.extEnvPressureRaw = 10132;
    si.extEnvStatus = ExtEnvStatus::PRESENT | ExtEnvStatus::VALID;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: 23.4C 45.2% 1013.2hPa");

    si.extEnvStatus = ExtEnvStatus::PRESENT | ExtEnvStatus::VALID | ExtEnvStatus::STALE;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: 23.4C 45.2% 1013.2hPa [STALE]");

    si.extEnvStatus = ExtEnvStatus::PRESENT | ExtEnvStatus::VALID | ExtEnvStatus::PAUSED;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: 23.4C 45.2% 1013.2hPa [PAUSED]");

    si.extEnvTempRaw = ENV_TEMP_INVALID_RAW;
    si.extEnvHumidityRaw = ENV_HUMIDITY_INVALID_RAW;
    si.extEnvPressureRaw = ENV_PRESSURE_INVALID_RAW;
    si.extEnvStatus = ExtEnvStatus::FAULT;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: N/A [FAULT]");

    // Firmware env_monitor asserts PRESENT | STALE | FAULT (0x000D) and clears VALID + values on I2C fault
    si.extEnvStatus = ExtEnvStatus::PRESENT | ExtEnvStatus::STALE | ExtEnvStatus::FAULT;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: N/A [FAULT]");

    // FAULT takes precedence over PAUSED so active hardware faults are never masked
    si.extEnvStatus = ExtEnvStatus::PRESENT | ExtEnvStatus::STALE | ExtEnvStatus::FAULT | ExtEnvStatus::PAUSED;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: N/A [FAULT]");

    // PRESENT before first sample completes renders INIT badge cleanly
    si.extEnvStatus = ExtEnvStatus::PRESENT;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: N/A [INIT]");

    si.extEnvStatus = 0;
    CHECK(fmtExtEnvTelemetry(si) == "Ext: N/A [ABSENT]");
}
