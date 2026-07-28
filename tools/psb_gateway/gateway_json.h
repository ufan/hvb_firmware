#pragma once

#include "operator_auth.h"
#include "psb_service.pb.h"

#include <string>

namespace psb::gateway {

std::string healthToJson(const psb::service::v1::HealthResponse& health);
std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology);
std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot);
std::string eventToJson(const psb::service::v1::ServiceEvent& event);
std::string commandToJson(const psb::service::v1::ServiceCommandResponse& command);
std::string errorToJson(bool ok, const std::string& error);
std::string operatorToJson(const OperatorIdentity& identity);
std::string meToJson(const OperatorIdentity& identity);
std::string writeLeaseToJson(const psb::service::v1::WriteLeaseResponse& lease);

} // namespace psb::gateway
