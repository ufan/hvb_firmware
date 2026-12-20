#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

// Shared register map from firmware — single UINT16 registers, raw LSB values
#include "reg_store/reg_map.h"

namespace psb::reg {

inline constexpr uint16_t MAX_CHANNELS = VC_PROTOCOL_MAX_CHANNELS;

// Poll category for each register — drives host-tool polling strategy.
enum class PollCat : uint8_t {
    Realtime = VC_POLL_REALTIME, // live measurements, status, faults — poll fast (~100 ms)
    Config   = VC_POLL_CONFIG,   // operational parameters — poll slow or on demand
    Fixed    = VC_POLL_FIXED,    // version, capabilities — read once at connect
    Command  = VC_POLL_COMMAND,  // write-only triggers — do not poll
};

// Per-register poll category constants: SYS_<NAME>_POLL and CH_<NAME>_POLL.
// Cast to PollCat for typed comparisons, e.g.:
//   static_cast<PollCat>(CH_MEASURED_VOLTAGE_POLL) == PollCat::Realtime
enum {
#define MODBUS_SYS16(name, bank, offset, poll_cat) SYS_##name##_POLL = VC_POLL_##poll_cat,
#define MODBUS_SYS32(name, bank, offset, poll_cat) SYS_##name##_POLL = VC_POLL_##poll_cat,
#define MODBUS_VC16(name, bank, offset, poll_cat)
#define MODBUS_VC32(name, bank, offset, poll_cat)
#include "reg_store/modbus_view.def"
#undef MODBUS_SYS16
#undef MODBUS_SYS32
#undef MODBUS_VC16
#undef MODBUS_VC32
};
enum {
#define MODBUS_SYS16(name, bank, offset, poll_cat)
#define MODBUS_SYS32(name, bank, offset, poll_cat)
#define MODBUS_VC16(name, bank, offset, poll_cat) CH_##name##_POLL = VC_POLL_##poll_cat,
#define MODBUS_VC32(name, bank, offset, poll_cat) CH_##name##_POLL = VC_POLL_##poll_cat,
#include "reg_store/modbus_view.def"
#undef MODBUS_SYS16
#undef MODBUS_SYS32
#undef MODBUS_VC16
#undef MODBUS_VC32
};

// channel absolute = SYS_BLOCK_BASE + offset, or CH_BLOCK_BASE(ch) + localOffset
inline constexpr uint16_t sysAddr(uint16_t off) {
    return SYS_BLOCK_BASE + off;
}
inline constexpr uint16_t chAddr(int ch, uint16_t off) {
    return static_cast<uint16_t>(CH_BLOCK_BASE(ch)) + off;
}

// Extension block address helper
inline constexpr uint16_t extAddr(uint16_t off) {
    return EXT_BLOCK_BASE + off;
}

// UINT32 packing for uptime/timestamps (HI at lower address, LO at higher)
inline uint32_t uint32FromRegs(uint16_t hi, uint16_t lo) {
    return (static_cast<uint32_t>(hi) << 16) | lo;
}

// INT32 signed packing for 32-bit telemetry/config registers (HI at lower address)
inline int32_t int32FromRegs(uint16_t hi, uint16_t lo) {
    uint32_t u = (static_cast<uint32_t>(hi) << 16) | lo;
    return static_cast<int32_t>(u);
}

inline void uint32ToRegs(uint32_t val, uint16_t& hi, uint16_t& lo) {
    hi = static_cast<uint16_t>((val >> 16) & 0xFFFFu);
    lo = static_cast<uint16_t>(val & 0xFFFFu);
}

inline void int32ToRegs(int32_t val, uint16_t& hi, uint16_t& lo) {
    uint32ToRegs(static_cast<uint32_t>(val), hi, lo);
}

// Protocol v4.0 default HVB scales:
//   voltage_scale = 1 mV/LSB (10^-3 V), current_scale = 1 pA/LSB (10^-12 A)
// Actual per-board exponents are declared by SYS_VOLTAGE_UNIT_EXP / SYS_CURRENT_UNIT_EXP.
namespace scale {
    inline constexpr double VOLTAGE_LSB_TO_V = 1e-3;   // 1 mV/LSB → V
    inline constexpr double CURRENT_LSB_TO_A = 1e-12;  // 1 pA/LSB → A

    inline constexpr double OUTPUT_CAL_DIVISOR = 10000.0;
    inline constexpr double MEAS_CAL_DIVISOR   = 1000000.0;
}

inline double voltageToV(int32_t raw, int16_t unitExp = -3) {
    return static_cast<double>(raw) * std::pow(10.0, unitExp);
}
inline int32_t voltageFromV(double v, int16_t unitExp = -3) {
    if (!std::isfinite(v)) return 0;
    const double scaled = v / std::pow(10.0, unitExp);
    if (!std::isfinite(scaled) || scaled >= 2147483647.0) return INT32_MAX;
    if (scaled <= -2147483648.0) return INT32_MIN;
    return static_cast<int32_t>(std::llround(scaled));
}
inline double currentToA(int32_t raw, int16_t unitExp = -12) {
    return static_cast<double>(raw) * std::pow(10.0, unitExp);
}
inline int32_t currentFromA(double a, int16_t unitExp = -12) {
    if (!std::isfinite(a)) return 0;
    const double scaled = a / std::pow(10.0, unitExp);
    if (!std::isfinite(scaled) || scaled >= 2147483647.0) return INT32_MAX;
    if (scaled <= -2147483648.0) return INT32_MIN;
    return static_cast<int32_t>(std::llround(scaled));
}

// Formats an already-converted ampere value with an auto-selected SI prefix
// (nA/uA/mA/A), so display code never has to assume — or hardcode a label
// for — which magnitude a given board's declared current unit lands in.
inline std::string formatAmpsAuto(double amps, int precision = 3) {
    double mag = std::fabs(amps);
    const char* unit; double scale;
    if (mag >= 1.0)          { unit = "A";  scale = 1.0; }
    else if (mag >= 1e-3)    { unit = "mA"; scale = 1e3; }
    else if (mag >= 1e-6)    { unit = "uA"; scale = 1e6; }
    else                     { unit = "nA"; scale = 1e9; }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%+.*f %s", precision, amps * scale, unit);
    return buf;
}

// Formats a packed FW_VERSION register (major:8 | minor:8 | patch:16, see
// docs/adr/005-version-management-and-board-identity.md
// §4) as "vMAJOR.MINOR.PATCH". All-zero ("v0.0.0") legitimately means "no
// real version known" (pre-v3.3 board, or an untagged firmware build) —
// not a read failure.
inline std::string formatFwVersion(uint32_t packed) {
    unsigned major = (packed >> 24) & 0xFFu;
    unsigned minor = (packed >> 16) & 0xFFu;
    unsigned patch = packed & 0xFFFFu;
    char buf[24];
    std::snprintf(buf, sizeof(buf), "v%u.%u.%u", major, minor, patch);
    return buf;
}

// Protocol compatibility rule (ADR 005 §6): exact major match required
// (a major bump is a breaking wire-format change this client cannot speak),
// and any non-negative minor within the same major series is compatible.
// Every minor bump within a major series is strictly additive (new registers
// only occupy previously-reserved slots; existing offsets and semantics never
// change), so higher-minor host tools always support lower-minor firmwares
// (gating newer additive registers via protocolAtLeast() + capability flags)
// and lower-minor host tools continue working with newer firmwares.
inline bool protocolCompatible(int major, int minor) {
    return major == VC_PROTOCOL_MAJOR && minor >= 0;
}

// Feature-level minor-version gate for additive registers within the same
// major protocol series (e.g. v3.1 CAL_K_EXP, v3.2 CURRENT_UNIT_EXP,
// v3.3 BOARD_HW_REVISION, v3.4 EXT_ENV_*).
inline bool protocolAtLeast(int major, int minor, int reqMajor, int reqMinor) {
    return major > reqMajor || (major == reqMajor && minor >= reqMinor);
}

// Time — single-register UINT16 seconds
inline double intervalToS(uint16_t raw) {
    return static_cast<double>(raw) * 0.1;  // seconds x10
}
inline uint16_t intervalFromS(double s) {
    if (!std::isfinite(s) || s <= 0.0) return 0;
    const double scaled = s * 10.0;
    if (scaled >= 65535.0) return 65535;
    return static_cast<uint16_t>(std::llround(scaled));
}

} // namespace psb::reg
