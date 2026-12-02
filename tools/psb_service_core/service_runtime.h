#pragma once

#include "board_runtime.h"
#include "service_audit.h"
#include "service_command.h"
#include "service_config.h"
#include "service_event.h"
#include "service_policy.h"
#include "service_snapshot.h"
#include "write_lease.h"

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace psb::svc {

struct TopologyMutationOutcome;

class ServiceRuntime {
public:
    static std::optional<std::unique_ptr<ServiceRuntime>> create(const ServiceConfig& config);
    ~ServiceRuntime();

    void setCommandAuditSink(ServiceCommandAuditSink sink);
    void start();
    void stop();
    WriteLeaseDecision acquireWriteLease(const ServiceRequestContext& request,
                                         const std::string& participantId);
    WriteLeaseDecision renewWriteLease(const ServiceRequestContext& request,
                                       const std::string& participantId);
    WriteLeaseDecision releaseWriteLease(const ServiceRequestContext& request);
    WriteLeaseDecision closeWriteLeaseParticipant(const ServiceRequestContext& request,
                                                  const std::string& participantId);
    WriteLeaseDecision forceReleaseWriteLease(const ServiceRequestContext& request,
                                              const std::string& reason);
    WriteLeaseDecision forceAcquireWriteLease(const ServiceRequestContext& request,
                                             const std::string& reason);
    WriteLeaseState writeLeaseStatus();
    ServiceCommandResult connectBoard(const ServiceAccessPolicy& policy,
                                      ServiceRequestContext request,
                                      const std::string& boardId);
    ServiceCommandResult reconnectBoard(const ServiceAccessPolicy& policy,
                                        ServiceRequestContext request,
                                        const std::string& boardId);
    ServiceCommandResult disconnectBoard(const ServiceAccessPolicy& policy,
                                         ServiceRequestContext request,
                                         const std::string& boardId);
    ServiceCommandResult setOperatingMode(const ServiceAccessPolicy& policy,
                                          ServiceRequestContext request,
                                          const std::string& boardId,
                                          psb::OpMode mode);
    ServiceCommandResult setExtEnvPollInterval(const ServiceAccessPolicy& policy,
                                               ServiceRequestContext request,
                                               const std::string& boardId,
                                               uint16_t seconds);
    ServiceCommandResult setConfiguredTargetVoltage(const ServiceAccessPolicy& policy,
                                                    ServiceRequestContext request,
                                                    const std::string& boardId,
                                                    int channelIndex,
                                                    int16_t raw);
    ServiceCommandResult sendOutputAction(const ServiceAccessPolicy& policy,
                                          ServiceRequestContext request,
                                          const std::string& boardId,
                                          int channelIndex,
                                          psb::OutputAction action);
    ServiceCommandResult sendChannelFaultCommand(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& boardId,
                                                 int channelIndex,
                                                 psb::ChannelFaultCommand command);
    ServiceCommandResult sendParamAction(const ServiceAccessPolicy& policy,
                                         ServiceRequestContext request,
                                         const std::string& boardId,
                                         std::optional<int> channelIndex,
                                         psb::ParamAction action);
    ServiceCommandResult replaceTopology(const ServiceAccessPolicy& policy,
                                         ServiceRequestContext request,
                                         TopologyConfig topology,
                                         bool persist);
    ServiceCommandResult renameBoard(const ServiceAccessPolicy& policy,
                                     ServiceRequestContext request,
                                     const std::string& previousBoardId,
                                     const std::string& nextBoardId,
                                     bool persist);
    ServiceCommandResult renameGroup(const ServiceAccessPolicy& policy,
                                     ServiceRequestContext request,
                                     const std::string& previousGroupId,
                                     const std::string& nextGroupId,
                                     bool persist);
    ServiceCommandResult renameGroupChannel(const ServiceAccessPolicy& policy,
                                            ServiceRequestContext request,
                                            const std::string& groupId,
                                            const std::string& previousAlias,
                                            const std::string& nextAlias,
                                            bool persist);
    ServiceCommandResult addGroup(const ServiceAccessPolicy& policy,
                                  ServiceRequestContext request,
                                  const std::string& groupId,
                                  bool persist);
    ServiceCommandResult addGroupChannel(const ServiceAccessPolicy& policy,
                                         ServiceRequestContext request,
                                         const std::string& groupId,
                                         const std::string& boardId,
                                         int channelIndex,
                                         const std::string& alias,
                                         bool persist);
    ServiceCommandResult removeBoard(const ServiceAccessPolicy& policy,
                                     ServiceRequestContext request,
                                     const std::string& boardId,
                                     bool persist);
    ServiceCommandResult addBoard(const ServiceAccessPolicy& policy,
                                  ServiceRequestContext request,
                                  const std::string& busName,
                                  const std::string& port,
                                  int baudRate,
                                  int slaveId,
                                  const std::string& boardId,
                                  bool persist);
    ServiceCommandResult removeGroup(const ServiceAccessPolicy& policy,
                                     ServiceRequestContext request,
                                     const std::string& groupId,
                                     bool persist);
    ServiceCommandResult removeGroupChannel(const ServiceAccessPolicy& policy,
                                            ServiceRequestContext request,
                                            const std::string& groupId,
                                            const std::string& alias,
                                            bool persist);
    ServiceCommandResult saveTopology(const ServiceAccessPolicy& policy,
                                      ServiceRequestContext request);
    ServiceSnapshot snapshot() const;
    EventRing& events();
    const EventRing& events() const;

private:
    explicit ServiceRuntime(ServiceConfig config);

    ServiceConfig m_config;
    std::chrono::system_clock::time_point m_startedAt;
    uint64_t m_topologyRevision = 1;                     /* guarded by m_mutex */
    TopologyConfig m_topologyConfig;                     /* guarded by m_mutex */
    TopologySnapshot m_topology;                         /* guarded by m_mutex */
    std::vector<std::shared_ptr<BoardRuntime>> m_boards; /* guarded by m_mutex */
    EventRing m_events;                                  /* internally thread-safe */
    ServiceWriteGate m_writeGate;                        /* lock after m_mutex */
    ServiceCommandAuditor m_auditor;                     /* lock outside m_mutex */
    mutable std::mutex m_mutex;
    bool m_started = false;                              /* guarded by m_mutex */

    /* requires m_mutex */
    std::shared_ptr<BoardRuntime> findBoardLocked(const std::string& boardId) const;
    /* requires m_mutex */
    ServiceCommandResult acceptCommandLocked(const ServiceAccessPolicy& policy,
                                             ServiceRequestContext request,
                                             const std::string& target,
                                             std::string acceptedMessage);
    /* requires m_mutex */
    ServiceCommandResult acceptBoardCommandLocked(const ServiceAccessPolicy& policy,
                                                  ServiceRequestContext request,
                                                  const std::string& boardId,
                                                  std::string acceptedMessage,
                                                  std::shared_ptr<BoardRuntime>& target);

    ServiceCommandResult runBoardCommand(
        std::string command,
        const ServiceAccessPolicy& policy,
        const ServiceRequestContext& request,
        const std::string& boardId,
        std::string acceptedMessage,
        const std::function<ServiceCommandResult(BoardRuntime&, const ServiceCommandResult&, bool)>& executor);

    void attachBoardEventSink(BoardRuntime& board);
    bool connectBoardForOrchestration(BoardRuntime& board);

    ServiceCommandResult mutateTopology(
        std::string command,
        const std::string& initialTarget,
        const ServiceAccessPolicy& policy,
        const ServiceRequestContext& request,
        bool persist,
        const std::function<TopologyMutationOutcome(TopologyConfig&)>& mutator);

    ServiceCommandResult applyTopologyChange(std::string command,
                                             const std::string& target,
                                             const ServiceAccessPolicy& policy,
                                             TopologyConfig topology,
                                             bool persist,
                                             const ServiceRequestContext& request,
                                             std::optional<uint64_t> baseRevision,
                                             std::optional<ServiceEventKind> eventKind,
                                             std::string eventText);
};

} // namespace psb::svc
