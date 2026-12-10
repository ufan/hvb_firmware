// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>

namespace psb::desktop {

struct ShellConfig {
    std::string title = "Jianwei PSB Desktop";
    int width = 1280;
    int height = 840;
    std::string userDataDir;
    bool ephemeralData = false;
    bool devtools = false;
    bool headlessHint = false;
    std::string staticDir;
    std::string initialUrl;
};

struct InvokeRequest {
    std::string method;
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
};

struct InvokeResponse {
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body;
    bool isBase64 = false;
};

struct CloseGuardDecision {
    bool allowClose = true;
    std::string blockedJson;
};

using InvokeCallback = std::function<InvokeResponse(const InvokeRequest&)>;
using CloseGuardCallback = std::function<CloseGuardDecision()>;
using ForceAllOffCallback = std::function<bool()>;
using ReadyCallback = std::function<void(bool ok, const std::string& error)>;

class IPsbWebViewShell {
public:
    virtual ~IPsbWebViewShell() = default;

    virtual void setInvokeHandler(InvokeCallback cb) = 0;
    virtual void setCloseGuard(CloseGuardCallback cb) = 0;
    virtual void setForceAllOffHandler(ForceAllOffCallback cb) = 0;
    virtual void setReadyHandler(ReadyCallback cb) = 0;

    virtual void pushEvent(const std::string& eventName, const std::string& jsonPayload) = 0;
    virtual void evalJs(const std::string& script) = 0;
    virtual int run() = 0;
    virtual void requestClose(bool bypassGuard = false) = 0;
};

std::unique_ptr<IPsbWebViewShell> createWebViewShell(const ShellConfig& config,
                                                     std::string& errorOut);

}  // namespace psb::desktop
