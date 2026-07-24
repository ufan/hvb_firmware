#include "service_runtime.h"

#include "topology_config.h"

#include <filesystem>
#include <utility>

namespace psb::svc {

ServiceRuntime::ServiceRuntime(ServiceConfig config)
    : m_config(std::move(config)),
      m_startedAt(std::chrono::system_clock::now()),
      m_events(m_config.eventRingCapacity) {}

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

    runtime->m_topology = makeTopologySnapshot(topology, runtime->m_topologyRevision);
    for (const auto& board : runtime->m_topology.boards) {
        runtime->m_boards.push_back(std::make_unique<BoardRuntime>(board));
    }

    runtime->m_events.append(ServiceEventKind::ServiceStarted, "psb-svc", "service started");
    runtime->m_events.append(ServiceEventKind::TopologyLoaded,
                             config.topologyPath,
                             std::to_string(runtime->m_topology.boards.size()) + " board(s)");
    return runtime;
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
