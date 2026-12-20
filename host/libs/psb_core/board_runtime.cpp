#include "board_runtime.h"

#include "bus_scheduler.h"
#include "psb/transport/modbus_transport.h"
#include "psb_board_session.h"
#include "psb_serial_bus.h"

#include <algorithm>
#include <chrono>
#include <future>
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

std::shared_ptr<const BoardSnapshot> makeInitialSnapshot(const TopologyBoardSnapshot& topology) {
    auto snap = std::make_shared<BoardSnapshot>();
    snap->boardId = topology.boardId;
    snap->port = topology.port;
    snap->baudRate = topology.baudRate;
    snap->slaveId = topology.slaveId;
    snap->state = BoardConnectionState::Offline;
    snap->updatedAt = std::chrono::system_clock::now();
    return snap;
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

    explicit ModbusBoardRuntimeIo(std::shared_ptr<psb::IModbusTransport> externalTransport,
                                  std::shared_ptr<std::mutex> externalMutex,
                                  bool /*borrowedTag*/)
        : m_externalTransport(std::move(externalTransport)),
          m_externalMutex(externalMutex ? std::move(externalMutex) : std::make_shared<std::mutex>()) {}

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
        if (m_countedActive && m_sharedBus) {
            if (m_sharedBus->activeSessions > 0) {
                --m_sharedBus->activeSessions;
            }
            m_countedActive = false;
        }

        std::shared_ptr<psb::IModbusTransport> wire;
        if (m_externalTransport) {
            if (!m_externalTransport->isConnected()) {
                error = m_externalTransport->lastError().empty()
                    ? "transport not connected"
                    : m_externalTransport->lastError();
                return false;
            }
            wire = m_externalTransport;
        } else {
            auto& bus = m_sharedBus->bus;
            if (!bus->isConnected() && !bus->connect(topology.port, topology.baudRate, timeoutMs)) {
                error = bus->lastError().empty() ? "connect failed" : bus->lastError();
                return false;
            }
            wire = bus;
        }

        auto session = std::make_unique<psb::PsbBoardSession>(wire, topology.slaveId);
        auto failConnect = [&](const char* fallback) {
            error = session->lastError().empty() ? fallback : session->lastError();
            session->disconnect();
            if (!m_externalTransport && m_sharedBus && m_sharedBus->activeSessions == 0) {
                m_sharedBus->bus->disconnect();
            }
            return false;
        };

        if (!session->verifyProtocol(timeoutMs)) {
            return failConnect("verify protocol failed");
        }

        psb::SystemInfo sysInfo;
        if (!session->readSystemInfoChecked(sysInfo, timeoutMs)) {
            return failConnect("read system info failed");
        }

        psb::SystemConfig sysCfg;
        if (!session->readSystemConfigChecked(sysCfg)) {
            return failConnect("read system config failed");
        }

        std::vector<ChannelSnapshot> channels;
        channels.reserve(static_cast<size_t>(std::max(0, sysInfo.supportedChannels)));
        const auto now = std::chrono::system_clock::now();
        for (int ch = 0; ch < sysInfo.supportedChannels; ++ch) {
            ChannelSnapshot channel;
            channel.boardId = topology.boardId;
            channel.channelIndex = ch;
            channel.name = topology.channelName(ch);

            if (!session->readChannelInfoChecked(ch, channel.live)) {
                return failConnect("read channel info failed");
            }
            channel.capabilityFlags = channel.live.chCapFlags;
            if (!session->readChannelConfigChecked(ch, channel.capabilityFlags, channel.config)) {
                return failConnect("read channel config failed");
            }
            if (!session->readChannelCalConfigChecked(ch, channel.capabilityFlags, channel.calibration)) {
                return failConnect("read channel calibration config failed");
            }
            channel.online = true;
            channel.updatedAt = now;
            channels.push_back(std::move(channel));
        }

        snapshot.systemInfo = sysInfo;
        snapshot.systemConfig = sysCfg;
        snapshot.channels = std::move(channels);
        m_session = std::move(session);
        if (!m_externalTransport && m_sharedBus) {
            ++m_sharedBus->activeSessions;
            m_countedActive = true;
        }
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

    bool refreshConfig(BoardSnapshot& snapshot, std::string& error) override {
        std::lock_guard<std::mutex> busLock(busMutex());
        if (!m_session) {
            error = "not connected";
            return false;
        }

        psb::SystemConfig sysCfg;
        if (!m_session->readSystemConfigChecked(sysCfg)) {
            error = m_session->lastError().empty() ? "read system config failed" : m_session->lastError();
            return false;
        }

        std::vector<ChannelSnapshot> updatedChannels = snapshot.channels;
        const auto now = std::chrono::system_clock::now();
        for (auto& channel : updatedChannels) {
            psb::ChannelConfig chCfg;
            if (!m_session->readChannelConfigChecked(channel.channelIndex, channel.capabilityFlags, chCfg)) {
                error = m_session->lastError().empty() ? "read channel config failed" : m_session->lastError();
                return false;
            }
            psb::ChannelCalConfig chCal;
            if (!m_session->readChannelCalConfigChecked(channel.channelIndex, channel.capabilityFlags, chCal)) {
                error = m_session->lastError().empty() ? "read channel calibration config failed"
                                                       : m_session->lastError();
                return false;
            }
            channel.config = chCfg;
            channel.calibration = chCal;
            channel.updatedAt = now;
        }

        snapshot.systemConfig = sysCfg;
        if (snapshot.systemInfo.hasExtEnvSensor()) {
            snapshot.systemInfo.extEnvPollIntervalSec = sysCfg.extEnvPollIntervalSec;
        }
        snapshot.channels = std::move(updatedChannels);
        snapshot.updatedAt = now;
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

    bool writeConfiguredTargetVoltage(int channelIndex, int32_t raw, std::string& error) override {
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
                         uint32_t upStepRaw,
                         uint16_t upInterval,
                         uint32_t downStepRaw,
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
                                int32_t thresholdRaw,
                                uint16_t safeBandPct,
                                uint32_t derateStepRaw,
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
        if (m_countedActive && m_sharedBus) {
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
    std::shared_ptr<psb::IModbusTransport> m_externalTransport;
    std::shared_ptr<std::mutex> m_externalMutex;
    std::unique_ptr<psb::PsbBoardSession> m_session;
    bool m_countedActive = false;
};

} // namespace

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology,
                           std::shared_ptr<SharedSerialBus> sharedBus,
                           int pollFailureOfflineThreshold)
    : m_topology(std::move(topology)),
      m_scheduler(sharedBus ? sharedBus->scheduler : std::shared_ptr<BusScheduler>{}),
      m_io(std::make_unique<ModbusBoardRuntimeIo>(std::move(sharedBus))),
      m_snapshotPtr(makeInitialSnapshot(m_topology)),
      m_pollFailureOfflineThreshold(pollFailureOfflineThreshold < 1 ? 1 : pollFailureOfflineThreshold) {}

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
      m_snapshotPtr(makeInitialSnapshot(m_topology)),
      m_pollFailureOfflineThreshold(pollFailureOfflineThreshold < 1 ? 1 : pollFailureOfflineThreshold) {}

BoardRuntime::BoardRuntime(TopologyBoardSnapshot topology,
                           std::unique_ptr<BoardRuntimeIo> io,
                           int pollFailureOfflineThreshold)
    : m_topology(std::move(topology)),
      m_io(std::move(io)),
      m_snapshotPtr(makeInitialSnapshot(m_topology)),
      m_pollFailureOfflineThreshold(pollFailureOfflineThreshold < 1 ? 1 : pollFailureOfflineThreshold) {}

std::unique_ptr<BoardRuntime> BoardRuntime::fromTransport(
    TopologyBoardSnapshot topology,
    std::shared_ptr<psb::IModbusTransport> transport,
    std::shared_ptr<std::mutex> busMutex,
    int pollFailureOfflineThreshold) {
    auto io = std::make_unique<ModbusBoardRuntimeIo>(std::move(transport), std::move(busMutex), true);
    return std::make_unique<BoardRuntime>(std::move(topology), std::move(io), pollFailureOfflineThreshold);
}

BoardRuntime::~BoardRuntime() {
    stop();
}

template <typename Fn>
void BoardRuntime::mutateSnapshotLocked(Fn&& fn) {
    auto next = std::make_shared<BoardSnapshot>(*m_snapshotPtr);
    fn(*next);
    m_snapshotPtr = std::move(next);
}

template <typename Fn>
bool BoardRuntime::runOnBus(BusTaskPriority priority, Fn&& fn, std::string& error) {
    std::shared_ptr<BusScheduler> sched;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        sched = m_scheduler.lock();
    }
    if (sched && sched->isRunning() && !sched->isOnWorkerThread()) {
        try {
            return sched->submit(priority, std::forward<Fn>(fn)).get();
        } catch (const std::future_error&) {
            error = "bus scheduler stopped";
            return false;
        }
    }
    return fn();
}

std::string BoardRuntime::boardId() const {
    return snapshotPtr()->boardId;
}

TopologyBoardSnapshot BoardRuntime::topology() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_topology;
}

std::shared_ptr<const BoardSnapshot> BoardRuntime::snapshotPtr() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshotPtr;
}

BoardSnapshot BoardRuntime::snapshot() const {
    return *snapshotPtr();
}

void BoardRuntime::updateChannelAliases(const std::vector<std::string>& channelNames,
                                        const std::string& busName) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_topology.channelNames = channelNames;
    if (!busName.empty()) {
        m_topology.busName = busName;
    }
    mutateSnapshotLocked([&](BoardSnapshot& snap) {
        for (auto& ch : snap.channels) {
            ch.name = m_topology.channelName(ch.channelIndex);
        }
        snap.updatedAt = std::chrono::system_clock::now();
    });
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
    mutateSnapshotLocked([&](BoardSnapshot& snap) {
        snap.boardId = nextBoardId;
        for (auto& ch : snap.channels) {
            ch.boardId = nextBoardId;
            ch.name = m_topology.channelName(ch.channelIndex);
        }
        snap.updatedAt = std::chrono::system_clock::now();
    });
}

void BoardRuntime::markConnecting() {
    std::lock_guard<std::mutex> lock(m_mutex);
    mutateSnapshotLocked([](BoardSnapshot& snap) {
        snap.state = BoardConnectionState::Connecting;
        snap.lastError.clear();
        snap.updatedAt = std::chrono::system_clock::now();
    });
}

void BoardRuntime::markOffline(std::string error) {
    std::lock_guard<std::mutex> lock(m_mutex);
    mutateSnapshotLocked([&](BoardSnapshot& snap) {
        snap.state = BoardConnectionState::Offline;
        snap.lastError = std::move(error);
        for (auto& ch : snap.channels) {
            ch.online = false;
        }
        snap.updatedAt = std::chrono::system_clock::now();
    });
}

void BoardRuntime::setEventSink(BoardEventSink sink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_eventSink = std::move(sink);
}

void BoardRuntime::setSampleSink(BoardSampleSink sink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_sampleSink = std::move(sink);
}

void BoardRuntime::setScheduler(std::shared_ptr<BusScheduler> scheduler) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_scheduler = std::move(scheduler);
}

std::shared_ptr<BusScheduler> BoardRuntime::scheduler() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_scheduler.lock();
}

bool BoardRuntime::connect(int timeoutMs) {
    std::string schedError;
    const bool ok = runOnBus(
        BusTaskPriority::Command,
        [this, timeoutMs]() { return connectImpl(timeoutMs); },
        schedError);
    if (!ok && !schedError.empty()) {
        markOffline(schedError);
    }
    return ok;
}

bool BoardRuntime::connectImpl(int timeoutMs) {
    std::unique_lock<std::mutex> commandLock(m_commandMutex);
    markConnecting();

    BoardSnapshot next;
    TopologyBoardSnapshot topology;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        next = *m_snapshotPtr;
        topology = m_topology;
    }

    std::string error;
    if (!m_io->connect(topology, timeoutMs, next, error)) {
        markOffline(error.empty() ? "connect failed" : error);
        return false;
    }

    BoardSampleSink sampleSink;
    std::shared_ptr<const BoardSnapshot> published;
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
        published = std::make_shared<const BoardSnapshot>(std::move(next));
        m_snapshotPtr = published;
        m_consecutivePollFailures = 0;
        sampleSink = m_sampleSink;
    }

    commandLock.unlock();
    if (sampleSink) {
        sampleSink(*published);
    }
    return true;
}

bool BoardRuntime::attemptReconnect(int timeoutMs) {
    std::unique_lock<std::mutex> commandLock(m_commandMutex);

    BoardSnapshot next;
    TopologyBoardSnapshot topology;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshotPtr->state == BoardConnectionState::Online) {
            return true;
        }
        next = *m_snapshotPtr;
        topology = m_topology;
    }

    std::string error;
    if (!m_io->connect(topology, timeoutMs, next, error)) {
        const std::string errMsg = error.empty() ? "connect failed" : error;
        BoardEventSink eventSink;
        std::string id;
        bool emitOffline = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            emitOffline = (m_snapshotPtr->state != BoardConnectionState::Offline);
            id = m_snapshotPtr->boardId;
            eventSink = m_eventSink;
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                snap.state = BoardConnectionState::Offline;
                snap.lastError = errMsg;
                for (auto& ch : snap.channels) {
                    ch.online = false;
                }
                snap.updatedAt = std::chrono::system_clock::now();
            });
        }
        commandLock.unlock();
        if (emitOffline && eventSink) {
            eventSink(ServiceEventKind::BoardOffline, id, errMsg);
        }
        return false;
    }

    BoardEventSink eventSink;
    BoardSampleSink sampleSink;
    std::string id;
    std::shared_ptr<const BoardSnapshot> onlineSnap;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        next.boardId = m_topology.boardId;
        id = next.boardId;
        for (auto& ch : next.channels) {
            ch.boardId = m_topology.boardId;
            ch.name = m_topology.channelName(ch.channelIndex);
        }
        next.state = BoardConnectionState::Online;
        next.lastError.clear();
        next.updatedAt = std::chrono::system_clock::now();
        onlineSnap = std::make_shared<const BoardSnapshot>(std::move(next));
        m_snapshotPtr = onlineSnap;
        m_consecutivePollFailures = 0;
        eventSink = m_eventSink;
        sampleSink = m_sampleSink;
    }

    commandLock.unlock();
    if (eventSink) {
        eventSink(ServiceEventKind::BoardOnline, id, "online");
    }
    if (sampleSink) {
        sampleSink(*onlineSnap);
    }
    return true;
}

void BoardRuntime::startPolling(int pollIntervalMs) {
    if (pollIntervalMs < 100) {
        pollIntervalMs = 100;
    }
    std::lock_guard<std::mutex> threadLock(m_pollThreadMutex);
    if (m_polling.exchange(true)) {
        return;
    }
    if (m_pollThread.joinable()) {
        m_pollThread.join();
    }
    m_pollThread = std::thread([this, pollIntervalMs] {
        while (m_polling) {
            pollOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(pollIntervalMs));
        }
    });
}

void BoardRuntime::pollOnce() {
    std::unique_lock<std::mutex> commandLock(m_commandMutex);

    BoardSnapshot workingCopy;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshotPtr->state != BoardConnectionState::Online) {
            return;
        }
        workingCopy = *m_snapshotPtr;
    }

    std::string error;
    const bool ok = m_io->poll(workingCopy, error, kPollTransactionTimeoutMs);

    bool needDisconnect = false;
    bool wentOffline = false;
    bool updated = false;
    BoardEventSink eventSink;
    BoardSampleSink sampleSink;
    std::shared_ptr<const BoardSnapshot> published;
    std::string id;
    std::string eventError;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshotPtr->state != BoardConnectionState::Online) {
            return;
        }
        id = m_snapshotPtr->boardId;
        eventSink = m_eventSink;
        sampleSink = m_sampleSink;

        if (!ok) {
            ++m_consecutivePollFailures;
            const std::string errMsg = error.empty() ? "poll failed" : error;
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                snap.updatedAt = std::chrono::system_clock::now();
                if (m_consecutivePollFailures >= m_pollFailureOfflineThreshold) {
                    snap.lastError = errMsg;
                    snap.state = BoardConnectionState::Offline;
                    for (auto& channel : snap.channels) {
                        channel.online = false;
                    }
                    needDisconnect = true;
                    wentOffline = true;
                    eventError = errMsg;
                }
            });
        } else {
            m_consecutivePollFailures = 0;
            const auto now = std::chrono::system_clock::now();
            workingCopy.boardId = m_topology.boardId;
            for (auto& channel : workingCopy.channels) {
                channel.boardId = m_topology.boardId;
                channel.name = m_topology.channelName(channel.channelIndex);
                channel.updatedAt = now;
            }
            workingCopy.state = BoardConnectionState::Online;
            workingCopy.lastError.clear();
            workingCopy.updatedAt = now;
            published = std::make_shared<const BoardSnapshot>(std::move(workingCopy));
            m_snapshotPtr = published;
            updated = true;
        }
    }

    if (needDisconnect) {
        m_io->disconnect();
    }
    commandLock.unlock();

    if (wentOffline) {
        if (eventSink) {
            eventSink(ServiceEventKind::BoardOffline, id, eventError);
        }
    } else if (updated) {
        if (eventSink) {
            eventSink(ServiceEventKind::BoardSnapshotUpdated, id, "snapshot updated");
        }
        if (sampleSink && published) {
            sampleSink(*published);
        }
    }
}

bool BoardRuntime::setOperatingMode(psb::OpMode mode, std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                snap.systemConfig.operatingMode = mode;
                snap.updatedAt = std::chrono::system_clock::now();
            });
            return true;
        },
        error);
}

bool BoardRuntime::setExtEnvPollInterval(uint16_t seconds, std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (!m_snapshotPtr->systemInfo.hasExtEnvSensor()) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                snap.systemInfo.extEnvPollIntervalSec = seconds;
                snap.systemConfig.extEnvPollIntervalSec = seconds;
                if (seconds == 0) {
                    snap.systemInfo.extEnvStatus |= psb::ExtEnvStatus::PAUSED;
                } else {
                    snap.systemInfo.extEnvStatus &= static_cast<uint16_t>(~psb::ExtEnvStatus::PAUSED);
                }
                snap.updatedAt = std::chrono::system_clock::now();
            });
            return true;
        },
        error);
}

bool BoardRuntime::setConfiguredTargetVoltage(int channelIndex, int32_t raw, std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                const auto now = std::chrono::system_clock::now();
                snap.channels[static_cast<size_t>(channelIndex)].config.configuredTargetVRaw = raw;
                snap.channels[static_cast<size_t>(channelIndex)].updatedAt = now;
                snap.updatedAt = now;
            });
            return true;
        },
        error);
}

bool BoardRuntime::sendOutputAction(int channelIndex, psb::OutputAction action, std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                const auto now = std::chrono::system_clock::now();
                snap.channels[static_cast<size_t>(channelIndex)].updatedAt = now;
                snap.updatedAt = now;
            });
            return true;
        },
        error);
}

bool BoardRuntime::emergencyOutputOff(int channelIndex, bool immediate, std::string& error) {
    const psb::OutputAction action =
        immediate ? psb::OutputAction::DisableImmediate : psb::OutputAction::DisableGraceful;
    return runOnBus(
        BusTaskPriority::Emergency,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            bool needReconnect = false;
            BoardSnapshot reconnectCopy;
            TopologyBoardSnapshot topology;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    needReconnect = true;
                    reconnectCopy = *m_snapshotPtr;
                    topology = m_topology;
                } else if (channelIndex < 0 ||
                           channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
                    error = "channel not found";
                    return false;
                }
            }

            if (needReconnect) {
                std::string connectErr;
                if (!m_io->connect(topology, 500, reconnectCopy, connectErr)) {
                    error = "board offline — hardware shutoff unconfirmed";
                    return false;
                }
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    reconnectCopy.boardId = m_topology.boardId;
                    for (auto& ch : reconnectCopy.channels) {
                        ch.boardId = m_topology.boardId;
                        ch.name = m_topology.channelName(ch.channelIndex);
                    }
                    reconnectCopy.state = BoardConnectionState::Online;
                    reconnectCopy.lastError.clear();
                    reconnectCopy.updatedAt = std::chrono::system_clock::now();
                    m_snapshotPtr = std::make_shared<const BoardSnapshot>(std::move(reconnectCopy));
                    m_consecutivePollFailures = 0;
                    if (channelIndex < 0 ||
                        channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
                        error = "channel not found";
                        return false;
                    }
                }
            }

            if (!m_io->sendOutputAction(channelIndex, action, error)) {
                if (error.empty()) {
                    error = "emergency output off failed";
                }
                return false;
            }

            std::lock_guard<std::mutex> lock(m_mutex);
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                const auto now = std::chrono::system_clock::now();
                snap.channels[static_cast<size_t>(channelIndex)].updatedAt = now;
                snap.updatedAt = now;
            });
            return true;
        },
        error);
}

bool BoardRuntime::sendChannelFaultCommand(int channelIndex,
                                           psb::ChannelFaultCommand command,
                                           std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                const auto now = std::chrono::system_clock::now();
                snap.channels[static_cast<size_t>(channelIndex)].updatedAt = now;
                snap.updatedAt = now;
            });
            return true;
        },
        error);
}

bool BoardRuntime::sendParamAction(std::optional<int> channelIndex,
                                   psb::ParamAction action,
                                   std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            BoardSnapshot workingCopy;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (channelIndex.has_value() &&
                    (*channelIndex < 0 || *channelIndex >= static_cast<int>(m_snapshotPtr->channels.size()))) {
                    error = "channel not found";
                    return false;
                }
                workingCopy = *m_snapshotPtr;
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

            const bool shouldRefresh =
                (action == psb::ParamAction::Load || action == psb::ParamAction::FactoryReset);
            if (shouldRefresh) {
                std::string refreshError;
                if (!m_io->refreshConfig(workingCopy, refreshError)) {
                    error = refreshError.empty() ? "refresh config failed" : refreshError;
                    return false;
                }
            }

            std::lock_guard<std::mutex> lock(m_mutex);
            const auto now = std::chrono::system_clock::now();
            if (shouldRefresh) {
                mutateSnapshotLocked([&](BoardSnapshot& snap) {
                    snap.systemConfig = workingCopy.systemConfig;
                    if (snap.systemInfo.hasExtEnvSensor()) {
                        snap.systemInfo.extEnvPollIntervalSec = workingCopy.systemConfig.extEnvPollIntervalSec;
                    }
                    for (size_t i = 0; i < snap.channels.size() && i < workingCopy.channels.size(); ++i) {
                        snap.channels[i].config = workingCopy.channels[i].config;
                        snap.channels[i].calibration = workingCopy.channels[i].calibration;
                        snap.channels[i].updatedAt = now;
                    }
                    snap.updatedAt = now;
                });
            } else {
                mutateSnapshotLocked([&](BoardSnapshot& snap) {
                    if (channelIndex.has_value()) {
                        snap.channels[static_cast<size_t>(*channelIndex)].updatedAt = now;
                    }
                    snap.updatedAt = now;
                });
            }
            return true;
        },
        error);
}

bool BoardRuntime::setStartupChannelPolicy(uint16_t policy, std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                snap.systemConfig.startupChannelPolicy = policy;
                snap.updatedAt = std::chrono::system_clock::now();
            });
            return true;
        },
        error);
}

bool BoardRuntime::setChannelRampConfig(int channelIndex,
                                        uint32_t upStepRaw,
                                        uint16_t upInterval,
                                        uint32_t downStepRaw,
                                        uint16_t downInterval,
                                        std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                auto& cfg = snap.channels[static_cast<size_t>(channelIndex)].config;
                cfg.rampUpStepRaw = upStepRaw;
                cfg.rampUpInterval = upInterval;
                cfg.rampDownStepRaw = downStepRaw;
                cfg.rampDownInterval = downInterval;
                const auto now = std::chrono::system_clock::now();
                snap.channels[static_cast<size_t>(channelIndex)].updatedAt = now;
                snap.updatedAt = now;
            });
            return true;
        },
        error);
}

bool BoardRuntime::setChannelCurrentProtection(int channelIndex,
                                               psb::ProtectionMode mode,
                                               psb::OutputAction action,
                                               int32_t thresholdRaw,
                                               uint16_t safeBandPct,
                                               uint32_t derateStepRaw,
                                               std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                auto& cfg = snap.channels[static_cast<size_t>(channelIndex)].config;
                cfg.iProtMode = mode;
                cfg.iProtOutputAction = action;
                cfg.iLimitThresholdRaw = thresholdRaw;
                cfg.currentSafeBandPct = safeBandPct;
                cfg.derateStepRaw = derateStepRaw;
                const auto now = std::chrono::system_clock::now();
                snap.channels[static_cast<size_t>(channelIndex)].updatedAt = now;
                snap.updatedAt = now;
            });
            return true;
        },
        error);
}

bool BoardRuntime::setChannelRecovery(int channelIndex,
                                      psb::RecoveryPolicy policy,
                                      uint16_t delay,
                                      uint16_t maxCount,
                                      uint16_t window,
                                      std::string& error) {
    return runOnBus(
        BusTaskPriority::Command,
        [&]() {
            std::lock_guard<std::mutex> commandLock(m_commandMutex);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_snapshotPtr->state != BoardConnectionState::Online) {
                    error = "board offline";
                    return false;
                }
                if (channelIndex < 0 || channelIndex >= static_cast<int>(m_snapshotPtr->channels.size())) {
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
            mutateSnapshotLocked([&](BoardSnapshot& snap) {
                auto& cfg = snap.channels[static_cast<size_t>(channelIndex)].config;
                cfg.recoveryPolicyMode = policy;
                cfg.autoRetryDelay = delay;
                cfg.autoRetryMaxCount = maxCount;
                cfg.autoRetryWindow = window;
                const auto now = std::chrono::system_clock::now();
                snap.channels[static_cast<size_t>(channelIndex)].updatedAt = now;
                snap.updatedAt = now;
            });
            return true;
        },
        error);
}

void BoardRuntime::stop() {
    {
        std::lock_guard<std::mutex> threadLock(m_pollThreadMutex);
        m_polling = false;
        if (m_pollThread.joinable() && m_pollThread.get_id() != std::this_thread::get_id()) {
            m_pollThread.join();
        }
    }

    std::lock_guard<std::mutex> commandLock(m_commandMutex);
    m_io->disconnect();

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_snapshotPtr->state != BoardConnectionState::Offline) {
        mutateSnapshotLocked([](BoardSnapshot& snap) {
            snap.state = BoardConnectionState::Offline;
            for (auto& ch : snap.channels) {
                ch.online = false;
            }
            snap.updatedAt = std::chrono::system_clock::now();
        });
    }
    m_consecutivePollFailures = 0;
}

} // namespace psb::svc
