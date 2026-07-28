#pragma once

#include <chrono>
#include <string>

namespace psb::svc {

enum class ServiceCommandStatus {
    Completed,
    Rejected,
    NotFound,
    Failed,
};

struct ServiceCommandResult {
    ServiceCommandStatus status = ServiceCommandStatus::Failed;
    bool accepted = false;
    bool completed = false;
    std::string message;
};

struct ServiceCommandAuditRecord {
    std::chrono::system_clock::time_point timestamp{};
    std::string command;
    std::string boardId;
    std::string clientIdentity;
    ServiceCommandStatus status = ServiceCommandStatus::Failed;
    bool accepted = false;
    bool completed = false;
    std::string message;
    std::string leaseId;
    std::string overrideKind;
    std::string previousLeaseOwnerId;
    std::string overrideReason;
};

} // namespace psb::svc
