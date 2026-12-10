#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "ui_backend.h"
#include "ui_types.h"

#include <string>

namespace psb::ui {

struct UiDispatcherConfig {
    std::string staticDir;
};

class PsbUiDispatcher {
public:
    explicit PsbUiDispatcher(IPsbUiBackend& backend, UiDispatcherConfig config = {});

    UiResponse dispatch(const UiRequest& req) const;

private:
    IPsbUiBackend& m_backend;
    UiDispatcherConfig m_config;
};

} // namespace psb::ui
