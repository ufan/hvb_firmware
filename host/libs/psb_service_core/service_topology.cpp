#include "service_topology.h"

#include "psb_serial_bus.h"
#include "topology_rules.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace psb::svc {

namespace {

int findGroupIndex(const TopologyConfig& topology, const std::string& groupId) {
    for (int i = 0; i < static_cast<int>(topology.groups.size()); ++i) {
        if (topology.groups[i].name == groupId) {
            return i;
        }
    }
    return -1;
}

int findGroupChannelIndex(const GroupConfig& group, const std::string& alias) {
    for (int j = 0; j < static_cast<int>(group.channels.size()); ++j) {
        const auto& channel = group.channels[j];
        const auto currentAlias =
            channel.alias.empty() ? psb::defaultChannelAlias(channel.channelIndex) : channel.alias;
        if (currentAlias == alias) {
            return j;
        }
    }
    return -1;
}

int findBusIndexByPort(const TopologyConfig& topology, const std::string& port) {
    for (int i = 0; i < static_cast<int>(topology.buses.size()); ++i) {
        if (topology.buses[i].port == port) {
            return i;
        }
    }
    return -1;
}

std::pair<int, int> findBoardIndices(const TopologyConfig& topology, const std::string& boardId) {
    for (int i = 0; i < static_cast<int>(topology.buses.size()); ++i) {
        for (int j = 0; j < static_cast<int>(topology.buses[i].boards.size()); ++j) {
            if (topology.buses[i].boards[j].nickname == boardId) {
                return {i, j};
            }
        }
    }
    return {-1, -1};
}

} // namespace

std::optional<TopologyConfig> loadServiceTopology(const std::string& topologyPath) {
    if (!std::filesystem::exists(topologyPath)) {
        return TopologyConfig{};
    }
    return TopologyConfig::load(topologyPath);
}

bool saveServiceTopology(const TopologyConfig& topology, const std::string& topologyPath) {
    return topology.save(topologyPath);
}

std::string validateTopologyForService(TopologyConfig& topology) {
    std::set<std::string> busPorts;
    std::set<std::string> boardNicknames;
    std::set<std::string> boardChannels;

    for (auto& bus : topology.buses) {
        if (bus.port.empty()) {
            return "port required";
        }
        if (!busPorts.insert(bus.port).second) {
            return "port already in use by bus";
        }

        std::set<int> slaveIds;
        for (const auto& board : bus.boards) {
            if (board.nickname.empty()) {
                return "nickname required";
            }
            if (!boardNicknames.insert(board.nickname).second) {
                return "nickname \"" + board.nickname + "\" already in use";
            }
            if (board.slaveId < 0 || board.slaveId > 247) {
                return "slave ID must be 0-247";
            }
            if (!slaveIds.insert(board.slaveId).second) {
                return "slave ID " + std::to_string(board.slaveId) + " already used on this bus";
            }
        }
    }

    std::set<std::string> groupNames;
    for (auto& group : topology.groups) {
        if (group.name.empty()) {
            return "group name required";
        }
        if (!groupNames.insert(group.name).second) {
            return "group name \"" + group.name + "\" already in use";
        }

        std::set<std::string> groupAliases;
        for (auto& channel : group.channels) {
            if (channel.boardNickname.empty()) {
                return "board required";
            }
            if (boardNicknames.find(channel.boardNickname) == boardNicknames.end()) {
                return "board \"" + channel.boardNickname + "\" not found";
            }
            if (channel.channelIndex < 0) {
                return "invalid channel index";
            }
            if (channel.alias.empty()) {
                channel.alias = psb::defaultChannelAlias(channel.channelIndex);
            }
            if (!groupAliases.insert(channel.alias).second) {
                return "alias \"" + channel.alias + "\" already in use in group " + group.name;
            }
            const auto boardChannel = channel.boardNickname + "/" + std::to_string(channel.channelIndex);
            if (!boardChannels.insert(boardChannel).second) {
                return psb::boardChannelId(channel.boardNickname, channel.channelIndex) +
                       " already assigned to another group";
            }
        }
    }

    return "";
}

std::string makeSerialBusKey(const std::string& port, int baudRate) {
    return port + "@" + std::to_string(baudRate);
}

std::vector<std::shared_ptr<BoardRuntime>> createBoardRuntimes(
    const TopologySnapshot& topology,
    int pollFailureOfflineThreshold,
    std::map<std::string, std::shared_ptr<SharedSerialBus>>& buses) {
    std::vector<std::shared_ptr<BoardRuntime>> boards;

    for (const auto& board : topology.boards) {
        const auto key = makeSerialBusKey(board.port, board.baudRate);
        auto& shared = buses[key];
        if (!shared) {
            shared = std::make_shared<SharedSerialBus>();
            shared->port = board.port;
            shared->baudRate = board.baudRate;
        }
        boards.push_back(std::make_shared<BoardRuntime>(board,
                                                        shared,
                                                        pollFailureOfflineThreshold));
    }

    return boards;
}

std::vector<std::shared_ptr<BoardRuntime>> createBoardRuntimes(const TopologySnapshot& topology,
                                                               int pollFailureOfflineThreshold) {
    std::map<std::string, std::shared_ptr<SharedSerialBus>> buses;
    return createBoardRuntimes(topology, pollFailureOfflineThreshold, buses);
}

std::string groupChannelCommandTarget(const std::string& groupId,
                                      int channelIndex,
                                      const std::string& alias) {
    return groupId + "/" + (alias.empty() ? psb::defaultChannelAlias(channelIndex) : alias);
}

TopologyMutationOutcome mutateRenameBoard(TopologyConfig& topology,
                                          const std::string& previousBoardId,
                                          const std::string& nextBoardId) {
    const auto error = psb::renameBoard(topology, previousBoardId, nextBoardId);
    if (!error.empty()) {
        return {error, previousBoardId, std::nullopt, ""};
    }
    return {"",
            nextBoardId,
            ServiceEventKind::BoardRenamed,
            previousBoardId + " -> " + nextBoardId};
}

TopologyMutationOutcome mutateSetBoardChannelAliases(TopologyConfig& topology,
                                                     const std::string& boardId,
                                                     const std::vector<std::string>& channelAliases) {
    const auto [busIdx, boardIdx] = findBoardIndices(topology, boardId);
    if (busIdx < 0 || boardIdx < 0) {
        return {"board \"" + boardId + "\" not found", boardId, std::nullopt, ""};
    }

    std::vector<std::string> trimmed = channelAliases;
    while (!trimmed.empty() && trimmed.back().empty()) {
        trimmed.pop_back();
    }
    topology.buses[busIdx].boards[boardIdx].channelAliases = std::move(trimmed);
    return {"", boardId, std::nullopt, ""};
}

TopologyMutationOutcome mutateRenameGroup(TopologyConfig& topology,
                                          const std::string& previousGroupId,
                                          const std::string& nextGroupId) {
    const int groupIdx = findGroupIndex(topology, previousGroupId);
    const auto error = psb::renameGroup(topology, groupIdx, nextGroupId);
    if (!error.empty()) {
        return {error, previousGroupId, std::nullopt, ""};
    }
    return {"",
            nextGroupId,
            ServiceEventKind::GroupRenamed,
            previousGroupId + " -> " + nextGroupId};
}

TopologyMutationOutcome mutateRenameGroupChannel(TopologyConfig& topology,
                                                 const std::string& groupId,
                                                 const std::string& previousAlias,
                                                 const std::string& nextAlias) {
    const auto previousTarget = groupId + "/" + previousAlias;
    const int groupIdx = findGroupIndex(topology, groupId);
    const int channelIdx =
        groupIdx >= 0 ? findGroupChannelIndex(topology.groups[groupIdx], previousAlias) : -1;

    const auto error = psb::renameGroupChannelAlias(topology, groupIdx, channelIdx, nextAlias);
    if (!error.empty()) {
        return {error, previousTarget, std::nullopt, ""};
    }
    const auto nextTarget = groupId + "/" + nextAlias;
    return {"",
            nextTarget,
            ServiceEventKind::GroupChannelRenamed,
            previousTarget + " -> " + nextTarget};
}

TopologyMutationOutcome mutateAddGroup(TopologyConfig& topology,
                                       const std::string& groupId) {
    const auto error = psb::addGroup(topology, groupId);
    if (!error.empty()) {
        return {error, groupId, std::nullopt, ""};
    }
    return {"", groupId, std::nullopt, ""};
}

TopologyMutationOutcome mutateAddGroupChannel(TopologyConfig& topology,
                                              const std::string& groupId,
                                              const std::string& boardId,
                                              int channelIndex,
                                              const std::string& alias) {
    const auto target = groupChannelCommandTarget(groupId, channelIndex, alias);
    const int groupIdx = findGroupIndex(topology, groupId);
    const auto error = psb::addChannelToGroup(topology, groupIdx, boardId, channelIndex, alias);
    if (!error.empty()) {
        return {error, target, std::nullopt, ""};
    }
    return {"", target, std::nullopt, ""};
}

TopologyMutationOutcome mutateRemoveBoard(TopologyConfig& topology,
                                          const std::string& boardId) {
    const auto [busIdx, boardIdx] = findBoardIndices(topology, boardId);
    const auto error = psb::removeBoard(topology, busIdx, boardIdx);
    if (!error.empty()) {
        return {error, boardId, std::nullopt, ""};
    }
    if (busIdx >= 0 &&
        busIdx < static_cast<int>(topology.buses.size()) &&
        topology.buses[busIdx].boards.empty()) {
        (void)psb::removeBus(topology, busIdx);
    }

    for (auto& group : topology.groups) {
        group.channels.erase(std::remove_if(group.channels.begin(),
                                            group.channels.end(),
                                            [&](const GroupChannelRef& ref) {
                                                return ref.boardNickname == boardId;
                                            }),
                             group.channels.end());
    }

    return {"", boardId, std::nullopt, ""};
}

TopologyMutationOutcome mutateAddBoard(TopologyConfig& topology,
                                       const std::string& busName,
                                       const std::string& port,
                                       int baudRate,
                                       int slaveId,
                                       const std::string& boardId) {
    int busIdx = findBusIndexByPort(topology, port);
    if (busIdx < 0) {
        const auto error = psb::addBus(topology, busName, port, baudRate);
        if (!error.empty()) {
            return {error, boardId, std::nullopt, ""};
        }
        busIdx = static_cast<int>(topology.buses.size()) - 1;
    } else if (topology.buses[busIdx].baudRate != baudRate) {
        return {"port already exists with a different baud rate", boardId, std::nullopt, ""};
    }

    const auto error = psb::addBoard(topology, busIdx, boardId, slaveId);
    if (!error.empty()) {
        return {error, boardId, std::nullopt, ""};
    }
    return {"", boardId, std::nullopt, ""};
}

TopologyMutationOutcome mutateRemoveGroup(TopologyConfig& topology,
                                          const std::string& groupId) {
    const int groupIdx = findGroupIndex(topology, groupId);
    const auto error = psb::removeGroup(topology, groupIdx);
    if (!error.empty()) {
        return {error, groupId, std::nullopt, ""};
    }
    return {"", groupId, std::nullopt, ""};
}

TopologyMutationOutcome mutateRemoveGroupChannel(TopologyConfig& topology,
                                                 const std::string& groupId,
                                                 const std::string& alias) {
    const auto target = groupId + "/" + alias;
    const int groupIdx = findGroupIndex(topology, groupId);
    const int channelIdx =
        groupIdx >= 0 ? findGroupChannelIndex(topology.groups[groupIdx], alias) : -1;

    const auto error = psb::removeChannelFromGroup(topology, groupIdx, channelIdx);
    if (!error.empty()) {
        return {error, target, std::nullopt, ""};
    }
    return {"", target, std::nullopt, ""};
}

} // namespace psb::svc
