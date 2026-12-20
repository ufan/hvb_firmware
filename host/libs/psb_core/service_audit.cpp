#include "service_audit.h"

#include <algorithm>
#include <utility>

namespace psb::svc {

namespace {

using namespace std::chrono_literals;

constexpr auto kDefaultWriteLeaseTtl = 30s;

bool isGatewayWrite(const ServiceRequestContext& request) {
    return request.location == ServiceClientLocation::Remote &&
           request.operation == ServiceOperationKind::MutatingCommand &&
           request.clientKind == "gateway";
}

OperatorLeaseIdentity leaseIdentityFrom(const ServiceRequestContext& request) {
    OperatorLeaseIdentity identity;
    identity.operatorId = request.operatorId;
    identity.displayName = request.operatorDisplayName;
    identity.credentialType = request.credentialType;
    return identity;
}

bool hasRole(const ServiceRequestContext& request, const std::string& role) {
    return std::find(request.roles.begin(), request.roles.end(), role) != request.roles.end();
}

bool shouldCaptureLocalOverride(const ServiceRequestContext& request, const WriteLeaseState& lease) {
    return request.location == ServiceClientLocation::Local &&
           request.operation == ServiceOperationKind::MutatingCommand &&
           lease.held;
}

} // namespace

ServiceCommandResult withOverrideMetadata(ServiceCommandResult result,
                                          const ServiceCommandResult& acceptedResult) {
    result.overrideMetadata = acceptedResult.overrideMetadata;
    return result;
}

std::string formatLocalOverrideEventText(const ServiceCommandOverrideMetadata& metadata,
                                         const std::string& command) {
    return metadata.overrideKind + " lease=" + metadata.leaseId +
           " owner=" + metadata.previousLeaseOwnerId +
           " command=" + command;
}

std::string formatAdminOverrideEventText(const WriteLeaseState& previousLease,
                                         const ServiceRequestContext& request,
                                         const std::string& action) {
    return "admin_lease_override lease=" + previousLease.leaseId +
           " previous_owner=" + previousLease.ownerId +
           " admin=" + request.operatorId +
           " action=" + action;
}

ServiceCommandAuditRecord buildCommandAuditRecord(std::string command,
                                                  const std::string& target,
                                                  const ServiceCommandResult& result,
                                                  const ServiceRequestContext& request,
                                                  std::chrono::system_clock::time_point timestamp) {
    const bool isLocalOverride = result.accepted && !result.overrideMetadata.overrideKind.empty();

    ServiceCommandAuditRecord record;
    record.timestamp = timestamp;
    record.command = std::move(command);
    record.boardId = target;
    record.clientIdentity = request.clientIdentity;
    record.status = result.status;
    record.accepted = result.accepted;
    record.completed = result.completed;
    record.message = result.message;
    record.leaseId = request.expectedLeaseId;
    if (isLocalOverride) {
        record.leaseId = result.overrideMetadata.leaseId;
        record.overrideKind = result.overrideMetadata.overrideKind;
        record.previousLeaseOwnerId = result.overrideMetadata.previousLeaseOwnerId;
    }
    return record;
}

WriteLeaseDecision ServiceWriteGate::acquire(const ServiceRequestContext& request,
                                             const std::string& participantId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.acquire(leaseIdentityFrom(request),
                                participantId,
                                std::chrono::system_clock::now(),
                                kDefaultWriteLeaseTtl,
                                std::chrono::steady_clock::now());
}

WriteLeaseDecision ServiceWriteGate::renew(const ServiceRequestContext& request,
                                           const std::string& participantId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.renew(leaseIdentityFrom(request),
                              participantId,
                              request.expectedLeaseId,
                              std::chrono::system_clock::now(),
                              kDefaultWriteLeaseTtl,
                              std::chrono::steady_clock::now());
}

WriteLeaseDecision ServiceWriteGate::release(const ServiceRequestContext& request) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.release(leaseIdentityFrom(request),
                                std::chrono::system_clock::now(),
                                std::chrono::steady_clock::now());
}

WriteLeaseDecision ServiceWriteGate::closeParticipant(const ServiceRequestContext& request,
                                                      const std::string& participantId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.closeParticipant(leaseIdentityFrom(request),
                                         participantId,
                                         std::chrono::system_clock::now(),
                                         std::chrono::steady_clock::now());
}

WriteLeaseDecision ServiceWriteGate::forceRelease(const ServiceRequestContext& request,
                                                  const std::string& reason,
                                                  EventRing& events) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::system_clock::now();
    const auto steadyNow = std::chrono::steady_clock::now();
    if (!hasRole(request, "admin")) {
        return {false, "admin role required", m_writeLease.status(now, steadyNow)};
    }
    const auto previousLease = m_writeLease.status(now, steadyNow);
    auto decision = m_writeLease.forceRelease(leaseIdentityFrom(request), now, reason, steadyNow);
    if (decision.allowed && previousLease.held) {
        events.append(ServiceEventKind::MessageRecord,
                      "write-lease",
                      formatAdminOverrideEventText(previousLease, request, "force-release"));
    }
    return decision;
}

WriteLeaseDecision ServiceWriteGate::forceAcquire(const ServiceRequestContext& request,
                                                  const std::string& reason,
                                                  EventRing& events) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::system_clock::now();
    const auto steadyNow = std::chrono::steady_clock::now();
    if (!hasRole(request, "admin")) {
        return {false, "admin role required", m_writeLease.status(now, steadyNow)};
    }
    const auto previousLease = m_writeLease.status(now, steadyNow);
    auto decision = m_writeLease.forceAcquire(leaseIdentityFrom(request),
                                              now,
                                              kDefaultWriteLeaseTtl,
                                              reason,
                                              steadyNow);
    if (decision.allowed && previousLease.held) {
        events.append(ServiceEventKind::MessageRecord,
                      "write-lease",
                      formatAdminOverrideEventText(previousLease, request, "force-acquire"));
    }
    return decision;
}

WriteLeaseState ServiceWriteGate::status() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_writeLease.status(std::chrono::system_clock::now(),
                               std::chrono::steady_clock::now());
}

ServiceCommandResult ServiceWriteGate::authorizeMutatingCommand(const ServiceAccessPolicy& policy,
                                                                ServiceRequestContext request) {
    request.operation = ServiceOperationKind::MutatingCommand;
    const auto decision = authorizeServiceOperation(policy, request);
    if (!decision.allowed) {
        return {ServiceCommandStatus::Rejected, false, false, decision.reason};
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    const auto now = std::chrono::system_clock::now();
    const auto steadyNow = std::chrono::steady_clock::now();
    if (isGatewayWrite(request)) {
        const auto leaseDecision = m_writeLease.checkGatewayWrite(leaseIdentityFrom(request),
                                                                  request.expectedLeaseId,
                                                                  now,
                                                                  steadyNow);
        if (!leaseDecision.allowed) {
            return {ServiceCommandStatus::Rejected, false, false, leaseDecision.reason};
        }
    }

    ServiceCommandResult result{ServiceCommandStatus::Completed, true, false, ""};
    const auto lease = m_writeLease.status(now, steadyNow);
    if (shouldCaptureLocalOverride(request, lease)) {
        result.overrideMetadata.leaseId = lease.leaseId;
        result.overrideMetadata.previousLeaseOwnerId = lease.ownerId;
        result.overrideMetadata.overrideKind = "local_override";
    }
    return result;
}

void ServiceCommandAuditor::setSink(ServiceCommandAuditSink sink) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_sink = std::move(sink);
}

ServiceCommandResult ServiceCommandAuditor::record(std::string command,
                                                   const std::string& target,
                                                   ServiceCommandResult result,
                                                   const ServiceRequestContext& request,
                                                   EventRing& events) const {
    ServiceCommandAuditSink sink;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        sink = m_sink;
    }

    const bool isLocalOverride = result.accepted && !result.overrideMetadata.overrideKind.empty();
    if (isLocalOverride) {
        events.append(ServiceEventKind::MessageRecord,
                      target,
                      formatLocalOverrideEventText(result.overrideMetadata, command));
    }

    if (sink) {
        sink(buildCommandAuditRecord(std::move(command),
                                     target,
                                     result,
                                     request,
                                     std::chrono::system_clock::now()));
    }
    return result;
}

ServiceCommandResult ServiceCommandAuditor::record(std::string command,
                                                   const std::string& target,
                                                   ServiceCommandResult result,
                                                   EventRing& events) const {
    ServiceRequestContext request;
    return record(std::move(command), target, std::move(result), request, events);
}

} // namespace psb::svc
