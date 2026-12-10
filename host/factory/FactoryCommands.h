// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "FactorySession.h"
#include <cli/cli.h>
#include <memory>
#include <string>

namespace psb::factory {

std::unique_ptr<cli::Menu> buildRootMenu(FactorySession& session,
                                         const std::string& toolLabel = "psb_factory_tui");

} // namespace psb::factory
