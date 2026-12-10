#pragma once

#include "board_runtime.h"
#include "bus_scanner.h"
#include "service_audit.h"
#include "service_command.h"
#include "service_config.h"
#include "service_event.h"
#include "service_policy.h"
#include "service_snapshot.h"
#include "write_lease.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace psb::svc {

class BusScheduler;
struct TopologyMutationOutcome;

struct SerialPortEntry {
    std::string port;
    bool inUse = false;
    std::string busName;
    int baudRate = 0;
};

struct SerialScanResult {
    bool ok = false;
    std::string error;
    std::vector<psb::DiscoveredBoard> discovered;
};

struct AllOffItemResult {
    std::string boardId;
    int channelIndex = 0;
    ServiceCommandResult result;
};

class IRuntimeObserver {
public:
    virtual ~IRuntimeObserver() = default;

    virtual void onBoardSampled(const TopologyBoardSnapshot& topo, const BoardSnapshot& board) {
        (void)topo;
        (void)board;
    }
    virtual void onServiceEvent(const ServiceEvent& event) { (void)event; }
    virtual void onBoardRenamed(const std::string& oldBoardId, const std::string& newBoardId) {
        (void)oldBoardId;
        (void)newBoardId;
    }
};

class ServiceRuntime {
public:
    using SerialPortEntry = psb::svc::SerialPortEntry;
    using SerialScanResult = psb::svc::SerialScanResult;

    static std::optional<std::unique_ptr<ServiceRuntime>> create(const ServiceConfig& config);
    ~ServiceRuntime();

    void setCommandAuditSink(ServiceCommandAuditSink sink);
    void addObserver(std::shared_ptr<IRuntimeObserver> observer);
    void removeObserver(const std::shared_ptr<IRuntimeObserver>& observer);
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
    std::vector<AllOffItemResult> allOutputsOff(const ServiceAccessPolicy& policy,
                                                ServiceRequestContext request,
                                                bool immediate = true,
                                                const std::string& boardIdFilter = {},
                                                const std::string& groupIdFilter = {});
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
    ServiceCommandResult setStartupChannelPolicy(const ServiceAccessPolicy& policy,
                                                 ServiceRequestContext request,
                                                 const std::string& boardId,
                                                 uint16_t startupPolicy);
    ServiceCommandResult setChannelRampConfig(const ServiceAccessPolicy& policy,
                                              ServiceRequestContext request,
                                              const std::string& boardId,
                                              int channelIndex,
                                              uint16_t upStepRaw,
                                              uint16_t upInterval,
                                              uint16_t downStepRaw,
                                              uint16_t downInterval);
    ServiceCommandResult setChannelCurrentProtection(const ServiceAccessPolicy& policy,
                                                     ServiceRequestContext request,
                                                     const std::string& boardId,
                                                     int channelIndex,
                                                     psb::ProtectionMode mode,
                                                     psb::OutputAction action,
                                                     int16_t thresholdRaw,
                                                     uint16_t safeBandPct,
                                                     uint16_t derateStepRaw);
    ServiceCommandResult setChannelRecovery(const ServiceAccessPolicy& policy,
                                            ServiceRequestContext request,
                                            const std::string& boardId,
                                            int channelIndex,
                                            psb::RecoveryPolicy recPolicy,
                                            uint16_t delay,
                                            uint16_t maxCount,
                                            uint16_t window);
    ServiceCommandResult replaceTopology(const ServiceAccessPolicy& policy,
                                         ServiceRequestContext request,
                                         TopologyConfig topology,
                                         bool persist);
    ServiceCommandResult renameBoard(const ServiceAccessPolicy& policy,
                                     ServiceRequestContext request,
                                     const std::string& previousBoardId,
                                     const std::string& nextBoardId,
                                     bool persist);
    ServiceCommandResult setBoardChannelAliases(const ServiceAccessPolicy& policy,
                                                ServiceRequestContext request,
                                                const std::string& boardId,
                                                const std::vector<std::string>& channelAliases,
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
    TopologyConfig topologyConfig() const;
    std::vector<SerialPortEntry> listSerialPorts() const;
    static std::vector<int> availableBaudRates();
    SerialScanResult scanSerialPort(const ServiceAccessPolicy& policy,
                                    ServiceRequestContext request,
                                    const std::string& port,
                                    int baudRate,
                                    int startSlaveId,
                                    int endSlaveId);
    std::shared_ptr<SharedSerialBus> sharedBusForEndpoint(const std::string& port,
                                                          int baudRate) const;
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
    std::map<std::string, std::shared_ptr<SharedSerialBus>> m_buses; /* guarded by m_mutex */
    std::vector<std::shared_ptr<BoardRuntime>> m_boards; /* guarded by m_mutex */
    EventRing m_events;                                  /* internally thread-safe */
    uint64_t m_eventListenerId = 0;                      /* guarded by m_mutex */
    ServiceWriteGate m_writeGate;                        /* lock after m_mutex */
    ServiceCommandAuditor m_auditor;                     /* lock outside m_mutex */
    std::vector<std::shared_ptr<IRuntimeObserver>> m_observers; /* guarded by m_observerMutex */
    mutable std::mutex m_observerMutex;
    mutable std::mutex m_mutex;
    bool m_started = false;                              /* guarded by m_mutex */

    /* requires m_mutex */
    std::shared_ptr<BoardRuntime> findBoardLocked(const std::string& boardId) const;
    /* requires m_mutex */
    std::shared_ptr<SharedSerialBus> ensureSharedBusLocked(const std::string& port, int baudRate);
    /* requires m_mutex */
    void pruneUnusedBusesLocked();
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

    void attachBoardSinks(BoardRuntime& board);
    void registerBoardWithScheduler(BoardRuntime& board, const std::shared_ptr<BusScheduler>& sched);
    bool connectBoardForOrchestration(BoardRuntime& board);
    std::vector<std::shared_ptr<IRuntimeObserver>> snapshotObservers() const;
    void notifyObserversEvent(const ServiceEvent& event) const;
    void notifyObserversBoardRenamed(const std::string& oldBoardId, const std::string& newBoardId) const;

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
