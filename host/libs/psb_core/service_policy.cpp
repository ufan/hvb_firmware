#include "service_policy.h"

namespace psb::svc {

ServiceAuthorizationDecision authorizeServiceOperation(const ServiceAccessPolicy& policy,
                                                       const ServiceRequestContext& request) {
    if (request.operation == ServiceOperationKind::ReadSnapshot) {
        return {true, ""};
    }

    if (request.operation == ServiceOperationKind::Calibration) {
        return {false, "calibration is outside psb-svc"};
    }

    if (request.location == ServiceClientLocation::Local) {
        if (policy.allowLocalMutatingOperations) {
            return {true, ""};
        }
        return {false, "mutating operations are disabled"};
    }

    if (policy.allowRemoteMutatingOperations) {
        return {true, ""};
    }
    return {false, "remote mutating operations are disabled"};
}

} // namespace psb::svc
