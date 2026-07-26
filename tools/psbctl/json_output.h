#pragma once

#include "psb_service.grpc.pb.h"

#include <string>

namespace psb::ctl {

std::string healthToJson(const psb::service::v1::HealthResponse& health);
std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology);
std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot);

} // namespace psb::ctl
