#pragma once

#include "service_command.h"
#include "service_event.h"
#include "service_policy.h"
#include "write_lease.h"

#include <chrono>
#include <functional>
#include <mutex>
#include <string>

namespace psb::svc {

using ServiceCommandAuditSink = std::function<void(const ServiceCommandAuditRecord&)>;

ServiceCommandResult withOverrideMetadata(ServiceCommandResult result,
                                          const ServiceCommandResult& acceptedResult);

std::string formatLocalOverrideEventText(const ServiceCommandOverrideMetadata& metadata,
                                         const std::string& command);

std::string formatAdminOverrideEventText(const WriteLeaseState& previousLease,
                                         const ServiceRequestContext& request,
                                         const std::string& action);

ServiceCommandAuditRecord buildCommandAuditRecord(std::string command,
                                                  const std::string& target,
                                                  const ServiceCommandResult& result,
                                                  const ServiceRequestContext& request,
                                                  std::chrono::system_clock::time_point timestamp);

// Thread-safe coordinator for write-lease lifecycle and mutating-command authorization.
// Lock ordering: may be acquired standalone or while holding ServiceRuntime::m_mutex;
// never calls back into ServiceRuntime. May invoke EventRing::append (leaf lock).
class ServiceWriteGate {
public:
    WriteLeaseDecision acquire(const ServiceRequestContext& request,
                               const std::string& participantId);
    WriteLeaseDecision renew(const ServiceRequestContext& request,
                             const std::string& participantId);
    WriteLeaseDecision release(const ServiceRequestContext& request);
    WriteLeaseDecision closeParticipant(const ServiceRequestContext& request,
                                        const std::string& participantId);
    WriteLeaseDecision forceRelease(const ServiceRequestContext& request,
                                    const std::string& reason,
                                    EventRing& events);
    WriteLeaseDecision forceAcquire(const ServiceRequestContext& request,
                                    const std::string& reason,
                                    EventRing& events);
    WriteLeaseState status();

    ServiceCommandResult authorizeMutatingCommand(const ServiceAccessPolicy& policy,
                                                  ServiceRequestContext request);

private:
    WriteLeaseManager m_writeLease;
    mutable std::mutex m_mutex;
};

// Thread-safe command audit recorder.
// Lock ordering: m_mutex is a leaf lock held only to copy/swap m_sink; record() must be
// called without holding ServiceRuntime::m_mutex so audit sinks cannot deadlock runtime calls.
class ServiceCommandAuditor {
public:
    void setSink(ServiceCommandAuditSink sink);

    ServiceCommandResult record(std::string command,
                                const std::string& target,
                                ServiceCommandResult result,
                                const ServiceRequestContext& request,
                                EventRing& events) const;

    ServiceCommandResult record(std::string command,
                                const std::string& target,
                                ServiceCommandResult result,
                                EventRing& events) const;

private:
    ServiceCommandAuditSink m_sink;
    mutable std::mutex m_mutex;
};

} // namespace psb::svc
