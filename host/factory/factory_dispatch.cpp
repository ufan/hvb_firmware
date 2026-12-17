// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "factory_dispatch.h"

#include <string_view>

namespace psb::factory {

namespace {

bool isValueOption(std::string_view arg) {
    return arg == "-p" || arg == "--port" ||
           arg == "-b" || arg == "--baud" ||
           arg == "-i" || arg == "--id" || arg == "--slave" ||
           arg == "-t" || arg == "--timeout" ||
           arg == "-T" || arg == "--topology" ||
           arg == "--board";
}

} // namespace

std::string extractExecutableBasename(const std::string& argv0) {
    const size_t pos = argv0.find_last_of("/\\");
    return (pos == std::string::npos) ? argv0 : argv0.substr(pos + 1);
}

DispatchDecision decideFactoryDispatch(int argc, const char* const* argv) {
    DispatchDecision decision;
    if (argc <= 0 || !argv) {
        return decision;
    }

    decision.forwardedArgs.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        decision.forwardedArgs.emplace_back(argv[i] ? argv[i] : "");
    }

    decision.role = FactoryBinaryRole::Unified;
    decision.toolLabel = "psb-factory";

    bool sawHelp = false;
    bool sawVersion = false;
    int firstPosIdx = -1;

    for (int i = 1; i < argc; ++i) {
        const std::string& arg = decision.forwardedArgs[static_cast<size_t>(i)];
        if (arg == "--") {
            if (i + 1 < argc) {
                firstPosIdx = i + 1;
            }
            break;
        }
        if (isValueOption(arg)) {
            if (i + 1 < argc) {
                ++i;
            }
            continue;
        }
        if (arg == "-h" || arg == "--help") {
            sawHelp = true;
            continue;
        }
        if (arg == "--version") {
            sawVersion = true;
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            continue;
        }
        firstPosIdx = i;
        break;
    }

    if (firstPosIdx >= 0) {
        const std::string& pos = decision.forwardedArgs[static_cast<size_t>(firstPosIdx)];
        if (pos == "repl") {
            decision.mode = FactoryEntryMode::Repl;
            decision.forwardedArgs.erase(decision.forwardedArgs.begin() + firstPosIdx);
        } else if (pos == "cli") {
            decision.mode = FactoryEntryMode::Cli;
            decision.forwardedArgs.erase(decision.forwardedArgs.begin() + firstPosIdx);
        } else {
            decision.mode = FactoryEntryMode::Cli;
        }
        return decision;
    }

    if (sawVersion) {
        decision.mode = FactoryEntryMode::TopLevelVersion;
    } else if (sawHelp) {
        decision.mode = FactoryEntryMode::TopLevelHelp;
    } else {
        decision.mode = FactoryEntryMode::Repl;
    }
    return decision;
}

} // namespace psb::factory
