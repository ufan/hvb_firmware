#pragma once

#include <string>
#include <utility>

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
    std::string clientIdentity;

    ServiceRequestContext() = default;
    ServiceRequestContext(ServiceClientLocation location_,
                          ServiceOperationKind operation_,
                          std::string clientIdentity_ = {})
        : location(location_),
          operation(operation_),
          clientIdentity(std::move(clientIdentity_)) {}
};

struct ServiceAuthorizationDecision {
    bool allowed = false;
    std::string reason;
};

ServiceAuthorizationDecision authorizeServiceOperation(const ServiceAccessPolicy& policy,
                                                       const ServiceRequestContext& request);

} // namespace psb::svc
