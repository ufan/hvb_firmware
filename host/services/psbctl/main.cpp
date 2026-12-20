// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "grpc_client.h"
#include "json_output.h"
#include "register_map.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::string envOrEmpty(const char* name) {
    const char* v = std::getenv(name);
    return v != nullptr ? std::string(v) : std::string{};
}

psb::OpMode parseOperatingMode(const std::string& text) {
    if (text == "normal" || text == "NORMAL" || text == "Normal") {
        return psb::OpMode::Normal;
    }
    if (text == "automatic" || text == "AUTOMATIC" || text == "Automatic" ||
        text == "auto" || text == "AUTO" || text == "Auto") {
        return psb::OpMode::Automatic;
    }
    throw std::runtime_error("mode must be normal or automatic");
}

psb::OutputAction parseOutputAction(const std::string& text, bool allowNoneAndForceZero = false) {
    if (allowNoneAndForceZero && (text == "none" || text == "NONE" || text == "None")) {
        return psb::OutputAction::None;
    }
    if (text == "enable" || text == "ENABLE" || text == "Enable") {
        return psb::OutputAction::Enable;
    }
    if (text == "disable" || text == "DISABLE" || text == "Disable") {
        return psb::OutputAction::DisableGraceful;
    }
    if (text == "kill" || text == "KILL" || text == "Kill") {
        return psb::OutputAction::DisableImmediate;
    }
    if (allowNoneAndForceZero &&
        (text == "force-zero" || text == "FORCE-ZERO" || text == "force_zero")) {
        return psb::OutputAction::ForceOutputZero;
    }
    throw std::runtime_error(allowNoneAndForceZero
                                 ? "action must be none, enable, disable, kill, or force-zero"
                                 : "action must be enable, disable, or kill");
}

psb::ProtectionMode parseProtectionMode(const std::string& text) {
    if (text == "disabled" || text == "Disabled") {
        return psb::ProtectionMode::Disabled;
    }
    if (text == "flag" || text == "flag-only" || text == "FlagOnly") {
        return psb::ProtectionMode::FlagOnly;
    }
    if (text == "apply" || text == "apply-action" || text == "ApplyAction") {
        return psb::ProtectionMode::ApplyOutputAction;
    }
    throw std::runtime_error("protection mode must be disabled, flag, or apply");
}

psb::RecoveryPolicy parseRecoveryPolicy(const std::string& text) {
    if (text == "manual" || text == "manual-latch" || text == "ManualLatch") {
        return psb::RecoveryPolicy::ManualLatch;
    }
    if (text == "auto-retry" || text == "auto" || text == "AutoRetry") {
        return psb::RecoveryPolicy::AutoRetry;
    }
    if (text == "auto-derate" || text == "derate" || text == "AutoDerate") {
        return psb::RecoveryPolicy::AutoDerateRetry;
    }
    if (text == "never" || text == "never-retry" || text == "NeverRetry") {
        return psb::RecoveryPolicy::NeverRetry;
    }
    throw std::runtime_error("recovery policy must be manual, auto-retry, auto-derate, or never");
}

psb::ChannelFaultCommand parseFaultCommand(const std::string& text) {
    if (text == "active" || text == "ACTIVE" || text == "Active") {
        return psb::ChannelFaultCommand::ClearActiveFaultBlock;
    }
    if (text == "history" || text == "HISTORY" || text == "History") {
        return psb::ChannelFaultCommand::ClearFaultHistory;
    }
    throw std::runtime_error("fault command must be active or history");
}

psb::ParamAction parseParamAction(const std::string& text) {
    if (text == "save" || text == "SAVE" || text == "Save") {
        return psb::ParamAction::Save;
    }
    if (text == "load" || text == "LOAD" || text == "Load") {
        return psb::ParamAction::Load;
    }
    if (text == "factory-reset" || text == "FACTORY-RESET" ||
        text == "Factory-Reset" || text == "factory" || text == "Factory") {
        return psb::ParamAction::FactoryReset;
    }
    throw std::runtime_error("param action must be save, load, or factory-reset");
}

uint16_t parseStartupPolicy(const std::string& text) {
    if (text == "0" || text == "load" || text == "load-nvs") {
        return 0;
    }
    if (text == "1" || text == "reset" || text == "factory-reset") {
        return 1;
    }
    throw std::runtime_error("startup policy must be 0/load-nvs or 1/factory-reset");
}

std::string formatBoardExtEnvLine(const psb::service::v1::BoardSnapshot& board) {
    const int16_t tempRaw = static_cast<int16_t>(board.ext_env_temperature_raw());
    const uint16_t humidityRaw = static_cast<uint16_t>(board.ext_env_humidity_raw());
    const uint16_t pressureRaw = static_cast<uint16_t>(board.ext_env_pressure_raw());
    const uint16_t status = static_cast<uint16_t>(board.ext_env_status());

    std::ostringstream ss;
    ss << std::fixed << std::setprecision(1);
    if (psb::isExtEnvTempValid(tempRaw)) {
        ss << (static_cast<double>(tempRaw) * 0.1) << " °C";
    } else {
        ss << "N/A";
    }
    ss << ", ";
    if (psb::isExtEnvHumidityValid(humidityRaw)) {
        ss << (static_cast<double>(humidityRaw) * 0.1) << " %RH";
    } else {
        ss << "N/A";
    }
    ss << ", ";
    if (psb::isExtEnvPressureValid(pressureRaw)) {
        ss << (static_cast<double>(pressureRaw) * 0.1) << " hPa";
    } else {
        ss << "N/A";
    }
    ss << " [" << psb::formatExtEnvStatus(status) << "] poll=" << board.ext_env_poll_interval_sec()
       << "s";
    if (board.ext_env_poll_interval_sec() == 0 || (status & psb::ExtEnvStatus::PAUSED)) {
        ss << "(PAUSED)";
    }
    return ss.str();
}

int emitCommandResult(const psb::service::v1::ServiceCommandResponse& result, bool jsonOutput) {
    if (jsonOutput) {
        std::cout << psb::ctl::commandToJson(result) << "\n";
    } else {
        std::cout << result.message() << "\n";
    }
    return result.completed() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    CLI::App app{"psb-svc client"};
    std::string socketPath = "/run/psb/psb-svc.sock";
    std::string targetArg = envOrEmpty("PSB_TARGET");
    std::string apiKeyArg = envOrEmpty("PSB_API_KEY");
    bool useTls = false;
    std::string tlsRootCerts;
    uint64_t after = 0;
    bool jsonOutput = false;

    app.add_option("--target", targetArg, "gRPC target (unix:///... or host:port; env PSB_TARGET)");
    app.add_option("--socket", socketPath, "psb-svc Unix socket path");
    app.add_option("--api-key", apiKeyArg, "gRPC API key for remote/authenticated targets (env PSB_API_KEY)");
    app.add_flag("--tls", useTls, "Use TLS when connecting to remote TCP target");
    app.add_option("--tls-ca", tlsRootCerts, "TLS CA certificate PEM path");
    app.add_flag("--json", jsonOutput, "Emit machine-readable JSON");
    app.set_version_flag("--version", std::string("psbctl ") + TOOL_VERSION_STRING);

    auto* health = app.add_subcommand("health", "Show daemon health");
    auto* topology = app.add_subcommand("topology", "Show topology");
    std::string topologyReplacePath;
    bool topologyNoPersist = false;
    auto* topologyReplace =
        topology->add_subcommand("replace", "Replace daemon topology from a TOML file");
    topologyReplace->add_option("file", topologyReplacePath, "Topology TOML file")->required();
    topologyReplace->add_flag("--no-persist", topologyNoPersist, "Runtime only; do not persist");
    auto* topologySave =
        topology->add_subcommand("save", "Persist current runtime topology to daemon topology path");
    std::string previousBoardId;
    std::string nextBoardId;
    bool renameBoardNoPersist = false;
    auto* topologyRenameBoard =
        topology->add_subcommand("rename-board", "Rename a board in daemon topology");
    topologyRenameBoard->add_option("old", previousBoardId, "Current board nickname")->required();
    topologyRenameBoard->add_option("new", nextBoardId, "New board nickname")->required();
    topologyRenameBoard->add_flag("--no-persist", renameBoardNoPersist, "Runtime only");
    std::string previousGroupId;
    std::string nextGroupId;
    bool renameGroupNoPersist = false;
    auto* topologyRenameGroup =
        topology->add_subcommand("rename-group", "Rename a group in daemon topology");
    topologyRenameGroup->add_option("old", previousGroupId, "Current group name")->required();
    topologyRenameGroup->add_option("new", nextGroupId, "New group name")->required();
    topologyRenameGroup->add_flag("--no-persist", renameGroupNoPersist, "Runtime only");
    std::string channelGroupId;
    std::string previousChannelAlias;
    std::string nextChannelAlias;
    bool renameChannelNoPersist = false;
    auto* topologyRenameChannel =
        topology->add_subcommand("rename-channel", "Rename a group channel alias");
    topologyRenameChannel->add_option("group", channelGroupId, "Group name")->required();
    topologyRenameChannel->add_option("old", previousChannelAlias, "Current alias")->required();
    topologyRenameChannel->add_option("new", nextChannelAlias, "New alias")->required();
    topologyRenameChannel->add_flag("--no-persist", renameChannelNoPersist, "Runtime only");
    std::string addGroupId;
    bool addGroupNoPersist = false;
    auto* topologyAddGroup = topology->add_subcommand("add-group", "Add a group");
    topologyAddGroup->add_option("group", addGroupId, "Group name")->required();
    topologyAddGroup->add_flag("--no-persist", addGroupNoPersist, "Runtime only");
    std::string addChannelGroupId;
    std::string addChannelBoardId;
    int addChannelIndex = 0;
    std::string addChannelAlias;
    bool addChannelNoPersist = false;
    auto* topologyAddChannel =
        topology->add_subcommand("add-channel", "Add a board channel to a group");
    topologyAddChannel->add_option("group", addChannelGroupId, "Group name")->required();
    topologyAddChannel->add_option("board", addChannelBoardId, "Board nickname")->required();
    topologyAddChannel->add_option("channel", addChannelIndex, "Firmware channel index")->required();
    topologyAddChannel->add_option("alias", addChannelAlias, "Group channel alias")->required();
    topologyAddChannel->add_flag("--no-persist", addChannelNoPersist, "Runtime only");
    std::string removeBoardId;
    bool removeBoardNoPersist = false;
    auto* topologyRemoveBoard = topology->add_subcommand("remove-board", "Remove a board");
    topologyRemoveBoard->add_option("board", removeBoardId, "Board nickname")->required();
    topologyRemoveBoard->add_flag("--no-persist", removeBoardNoPersist, "Runtime only");
    std::string addBoardBusName;
    std::string addBoardPort;
    int addBoardBaud = 115200;
    int addBoardSlaveId = 1;
    std::string addBoardId;
    bool addBoardNoPersist = false;
    auto* topologyAddBoard = topology->add_subcommand("add-board", "Add a board");
    topologyAddBoard->add_option("bus", addBoardBusName, "Bus name")->required();
    topologyAddBoard->add_option("port", addBoardPort, "Serial port")->required();
    topologyAddBoard->add_option("slave", addBoardSlaveId, "Modbus slave ID")->required();
    topologyAddBoard->add_option("board", addBoardId, "Board nickname")->required();
    topologyAddBoard->add_option("--baud", addBoardBaud, "Serial baud rate");
    topologyAddBoard->add_flag("--no-persist", addBoardNoPersist, "Runtime only");
    std::string removeGroupId;
    bool removeGroupNoPersist = false;
    auto* topologyRemoveGroup = topology->add_subcommand("remove-group", "Remove a group");
    topologyRemoveGroup->add_option("group", removeGroupId, "Group name")->required();
    topologyRemoveGroup->add_flag("--no-persist", removeGroupNoPersist, "Runtime only");
    std::string removeChannelGroupId;
    std::string removeChannelAlias;
    bool removeChannelNoPersist = false;
    auto* topologyRemoveChannel =
        topology->add_subcommand("remove-channel", "Remove a group channel");
    topologyRemoveChannel->add_option("group", removeChannelGroupId, "Group name")->required();
    topologyRemoveChannel->add_option("alias", removeChannelAlias, "Channel alias")->required();
    topologyRemoveChannel->add_flag("--no-persist", removeChannelNoPersist, "Runtime only");

    auto* status = app.add_subcommand("status", "Show service snapshot");
    auto* watch = app.add_subcommand("watch", "Watch service events");
    watch->add_option("--after", after, "Replay events after sequence");

    auto* events = app.add_subcommand("events", "Show recent service events");
    uint64_t eventsAfter = 0;
    size_t eventsLimit = 50;
    int eventsTimeoutMs = 300;
    events->add_option("--after", eventsAfter, "Replay events after sequence");
    events->add_option("--limit", eventsLimit, "Maximum events to return; 0 means no explicit limit");
    events->add_option("--timeout-ms", eventsTimeoutMs, "Finite event read timeout");

    auto* connect = app.add_subcommand("connect", "Connect a board");
    std::string connectBoardId;
    connect->add_option("board", connectBoardId, "Board nickname")->required();
    auto* reconnect = app.add_subcommand("reconnect", "Reconnect a board");
    std::string reconnectBoardId;
    reconnect->add_option("board", reconnectBoardId, "Board nickname")->required();
    auto* disconnect = app.add_subcommand("disconnect", "Disconnect a board");
    std::string disconnectBoardId;
    disconnect->add_option("board", disconnectBoardId, "Board nickname")->required();

    auto* mode = app.add_subcommand("mode", "Set board operating mode");
    std::string modeBoardId;
    std::string modeName;
    mode->add_option("board", modeBoardId, "Board nickname")->required();
    mode->add_option("mode", modeName, "normal|automatic")->required();

    auto* startupPolicy = app.add_subcommand("startup-policy", "Set board startup channel policy");
    std::string startupBoardId;
    std::string startupPolicyText;
    startupPolicy->add_option("board", startupBoardId, "Board nickname")->required();
    startupPolicy->add_option("policy", startupPolicyText, "0|load-nvs|1|factory-reset")->required();

    auto* aliases = app.add_subcommand("aliases", "Set board channel aliases");
    std::string aliasesBoardId;
    std::vector<std::string> aliasesList;
    bool aliasesNoPersist = false;
    aliases->add_option("board", aliasesBoardId, "Board nickname")->required();
    aliases->add_option("aliases", aliasesList, "Channel aliases");
    aliases->add_flag("--no-persist", aliasesNoPersist, "Runtime only");

    auto* extEnvInterval =
        app.add_subcommand("ext-env-interval", "Set external environment sensor poll interval");
    std::string extEnvBoardId;
    int extEnvIntervalSec = 0;
    extEnvInterval->add_option("board", extEnvBoardId, "Board nickname")->required();
    extEnvInterval->add_option("seconds", extEnvIntervalSec, "0=paused, 1..3600 s")->required();

    auto* target = app.add_subcommand("target", "Set configured channel target voltage");
    std::string targetBoardId;
    int targetChannel = 0;
    int targetRaw = 0;
    target->add_option("board", targetBoardId, "Board nickname")->required();
    target->add_option("channel", targetChannel, "Firmware channel index")->required();
    target->add_option("raw", targetRaw, "Configured target voltage raw LSB")->required();

    auto* output = app.add_subcommand("output", "Send channel output action");
    std::string outputBoardId;
    int outputChannel = 0;
    std::string outputAction;
    output->add_option("board", outputBoardId, "Board nickname")->required();
    output->add_option("channel", outputChannel, "Firmware channel index")->required();
    output->add_option("action", outputAction, "enable|disable|kill")->required();

    auto* allOff = app.add_subcommand("all-off", "Emergency disable all online outputs (lease-exempt)");
    bool allOffImmediateFlag = false;
    bool allOffGraceful = false;
    std::string allOffBoardFilter;
    std::string allOffGroupFilter;
    allOff->add_flag("--immediate", allOffImmediateFlag, "Immediate kill (default)");
    allOff->add_flag("--graceful", allOffGraceful, "Graceful ramp-down instead of immediate kill");
    allOff->add_option("--board", allOffBoardFilter, "Restrict to single board nickname");
    allOff->add_option("--group", allOffGroupFilter, "Restrict to single group name");

    auto* ramp = app.add_subcommand("ramp", "Set channel ramp configuration");
    std::string rampBoardId;
    int rampChannel = 0;
    int64_t rampUpStep = 0;
    double rampUpInt = 0.0;
    int64_t rampDownStep = 0;
    double rampDownInt = 0.0;
    ramp->add_option("board", rampBoardId, "Board nickname")->required();
    ramp->add_option("channel", rampChannel, "Firmware channel index")->required();
    ramp->add_option("up-step", rampUpStep, "Ramp up step raw LSB")->required();
    ramp->add_option("up-interval", rampUpInt, "Ramp up interval (s, 0..6553.5)")->required();
    ramp->add_option("down-step", rampDownStep, "Ramp down step raw LSB")->required();
    ramp->add_option("down-interval", rampDownInt, "Ramp down interval (s, 0..6553.5)")->required();

    auto* protection = app.add_subcommand("protection", "Set channel current protection configuration");
    std::string protBoardId;
    int protChannel = 0;
    std::string protModeStr;
    std::string protActionStr;
    int64_t protThreshRaw = 0;
    int protSafeBandPct = 10;
    int64_t protDerateStep = 0;
    protection->add_option("board", protBoardId, "Board nickname")->required();
    protection->add_option("channel", protChannel, "Firmware channel index")->required();
    protection->add_option("mode", protModeStr, "disabled|flag|apply")->required();
    protection->add_option("action", protActionStr, "none|enable|disable|kill|force-zero")->required();
    protection->add_option("threshold", protThreshRaw, "Current limit threshold raw LSB")->required();
    protection->add_option("--safe-band-pct", protSafeBandPct, "Safe hysteresis band percentage");
    protection->add_option("--derate-step-raw", protDerateStep, "Auto-derate voltage step raw LSB");

    auto* recovery = app.add_subcommand("recovery", "Set channel fault recovery policy");
    std::string recBoardId;
    int recChannel = 0;
    std::string recPolicyStr;
    int recDelay = 0;
    int recMaxCount = 0;
    int recWindow = 0;
    recovery->add_option("board", recBoardId, "Board nickname")->required();
    recovery->add_option("channel", recChannel, "Firmware channel index")->required();
    recovery->add_option("policy", recPolicyStr, "manual|auto-retry|auto-derate|never")->required();
    recovery->add_option("--delay", recDelay, "Auto-retry delay (s)");
    recovery->add_option("--max-count", recMaxCount, "Max retries inside window");
    recovery->add_option("--window", recWindow, "Retry window duration (s)");

    auto* fault = app.add_subcommand("fault", "Send channel fault command");
    std::string faultBoardId;
    int faultChannel = 0;
    std::string faultCommand;
    fault->add_option("board", faultBoardId, "Board nickname")->required();
    fault->add_option("channel", faultChannel, "Firmware channel index")->required();
    fault->add_option("command", faultCommand, "active|history")->required();

    auto* config = app.add_subcommand("config", "Send config save/load/factory-reset");
    std::string configBoardId;
    std::string configAction;
    int configChannel = -1;
    config->add_option("board", configBoardId, "Board nickname")->required();
    config->add_option("action", configAction, "save|load|factory-reset")->required();
    config->add_option("--channel", configChannel, "Firmware channel index; omitted for system config");

    auto* serial = app.add_subcommand("serial", "Serial bus discovery");
    auto* serialPorts = serial->add_subcommand("ports", "List detected serial ports");
    auto* serialScan = serial->add_subcommand("scan", "Scan Modbus slave IDs on a serial port");
    std::string scanPort;
    int scanBaud = 115200;
    int scanStartId = 1;
    int scanEndId = 16;
    serialScan->add_option("port", scanPort, "Serial device path")->required();
    serialScan->add_option("--baud", scanBaud, "Baud rate (default 115200)");
    serialScan->add_option("--start", scanStartId, "Start Modbus slave ID");
    serialScan->add_option("--end", scanEndId, "End Modbus slave ID");
    serial->require_subcommand(1);

    auto* storage = app.add_subcommand("storage", "Telemetry storage management");
    auto* storageStatus = storage->add_subcommand("status", "Show SQLite and Influx storage status");
    auto* storageRetention = storage->add_subcommand("retention", "Get or set retention policy");
    int rawDaysOpt = -1;
    int rollupDaysOpt = -1;
    storageRetention->add_option("--raw-days", rawDaysOpt, "Raw sample retention days");
    storageRetention->add_option("--rollup-days", rollupDaysOpt, "1m rollup retention days");
    auto* storagePrune = storage->add_subcommand("prune", "Run storage retention prune");
    bool pruneNoCompact = false;
    storagePrune->add_flag("--no-compact", pruneNoCompact, "Skip VACUUM compaction after delete");
    storage->require_subcommand(1);

    auto* exportCmd = app.add_subcommand("export", "Export telemetry or topology");
    auto* exportCsv = exportCmd->add_subcommand("csv", "Export channel CSV");
    std::string exportCsvBoard;
    int exportCsvCh = 0;
    int64_t exportCsvFrom = 0;
    int64_t exportCsvTo = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    std::string exportOutPath;
    exportCsv->add_option("board", exportCsvBoard, "Board nickname")->required();
    exportCsv->add_option("channel", exportCsvCh, "Channel index")->required();
    exportCsv->add_option("--from", exportCsvFrom, "Start unix ms");
    exportCsv->add_option("--to", exportCsvTo, "End unix ms");
    exportCsv->add_option("--out", exportOutPath, "Output file path (stdout if omitted)");
    auto* exportSqlite = exportCmd->add_subcommand("sqlite", "Export consistent SQLite backup file");
    std::string exportSqlitePath;
    exportSqlite->add_option("file", exportSqlitePath, "Destination SQLite file path")->required();
    auto* exportTopo = exportCmd->add_subcommand("topology", "Export daemon topology TOML");
    std::string exportTopoOut;
    exportTopo->add_option("--out", exportTopoOut, "Output file path (stdout if omitted)");
    exportCmd->require_subcommand(1);

    app.require_subcommand(1);

    CLI11_PARSE(app, argc, argv);

    try {
        psb::svc::GrpcClientOptions clientOpts;
        clientOpts.target = !targetArg.empty() ? targetArg : socketPath;
        clientOpts.apiKey = apiKeyArg;
        clientOpts.useTls = useTls;
        clientOpts.tlsRootCertsPem = tlsRootCerts;
        psb::svc::GrpcClient client(clientOpts);

        if (*health) {
            auto h = client.health();
            if (jsonOutput) {
                std::cout << psb::ctl::healthToJson(h) << "\n";
                return 0;
            }
            std::cout << "status: " << h.status() << "\n";
            std::cout << "boards: " << h.online_board_count() << "/" << h.board_count() << " online\n";
            std::cout << "topology_revision: " << h.topology_revision() << "\n";
            std::cout << "event_sequence: " << h.event_sequence() << "\n";
            std::cout << "daemon_version: " << h.daemon_version() << "\n";
            std::cout << "service_api: " << h.service_api_version() << "\n";
            return 0;
        }
        if (*topologyReplace) {
            std::ifstream in(topologyReplacePath);
            if (!in.is_open()) {
                throw std::runtime_error("failed to open topology file: " + topologyReplacePath);
            }
            std::ostringstream ss;
            ss << in.rdbuf();
            return emitCommandResult(client.replaceTopologyToml(ss.str(), !topologyNoPersist),
                                     jsonOutput);
        }
        if (*topologySave) {
            return emitCommandResult(client.saveTopology(), jsonOutput);
        }
        if (*topologyRenameBoard) {
            return emitCommandResult(
                client.renameBoard(previousBoardId, nextBoardId, !renameBoardNoPersist),
                jsonOutput);
        }
        if (*topologyRenameGroup) {
            return emitCommandResult(
                client.renameGroup(previousGroupId, nextGroupId, !renameGroupNoPersist),
                jsonOutput);
        }
        if (*topologyRenameChannel) {
            return emitCommandResult(
                client.renameGroupChannel(channelGroupId,
                                          previousChannelAlias,
                                          nextChannelAlias,
                                          !renameChannelNoPersist),
                jsonOutput);
        }
        if (*topologyAddGroup) {
            return emitCommandResult(client.addGroup(addGroupId, !addGroupNoPersist), jsonOutput);
        }
        if (*topologyAddChannel) {
            return emitCommandResult(client.addGroupChannel(addChannelGroupId,
                                                            addChannelBoardId,
                                                            addChannelIndex,
                                                            addChannelAlias,
                                                            !addChannelNoPersist),
                                     jsonOutput);
        }
        if (*topologyRemoveBoard) {
            return emitCommandResult(client.removeBoard(removeBoardId, !removeBoardNoPersist),
                                     jsonOutput);
        }
        if (*topologyAddBoard) {
            return emitCommandResult(client.addBoard(addBoardBusName,
                                                     addBoardPort,
                                                     addBoardBaud,
                                                     addBoardSlaveId,
                                                     addBoardId,
                                                     !addBoardNoPersist),
                                     jsonOutput);
        }
        if (*topologyRemoveGroup) {
            return emitCommandResult(client.removeGroup(removeGroupId, !removeGroupNoPersist),
                                     jsonOutput);
        }
        if (*topologyRemoveChannel) {
            return emitCommandResult(
                client.removeGroupChannel(
                    removeChannelGroupId, removeChannelAlias, !removeChannelNoPersist),
                jsonOutput);
        }
        if (*topology) {
            auto t = client.topology();
            if (jsonOutput) {
                std::cout << psb::ctl::topologyToJson(t) << "\n";
                return 0;
            }
            std::cout << "topology revision " << t.revision() << "\n";
            for (const auto& b : t.boards()) {
                std::cout << "board " << b.board_id() << " " << b.port() << " slave=" << b.slave_id()
                          << "\n";
            }
            for (const auto& g : t.groups()) {
                std::cout << "group " << g.group_id() << "\n";
            }
            return 0;
        }
        if (*status) {
            auto s = client.snapshot();
            if (jsonOutput) {
                std::cout << psb::ctl::snapshotToJson(s) << "\n";
                return 0;
            }
            std::cout << "event_sequence: " << s.event_sequence() << "\n";
            for (const auto& b : s.boards()) {
                std::cout << "board " << b.board_id() << " state=" << b.state() << " error='"
                          << b.last_error() << "'\n";
                if (b.ext_env_supported()) {
                    std::cout << "  ext_env: " << formatBoardExtEnvLine(b) << "\n";
                }
            }
            return 0;
        }
        if (*events) {
            if (eventsTimeoutMs < 1) {
                throw std::runtime_error("timeout-ms must be positive");
            }
            auto ev = client.events(
                eventsAfter, eventsLimit, std::chrono::milliseconds(eventsTimeoutMs));
            if (jsonOutput) {
                std::cout << psb::ctl::eventsToJson(ev) << "\n";
                return 0;
            }
            for (const auto& event : ev) {
                std::cout << event.sequence() << " " << event.source() << " " << event.text()
                          << "\n";
            }
            return 0;
        }
        if (*disconnect) {
            return emitCommandResult(client.disconnectBoard(disconnectBoardId), jsonOutput);
        }
        if (*connect) {
            return emitCommandResult(client.connectBoard(connectBoardId), jsonOutput);
        }
        if (*reconnect) {
            return emitCommandResult(client.reconnectBoard(reconnectBoardId), jsonOutput);
        }
        if (*mode) {
            return emitCommandResult(
                client.setOperatingMode(modeBoardId, parseOperatingMode(modeName)), jsonOutput);
        }
        if (*startupPolicy) {
            return emitCommandResult(
                client.setStartupChannelPolicy(
                    startupBoardId, parseStartupPolicy(startupPolicyText)),
                jsonOutput);
        }
        if (*aliases) {
            return emitCommandResult(
                client.setBoardChannelAliases(aliasesBoardId, aliasesList, !aliasesNoPersist),
                jsonOutput);
        }
        if (*extEnvInterval) {
            if (extEnvIntervalSec < 0 ||
                extEnvIntervalSec > static_cast<int>(psb::EXT_ENV_POLL_INTERVAL_MAX_SEC)) {
                throw std::runtime_error("interval must be between 0 and 3600 seconds");
            }
            return emitCommandResult(
                client.setExtEnvPollInterval(
                    extEnvBoardId, static_cast<uint16_t>(extEnvIntervalSec)),
                jsonOutput);
        }
        if (*target) {
            return emitCommandResult(
                client.setConfiguredTargetVoltage(
                    targetBoardId, targetChannel, static_cast<int32_t>(targetRaw)),
                jsonOutput);
        }
        if (*output) {
            return emitCommandResult(
                client.sendOutputAction(outputBoardId, outputChannel, parseOutputAction(outputAction)),
                jsonOutput);
        }
        if (*allOff) {
            if (allOffImmediateFlag && allOffGraceful) {
                throw std::runtime_error("cannot combine --immediate and --graceful");
            }
            const bool effectiveImmediate = !allOffGraceful;
            const auto resp =
                client.allOutputsOff(effectiveImmediate, allOffBoardFilter, allOffGroupFilter);
            if (jsonOutput) {
                std::cout << psb::ctl::allOffToJson(resp) << "\n";
            } else {
                std::cout << "all_ok=" << (resp.all_ok() ? "true" : "false")
                          << " items=" << resp.items_size() << "\n";
                for (const auto& item : resp.items()) {
                    std::cout << "  " << item.board_id() << " ch" << item.channel_index() << ": "
                              << item.result().message() << "\n";
                }
            }
            return resp.all_ok() ? 0 : 1;
        }
        if (*ramp) {
            if (rampUpStep < 0 || rampUpStep > static_cast<int64_t>(std::numeric_limits<uint32_t>::max()) ||
                !std::isfinite(rampUpInt) || rampUpInt < 0.0 || rampUpInt > 6553.5 ||
                rampDownStep < 0 || rampDownStep > static_cast<int64_t>(std::numeric_limits<uint32_t>::max()) ||
                !std::isfinite(rampDownInt) || rampDownInt < 0.0 || rampDownInt > 6553.5) {
                throw std::runtime_error("ramp parameters out of range");
            }
            return emitCommandResult(
                client.setChannelRampConfig(rampBoardId,
                                            rampChannel,
                                            static_cast<uint32_t>(rampUpStep),
                                            psb::reg::intervalFromS(rampUpInt),
                                            static_cast<uint32_t>(rampDownStep),
                                            psb::reg::intervalFromS(rampDownInt)),
                jsonOutput);
        }
        if (*protection) {
            if (protThreshRaw < std::numeric_limits<int32_t>::min() ||
                protThreshRaw > std::numeric_limits<int32_t>::max() ||
                protSafeBandPct < 0 || protSafeBandPct > 65535 ||
                protDerateStep < 0 || protDerateStep > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
                throw std::runtime_error("protection parameters out of range");
            }
            return emitCommandResult(
                client.setChannelCurrentProtection(protBoardId,
                                                   protChannel,
                                                   parseProtectionMode(protModeStr),
                                                   parseOutputAction(protActionStr, true),
                                                   static_cast<int32_t>(protThreshRaw),
                                                   static_cast<uint16_t>(protSafeBandPct),
                                                   static_cast<uint32_t>(protDerateStep)),
                jsonOutput);
        }
        if (*recovery) {
            if (recDelay < 0 || recDelay > 65535 || recMaxCount < 0 || recMaxCount > 65535 ||
                recWindow < 0 || recWindow > 65535) {
                throw std::runtime_error("recovery parameters must fit uint16");
            }
            return emitCommandResult(
                client.setChannelRecovery(recBoardId,
                                          recChannel,
                                          parseRecoveryPolicy(recPolicyStr),
                                          static_cast<uint16_t>(recDelay),
                                          static_cast<uint16_t>(recMaxCount),
                                          static_cast<uint16_t>(recWindow)),
                jsonOutput);
        }
        if (*fault) {
            return emitCommandResult(
                client.sendChannelFaultCommand(
                    faultBoardId, faultChannel, parseFaultCommand(faultCommand)),
                jsonOutput);
        }
        if (*config) {
            std::optional<int> channelIndex;
            if (configChannel < -1) {
                throw std::runtime_error("channel must be non-negative");
            }
            if (configChannel >= 0) {
                channelIndex = configChannel;
            }
            return emitCommandResult(
                client.sendParamAction(configBoardId, channelIndex, parseParamAction(configAction)),
                jsonOutput);
        }
        if (*serialPorts) {
            const auto resp = client.listSerialPorts();
            if (jsonOutput) {
                std::cout << psb::ctl::serialPortsToJson(resp) << "\n";
                return 0;
            }
            for (const auto& p : resp.ports()) {
                std::cout << p.port() << (p.in_use() ? " [in_use bus=" + p.bus_name() + "]" : "")
                          << "\n";
            }
            return 0;
        }
        if (*serialScan) {
            const auto resp = client.scanSerialPort(scanPort, scanBaud, scanStartId, scanEndId);
            if (jsonOutput) {
                std::cout << psb::ctl::serialScanToJson(resp) << "\n";
            } else {
                if (!resp.ok()) {
                    std::cerr << "scan error: " << resp.error() << "\n";
                }
                for (const auto& d : resp.discovered()) {
                    std::cout << "slave=" << d.slave_id() << " variant=" << d.variant_name()
                              << " ch=" << d.supported_channels() << "\n";
                }
            }
            return resp.ok() ? 0 : 1;
        }
        if (*storageStatus) {
            const auto resp = client.getStorageHealth();
            if (jsonOutput) {
                std::cout << psb::ctl::storageHealthToJson(resp) << "\n";
                return 0;
            }
            std::cout << "store_enabled=" << (resp.store_enabled() ? "true" : "false")
                      << " samples=" << resp.sample_count()
                      << " bytes=" << resp.db_size_bytes()
                      << " retention=" << resp.retention().raw_retention_days() << "d/"
                      << resp.retention().rollup_retention_days() << "d\n";
            return 0;
        }
        if (*storageRetention) {
            auto current = client.getRetentionPolicy();
            if (rawDaysOpt < 0 && rollupDaysOpt < 0) {
                if (jsonOutput) {
                    std::cout << psb::ctl::retentionToJson(current) << "\n";
                } else {
                    std::cout << "raw_retention_days=" << current.raw_retention_days()
                              << " rollup_retention_days=" << current.rollup_retention_days()
                              << "\n";
                }
                return 0;
            }
            if (rawDaysOpt >= 0) {
                current.set_raw_retention_days(rawDaysOpt);
            }
            if (rollupDaysOpt >= 0) {
                current.set_rollup_retention_days(rollupDaysOpt);
            }
            const auto resp = client.setRetentionPolicy(current);
            if (jsonOutput) {
                std::cout << psb::ctl::retentionToJson(resp.policy(), resp.ok(), resp.error())
                          << "\n";
            } else if (!resp.ok()) {
                std::cerr << resp.error() << "\n";
            } else {
                std::cout << "updated raw=" << resp.policy().raw_retention_days()
                          << "d rollup=" << resp.policy().rollup_retention_days() << "d\n";
            }
            return resp.ok() ? 0 : 1;
        }
        if (*storagePrune) {
            const auto resp = client.pruneStorage(!pruneNoCompact);
            if (jsonOutput) {
                std::cout << psb::ctl::pruneToJson(resp) << "\n";
            } else {
                std::cout << "pruned ch=" << resp.deleted_channel_samples()
                          << " board=" << resp.deleted_board_samples()
                          << " rollup=" << resp.deleted_rollups()
                          << " events=" << resp.deleted_events() << "\n";
            }
            return resp.ok() ? 0 : 1;
        }
        if (*exportCsv) {
            const std::string csv =
                client.exportCsv(exportCsvBoard, exportCsvCh, exportCsvFrom, exportCsvTo);
            if (exportOutPath.empty()) {
                std::cout << csv;
            } else {
                std::ofstream out(exportOutPath, std::ios::binary);
                out << csv;
                if (!out.good()) {
                    throw std::runtime_error("failed to write CSV to " + exportOutPath);
                }
            }
            return 0;
        }
        if (*exportSqlite) {
            const std::string bytes = client.exportSqliteBackup();
            std::ofstream out(exportSqlitePath, std::ios::binary);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!out.good()) {
                throw std::runtime_error("failed to write SQLite backup to " + exportSqlitePath);
            }
            return 0;
        }
        if (*exportTopo) {
            const auto resp = client.exportTopologyToml();
            if (exportTopoOut.empty()) {
                std::cout << resp.toml();
            } else {
                std::ofstream out(exportTopoOut);
                out << resp.toml();
                if (!out.good()) {
                    throw std::runtime_error("failed to write topology TOML to " + exportTopoOut);
                }
            }
            return 0;
        }
        if (*watch) {
            return client.watch(after);
        }
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "psbctl: " << e.what() << "\n";
        return 1;
    }
}
