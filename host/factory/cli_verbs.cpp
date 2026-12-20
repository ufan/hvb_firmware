// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "cli_verbs.h"

#include "board_catalog.h"
#include "channel_policy.h"
#include "psb_modbus_client.h"
#include "register_map.h"
#include "tool_version.h"
#include "topology_config.h"
#include "topology_rules.h"

#include <CLI/CLI.hpp>

#include <chrono>
#include <cmath>
#include <csignal>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <thread>
#include <vector>

extern std::string renderMonitorTable(const psb::SystemInfo&,
                                      const std::vector<psb::ChannelInfo>&);

namespace psb::factory {

namespace {

// ============================================================================
//  Output helpers — raw LSB + estimated physical
// ============================================================================

std::string formatVRaw(int64_t raw, int16_t voltageUnitExp = -3) {
    const auto v = psb::reg::voltageToV(static_cast<int32_t>(raw), voltageUnitExp);
    std::ostringstream ss;
    const int decimals = (voltageUnitExp <= -3) ? 3 : 1;
    ss << raw << " LSB ≈ " << std::showpos << std::fixed << std::setprecision(decimals) << v << " V";
    return ss.str();
}

std::string formatIRaw(int32_t raw, int16_t currentUnitExp) {
    const auto a = psb::reg::currentToA(raw, currentUnitExp);
    std::ostringstream ss;
    ss << raw << " LSB ≈ " << psb::reg::formatAmpsAuto(a);
    return ss.str();
}

struct StreamFlagsGuard {
    std::ostream& os;
    std::ios_base::fmtflags flags;
    char fill;
    explicit StreamFlagsGuard(std::ostream& s)
        : os(s), flags(s.flags()), fill(s.fill()) {}
    ~StreamFlagsGuard() {
        os.flags(flags);
        os.fill(fill);
    }
};

void printSep(const std::string& left, const std::string& right) {
    StreamFlagsGuard guard(std::cout);
    std::cout << std::left << std::setw(24) << left << " " << right << "\n";
}

// Mirrors enum vc_baud_rate_code (include/modbus_adapter/modbus_adapter.h).
const char* baudRateCodeName(uint16_t code) {
    switch (code) {
    case 1:  return "9600";
    case 2:  return "19200";
    case 3:  return "38400";
    default: return "115200";
    }
}

void printStatusBits(uint16_t status) {
    auto yn = [status](uint16_t m) { return (status & m) ? "Yes" : "No"; };
    std::cout << "  Output Drive:     " << yn(psb::ChStatus::OUTPUT_DRIVE_NONZERO) << "\n";
    std::cout << "  Output Enable:    " << yn(psb::ChStatus::OUTPUT_ENABLE_ACTIVE) << "\n";
    std::cout << "  Ramping:          " << yn(psb::ChStatus::RAMPING_ACTIVE) << "\n";
    std::cout << "  Active Fault:     " << yn(psb::ChStatus::ACTIVE_FAULT) << "\n";
    std::cout << "  Fault History:    " << yn(psb::ChStatus::FAULT_HISTORY) << "\n";
    std::cout << "  Cooldown:         " << yn(psb::ChStatus::COOLDOWN_ACTIVE) << "\n";
    std::cout << "  Meas Stale:       " << yn(psb::ChStatus::MEASUREMENT_STALE) << "\n";
}

void printFaultCause(uint16_t fault, const char* label) {
    {
        StreamFlagsGuard guard(std::cout);
        std::cout << std::left << std::setw(22) << label;
    }
    if (fault == 0) { std::cout << "None\n"; return; }
    bool first = true;
    auto p = [&](const char* s) { if (!first) std::cout << ","; std::cout << s; first = false; };
    if (fault & psb::FaultCause::CURRENT)        p("CL");
    if (fault & psb::FaultCause::MEASUREMENT)    p("MI");
    if (fault & psb::FaultCause::HARDWARE)       p("HW");
    if (fault & psb::FaultCause::INTERLOCK)      p("IL");
    if (fault & psb::FaultCause::RETRY_EXHAUST)  p("RE");
    if (fault & psb::FaultCause::CFG_INVALID)    p("CI");
    if (fault & psb::FaultCause::STALE)          p("ST");
    std::cout << "\n";
}

std::string formatHex(uint16_t v) {
    std::ostringstream ss;
    ss << "0x" << std::hex << std::setw(4) << std::setfill('0') << v;
    return ss.str();
}

std::string formatExtEnvSummary(const psb::SystemInfo& info) {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(1);
    if (auto t = info.extEnvTempC()) {
        ss << *t << " °C";
    } else {
        ss << "N/A";
    }
    ss << ", ";
    if (auto h = info.extEnvHumidityPct()) {
        ss << *h << " %RH";
    } else {
        ss << "N/A";
    }
    ss << ", ";
    if (auto p = info.extEnvPressureHpa()) {
        ss << *p << " hPa";
    } else {
        ss << "N/A";
    }
    ss << " [" << psb::formatExtEnvStatus(info.extEnvStatus) << "]";
    return ss.str();
}

std::string formatExtEnvPollInterval(uint16_t intervalSec, uint16_t status) {
    if (intervalSec == 0 || (status & psb::ExtEnvStatus::PAUSED)) {
        return std::to_string(intervalSec) + " s (PAUSED)";
    }
    return std::to_string(intervalSec) + " s";
}

volatile sig_atomic_t g_running = 1;
void sigintHandler(int) { g_running = 0; }

int cmdListPorts() {
    auto ports = psb::PsbModbusClient::scanPorts();
    if (ports.empty()) { std::cout << "No serial ports found.\n"; return 0; }
    for (const auto& p : ports) std::cout << p << "\n";
    return 0;
}

int cmdInfo(psb::PsbModbusClient& client, const std::string& toolLabel) {
    psb::SystemInfo info;
    if (!client.readSystemInfo(info)) {
        std::cerr << "Error reading system info: " << client.lastError() << "\n";
        return 1;
    }
    std::cout << "=== System Info ===\n";
    printSep("Tool:", toolLabel + " " + TOOL_VERSION_STRING);
    printSep("Protocol:", std::to_string(info.protoMajor) + "." + std::to_string(info.protoMinor));
    printSep("Variant:", psb::catalog::variantName(info.variantId) + " ("
        + psb::catalog::variantFamily(info.variantId) + ", "
        + psb::catalog::hwRevisionLabel(info.boardHwRevision) + ")");
    printSep("Cap Flags:", std::to_string(info.sysCapFlags) + " "
        + (info.sysCapFlags & psb::SysCap::AUTOMATIC_MODE ? "[Auto]" : "")
        + (info.sysCapFlags & psb::SysCap::ENV_SENSOR ? "[Env]" : "")
        + (info.sysCapFlags & psb::SysCap::CALIBRATION_MODE ? "[Cal]" : "")
        + (info.sysCapFlags & psb::SysCap::EXT_ENV_SENSOR ? "[ExtEnv]" : ""));
    printSep("Channels:", std::to_string(info.supportedChannels) + " (mask " + formatHex(info.activeChMask) + ")");
    if (info.sysCapFlags & psb::SysCap::ENV_SENSOR) {
        printSep("Board Temp:", std::to_string(info.boardTempRaw) + " raw");
        printSep("Humidity:", std::to_string(info.boardHumidityRaw) + " raw");
    } else {
        printSep("Board Temp:", "n/a — no environment sensor");
        printSep("Humidity:", "n/a — no environment sensor");
    }
    if (info.hasExtEnvSensor()) {
        printSep("Ext Env:", formatExtEnvSummary(info));
        printSep("Ext Env Poll:", formatExtEnvPollInterval(info.extEnvPollIntervalSec, info.extEnvStatus));
    }
    printSep("Uptime:", std::to_string(info.uptimeSec) + " s");
    printSep("FW Version:", psb::reg::formatFwVersion(info.fwVersion));
    printSep("Active OpMode:", psb::opModeName(info.activeOpMode));
    printSep("Sys Status:", formatHex(info.sysStatus));
    printSep("Fault Cause:", formatHex(info.faultCause));
    return 0;
}

int cmdStatus(psb::PsbModbusClient& client) {
    psb::SystemInfo sysInfo;
    if (!client.readSystemInfo(sysInfo)) {
        std::cerr << "Error reading system info: " << client.lastError() << "\n";
        return 1;
    }
    if (sysInfo.hasExtEnvSensor()) {
        printSep("Ext Env:", formatExtEnvSummary(sysInfo));
        printSep("Ext Env Poll:", formatExtEnvPollInterval(sysInfo.extEnvPollIntervalSec, sysInfo.extEnvStatus));
        std::cout << "\n";
    }
    for (int ch = 0; ch < sysInfo.supportedChannels; ++ch) {
        psb::ChannelInfo ci;
        if (!client.readChannelInfo(ch, 0, ci)) {
            std::cerr << "Error reading ch" << ch << ": " << client.lastError() << "\n";
            return 1;
        }
        std::cout << "=== Channel " << ch << " ===\n";
        std::string vStr = formatVRaw(ci.voltageRaw, sysInfo.voltageUnitExp);
        if (ci.hasRawAdcVoltage) {
            vStr += " (24-bit raw=" + std::to_string(ci.rawAdcVoltage) + ")";
        }
        printSep("Measured Voltage:", vStr);
        std::string iStr = formatIRaw(ci.currentRaw, sysInfo.currentUnitExp);
        if (ci.hasRawAdcCurrent) {
            iStr += " (24-bit raw=" + std::to_string(ci.rawAdcCurrent) + ")";
        }
        printSep("Measured Current:", iStr);
        printSep("Operational Target:", formatVRaw(ci.operationalTargetVoltageRaw, sysInfo.voltageUnitExp));
        printSep("Status:", formatHex(ci.status));
        printStatusBits(ci.status);
        printFaultCause(ci.activeFault, "Active Fault:");
        printFaultCause(ci.faultHistory, "Fault History:");
        printSep("Last Prot Output:", psb::outputActionName(static_cast<psb::OutputAction>(ci.lastProtOutputAction)));
        printSep("Retries:", std::to_string(ci.retryCount));
        printSep("Cooldown:", std::to_string(ci.cooldownSec) + " s");
        printSep("Last Fault TS:", std::to_string(ci.lastFaultTimestamp) + " s");
        printSep("Cap Flags:", formatHex(ci.chCapFlags)
            + (ci.chCapFlags & CH_CAP_OUTPUT_ENABLE ? " [OutEn]" : "")
            + (ci.chCapFlags & CH_CAP_RAW_OUTPUT_DRIVE ? " [RawDrive]" : "")
            + (ci.chCapFlags & CH_CAP_VOLTAGE_MEASUREMENT ? " [VMeas]" : "")
            + (ci.chCapFlags & CH_CAP_CURRENT_MEASUREMENT ? " [IMeas]" : ""));
        if (ch != sysInfo.supportedChannels - 1) std::cout << "\n";
    }
    return 0;
}

int cmdMonitor(psb::PsbModbusClient& client, int intervalSec) {
    if (!client.isConnected()) { std::cerr << "Not connected\n"; return 1; }

    auto info = client.readSystemInfo();
    if (!client.isConnected()) { std::cerr << "Error\n"; return 1; }
    std::vector<psb::ChannelInfo> channels;
    for (int ch = 0; ch < info.supportedChannels; ++ch)
        channels.push_back(client.readChannelInfo(ch));

    g_running = 1;
    ::signal(SIGINT, sigintHandler);
    while (g_running) {
        client.readSystemStatus(info);
        for (int ch = 0; ch < static_cast<int>(channels.size()); ++ch)
            client.readChannelStatus(ch, channels[ch].chCapFlags, channels[ch]);
        std::cout << "\033[2J\033[H" << renderMonitorTable(info, channels) << std::flush;
        for (int i = 0; i < intervalSec && g_running; ++i)
            std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    std::cout << "\n";
    return 0;
}

int cmdSystemConfig(psb::PsbModbusClient& client) {
    auto info = client.readSystemInfo();
    auto cfg = client.readSystemConfig();
    if (!client.isConnected()) return 1;
    std::cout << "=== System Configuration ===\n";
    printSep("Operating Mode:", psb::opModeName(cfg.operatingMode));
    printSep("Startup Ch Policy:", std::to_string(cfg.startupChannelPolicy));
    printSep("Slave Address:", std::to_string(cfg.slaveAddr));
    printSep("Baud Rate:", baudRateCodeName(cfg.baudRateCode));
    if (info.hasExtEnvSensor()) {
        printSep("Ext Env Poll:", formatExtEnvPollInterval(cfg.extEnvPollIntervalSec, info.extEnvStatus));
    }
    return 0;
}

int cmdChannelConfig(psb::PsbModbusClient& client, int ch) {
    uint16_t caps = client.readChannelInfo(ch).chCapFlags;
    auto cfg = client.readChannelConfig(ch, caps);
    if (!client.isConnected()) return 1;
    auto sysInfo = client.readSystemInfo();
    int16_t voltageUnitExp = sysInfo.voltageUnitExp;
    int16_t currentUnitExp = sysInfo.currentUnitExp;
    std::cout << "=== Channel " << ch << " Configuration ===\n";
    if (psb::ChannelPolicy::supportsTargetVoltageConfig(caps)) {
        printSep("Configured Target:", formatVRaw(cfg.configuredTargetVRaw, voltageUnitExp));
    } else if (psb::ChannelPolicy::supportsOutputEnabledConfig(caps)) {
        printSep("Output Enabled (cfg):", cfg.outputEnabledCfg ? "1 (on)" : "0 (off)");
    } else {
        printSep("Output Enabled (cfg):", "n/a — channel is locked always-on");
    }
    printSep("Output Action:", psb::outputActionName(cfg.outputAction));
    printSep("Fault Command:", psb::faultCommandName(cfg.faultCommand));
    if (psb::ChannelPolicy::supportsTargetVoltageConfig(caps)) {
        printSep("Ramp Up:", std::to_string(cfg.rampUpStepRaw) + " raw / " + std::to_string(cfg.rampUpInterval) + " s");
        printSep("Ramp Down:", std::to_string(cfg.rampDownStepRaw) + " raw / " + std::to_string(cfg.rampDownInterval) + " s");
    } else {
        printSep("Ramp Up/Down:", "n/a — no DAC");
    }
    printSep("Recovery Policy:", psb::recoveryPolicyName(cfg.recoveryPolicyMode));
    printSep("Auto Retry:", "delay=" + std::to_string(cfg.autoRetryDelay) + "s  max="
             + std::to_string(cfg.autoRetryMaxCount) + "  window=" + std::to_string(cfg.autoRetryWindow) + "s");
    printSep("I Safe Band:", std::to_string(cfg.currentSafeBandPct) + "%");
    if (psb::ChannelPolicy::supportsCurrentProtection(caps)) {
        printSep("I Protection:", std::string(psb::protectionModeName(cfg.iProtMode)) + " / "
                 + psb::outputActionName(cfg.iProtOutputAction) + " / " + formatIRaw(cfg.iLimitThresholdRaw, currentUnitExp));
    } else {
        printSep("I Protection:", "n/a — no current measurement");
    }
    if (psb::ChannelPolicy::supportsAutoDerate(caps)) {
        printSep("Derate Step:", formatVRaw(cfg.derateStepRaw, voltageUnitExp));
    } else {
        printSep("Derate Step:", "n/a — needs DAC + voltage measurement");
    }
    return 0;
}

int cmdChannelCal(psb::PsbModbusClient& client, int ch) {
    auto cal = client.readChannelCalConfig(ch);
    if (!client.isConnected()) return 1;
    std::cout << "=== Channel " << ch << " Calibration ===\n";
    auto expTag = [](int16_t exp) {
        return " (x10^" + std::to_string(exp) + ")";
    };
    printSep("Output:", "K=" + std::to_string(cal.outCalK) + expTag(cal.outCalKExp)
             + "  B=" + std::to_string(cal.outCalB) + " (DAC counts)");
    printSep("Meas V:", "K=" + std::to_string(cal.measVCalK) + expTag(cal.measVCalKExp)
             + "  B=" + std::to_string(cal.measVCalB) + " (raw LSB)");
    printSep("Meas I:", "K=" + std::to_string(cal.measICalK) + expTag(cal.measICalKExp)
             + "  B=" + std::to_string(cal.measICalB) + " (raw LSB)");
    return 0;
}

int cmdRawFc04(psb::PsbModbusClient& client, uint16_t addr, uint16_t count) {
    std::vector<uint16_t> buf(count);
    if (!client.readInputRegs(addr, count, buf.data())) { std::cerr << client.lastError() << "\n"; return 1; }
    StreamFlagsGuard guard(std::cout);
    std::cout << std::right << std::hex << std::uppercase;
    for (uint16_t i = 0; i < count; ++i)
        std::cout << std::setw(4) << std::setfill('0') << buf[i] << (i % 8 == 7 ? "\n" : " ");
    std::cout << "\n";
    return 0;
}

int cmdRawFc03(psb::PsbModbusClient& client, uint16_t addr, uint16_t count) {
    std::vector<uint16_t> buf(count);
    if (!client.readHoldingRegs(addr, count, buf.data())) { std::cerr << client.lastError() << "\n"; return 1; }
    StreamFlagsGuard guard(std::cout);
    std::cout << std::right << std::hex << std::uppercase;
    for (uint16_t i = 0; i < count; ++i)
        std::cout << std::setw(4) << std::setfill('0') << buf[i] << (i % 8 == 7 ? "\n" : " ");
    std::cout << "\n";
    return 0;
}

int cmdRawFc06(psb::PsbModbusClient& client, uint16_t addr, uint16_t value) {
    if (!client.writeReg16(addr, value)) { std::cerr << client.lastError() << "\n"; return 1; }
    std::cout << "OK\n";
    return 0;
}

int cmdRawFc16(psb::PsbModbusClient& client,
               uint32_t addr,
               const std::vector<std::string>& rawValues) {
    if (addr > 0xFFFFu) {
        std::cerr << "Error: address out of uint16 range: " << addr << "\n";
        return 1;
    }
    if (rawValues.empty() || rawValues.size() > 123u) {
        std::cerr << "Error: fc16 requires 1..123 register values\n";
        return 1;
    }
    std::vector<uint16_t> words;
    words.reserve(rawValues.size());
    for (const auto& token : rawValues) {
        try {
            size_t pos = 0;
            const unsigned long parsed = std::stoul(token, &pos, 0);
            if (pos != token.size() || parsed > 0xFFFFul) {
                std::cerr << "Error: register value out of uint16 range: " << token << "\n";
                return 1;
            }
            words.push_back(static_cast<uint16_t>(parsed));
        } catch (const std::exception&) {
            std::cerr << "Error: invalid register value: " << token << "\n";
            return 1;
        }
    }
    if (!client.writeRegs(static_cast<uint16_t>(addr),
                          static_cast<uint16_t>(words.size()),
                          words.data())) {
        std::cerr << client.lastError() << "\n";
        return 1;
    }
    std::cout << "OK\n";
    return 0;
}

} // namespace

int runCliVerbs(int argc,
                char** argv,
                const std::string& toolLabel,
                psb::PsbModbusClient* testClientOverride) {
    CLI::App app{"PSB Factory & Engineering CLI"};
    app.set_version_flag("--version", toolLabel + " " + TOOL_VERSION_STRING);

    // Global option variables — declared in outer scope for CLI11 lifetime safety
    std::string port;
    int baud = 115200, slaveId = 1, timeout = 500;
    bool save = false;
    std::string topologyPath = psb::TopologyConfig::defaultPath();
    std::string boardNickname;
    app.add_option("-p,--port", port, "Serial port (quick single-board connect, bypasses --topology)");
    app.add_option("-b,--baud", baud, "Baud rate")
        ->check(CLI::IsMember({9600, 19200, 38400, 115200}));
    app.add_option("-i,--id,--slave", slaveId, "Slave ID")->check(CLI::Range(0, 247));
    app.add_option("-t,--timeout", timeout, "Timeout ms");
    auto* topologyOpt = app.add_option("-T,--topology", topologyPath,
        "Topology config file (default: " + topologyPath + ")");
    app.add_option("--board", boardNickname,
        "Board nickname to use from --topology (required if it has more than one board)");
    app.add_flag("--save", save, "Save the connection just used to --topology (or its default path)");

    // Monitor
    int interval = 2;
    auto* monitorCmd = app.add_subcommand("monitor", "Live polling");
    monitorCmd->add_option("interval", interval, "Poll interval (s)");

    // System subcommand option variables
    std::string sys_mode;
    uint16_t sys_addr_val = 1;
    uint16_t sys_baud_code = 0;
    uint16_t sys_ext_env_interval = 0;
    uint16_t sys_startup_policy = 0;

    // Channel / convenience verb option variables
    int ch = 0;
    int on_ch = 0;
    int off_ch = 0;
    int set_v_ch = 0;
    int32_t set_v_raw = 0;
    std::string ch_output_action;
    std::string ch_fault_cmd;
    int32_t ch_voltage_raw = 0;
    uint16_t ch_enable_cfg = 0;
    uint32_t ch_ramp_up_step = 0;
    uint16_t ch_ramp_up_interval = 0;
    uint32_t ch_ramp_dn_step = 0;
    uint16_t ch_ramp_dn_interval = 0;
    std::string ch_recovery_policy;
    int ch_recovery_d = 0, ch_recovery_mx = 0, ch_recovery_w = 0;
    uint16_t ch_safe_band_pct = 10;
    std::string ch_prot_i_mode, ch_prot_i_action;
    int32_t ch_prot_i_thresh = 0;
    uint32_t ch_derate_step = 0;

    // Raw subcommand option variables
    uint16_t raw_fc04_addr = 0, raw_fc04_count = 16;
    uint16_t raw_fc03_addr = 0, raw_fc03_count = 16;
    uint32_t raw_fc06_addr = 0, raw_fc06_value = 0;
    uint32_t raw_fc16_addr = 0;
    std::vector<std::string> raw_fc16_values;

    psb::PsbModbusClient ownedClient;
    psb::PsbModbusClient* clientPtr = testClientOverride ? testClientOverride : &ownedClient;
    int cmdExitCode = 0;
    auto recordWriteResult = [&](bool ok) {
        if (ok) {
            std::cout << "OK\n";
        } else {
            const std::string err = clientPtr->lastError();
            std::cerr << (err.empty() ? "command failed" : err) << "\n";
            cmdExitCode = 1;
        }
    };

    monitorCmd->callback([&]() { cmdExitCode = cmdMonitor(*clientPtr, interval); });

    // Discovery
    auto* listCmd = app.add_subcommand("list", "Discovery")->require_subcommand(1);
    listCmd->add_subcommand("ports", "List serial ports")->callback([&]() { cmdExitCode = cmdListPorts(); });
    auto* portsCmd = app.add_subcommand("ports", "List serial ports");
    portsCmd->callback([&]() { cmdExitCode = cmdListPorts(); });

    // Top-level reads
    app.add_subcommand("info", "System info dump")->callback([&]() { cmdExitCode = cmdInfo(*clientPtr, toolLabel); });
    app.add_subcommand("status", "Channel summary")->callback([&]() { cmdExitCode = cmdStatus(*clientPtr); });

    // Top-level convenience verbs (set-voltage / on / off)
    auto* setVoltageCmd = app.add_subcommand("set-voltage", "Set configured target voltage (raw LSB) — DAC channels only");
    setVoltageCmd->add_option("channel", set_v_ch, "0.." + std::to_string(psb::reg::MAX_CHANNELS - 1))
        ->required()->check(CLI::Range(0, static_cast<int>(psb::reg::MAX_CHANNELS) - 1));
    setVoltageCmd->add_option("raw", set_v_raw, "Raw LSB value")->required();
    setVoltageCmd->callback([&]() {
        uint16_t caps = clientPtr->readChannelInfo(set_v_ch).chCapFlags;
        if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
            std::cerr << "ch" << set_v_ch << " has no DAC (CH_CAP_RAW_OUTPUT_DRIVE absent) — "
                      << "use 'channel " << set_v_ch << " enable-cfg' for a fixed-voltage channel instead\n";
            cmdExitCode = 1;
            return;
        }
        recordWriteResult(clientPtr->writeConfiguredTargetVoltage(set_v_ch, set_v_raw));
    });

    auto* onCmd = app.add_subcommand("on", "Enable channel output");
    onCmd->add_option("channel", on_ch, "0.." + std::to_string(psb::reg::MAX_CHANNELS - 1))
        ->required()->check(CLI::Range(0, static_cast<int>(psb::reg::MAX_CHANNELS) - 1));
    onCmd->callback([&]() {
        recordWriteResult(clientPtr->sendOutputAction(on_ch, psb::OutputAction::Enable));
    });

    auto* offCmd = app.add_subcommand("off", "Disable channel output gracefully");
    offCmd->add_option("channel", off_ch, "0.." + std::to_string(psb::reg::MAX_CHANNELS - 1))
        ->required()->check(CLI::Range(0, static_cast<int>(psb::reg::MAX_CHANNELS) - 1));
    offCmd->callback([&]() {
        uint16_t caps = clientPtr->readChannelInfo(off_ch).chCapFlags;
        if (!(caps & CH_CAP_OUTPUT_ENABLE)) {
            std::cerr << "ch" << off_ch << " is locked always-on (CH_CAP_OUTPUT_ENABLE absent) — "
                      << "disable will be rejected by the device\n";
        }
        recordWriteResult(clientPtr->sendOutputAction(off_ch, psb::OutputAction::DisableGraceful));
    });

    // System subcommands
    auto* sysCmd = app.add_subcommand("system", "System config read/write")->require_subcommand(1);
    sysCmd->add_subcommand("config", "Read system config")->callback([&]() { cmdExitCode = cmdSystemConfig(*clientPtr); });

    auto* sysMode = sysCmd->add_subcommand("mode", "Set operating mode");
    sysMode->add_option("mode", sys_mode, "NORMAL|AUTO")->required();
    sysMode->callback([&]() {
        if (sys_mode != "AUTO" && sys_mode != "NORMAL") {
            std::cerr << "Error: mode must be NORMAL or AUTO\n";
            cmdExitCode = 1;
            return;
        }
        recordWriteResult(clientPtr->writeOperatingMode(
            sys_mode == "AUTO" ? psb::OpMode::Automatic : psb::OpMode::Normal));
    });

    auto* sysStartupPol = sysCmd->add_subcommand("startup-policy", "Set startup channel policy");
    sysStartupPol->add_option("policy", sys_startup_policy, "0=load-nvs, 1=factory-default")->required()->check(CLI::Range(0u, 1u));
    sysStartupPol->callback([&]() {
        recordWriteResult(clientPtr->writeStartupChannelPolicy(sys_startup_policy));
    });

    auto* sysAddr = sysCmd->add_subcommand("addr", "Set slave address");
    sysAddr->add_option("addr", sys_addr_val, "0-247")->required()->check(CLI::Range(0u, 247u));
    sysAddr->callback([&]() {
        recordWriteResult(clientPtr->writeSlaveAddress(sys_addr_val));
    });

    auto* sysBaud = sysCmd->add_subcommand("baud", "Set baud rate");
    sysBaud->add_option("code", sys_baud_code, "0=115200,1=9600,2=19200,3=38400")
        ->required()->check(CLI::Range(0u, 3u));
    sysBaud->callback([&]() {
        recordWriteResult(clientPtr->writeBaudRateCode(sys_baud_code));
    });

    auto* sysExtEnvInterval = sysCmd->add_subcommand("ext-env-interval", "Read or set external env sensor poll interval (0=paused, 1..3600 s)");
    auto* sysExtEnvIntervalOpt = sysExtEnvInterval->add_option("seconds", sys_ext_env_interval, "0=paused, 1..3600 s")
        ->check(CLI::Range(0u, static_cast<unsigned>(psb::EXT_ENV_POLL_INTERVAL_MAX_SEC)));
    sysExtEnvInterval->callback([&]() {
        auto info = clientPtr->readSystemInfo();
        if (!clientPtr->isConnected()) {
            std::cerr << clientPtr->lastError() << "\n";
            cmdExitCode = 1;
            return;
        }
        if (!info.hasExtEnvSensor()) {
            std::cerr << "external environment sensor not supported by board\n";
            cmdExitCode = 1;
            return;
        }
        if (sysExtEnvIntervalOpt->count() == 0) {
            std::cout << formatExtEnvPollInterval(info.extEnvPollIntervalSec, info.extEnvStatus) << "\n";
            return;
        }
        recordWriteResult(clientPtr->setExtEnvPollInterval(sys_ext_env_interval));
    });

    sysCmd->add_subcommand("save", "Save system params")->callback([&]() { recordWriteResult(clientPtr->sendParamAction(-1, psb::ParamAction::Save)); });
    sysCmd->add_subcommand("load", "Load system params")->callback([&]() { recordWriteResult(clientPtr->sendParamAction(-1, psb::ParamAction::Load)); });
    sysCmd->add_subcommand("factory", "Factory reset system")->callback([&]() { recordWriteResult(clientPtr->sendParamAction(-1, psb::ParamAction::FactoryReset)); });

    // Calibration session commands
    auto* calCmd = app.add_subcommand("cal", "Calibration session commands")->require_subcommand(1);
    calCmd->add_subcommand("exit", "Exit calibration mode and restore the pre-calibration operating mode")
        ->callback([&]() {
            recordWriteResult(clientPtr->exitCalibrationMode());
        });

    // Channel subcommands
    auto* chCmd = app.add_subcommand("channel", "Channel operations");
    chCmd->add_option("channel", ch, "0.." + std::to_string(psb::reg::MAX_CHANNELS - 1))
        ->required()->check(CLI::Range(0, static_cast<int>(psb::reg::MAX_CHANNELS) - 1));
    chCmd->require_subcommand(1);

    chCmd->add_subcommand("info", "Measurements")->callback([&]() {
        psb::ChannelInfo ci;
        if (!clientPtr->readChannelInfo(ch, 0, ci)) {
            std::cerr << "Error reading ch" << ch << ": " << clientPtr->lastError() << "\n";
            cmdExitCode = 1;
            return;
        }
        const auto sysInfo = clientPtr->readSystemInfo();
        const int16_t voltageUnitExp = sysInfo.voltageUnitExp;
        const int16_t currentUnitExp = sysInfo.currentUnitExp;
        std::cout << "=== Channel " << ch << " ===\n";
        std::string vStr = formatVRaw(ci.voltageRaw, voltageUnitExp);
        if (ci.hasRawAdcVoltage) {
            vStr += " (24-bit raw=" + std::to_string(ci.rawAdcVoltage) + ")";
        }
        printSep("Measured V:", vStr);
        std::string iStr = formatIRaw(ci.currentRaw, currentUnitExp);
        if (ci.hasRawAdcCurrent) {
            iStr += " (24-bit raw=" + std::to_string(ci.rawAdcCurrent) + ")";
        }
        printSep("Measured I:", iStr);
        printSep("Operational Target:", formatVRaw(ci.operationalTargetVoltageRaw, voltageUnitExp));
        printSep("Status:", formatHex(ci.status));
        printStatusBits(ci.status);
        printFaultCause(ci.activeFault, "Active Fault:");
        printFaultCause(ci.faultHistory, "Fault History:");
        printSep("Last Prot:", psb::outputActionName(static_cast<psb::OutputAction>(ci.lastProtOutputAction)));
        printSep("Retries:", std::to_string(ci.retryCount));
        printSep("Cooldown:", std::to_string(ci.cooldownSec) + "s");
    });
    chCmd->add_subcommand("config", "Configuration")->callback([&]() { cmdExitCode = cmdChannelConfig(*clientPtr, ch); });
    chCmd->add_subcommand("cal", "Calibration")->callback([&]() { cmdExitCode = cmdChannelCal(*clientPtr, ch); });

    auto* chOutput = chCmd->add_subcommand("output", "Set output action");
    chOutput->add_option("action", ch_output_action, "NONE|ENABLE|DISABLE-GRACEFUL|DISABLE-IMMEDIATE")->required();
    chOutput->callback([&]() {
        psb::OutputAction oa = psb::OutputAction::None;
        if (ch_output_action == "NONE") oa = psb::OutputAction::None;
        else if (ch_output_action == "ENABLE") oa = psb::OutputAction::Enable;
        else if (ch_output_action == "DISABLE-GRACEFUL") oa = psb::OutputAction::DisableGraceful;
        else if (ch_output_action == "DISABLE-IMMEDIATE") oa = psb::OutputAction::DisableImmediate;
        else {
            std::cerr << "Error: action must be NONE|ENABLE|DISABLE-GRACEFUL|DISABLE-IMMEDIATE\n";
            cmdExitCode = 1;
            return;
        }
        bool isDisable = (oa == psb::OutputAction::DisableGraceful || oa == psb::OutputAction::DisableImmediate);
        if (isDisable) {
            uint16_t caps = clientPtr->readChannelInfo(ch).chCapFlags;
            if (!(caps & CH_CAP_OUTPUT_ENABLE)) {
                std::cerr << "ch" << ch << " is locked always-on (CH_CAP_OUTPUT_ENABLE absent) — "
                          << "disable will be rejected by the device\n";
            }
        }
        recordWriteResult(clientPtr->sendOutputAction(ch, oa));
    });

    auto* chFault = chCmd->add_subcommand("fault", "Fault command");
    chFault->add_option("cmd", ch_fault_cmd, "CLEAR-ACTIVE|CLEAR-HISTORY")->required();
    chFault->callback([&]() {
        psb::ChannelFaultCommand fc = psb::ChannelFaultCommand::None;
        if (ch_fault_cmd == "CLEAR-ACTIVE") fc = psb::ChannelFaultCommand::ClearActiveFaultBlock;
        else if (ch_fault_cmd == "CLEAR-HISTORY") fc = psb::ChannelFaultCommand::ClearFaultHistory;
        else {
            std::cerr << "Error: cmd must be CLEAR-ACTIVE|CLEAR-HISTORY\n";
            cmdExitCode = 1;
            return;
        }
        recordWriteResult(clientPtr->sendChannelFaultCommand(ch, fc));
    });

    auto* chVoltage = chCmd->add_subcommand("voltage", "Set configured target voltage (raw LSB) — DAC channels only");
    chVoltage->add_option("raw", ch_voltage_raw, "Raw LSB value")->required();
    chVoltage->callback([&]() {
        uint16_t caps = clientPtr->readChannelInfo(ch).chCapFlags;
        if (!(caps & CH_CAP_RAW_OUTPUT_DRIVE)) {
            std::cerr << "ch" << ch << " has no DAC (CH_CAP_RAW_OUTPUT_DRIVE absent) — "
                      << "use 'channel " << ch << " enable-cfg' for a fixed-voltage channel instead\n";
            cmdExitCode = 1;
            return;
        }
        recordWriteResult(clientPtr->writeConfiguredTargetVoltage(ch, ch_voltage_raw));
    });

    auto* chEnableCfg = chCmd->add_subcommand("enable-cfg",
        "Set startup/AUTOMATIC-mode desired on/off state (0|1) — fixed-voltage channels only");
    chEnableCfg->add_option("value", ch_enable_cfg, "0=off, 1=on")->required()->check(CLI::Range(0u, 1u));
    chEnableCfg->callback([&]() {
        uint16_t caps = clientPtr->readChannelInfo(ch).chCapFlags;
        if (caps & CH_CAP_RAW_OUTPUT_DRIVE) {
            std::cerr << "ch" << ch << " has a DAC (CH_CAP_RAW_OUTPUT_DRIVE) — "
                      << "use 'channel " << ch << " voltage' instead\n";
            cmdExitCode = 1;
            return;
        }
        if (!(caps & CH_CAP_OUTPUT_ENABLE)) {
            std::cerr << "ch" << ch << " is locked always-on (CH_CAP_OUTPUT_ENABLE absent) — "
                      << "startup state can't be changed\n";
            cmdExitCode = 1;
            return;
        }
        recordWriteResult(clientPtr->writeOutputEnabled(ch, ch_enable_cfg != 0));
    });

    auto* chRampUp = chCmd->add_subcommand("ramp-up", "Set ramp up (raw step, interval in seconds)");
    chRampUp->add_option("step", ch_ramp_up_step, "Raw LSB")->required();
    chRampUp->add_option("interval", ch_ramp_up_interval, "Interval in seconds")->required();
    chRampUp->callback([&]() { recordWriteResult(clientPtr->writeRampUp(ch, ch_ramp_up_step, ch_ramp_up_interval)); });

    auto* chRampDn = chCmd->add_subcommand("ramp-down", "Set ramp down (raw step, interval in seconds)");
    chRampDn->add_option("step", ch_ramp_dn_step, "Raw LSB")->required();
    chRampDn->add_option("interval", ch_ramp_dn_interval, "Interval in seconds")->required();
    chRampDn->callback([&]() { recordWriteResult(clientPtr->writeRampDown(ch, ch_ramp_dn_step, ch_ramp_dn_interval)); });

    auto* chRecovery = chCmd->add_subcommand("recovery", "Set channel recovery policy");
    chRecovery->add_option("policy", ch_recovery_policy, "MANUAL-LATCH|AUTO-RETRY|AUTO-DERATE|NEVER-RETRY")->required();
    chRecovery->add_option("delay", ch_recovery_d, "Cooldown seconds")->required();
    chRecovery->add_option("max", ch_recovery_mx, "Max retries")->required();
    chRecovery->add_option("window", ch_recovery_w, "Retry window seconds")->required();
    chRecovery->callback([&]() {
        psb::RecoveryPolicy rp = psb::RecoveryPolicy::ManualLatch;
        if (ch_recovery_policy == "MANUAL-LATCH") rp = psb::RecoveryPolicy::ManualLatch;
        else if (ch_recovery_policy == "AUTO-RETRY") rp = psb::RecoveryPolicy::AutoRetry;
        else if (ch_recovery_policy == "AUTO-DERATE") rp = psb::RecoveryPolicy::AutoDerateRetry;
        else if (ch_recovery_policy == "NEVER-RETRY") rp = psb::RecoveryPolicy::NeverRetry;
        else {
            std::cerr << "Error: policy must be MANUAL-LATCH|AUTO-RETRY|AUTO-DERATE|NEVER-RETRY\n";
            cmdExitCode = 1;
            return;
        }
        recordWriteResult(clientPtr->writeChannelRecovery(ch, rp, ch_recovery_d, ch_recovery_mx, ch_recovery_w));
    });

    auto* chSafeBand = chCmd->add_subcommand("safe-band", "Set I safe band %");
    chSafeBand->add_option("pct", ch_safe_band_pct, "0-50")->required()->check(CLI::Range(0u, 50u));
    chSafeBand->callback([&]() { recordWriteResult(clientPtr->writeChannelSafeBand(ch, ch_safe_band_pct)); });

    auto* chProtI = chCmd->add_subcommand("prot-i", "Set current protection");
    chProtI->add_option("mode", ch_prot_i_mode, "DISABLED|FLAG-ONLY|APPLY-ACTION")->required();
    chProtI->add_option("action", ch_prot_i_action, "NONE|DISABLE-GRACEFUL|DISABLE-IMMEDIATE|FORCE-ZERO")->required();
    chProtI->add_option("threshold", ch_prot_i_thresh, "Raw LSB")->required();
    chProtI->callback([&]() {
        psb::ProtectionMode pm = psb::ProtectionMode::Disabled;
        if (ch_prot_i_mode == "DISABLED") pm = psb::ProtectionMode::Disabled;
        else if (ch_prot_i_mode == "FLAG-ONLY") pm = psb::ProtectionMode::FlagOnly;
        else if (ch_prot_i_mode == "APPLY-ACTION") pm = psb::ProtectionMode::ApplyOutputAction;
        else {
            std::cerr << "Error: mode must be DISABLED|FLAG-ONLY|APPLY-ACTION\n";
            cmdExitCode = 1;
            return;
        }
        psb::OutputAction oa = psb::OutputAction::None;
        if (ch_prot_i_action == "NONE") oa = psb::OutputAction::None;
        else if (ch_prot_i_action == "DISABLE-GRACEFUL") oa = psb::OutputAction::DisableGraceful;
        else if (ch_prot_i_action == "DISABLE-IMMEDIATE") oa = psb::OutputAction::DisableImmediate;
        else if (ch_prot_i_action == "FORCE-ZERO") oa = psb::OutputAction::ForceOutputZero;
        else {
            std::cerr << "Error: action must be NONE|DISABLE-GRACEFUL|DISABLE-IMMEDIATE|FORCE-ZERO\n";
            cmdExitCode = 1;
            return;
        }
        recordWriteResult(clientPtr->writeCurrentProtection(ch, pm, oa, ch_prot_i_thresh));
    });

    auto* chDerate = chCmd->add_subcommand("derate", "Set derate step (raw LSB)");
    chDerate->add_option("step", ch_derate_step, "Raw LSB")->required();
    chDerate->callback([&]() { recordWriteResult(clientPtr->writeDerateStep(ch, ch_derate_step)); });

    chCmd->add_subcommand("save", "Save channel params")->callback([&]() { recordWriteResult(clientPtr->sendParamAction(ch, psb::ParamAction::Save)); });
    chCmd->add_subcommand("load", "Load channel params")->callback([&]() { recordWriteResult(clientPtr->sendParamAction(ch, psb::ParamAction::Load)); });
    chCmd->add_subcommand("factory", "Factory reset channel")->callback([&]() { recordWriteResult(clientPtr->sendParamAction(ch, psb::ParamAction::FactoryReset)); });

    // Reset
    app.add_subcommand("reset", "Software reset")->callback([&]() { recordWriteResult(clientPtr->sendParamAction(-1, psb::ParamAction::SoftwareReset)); });

    // Raw subcommands
    auto* rawCmd = app.add_subcommand("raw", "Raw Modbus")->require_subcommand(1);
    auto* rawFc04 = rawCmd->add_subcommand("fc04", "Raw FC04 read");
    rawFc04->add_option("addr", raw_fc04_addr)->required();
    rawFc04->add_option("count", raw_fc04_count);
    rawFc04->callback([&]() { cmdExitCode = cmdRawFc04(*clientPtr, raw_fc04_addr, raw_fc04_count); });

    auto* rawFc03 = rawCmd->add_subcommand("fc03", "Raw FC03 read");
    rawFc03->add_option("addr", raw_fc03_addr)->required();
    rawFc03->add_option("count", raw_fc03_count);
    rawFc03->callback([&]() { cmdExitCode = cmdRawFc03(*clientPtr, raw_fc03_addr, raw_fc03_count); });

    auto* rawFc06 = rawCmd->add_subcommand("fc06", "Raw FC06 write");
    rawFc06->add_option("addr", raw_fc06_addr)->required();
    rawFc06->add_option("value", raw_fc06_value)->required();
    rawFc06->callback([&]() { cmdExitCode = cmdRawFc06(*clientPtr, static_cast<uint16_t>(raw_fc06_addr), static_cast<uint16_t>(raw_fc06_value)); });

    auto* rawFc16 = rawCmd->add_subcommand("fc16", "Raw FC16 multi-register write (1..123 words)");
    rawFc16->add_option("addr", raw_fc16_addr)->required();
    rawFc16->add_option("values", raw_fc16_values, "1..123 register values (dec or 0x hex)")->required();
    rawFc16->callback([&]() { cmdExitCode = cmdRawFc16(*clientPtr, raw_fc16_addr, raw_fc16_values); });

    bool connectFailed = false;
    app.parse_complete_callback([&]() {
        if (testClientOverride != nullptr && testClientOverride->isConnected()) {
            return;
        }
        const bool isPortList = listCmd->parsed() || portsCmd->parsed();
        if (isPortList) {
            return;
        }
        bool topologyExplicit = topologyOpt->count() > 0;
        if (port.empty()) {
            if (psb::TopologyConfig::exists(topologyPath)) {
                auto topo = psb::TopologyConfig::load(topologyPath);
                if (!topo.has_value()) {
                    std::cerr << "Topology config error: could not parse " << topologyPath << "\n";
                    connectFailed = true;
                    throw CLI::RuntimeError(1);
                }
                psb::BoardEndpoint endpoint;
                std::string endpointErr = psb::resolveBoardEndpoint(*topo, boardNickname, endpoint);
                if (!endpointErr.empty()) {
                    std::cerr << "Topology config error: " << endpointErr
                              << " in " << topologyPath << "\n";
                    connectFailed = true;
                    throw CLI::RuntimeError(1);
                }
                port = endpoint.port;
                baud = endpoint.baudRate;
                slaveId = endpoint.slaveId;
            } else if (topologyExplicit) {
                std::cerr << "Topology config error: " << topologyPath << " not found\n";
                connectFailed = true;
                throw CLI::RuntimeError(1);
            }
        }
        if (!port.empty()) {
            if (!clientPtr->connect(port, baud, slaveId, timeout)) {
                std::cerr << "Connection error: " << clientPtr->lastError() << "\n";
                connectFailed = true;
                throw CLI::RuntimeError(1);
            }
        } else if (!app.get_subcommands().empty()) {
            std::cerr << "Error: no serial port or topology configured\n";
            connectFailed = true;
            throw CLI::RuntimeError(1);
        }
    });

    CLI11_PARSE(app, argc, argv);
    if (connectFailed) {
        return 1;
    }

    if (!port.empty() && save) {
        auto cfg = psb::TopologyConfig::singleBoard(port, baud, slaveId);
        cfg.save(topologyPath);
    }

    return cmdExitCode;
}

} // namespace psb::factory
