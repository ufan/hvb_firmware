#pragma once

#include <string>

namespace psb::svc {

enum class ServiceApiStability {
    Experimental,
    Stable,
};

struct ServiceApiVersion {
    int major = 0;
    int minor = 0;
    int patch = 0;
    ServiceApiStability stability = ServiceApiStability::Experimental;
};

struct ServiceApiCapabilities {
    bool readOnlySnapshotApi = true;
    bool unixDomainGrpcBaseline = true;
    bool transportIndependentCore = true;
    bool mutatingOperations = false;
    bool calibrationOperations = false;
};

ServiceApiVersion serviceApiVersion();
std::string formatServiceApiVersion();
ServiceApiCapabilities serviceApiCapabilities();

} // namespace psb::svc
