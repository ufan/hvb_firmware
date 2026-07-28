#pragma once

#include <chrono>
#include <string>
#include <utility>

namespace psb::svc {

enum class ServiceCommandStatus {
    Completed,
    Rejected,
    NotFound,
    Failed,
};

struct ServiceCommandOverrideMetadata {
    std::string leaseId;
    std::string previousLeaseOwnerId;
    std::string overrideKind;
};

struct ServiceCommandResult {
    ServiceCommandStatus status = ServiceCommandStatus::Failed;
    bool accepted = false;
    bool completed = false;
    std::string message;
    ServiceCommandOverrideMetadata overrideMetadata;

    ServiceCommandResult() = default;
    ServiceCommandResult(ServiceCommandStatus status_,
                         bool accepted_,
                         bool completed_,
                         std::string message_,
                         ServiceCommandOverrideMetadata overrideMetadata_ = {})
        : status(status_),
          accepted(accepted_),
          completed(completed_),
          message(std::move(message_)),
          overrideMetadata(std::move(overrideMetadata_)) {}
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
