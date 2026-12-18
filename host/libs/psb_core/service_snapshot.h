#pragma once

#include "register_map.h"
#include "topology_config.h"
#include "types.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace psb::svc {

enum class BoardConnectionState {
    Offline,
    Connecting,
    Online,
};

struct TopologyBoardSnapshot {
    std::string busName;
    std::string boardId;
    std::string port;
    int baudRate = 115200;
    int slaveId = 1;
    std::vector<std::string> channelNames;

    std::string channelName(int channelIndex) const;
};

struct TopologyGroupChannelSnapshot {
    std::string groupChannelId;
    std::string alias;
    std::string boardId;
    int channelIndex = 0;
};

struct TopologyGroupSnapshot {
    std::string groupId;
    std::vector<TopologyGroupChannelSnapshot> channels;
};

struct TopologySnapshot {
    uint64_t revision = 0;
    std::vector<TopologyBoardSnapshot> boards;
    std::vector<TopologyGroupSnapshot> groups;
};

struct ChannelSnapshot {
    std::string boardId;
    int channelIndex = 0;
    std::string name;
    uint16_t capabilityFlags = 0;
    ChannelInfo live;
    ChannelConfig config;
    ChannelCalConfig calibration;
    bool online = false;
    std::chrono::system_clock::time_point updatedAt{};

    double measuredVoltageV(int16_t voltageUnitExp) const {
        return psb::reg::voltageToV(live.voltageRaw, voltageUnitExp);
    }
    double measuredCurrentA(int16_t currentUnitExp) const {
        return psb::reg::currentToA(live.currentRaw, currentUnitExp);
    }
};

struct ExtEnvState {
    bool supported = false;
    int16_t temperatureRaw = ENV_TEMP_INVALID_RAW;
    uint16_t humidityRaw = ENV_HUMIDITY_INVALID_RAW;
    uint16_t pressureRaw = ENV_PRESSURE_INVALID_RAW;
    uint16_t status = 0;
    uint16_t pollIntervalSec = 0;
};

struct BoardSnapshot {
    std::string boardId;
    std::string port;
    int baudRate = 115200;
    int slaveId = 1;
    BoardConnectionState state = BoardConnectionState::Offline;
    std::string lastError;
    SystemInfo systemInfo;
    SystemConfig systemConfig;
    std::vector<ChannelSnapshot> channels;
    std::chrono::system_clock::time_point updatedAt{};

    ExtEnvState extEnv() const {
        ExtEnvState out;
        out.supported = systemInfo.hasExtEnvSensor();
        if (out.supported) {
            out.temperatureRaw = systemInfo.extEnvTempRaw;
            out.humidityRaw = systemInfo.extEnvHumidityRaw;
            out.pressureRaw = systemInfo.extEnvPressureRaw;
            out.status = systemInfo.extEnvStatus;
            out.pollIntervalSec = systemInfo.extEnvPollIntervalSec;
        }
        return out;
    }
};

struct ServiceSnapshot {
    std::chrono::system_clock::time_point startedAt{};
    std::string serviceInstanceId;
    std::string configPath;
    std::string topologyPath;
    uint64_t topologyRevision = 0;
    uint64_t eventSequence = 0;
    uint64_t oldestEventSequence = 0;
    size_t eventRingCapacity = 0;
    TopologySnapshot topology;
    std::vector<BoardSnapshot> boards;
};

TopologySnapshot makeTopologySnapshot(const TopologyConfig& topology, uint64_t revision);

} // namespace psb::svc
