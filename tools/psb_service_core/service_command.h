#pragma once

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

} // namespace psb::svc
