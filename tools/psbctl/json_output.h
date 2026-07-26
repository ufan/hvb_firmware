#pragma once

#include "psb_service.grpc.pb.h"

#include <string>
#include <vector>

namespace psb::ctl {

std::string healthToJson(const psb::service::v1::HealthResponse& health);
std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology);
std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot);
std::string eventsToJson(const std::vector<psb::service::v1::ServiceEvent>& events);

} // namespace psb::ctl
