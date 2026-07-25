#include "service_api.h"

namespace psb::svc {

ServiceApiVersion serviceApiVersion() {
    return {0, 1, 0, ServiceApiStability::Experimental};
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
    return {};
}

} // namespace psb::svc
