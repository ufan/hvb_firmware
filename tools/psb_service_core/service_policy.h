#pragma once

#include <string>

namespace psb::svc {

enum class ServiceClientLocation {
    Local,
    Remote,
};

enum class ServiceOperationKind {
    ReadSnapshot,
    MutatingCommand,
    Calibration,
};

struct ServiceAccessPolicy {
    bool allowLocalMutatingOperations = false;
    bool allowRemoteMutatingOperations = false;
};

struct ServiceRequestContext {
    ServiceClientLocation location = ServiceClientLocation::Local;
    ServiceOperationKind operation = ServiceOperationKind::ReadSnapshot;
};

struct ServiceAuthorizationDecision {
    bool allowed = false;
    std::string reason;
};

ServiceAuthorizationDecision authorizeServiceOperation(const ServiceAccessPolicy& policy,
                                                       const ServiceRequestContext& request);

} // namespace psb::svc
