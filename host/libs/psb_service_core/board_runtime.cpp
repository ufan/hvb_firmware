#include "board_runtime.h"

#include "psb_board_session.h"
#include "psb_serial_bus.h"

#include <chrono>
#include <memory>
#include <utility>

namespace psb::svc {

namespace {

constexpr int kPollTransactionTimeoutMs = 300;

bool isNormalParamAction(psb::ParamAction action) {
    return action == psb::ParamAction::Save ||
           action == psb::ParamAction::Load ||
           action == psb::ParamAction::FactoryReset;
}

class ModbusBoardRuntimeIo final : public BoardRuntimeIo {
public:
    explicit ModbusBoardRuntimeIo(std::shared_ptr<SharedSerialBus> sharedBus,
                                  std::shared_ptr<std::mutex> externalMutex = nullptr)
        : m_sharedBus(sharedBus ? std::move(sharedBus) : std::make_shared<SharedSerialBus>()),
          m_externalMutex(std::move(externalMutex)) {
        if (!m_sharedBus->bus) {
            m_sharedBus->bus = std::make_shared<psb::PsbSerialBus>();
        }
    }

    ~ModbusBoardRuntimeIo() override {
        disconnect();
    }

    bool connect(const TopologyBoardSnapshot& topology,
                 int timeoutMs,
                 BoardSnapshot& snapshot,
                 std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (m_session) {
            m_session->disconnect();
            m_session.reset();
        }
        if (m_countedActive) {
            if (m_sharedBus->activeSessions > 0) {
                --m_sharedBus->activeSessions;
            }
            m_countedActive = false;
        }

        auto& bus = m_sharedBus->bus;
        if (!bus->isConnected() && !bus->connect(topology.port, topology.baudRate, timeoutMs)) {
            error = bus->lastError().empty() ? "connect failed" : bus->lastError();
            return false;
        }

        auto session = std::make_unique<psb::PsbBoardSession>(bus, topology.slaveId);
        if (!session->verifyProtocol(timeoutMs)) {
            error = session->lastError().empty() ? "verify protocol failed" : session->lastError();
            if (m_sharedBus->activeSessions == 0) {
                bus->disconnect();
            }
            return false;
        }

        snapshot.systemInfo = session->readSystemInfo();
        snapshot.systemConfig = session->readSystemConfig();
        snapshot.channels.clear();
        for (int ch = 0; ch < snapshot.systemInfo.supportedChannels; ++ch) {
            ChannelSnapshot channel;
            channel.boardId = topology.boardId;
            channel.channelIndex = ch;
            channel.name = topology.channelName(ch);
            channel.live = session->readChannelInfo(ch);
            channel.capabilityFlags = channel.live.chCapFlags;
            channel.config = session->readChannelConfig(ch, channel.capabilityFlags);
            channel.calibration = session->readChannelCalConfig(ch, channel.capabilityFlags);
            channel.online = true;
            channel.updatedAt = std::chrono::system_clock::now();
            snapshot.channels.push_back(channel);
        }
        m_session = std::move(session);
        ++m_sharedBus->activeSessions;
        m_countedActive = true;
        return true;
    }

    bool poll(BoardSnapshot& snapshot, std::string& error, int timeoutMs) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }

        if (!m_session->readSystemStatus(snapshot.systemInfo, timeoutMs)) {
            error = m_session->lastError();
            return false;
        }

        for (auto& channel : snapshot.channels) {
            if (m_session->readChannelStatus(channel.channelIndex, channel.capabilityFlags, channel.live, timeoutMs)) {
                channel.online = true;
                channel.updatedAt = std::chrono::system_clock::now();
            } else {
                channel.online = false;
            }
        }
        return true;
    }

    bool writeOperatingMode(psb::OpMode mode, std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->writeOperatingMode(mode)) {
            error = m_session->lastError().empty() ? "write operating mode failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool setExtEnvPollInterval(uint16_t seconds, std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->setExtEnvPollInterval(seconds)) {
            error = m_session->lastError().empty() ? "set ext env poll interval failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool writeConfiguredTargetVoltage(int channelIndex, int16_t raw, std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->writeConfiguredTargetVoltage(channelIndex, raw)) {
            error = m_session->lastError().empty() ? "write target voltage failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->sendOutputAction(channelIndex, action)) {
            error = m_session->lastError().empty() ? "send output action failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool sendChannelFaultCommand(int channelIndex,
                                 psb::ChannelFaultCommand command,
                                 std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->sendChannelFaultCommand(channelIndex, command)) {
            error = m_session->lastError().empty() ? "send fault command failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool sendParamAction(int channelScope, psb::ParamAction action, std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->sendParamAction(channelScope, action)) {
            error = m_session->lastError().empty() ? "send param action failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool writeStartupChannelPolicy(uint16_t policy, std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->writeStartupChannelPolicy(policy)) {
            error = m_session->lastError().empty() ? "write startup channel policy failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool writeRampConfig(int channelIndex,
                         uint16_t upStepRaw,
                         uint16_t upInterval,
                         uint16_t downStepRaw,
                         uint16_t downInterval,
                         std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->writeRampUp(channelIndex, upStepRaw, upInterval)) {
            error = m_session->lastError().empty() ? "write ramp-up config failed" : m_session->lastError();
            return false;
        }
        if (!m_session->writeRampDown(channelIndex, downStepRaw, downInterval)) {
            error = m_session->lastError().empty() ? "write ramp-down config failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool writeCurrentProtection(int channelIndex,
                                psb::ProtectionMode mode,
                                psb::OutputAction action,
                                int16_t thresholdRaw,
                                uint16_t safeBandPct,
                                uint16_t derateStepRaw,
                                std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->writeCurrentProtection(channelIndex, mode, action, thresholdRaw)) {
            error = m_session->lastError().empty() ? "write current protection failed" : m_session->lastError();
            return false;
        }
        if (!m_session->writeChannelSafeBand(channelIndex, safeBandPct)) {
            error = m_session->lastError().empty() ? "write safe band failed" : m_session->lastError();
            return false;
        }
        if (!m_session->writeDerateStep(channelIndex, derateStepRaw)) {
            error = m_session->lastError().empty() ? "write derate step failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    bool writeChannelRecovery(int channelIndex,
                              psb::RecoveryPolicy policy,
                              uint16_t delay,
                              uint16_t maxCount,
                              uint16_t window,
                              std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }
        if (!m_session->writeChannelRecovery(channelIndex, policy, delay, maxCount, window)) {
            error = m_session->lastError().empty() ? "write channel recovery failed" : m_session->lastError();
            return false;
        }
        return true;
    }

    void disconnect() override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (m_session) {
            m_session->disconnect();
            m_session.reset();
        }
        if (m_countedActive) {
            if (m_sharedBus->activeSessions > 0) {
                --m_sharedBus->activeSessions;
            }
            m_countedActive = false;
            if (m_sharedBus->activeSessions == 0 && m_sharedBus->bus) {
                m_sharedBus->bus->disconnect();
            }
        }
    }

private:
    std::mutex& busMutex() const {
        return m_externalMutex ? *m_externalMutex : m_sharedBus->mutex;
    }

    std::shared_ptr<SharedSerialBus> m_sharedBus;
    std::shared_ptr<std::mutex> m_externalMutex;
    std::unique_ptr<psb::PsbBoardSession> m_session;
    bool m_countedActive = false;
};

} // namespace

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology,
                           std::shared_ptr<SharedSerialBus> sharedBus,
                           int pollFailureOfflineThreshold)
    : m_topology(std::move(topology)),
      m_io(std::make_unique<ModbusBoardRuntimeIo>(std::move(sharedBus))),
      m_pollFailureOfflineThreshold(pollFailureOfflineThreshold < 1 ? 1 : pollFailureOfflineThreshold) {
    m_snapshot.boardId = m_topology.boardId;
    m_snapshot.port = m_topology.port;
    m_snapshot.baudRate = m_topology.baudRate;
    m_snapshot.slaveId = m_topology.slaveId;
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology,
                           std::shared_ptr<psb::PsbSerialBus> bus,
                           std::shared_ptr<std::mutex> busMutex,
                           int pollFailureOfflineThreshold)
    : m_topology(std::move(topology)),
      m_io([&] {
          auto shared = std::make_shared<SharedSerialBus>();
          shared->port = m_topology.port;
          shared->baudRate = m_topology.baudRate;
          if (bus) {
              shared->bus = std::move(bus);
          }
          return std::make_unique<ModbusBoardRuntimeIo>(std::move(shared), std::move(busMutex));
      }()),
      m_pollFailureOfflineThreshold(pollFailureOfflineThreshold < 1 ? 1 : pollFailureOfflineThreshold) {
    m_snapshot.boardId = m_topology.boardId;
    m_snapshot.port = m_topology.port;
    m_snapshot.baudRate = m_topology.baudRate;
    m_snapshot.slaveId = m_topology.slaveId;
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology,
                           std::unique_ptr<BoardRuntimeIo> io,
                           int pollFailureOfflineThreshold)
    : m_topology(std::move(topology)),
      m_io(std::move(io)),
      m_pollFailureOfflineThreshold(pollFailureOfflineThreshold < 1 ? 1 : pollFailureOfflineThreshold) {
    m_snapshot.boardId = m_topology.boardId;
    m_snapshot.port = m_topology.port;
    m_snapshot.baudRate = m_topology.baudRate;
    m_snapshot.slaveId = m_topology.slaveId;
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

BoardRuntime::~BoardRuntime() {
    stop();
}

std::string BoardRuntime::boardId() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot.boardId;
}

TopologyBoardSnapshot BoardRuntime::topology() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_topology;
}

BoardSnapshot BoardRuntime::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void BoardRuntime::updateChannelAliases(const std::vector<std::string>& channelNames,
                                        const std::string& busName) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_topology.channelNames = channelNames;
    if (!busName.empty()) {
        m_topology.busName = busName;
    }
    for (auto& ch : m_snapshot.channels) {
        ch.name = m_topology.channelName(ch.channelIndex);
    }
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

void BoardRuntime::rename(const std::string& nextBoardId,
                          const std::vector<std::string>& channelNames,
                          const std::string& busName) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_topology.boardId = nextBoardId;
    m_topology.channelNames = channelNames;
    if (!busName.empty()) {
        m_topology.busName = busName;
    }
    m_snapshot.boardId = nextBoardId;
    for (auto& ch : m_snapshot.channels) {
        ch.boardId = nextBoardId;
        ch.name = m_topology.channelName(ch.channelIndex);
    }
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

void BoardRuntime::markConnecting() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.state = BoardConnectionState::Connecting;
    m_snapshot.lastError.clear();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

void BoardRuntime::markOffline(std::string error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.state = BoardConnectionState::Offline;
    m_snapshot.lastError = std::move(error);
    m_snapshot.updatedAt = std::chrono::system_clock::now();
}

void BoardRuntime::setEventSink(BoardEventSink sink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_eventSink = std::move(sink);
}

bool BoardRuntime::connect(int timeoutMs) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    markConnecting();

    BoardSnapshot next;
    TopologyBoardSnapshot topology;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        next = m_snapshot;
        topology = m_topology;
    }

    std::string error;
    if (!m_io->connect(topology, timeoutMs, next, error)) {
        markOffline(error.empty() ? "connect failed" : error);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        next.boardId = m_topology.boardId;
        for (auto& ch : next.channels) {
            ch.boardId = m_topology.boardId;
            ch.name = m_topology.channelName(ch.channelIndex);
        }
        next.state = BoardConnectionState::Online;
        next.lastError.clear();
        next.updatedAt = std::chrono::system_clock::now();
        m_snapshot = std::move(next);
        m_consecutivePollFailures = 0;
    }
    return true;
}

void BoardRuntime::startPolling(int pollIntervalMs) {
    if (pollIntervalMs < 100) {
        pollIntervalMs = 100;
    }
    if (m_polling.exchange(true)) {
        return;
    }
    m_pollThread = std::thread([this, pollIntervalMs] {
        while (m_polling) {
            pollOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(pollIntervalMs));
        }
    });
}

void BoardRuntime::pollOnce() {
    BoardEventSink sink;
    std::string id;
    bool updated = false;
    bool wentOffline = false;
    std::string error;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            return;
        }

        id = m_snapshot.boardId;
        sink = m_eventSink;
        if (!m_io->poll(m_snapshot, error, kPollTransactionTimeoutMs)) {
            ++m_consecutivePollFailures;
            m_snapshot.updatedAt = std::chrono::system_clock::now();
            if (m_consecutivePollFailures >= m_pollFailureOfflineThreshold) {
                m_snapshot.lastError = error.empty() ? "poll failed" : error;
                m_snapshot.state = BoardConnectionState::Offline;
                for (auto& channel : m_snapshot.channels) {
                    channel.online = false;
                }
                m_io->disconnect();
                wentOffline = true;
            }
            error = m_snapshot.lastError;
        } else {
            m_consecutivePollFailures = 0;
            m_snapshot.lastError.clear();
            for (auto& channel : m_snapshot.channels) {
                channel.updatedAt = std::chrono::system_clock::now();
            }
            m_snapshot.updatedAt = std::chrono::system_clock::now();
            updated = true;
        }
    }

    if (sink && wentOffline) {
        sink(ServiceEventKind::BoardOffline, id, error.empty() ? "poll failed" : error);
    } else if (sink && updated) {
        sink(ServiceEventKind::BoardSnapshotUpdated, id, "snapshot updated");
    }
}

bool BoardRuntime::setOperatingMode(psb::OpMode mode, std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
    }

    if (!m_io->writeOperatingMode(mode, error)) {
        if (error.empty()) {
            error = "write operating mode failed";
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.systemConfig.operatingMode = mode;
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::setExtEnvPollInterval(uint16_t seconds, std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (!m_snapshot.systemInfo.hasExtEnvSensor()) {
            error = "external environment sensor not supported by board";
            return false;
        }
    }

    if (seconds > psb::EXT_ENV_POLL_INTERVAL_MAX_SEC) {
        error = "ext env poll interval out of range (0..3600 s)";
        return false;
    }

    if (!m_io->setExtEnvPollInterval(seconds, error)) {
        if (error.empty()) {
            error = "set ext env poll interval failed";
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.systemInfo.extEnvPollIntervalSec = seconds;
    m_snapshot.systemConfig.extEnvPollIntervalSec = seconds;
    if (seconds == 0) {
        m_snapshot.systemInfo.extEnvStatus |= psb::ExtEnvStatus::PAUSED;
    } else {
        m_snapshot.systemInfo.extEnvStatus &= static_cast<uint16_t>(~psb::ExtEnvStatus::PAUSED);
    }
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::setConfiguredTargetVoltage(int channelIndex, int16_t raw, std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshot.channels.size())) {
            error = "channel not found";
            return false;
        }
    }

    if (!m_io->writeConfiguredTargetVoltage(channelIndex, raw, error)) {
        if (error.empty()) {
            error = "write target voltage failed";
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.channels[static_cast<size_t>(channelIndex)].config.configuredTargetVRaw = raw;
    m_snapshot.channels[static_cast<size_t>(channelIndex)].updatedAt = std::chrono::system_clock::now();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshot.channels.size())) {
            error = "channel not found";
            return false;
        }
    }

    if (!psb::isValidOutputAction(action, psb::ActionContext::Host)) {
        error = "invalid output action for host context";
        return false;
    }

    if (!m_io->sendOutputAction(channelIndex, action, error)) {
        if (error.empty()) {
            error = "send output action failed";
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.channels[static_cast<size_t>(channelIndex)].updatedAt = std::chrono::system_clock::now();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::sendChannelFaultCommand(int channelIndex,
                                           psb::ChannelFaultCommand command,
                                           std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshot.channels.size())) {
            error = "channel not found";
            return false;
        }
    }

    if (!m_io->sendChannelFaultCommand(channelIndex, command, error)) {
        if (error.empty()) {
            error = "send fault command failed";
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.channels[static_cast<size_t>(channelIndex)].updatedAt = std::chrono::system_clock::now();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::sendParamAction(std::optional<int> channelIndex,
                                   psb::ParamAction action,
                                   std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (channelIndex.has_value() &&
            (*channelIndex < 0 || *channelIndex >= static_cast<int>(m_snapshot.channels.size()))) {
            error = "channel not found";
            return false;
        }
    }

    if (!isNormalParamAction(action)) {
        error = "param action must be save, load, or factory-reset";
        return false;
    }

    const int channelScope = channelIndex.has_value() ? *channelIndex : -1;
    if (!m_io->sendParamAction(channelScope, action, error)) {
        if (error.empty()) {
            error = "send param action failed";
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (channelIndex.has_value()) {
        m_snapshot.channels[static_cast<size_t>(*channelIndex)].updatedAt = std::chrono::system_clock::now();
    }
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::setStartupChannelPolicy(uint16_t policy, std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
    }
    if (policy > 1) {
        error = "startup channel policy must be 0 or 1";
        return false;
    }
    if (!m_io->writeStartupChannelPolicy(policy, error)) {
        if (error.empty()) {
            error = "write startup channel policy failed";
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.systemConfig.startupChannelPolicy = policy;
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::setChannelRampConfig(int channelIndex,
                                        uint16_t upStepRaw,
                                        uint16_t upInterval,
                                        uint16_t downStepRaw,
                                        uint16_t downInterval,
                                        std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshot.channels.size())) {
            error = "channel not found";
            return false;
        }
    }
    if (!m_io->writeRampConfig(channelIndex, upStepRaw, upInterval, downStepRaw, downInterval, error)) {
        if (error.empty()) {
            error = "write ramp config failed";
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& cfg = m_snapshot.channels[static_cast<size_t>(channelIndex)].config;
    cfg.rampUpStepRaw = upStepRaw;
    cfg.rampUpInterval = upInterval;
    cfg.rampDownStepRaw = downStepRaw;
    cfg.rampDownInterval = downInterval;
    m_snapshot.channels[static_cast<size_t>(channelIndex)].updatedAt = std::chrono::system_clock::now();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::setChannelCurrentProtection(int channelIndex,
                                               psb::ProtectionMode mode,
                                               psb::OutputAction action,
                                               int16_t thresholdRaw,
                                               uint16_t safeBandPct,
                                               uint16_t derateStepRaw,
                                               std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshot.channels.size())) {
            error = "channel not found";
            return false;
        }
    }
    if (safeBandPct > 100) {
        error = "current safe band must be 0..100%";
        return false;
    }
    if (!m_io->writeCurrentProtection(channelIndex, mode, action, thresholdRaw, safeBandPct, derateStepRaw, error)) {
        if (error.empty()) {
            error = "write current protection failed";
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& cfg = m_snapshot.channels[static_cast<size_t>(channelIndex)].config;
    cfg.iProtMode = mode;
    cfg.iProtOutputAction = action;
    cfg.iLimitThresholdRaw = thresholdRaw;
    cfg.currentSafeBandPct = safeBandPct;
    cfg.derateStepRaw = derateStepRaw;
    m_snapshot.channels[static_cast<size_t>(channelIndex)].updatedAt = std::chrono::system_clock::now();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

bool BoardRuntime::setChannelRecovery(int channelIndex,
                                      psb::RecoveryPolicy policy,
                                      uint16_t delay,
                                      uint16_t maxCount,
                                      uint16_t window,
                                      std::string& error) {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot.state != BoardConnectionState::Online) {
            error = "board offline";
            return false;
        }
        if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshot.channels.size())) {
            error = "channel not found";
            return false;
        }
    }
    if (!m_io->writeChannelRecovery(channelIndex, policy, delay, maxCount, window, error)) {
        if (error.empty()) {
            error = "write channel recovery failed";
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& cfg = m_snapshot.channels[static_cast<size_t>(channelIndex)].config;
    cfg.recoveryPolicyMode = policy;
    cfg.autoRetryDelay = delay;
    cfg.autoRetryMaxCount = maxCount;
    cfg.autoRetryWindow = window;
    m_snapshot.channels[static_cast<size_t>(channelIndex)].updatedAt = std::chrono::system_clock::now();
    m_snapshot.updatedAt = std::chrono::system_clock::now();
    return true;
}

void BoardRuntime::stop() {
    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    m_polling = false;
    if (m_pollThread.joinable()) {
        m_pollThread.join();
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    m_io->disconnect();
    if (m_snapshot.state != BoardConnectionState::Offline) {
        m_snapshot.state = BoardConnectionState::Offline;
        m_snapshot.updatedAt = std::chrono::system_clock::now();
    }
}

} // namespace psb::svc
