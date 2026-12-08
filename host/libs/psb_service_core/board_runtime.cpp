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
    ModbusBoardRuntimeIo(std::shared_ptr<psb::PsbSerialBus> bus, std::shared_ptr<std::mutex> busMutex)
        : m_bus(std::move(bus)), m_busMutex(std::move(busMutex)) {}

    bool connect(const TopologyBoardSnapshot& topology,
                 int timeoutMs,
                 BoardSnapshot& snapshot,
                 std::string& error) override {
        auto session = std::make_unique<psb::PsbBoardSession>(m_bus, topology.slaveId);

        std::lock_guard<std::mutex> busLock(*m_busMutex);
        if (!m_bus->isConnected() && !m_bus->connect(topology.port, topology.baudRate, timeoutMs)) {
            error = m_bus->lastError().empty() ? "connect failed" : m_bus->lastError();
            return false;
        }
        if (!session->verifyProtocol(timeoutMs)) {
            error = session->lastError().empty() ? "verify protocol failed" : session->lastError();
            if (m_bus && m_bus.use_count() == 1) {
                m_bus->disconnect();
            }
            return false;
        }

        snapshot.systemInfo = session->readSystemInfo();
        snapshot.systemConfig = session->readSystemConfig();
        snapshot.channels.clear();
        for (int ch = 0; ch < snapshot.systemInfo.supportedChannels; ++ch) {
            ChannelSnapshot channel;
            channel.boardId = snapshot.boardId;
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
        return true;
    }

    bool poll(BoardSnapshot& snapshot, std::string& error, int timeoutMs) override {
        std::lock_guard<std::mutex> busLock(*m_busMutex);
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
        std::lock_guard<std::mutex> busLock(*m_busMutex);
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
        std::lock_guard<std::mutex> busLock(*m_busMutex);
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
        std::lock_guard<std::mutex> busLock(*m_busMutex);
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
        std::lock_guard<std::mutex> busLock(*m_busMutex);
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
        std::lock_guard<std::mutex> busLock(*m_busMutex);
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
        std::lock_guard<std::mutex> busLock(*m_busMutex);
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

    void disconnect() override {
        std::lock_guard<std::mutex> busLock(*m_busMutex);
        if (m_session) {
            m_session->disconnect();
            m_session.reset();
        }
        if (m_bus && m_bus.use_count() == 1) {
            m_bus->disconnect();
        }
    }

private:
    std::shared_ptr<psb::PsbSerialBus> m_bus;
    std::shared_ptr<std::mutex> m_busMutex;
    std::unique_ptr<psb::PsbBoardSession> m_session;
};

} // namespace

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology,
                           std::shared_ptr<psb::PsbSerialBus> bus,
                           std::shared_ptr<std::mutex> busMutex,
                           int pollFailureOfflineThreshold)
    : m_topology(std::move(topology)),
      m_io(std::make_unique<ModbusBoardRuntimeIo>(std::move(bus), std::move(busMutex))),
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

BoardSnapshot BoardRuntime::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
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
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        next = m_snapshot;
    }

    std::string error;
    if (!m_io->connect(m_topology, timeoutMs, next, error)) {
        markOffline(error.empty() ? "connect failed" : error);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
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
