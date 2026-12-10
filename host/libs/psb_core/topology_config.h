#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace psb {

struct BoardConfig {
    std::string nickname;
    int slaveId = 1;
    // Index = channel number; "" means no alias set for that channel. Only
    // as long as the highest-set channel needs it — never pre-sized to
    // MAX_CHANNELS on disk.
    std::vector<std::string> channelAliases;
};

struct BusConfig {
    std::string name;
    std::string port;
    int baudRate = 115200;
    std::vector<BoardConfig> boards;
};

struct GroupChannelRef {
    std::string boardNickname;
    int channelIndex = 0;
    std::string alias;
};

struct GroupConfig {
    std::string name;
    std::vector<GroupChannelRef> channels;
};

inline std::string defaultChannelAlias(int channelIndex) {
    return "CH" + std::to_string(channelIndex);
}

// See docs/adr/006-psb-serial-bus-session-split-and-topology.md and ADR 010.
struct TopologyConfig {
    std::vector<BusConfig> buses;
    std::vector<GroupConfig> groups;

    static std::optional<TopologyConfig> parseToml(std::string_view tomlText,
                                                   std::string* errorOut = nullptr);
    std::string toTomlString() const;

    static std::optional<TopologyConfig> load(const std::string& path);
    bool save(const std::string& path) const;
    static bool exists(const std::string& path);
    static TopologyConfig singleBoard(const std::string& port, int baud,
                                      int slaveId, const std::string& nickname = "board1");
    static std::string defaultPath();
    static std::string lastSingleConnectPath();
    int totalBoardCount() const;
};

} // namespace psb
