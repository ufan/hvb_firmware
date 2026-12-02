#include "service_snapshot.h"

namespace psb::svc {

std::string TopologyBoardSnapshot::channelName(int channelIndex) const {
    if (channelIndex >= 0 &&
        channelIndex < static_cast<int>(channelNames.size()) &&
        !channelNames[channelIndex].empty()) {
        return channelNames[channelIndex];
    }
    return psb::defaultChannelAlias(channelIndex);
}

TopologySnapshot makeTopologySnapshot(const TopologyConfig& topology, uint64_t revision) {
    TopologySnapshot snapshot;
    snapshot.revision = revision;

    for (const auto& bus : topology.buses) {
        for (const auto& board : bus.boards) {
            TopologyBoardSnapshot out;
            out.busName = bus.name;
            out.boardId = board.nickname;
            out.port = bus.port;
            out.baudRate = bus.baudRate;
            out.slaveId = board.slaveId;
            out.channelNames = board.channelAliases;
            snapshot.boards.push_back(out);
        }
    }

    for (const auto& group : topology.groups) {
        TopologyGroupSnapshot out;
        out.groupId = group.name;
        for (const auto& ch : group.channels) {
            TopologyGroupChannelSnapshot gout;
            gout.alias = ch.alias.empty() ? psb::defaultChannelAlias(ch.channelIndex) : ch.alias;
            gout.groupChannelId = group.name + "/" + gout.alias;
            gout.boardId = ch.boardNickname;
            gout.channelIndex = ch.channelIndex;
            out.channels.push_back(gout);
        }
        snapshot.groups.push_back(out);
    }

    return snapshot;
}

} // namespace psb::svc
