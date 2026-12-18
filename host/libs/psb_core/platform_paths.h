#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include <string>

namespace psb {

std::string homeDir();
std::string defaultPsbConfigDir();
std::string defaultPsbDataDir();
std::string legacyTopologyPath();
std::string defaultTopologyPath();
std::string defaultTelemetryPushPath();
std::string defaultTelemetryDbPath();
std::string executableDir();

} // namespace psb
