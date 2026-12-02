#include "grpc_client.h"
#include "json_output.h"
#include "tool_version.h"

#include <CLI/CLI.hpp>

#include <cstdint>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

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

psb::OutputAction parseOutputAction(const std::string& text) {
    if (text == "enable" || text == "ENABLE" || text == "Enable") {
        return psb::OutputAction::Enable;
    }
    if (text == "disable" || text == "DISABLE" || text == "Disable") {
        return psb::OutputAction::DisableGraceful;
    }
    if (text == "kill" || text == "KILL" || text == "Kill") {
        return psb::OutputAction::DisableImmediate;
    }
    throw std::runtime_error("action must be enable, disable, or kill");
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
    ss << " [" << psb::formatExtEnvStatus(status) << "] poll=" << board.ext_env_poll_interval_sec() << "s";
    if (board.ext_env_poll_interval_sec() == 0 || (status & psb::ExtEnvStatus::PAUSED)) {
        ss << "(PAUSED)";
    }
    return ss.str();
}

} // namespace

int main(int argc, char** argv) {
    CLI::App app{"psb-svc client"};
    std::string socketPath = "/run/psb/psb-svc.sock";
    uint64_t after = 0;
    bool jsonOutput = false;

    app.add_option("--socket", socketPath, "psb-svc Unix socket path");
    app.add_flag("--json", jsonOutput, "Emit machine-readable JSON for read-only commands");
    app.set_version_flag("--version", std::string("psbctl ") + TOOL_VERSION_STRING);

    auto* health = app.add_subcommand("health", "Show daemon health");
    auto* topology = app.add_subcommand("topology", "Show topology");
    std::string topologyReplacePath;
    bool topologyNoPersist = false;
    auto* topologyReplace = topology->add_subcommand("replace", "Replace daemon topology from a TOML file");
    topologyReplace->add_option("file", topologyReplacePath, "Topology TOML file")->required();
    topologyReplace->add_flag("--no-persist", topologyNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    auto* topologySave = topology->add_subcommand("save", "Persist current runtime topology to daemon topology path");
    std::string previousBoardId;
    std::string nextBoardId;
    bool renameBoardNoPersist = false;
    auto* topologyRenameBoard = topology->add_subcommand("rename-board", "Rename a board in daemon topology");
    topologyRenameBoard->add_option("old", previousBoardId, "Current board nickname")->required();
    topologyRenameBoard->add_option("new", nextBoardId, "New board nickname")->required();
    topologyRenameBoard->add_flag("--no-persist", renameBoardNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string previousGroupId;
    std::string nextGroupId;
    bool renameGroupNoPersist = false;
    auto* topologyRenameGroup = topology->add_subcommand("rename-group", "Rename a group in daemon topology");
    topologyRenameGroup->add_option("old", previousGroupId, "Current group name")->required();
    topologyRenameGroup->add_option("new", nextGroupId, "New group name")->required();
    topologyRenameGroup->add_flag("--no-persist", renameGroupNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string channelGroupId;
    std::string previousChannelAlias;
    std::string nextChannelAlias;
    bool renameChannelNoPersist = false;
    auto* topologyRenameChannel = topology->add_subcommand("rename-channel", "Rename a group channel alias in daemon topology");
    topologyRenameChannel->add_option("group", channelGroupId, "Group name")->required();
    topologyRenameChannel->add_option("old", previousChannelAlias, "Current channel alias")->required();
    topologyRenameChannel->add_option("new", nextChannelAlias, "New channel alias")->required();
    topologyRenameChannel->add_flag("--no-persist", renameChannelNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string addGroupId;
    bool addGroupNoPersist = false;
    auto* topologyAddGroup = topology->add_subcommand("add-group", "Add a group to daemon topology");
    topologyAddGroup->add_option("group", addGroupId, "Group name")->required();
    topologyAddGroup->add_flag("--no-persist", addGroupNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string addChannelGroupId;
    std::string addChannelBoardId;
    int addChannelIndex = 0;
    std::string addChannelAlias;
    bool addChannelNoPersist = false;
    auto* topologyAddChannel = topology->add_subcommand("add-channel", "Add a board channel to a group");
    topologyAddChannel->add_option("group", addChannelGroupId, "Group name")->required();
    topologyAddChannel->add_option("board", addChannelBoardId, "Board nickname")->required();
    topologyAddChannel->add_option("channel", addChannelIndex, "Firmware channel index")->required();
    topologyAddChannel->add_option("alias", addChannelAlias, "Group channel alias")->required();
    topologyAddChannel->add_flag("--no-persist", addChannelNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string removeBoardId;
    bool removeBoardNoPersist = false;
    auto* topologyRemoveBoard = topology->add_subcommand("remove-board", "Remove a board from daemon topology");
    topologyRemoveBoard->add_option("board", removeBoardId, "Board nickname")->required();
    topologyRemoveBoard->add_flag("--no-persist", removeBoardNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string addBoardBusName;
    std::string addBoardPort;
    int addBoardBaud = 115200;
    int addBoardSlaveId = 1;
    std::string addBoardId;
    bool addBoardNoPersist = false;
    auto* topologyAddBoard = topology->add_subcommand("add-board", "Add a board to daemon topology");
    topologyAddBoard->add_option("bus", addBoardBusName, "Bus name; used when creating a new bus for the port")->required();
    topologyAddBoard->add_option("port", addBoardPort, "Serial port")->required();
    topologyAddBoard->add_option("slave", addBoardSlaveId, "Modbus slave ID")->required();
    topologyAddBoard->add_option("board", addBoardId, "Board nickname")->required();
    topologyAddBoard->add_option("--baud", addBoardBaud, "Serial baud rate");
    topologyAddBoard->add_flag("--no-persist", addBoardNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string removeGroupId;
    bool removeGroupNoPersist = false;
    auto* topologyRemoveGroup = topology->add_subcommand("remove-group", "Remove a group from daemon topology");
    topologyRemoveGroup->add_option("group", removeGroupId, "Group name")->required();
    topologyRemoveGroup->add_flag("--no-persist", removeGroupNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    std::string removeChannelGroupId;
    std::string removeChannelAlias;
    bool removeChannelNoPersist = false;
    auto* topologyRemoveChannel = topology->add_subcommand("remove-channel", "Remove a group channel from daemon topology");
    topologyRemoveChannel->add_option("group", removeChannelGroupId, "Group name")->required();
    topologyRemoveChannel->add_option("alias", removeChannelAlias, "Group channel alias")->required();
    topologyRemoveChannel->add_flag("--no-persist", removeChannelNoPersist, "Apply to runtime only; do not persist to daemon topology path");
    auto* status = app.add_subcommand("status", "Show service snapshot");
    auto* watch = app.add_subcommand("watch", "Watch service events");
    auto* events = app.add_subcommand("events", "Show recent service events");
    uint64_t eventsAfter = 0;
    size_t eventsLimit = 50;
    int eventsTimeoutMs = 300;
    events->add_option("--after", eventsAfter, "Replay events after sequence");
    events->add_option("--limit", eventsLimit, "Maximum events to return; 0 means no explicit limit");
    events->add_option("--timeout-ms", eventsTimeoutMs, "Finite event read timeout");
    auto* connect = app.add_subcommand("connect", "Connect a board through psb-svc");
    std::string connectBoardId;
    connect->add_option("board", connectBoardId, "Board nickname")->required();
    auto* reconnect = app.add_subcommand("reconnect", "Reconnect a board through psb-svc");
    std::string reconnectBoardId;
    reconnect->add_option("board", reconnectBoardId, "Board nickname")->required();
    auto* disconnect = app.add_subcommand("disconnect", "Disconnect a board through psb-svc");
    std::string disconnectBoardId;
    disconnect->add_option("board", disconnectBoardId, "Board nickname")->required();
    auto* mode = app.add_subcommand("mode", "Set board operating mode through psb-svc");
    std::string modeBoardId;
    std::string modeName;
    mode->add_option("board", modeBoardId, "Board nickname")->required();
    mode->add_option("mode", modeName, "normal|automatic")->required();
    auto* extEnvInterval = app.add_subcommand("ext-env-interval",
                                              "Set external environment sensor poll interval through psb-svc");
    std::string extEnvBoardId;
    int extEnvIntervalSec = 0;
    extEnvInterval->add_option("board", extEnvBoardId, "Board nickname")->required();
    extEnvInterval->add_option("seconds", extEnvIntervalSec, "0=paused, 1..3600 s")->required();
    auto* target = app.add_subcommand("target", "Set configured channel target voltage through psb-svc");
    std::string targetBoardId;
    int targetChannel = 0;
    int targetRaw = 0;
    target->add_option("board", targetBoardId, "Board nickname")->required();
    target->add_option("channel", targetChannel, "Firmware channel index")->required();
    target->add_option("raw", targetRaw, "Configured target voltage raw LSB")->required();
    auto* output = app.add_subcommand("output", "Send channel output action through psb-svc");
    std::string outputBoardId;
    int outputChannel = 0;
    std::string outputAction;
    output->add_option("board", outputBoardId, "Board nickname")->required();
    output->add_option("channel", outputChannel, "Firmware channel index")->required();
    output->add_option("action", outputAction, "enable|disable|kill")->required();
    auto* fault = app.add_subcommand("fault", "Send channel fault command through psb-svc");
    std::string faultBoardId;
    int faultChannel = 0;
    std::string faultCommand;
    fault->add_option("board", faultBoardId, "Board nickname")->required();
    fault->add_option("channel", faultChannel, "Firmware channel index")->required();
    fault->add_option("command", faultCommand, "active|history")->required();
    auto* config = app.add_subcommand("config", "Send config save/load/factory-reset through psb-svc");
    std::string configBoardId;
    std::string configAction;
    int configChannel = -1;
    config->add_option("board", configBoardId, "Board nickname")->required();
    config->add_option("action", configAction, "save|load|factory-reset")->required();
    config->add_option("--channel", configChannel, "Firmware channel index; omitted for system config");
    watch->add_option("--after", after, "Replay events after sequence");
    app.require_subcommand(1);

    CLI11_PARSE(app, argc, argv);

    try {
        psb::svc::GrpcClient client(socketPath);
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
            auto loaded = psb::TopologyConfig::load(topologyReplacePath);
            if (!loaded.has_value()) {
                throw std::runtime_error("failed to load topology file");
            }
            auto result = client.replaceTopology(*loaded, !topologyNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologySave) {
            auto result = client.saveTopology();
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyRenameBoard) {
            auto result = client.renameBoard(previousBoardId, nextBoardId, !renameBoardNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyRenameGroup) {
            auto result = client.renameGroup(previousGroupId, nextGroupId, !renameGroupNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyRenameChannel) {
            auto result = client.renameGroupChannel(channelGroupId,
                                                   previousChannelAlias,
                                                   nextChannelAlias,
                                                   !renameChannelNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyAddGroup) {
            auto result = client.addGroup(addGroupId, !addGroupNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyAddChannel) {
            auto result = client.addGroupChannel(addChannelGroupId,
                                                addChannelBoardId,
                                                addChannelIndex,
                                                addChannelAlias,
                                                !addChannelNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyRemoveBoard) {
            auto result = client.removeBoard(removeBoardId, !removeBoardNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyAddBoard) {
            auto result = client.addBoard(addBoardBusName,
                                         addBoardPort,
                                         addBoardBaud,
                                         addBoardSlaveId,
                                         addBoardId,
                                         !addBoardNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyRemoveGroup) {
            auto result = client.removeGroup(removeGroupId, !removeGroupNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topologyRemoveChannel) {
            auto result = client.removeGroupChannel(removeChannelGroupId, removeChannelAlias, !removeChannelNoPersist);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*topology) {
            auto t = client.topology();
            if (jsonOutput) {
                std::cout << psb::ctl::topologyToJson(t) << "\n";
                return 0;
            }
            std::cout << "topology revision " << t.revision() << "\n";
            for (const auto& b : t.boards()) {
                std::cout << "board " << b.board_id() << " " << b.port()
                          << " slave=" << b.slave_id() << "\n";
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
                std::cout << "board " << b.board_id() << " state=" << b.state()
                          << " error='" << b.last_error() << "'\n";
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
            auto ev = client.events(eventsAfter, eventsLimit, std::chrono::milliseconds(eventsTimeoutMs));
            if (jsonOutput) {
                std::cout << psb::ctl::eventsToJson(ev) << "\n";
                return 0;
            }
            for (const auto& event : ev) {
                std::cout << event.sequence() << " " << event.source() << " " << event.text() << "\n";
            }
            return 0;
        }
        if (*disconnect) {
            auto result = client.disconnectBoard(disconnectBoardId);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*connect) {
            auto result = client.connectBoard(connectBoardId);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*reconnect) {
            auto result = client.reconnectBoard(reconnectBoardId);
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*mode) {
            auto result = client.setOperatingMode(modeBoardId, parseOperatingMode(modeName));
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*extEnvInterval) {
            if (extEnvIntervalSec < 0 ||
                extEnvIntervalSec > static_cast<int>(psb::EXT_ENV_POLL_INTERVAL_MAX_SEC)) {
                throw std::runtime_error("interval must be between 0 and 3600 seconds");
            }
            auto result = client.setExtEnvPollInterval(extEnvBoardId,
                                                       static_cast<uint16_t>(extEnvIntervalSec));
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*target) {
            if (targetRaw < std::numeric_limits<int16_t>::min() ||
                targetRaw > std::numeric_limits<int16_t>::max()) {
                throw std::runtime_error("raw target must fit int16");
            }
            auto result = client.setConfiguredTargetVoltage(targetBoardId,
                                                           targetChannel,
                                                           static_cast<int16_t>(targetRaw));
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*output) {
            auto result = client.sendOutputAction(outputBoardId,
                                                 outputChannel,
                                                 parseOutputAction(outputAction));
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*fault) {
            auto result = client.sendChannelFaultCommand(faultBoardId,
                                                        faultChannel,
                                                        parseFaultCommand(faultCommand));
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
        }
        if (*config) {
            std::optional<int> channelIndex;
            if (configChannel < -1) {
                throw std::runtime_error("channel must be non-negative");
            }
            if (configChannel >= 0) {
                channelIndex = configChannel;
            }
            auto result = client.sendParamAction(configBoardId,
                                                channelIndex,
                                                parseParamAction(configAction));
            std::cout << result.message() << "\n";
            return result.completed() ? 0 : 1;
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
