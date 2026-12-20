#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "ui_backend.h"
#include "ui_types.h"

#include <string>
#include <vector>

namespace psb::ui {

struct UiDispatcherConfig {
    std::string staticDir;
    bool isDesktopWebView = false;
    std::vector<std::string> allowedCorsOrigins;
};

class PsbUiDispatcher {
public:
    explicit PsbUiDispatcher(IPsbUiBackend& backend, UiDispatcherConfig config = {});

    UiResponse dispatch(const UiRequest& req) const;

private:
    UiResponse dispatchInner(const UiRequest& req) const;

    IPsbUiBackend& m_backend;
    UiDispatcherConfig m_config;
};

} // namespace psb::ui
