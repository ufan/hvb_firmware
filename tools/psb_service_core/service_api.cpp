#include "service_api.h"

namespace psb::svc {

ServiceApiVersion serviceApiVersion() {
    return {0, 12, 0, ServiceApiStability::Experimental};
}

std::string formatServiceApiVersion() {
    const auto version = serviceApiVersion();
    std::string out = std::to_string(version.major) + "." +
                      std::to_string(version.minor) + "." +
                      std::to_string(version.patch);
    if (version.stability == ServiceApiStability::Experimental) {
        out += "-experimental";
    }
    return out;
}

ServiceApiCapabilities serviceApiCapabilities() {
    ServiceApiCapabilities capabilities;
    capabilities.mutatingOperations = true;
    return capabilities;
}

} // namespace psb::svc
