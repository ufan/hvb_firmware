#pragma once

#include "board_runtime.h"
#include "service_event.h"
#include "service_snapshot.h"
#include "topology_config.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace psb::svc {

struct TopologyMutationOutcome {
    std::string error;
    std::string target;
    std::optional<ServiceEventKind> eventKind;
    std::string eventText;

    bool ok() const { return error.empty(); }
};

// Loads topology from disk, returning an empty TopologyConfig if the file does not exist
// and std::nullopt if the file exists but fails to parse.
std::optional<TopologyConfig> loadServiceTopology(const std::string& topologyPath);

bool saveServiceTopology(const TopologyConfig& topology, const std::string& topologyPath);

// Validates topology invariants for service runtime and normalizes empty channel aliases
// to their default aliases. Returns an empty string on success or an error description.
std::string validateTopologyForService(TopologyConfig& topology);

std::string makeSerialBusKey(const std::string& port, int baudRate);

// Constructs BoardRuntime instances sharing one SharedSerialBus per unique port@baudRate.
std::vector<std::shared_ptr<BoardRuntime>> createBoardRuntimes(const TopologySnapshot& topology,
                                                               int pollFailureOfflineThreshold);

std::vector<std::shared_ptr<BoardRuntime>> createBoardRuntimes(
    const TopologySnapshot& topology,
    int pollFailureOfflineThreshold,
    std::map<std::string, std::shared_ptr<SharedSerialBus>>& buses);

std::string groupChannelCommandTarget(const std::string& groupId,
                                      int channelIndex,
                                      const std::string& alias);

TopologyMutationOutcome mutateRenameBoard(TopologyConfig& topology,
                                          const std::string& previousBoardId,
                                          const std::string& nextBoardId);

TopologyMutationOutcome mutateSetBoardChannelAliases(TopologyConfig& topology,
                                                     const std::string& boardId,
                                                     const std::vector<std::string>& channelAliases);

TopologyMutationOutcome mutateRenameGroup(TopologyConfig& topology,
                                          const std::string& previousGroupId,
                                          const std::string& nextGroupId);

TopologyMutationOutcome mutateRenameGroupChannel(TopologyConfig& topology,
                                                 const std::string& groupId,
                                                 const std::string& previousAlias,
                                                 const std::string& nextAlias);

TopologyMutationOutcome mutateAddGroup(TopologyConfig& topology,
                                       const std::string& groupId);

TopologyMutationOutcome mutateAddGroupChannel(TopologyConfig& topology,
                                              const std::string& groupId,
                                              const std::string& boardId,
                                              int channelIndex,
                                              const std::string& alias);

TopologyMutationOutcome mutateRemoveBoard(TopologyConfig& topology,
                                          const std::string& boardId);

TopologyMutationOutcome mutateAddBoard(TopologyConfig& topology,
                                       const std::string& busName,
                                       const std::string& port,
                                       int baudRate,
                                       int slaveId,
                                       const std::string& boardId);

TopologyMutationOutcome mutateRemoveGroup(TopologyConfig& topology,
                                          const std::string& groupId);

TopologyMutationOutcome mutateRemoveGroupChannel(TopologyConfig& topology,
                                                 const std::string& groupId,
                                                 const std::string& alias);

} // namespace psb::svc
