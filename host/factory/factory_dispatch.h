// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string>
#include <vector>

namespace psb::factory {

enum class FactoryBinaryRole {
    Unified,
    DemoCli,
    FactoryTui,
};

enum class FactoryEntryMode {
    Cli,
    Repl,
    TopLevelHelp,
    TopLevelVersion,
};

struct DispatchDecision {
    FactoryBinaryRole role = FactoryBinaryRole::Unified;
    FactoryEntryMode mode = FactoryEntryMode::Repl;
    std::string toolLabel = "psb-factory";
    std::vector<std::string> forwardedArgs;
};

std::string extractExecutableBasename(const std::string& argv0);

DispatchDecision decideFactoryDispatch(int argc, const char* const* argv);

} // namespace psb::factory
