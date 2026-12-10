#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "psb_service.grpc.pb.h"

#include <string>
#include <vector>

namespace psb::ctl {

std::string healthToJson(const psb::service::v1::HealthResponse& health);
std::string topologyToJson(const psb::service::v1::TopologySnapshot& topology);
std::string snapshotToJson(const psb::service::v1::ServiceSnapshot& snapshot);
std::string eventsToJson(const std::vector<psb::service::v1::ServiceEvent>& events);
std::string commandToJson(const psb::service::v1::ServiceCommandResponse& resp);
std::string allOffToJson(const psb::service::v1::AllOutputsOffResponse& resp);
std::string serialPortsToJson(const psb::service::v1::ListSerialPortsResponse& resp);
std::string serialScanToJson(const psb::service::v1::ScanSerialPortResponse& resp);
std::string storageHealthToJson(const psb::service::v1::GetStorageHealthResponse& resp);
std::string retentionToJson(const psb::service::v1::RetentionPolicy& policy,
                            bool ok = true,
                            const std::string& error = {});
std::string pruneToJson(const psb::service::v1::PruneStorageResponse& prune);

} // namespace psb::ctl
