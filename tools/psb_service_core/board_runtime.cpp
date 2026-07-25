#include "board_runtime.h"

#include "psb_board_session.h"
#include "psb_serial_bus.h"

#include <chrono>
#include <utility>

namespace psb::svc {

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology,
                           std::shared_ptr<psb::PsbSerialBus> bus,
                           std::shared_ptr<std::mutex> busMutex)
    : m_topology(std::move(topology)),
      m_bus(std::move(bus)),
      m_busMutex(std::move(busMutex)) {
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
    markConnecting();

    std::string port;
    int baudRate = 115200;
    int slaveId = 1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        port = m_snapshot.port;
        baudRate = m_snapshot.baudRate;
        slaveId = m_snapshot.slaveId;
    }

    auto session = std::make_unique<psb::PsbBoardSession>(m_bus, slaveId);

    SystemInfo info;
    {
        std::lock_guard<std::mutex> busLock(*m_busMutex);
        if (!m_bus->isConnected() && !m_bus->connect(port, baudRate, timeoutMs)) {
            const auto err = m_bus->lastError();
            markOffline(err.empty() ? "connect failed" : err);
            return false;
        }
        if (!session->verifyProtocol(timeoutMs)) {
            const auto err = session->lastError();
            markOffline(err.empty() ? "verify protocol failed" : err);
            return false;
        }

        info = session->readSystemInfo();

        std::lock_guard<std::mutex> lock(m_mutex);
        m_session = std::move(session);
        m_snapshot.state = BoardConnectionState::Online;
        m_snapshot.lastError.clear();
        m_snapshot.systemInfo = info;
        m_snapshot.systemConfig = m_session->readSystemConfig();
        m_snapshot.channels.clear();
        for (int ch = 0; ch < info.supportedChannels; ++ch) {
            ChannelSnapshot channel;
            channel.boardId = m_snapshot.boardId;
            channel.channelIndex = ch;
            channel.name = m_topology.channelName(ch);
            channel.live = m_session->readChannelInfo(ch);
            channel.capabilityFlags = channel.live.chCapFlags;
            channel.config = m_session->readChannelConfig(ch, channel.capabilityFlags);
            channel.calibration = m_session->readChannelCalConfig(ch, channel.capabilityFlags);
            channel.online = true;
            channel.updatedAt = std::chrono::system_clock::now();
            m_snapshot.channels.push_back(channel);
        }
        m_snapshot.updatedAt = std::chrono::system_clock::now();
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
        std::lock_guard<std::mutex> busLock(*m_busMutex);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_session || m_snapshot.state != BoardConnectionState::Online) {
            return;
        }

        id = m_snapshot.boardId;
        sink = m_eventSink;
        if (!m_session->readSystemStatus(m_snapshot.systemInfo, 300)) {
            m_snapshot.state = BoardConnectionState::Offline;
            m_snapshot.lastError = m_session->lastError();
            m_snapshot.updatedAt = std::chrono::system_clock::now();
            wentOffline = true;
            error = m_snapshot.lastError;
        } else {
            for (auto& channel : m_snapshot.channels) {
                if (m_session->readChannelStatus(channel.channelIndex, channel.capabilityFlags, channel.live, 300)) {
                    channel.online = true;
                    channel.updatedAt = std::chrono::system_clock::now();
                } else {
                    channel.online = false;
                }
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

void BoardRuntime::stop() {
    m_polling = false;
    if (m_pollThread.joinable()) {
        m_pollThread.join();
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_session) {
        m_session->disconnect();
        m_session.reset();
    }
    if (m_snapshot.state != BoardConnectionState::Offline) {
        m_snapshot.state = BoardConnectionState::Offline;
        m_snapshot.updatedAt = std::chrono::system_clock::now();
    }
}

} // namespace psb::svc
