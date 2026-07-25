#include "service_runtime.h"

#include "psb_serial_bus.h"
#include "topology_config.h"

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace psb::svc {

ServiceRuntime::ServiceRuntime(ServiceConfig config)
    : m_config(std::move(config)),
      m_startedAt(std::chrono::system_clock::now()),
      m_events(m_config.eventRingCapacity) {}

ServiceRuntime::~ServiceRuntime() {
    stop();
}

std::optional<std::unique_ptr<ServiceRuntime>> ServiceRuntime::create(const ServiceConfig& config) {
    auto runtime = std::unique_ptr<ServiceRuntime>(new ServiceRuntime(config));
    TopologyConfig topology;

    if (std::filesystem::exists(config.topologyPath)) {
        auto loaded = TopologyConfig::load(config.topologyPath);
        if (!loaded.has_value()) {
            return std::nullopt;
        }
        topology = *loaded;
    }

    struct SharedBus {
        std::shared_ptr<psb::PsbSerialBus> bus;
        std::shared_ptr<std::mutex> mutex;
    };
    std::map<std::string, SharedBus> buses;

    runtime->m_topology = makeTopologySnapshot(topology, runtime->m_topologyRevision);
    for (const auto& board : runtime->m_topology.boards) {
        const auto key = board.port + "@" + std::to_string(board.baudRate);
        auto& shared = buses[key];
        if (!shared.bus) {
            shared.bus = std::make_shared<psb::PsbSerialBus>();
            shared.mutex = std::make_shared<std::mutex>();
        }
        runtime->m_boards.push_back(std::make_unique<BoardRuntime>(board, shared.bus, shared.mutex));
    }

    runtime->m_events.append(ServiceEventKind::ServiceStarted, "psb-svc", "service started");
    runtime->m_events.append(ServiceEventKind::TopologyLoaded,
                             config.topologyPath,
                             std::to_string(runtime->m_topology.boards.size()) + " board(s)");
    return runtime;
}

void ServiceRuntime::start() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_started) {
            return;
        }
        m_started = true;
    }

    std::vector<BoardRuntime*> onlineBoards;

    for (auto& board : m_boards) {
        board->setEventSink([this](ServiceEventKind kind, const std::string& source, const std::string& text) {
            m_events.append(kind, source, text);
        });

        const auto id = board->boardId();
        m_events.append(ServiceEventKind::BoardConnecting, id, "connecting");
        if (board->connect(m_config.connectTimeoutMs)) {
            m_events.append(ServiceEventKind::BoardOnline, id, "online");
            onlineBoards.push_back(board.get());
        } else {
            auto snap = board->snapshot();
            m_events.append(ServiceEventKind::BoardOffline, id, snap.lastError);
        }
    }

    for (auto* board : onlineBoards) {
        board->startPolling(m_config.pollIntervalMs);
    }
}

void ServiceRuntime::stop() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_started) {
        return;
    }
    for (auto& board : m_boards) {
        board->stop();
    }
    m_events.append(ServiceEventKind::ServiceStopping, "psb-svc", "service stopping");
    m_started = false;
}

ServiceCommandResult ServiceRuntime::disconnectBoard(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& boardId) {
    request.operation = ServiceOperationKind::MutatingCommand;
    const auto decision = authorizeServiceOperation(policy, request);
    if (!decision.allowed) {
        return {ServiceCommandStatus::Rejected, false, false, decision.reason};
    }

    BoardRuntime* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& board : m_boards) {
            if (board->boardId() == boardId) {
                target = board.get();
                break;
            }
        }
    }

    if (!target) {
        return {ServiceCommandStatus::NotFound, false, false, "board not found"};
    }

    m_events.append(ServiceEventKind::CommandAccepted, boardId, "disconnect accepted");
    target->stop();
    m_events.append(ServiceEventKind::CommandFinished, boardId, "board disconnected");
    return {ServiceCommandStatus::Completed, true, true, "board disconnected"};
}

ServiceSnapshot ServiceRuntime::snapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);

    ServiceSnapshot out;
    out.startedAt = m_startedAt;
    out.configPath = m_config.configPath;
    out.topologyPath = m_config.topologyPath;
    out.topologyRevision = m_topologyRevision;
    out.eventSequence = m_events.latestSequence();
    out.oldestEventSequence = m_events.oldestSequence();
    out.eventRingCapacity = m_events.capacity();
    out.topology = m_topology;
    for (const auto& board : m_boards) {
        out.boards.push_back(board->snapshot());
    }
    return out;
}

EventRing& ServiceRuntime::events() {
    return m_events;
}

const EventRing& ServiceRuntime::events() const {
    return m_events;
}

} // namespace psb::svc
