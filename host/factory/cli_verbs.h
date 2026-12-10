// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>

namespace psb {
class PsbModbusClient;
} // namespace psb

namespace psb::factory {

int runCliVerbs(int argc,
                char** argv,
                const std::string& toolLabel = "psb_demo_cli",
                psb::PsbModbusClient* testClientOverride = nullptr);

} // namespace psb::factory
