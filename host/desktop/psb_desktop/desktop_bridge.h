// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "psb_webview_shell.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace psb::desktop {

struct WireInvokeEnvelope {
    int64_t id = 0;
    bool valid = false;
    InvokeRequest request;
};

/// JavaScript bootstrap injected at document start to expose window.psbInvoke
/// and window.__psbResolve across both GTK WebKit2GTK and Win32 WebView2.
const char* desktopBridgeInitJs();

/// Parses an inbound JSON invocation payload `{id, method, url, headers, body}`.
WireInvokeEnvelope parseWireInvokeJson(const std::string& rawJson);

/// Builds a JS snippet invoking `window.__psbResolve(id, ok, payload)` safely.
std::string buildResolveScript(int64_t id,
                               bool ok,
                               const InvokeResponse& resp,
                               const std::string& errorMsg = {});

/// Builds a JS snippet invoking `window.__psbOnPush({event, data})` safely.
std::string buildPushEventScript(const std::string& eventName,
                                 const std::string& rawJsonPayload);

/// Builds WebView2 `PostWebMessageAsJson` envelopes for Win32 resolve/push routing.
std::string buildWin32PostResolveJson(int64_t id,
                                      bool ok,
                                      const InvokeResponse& resp,
                                      const std::string& errorMsg = {});
std::string buildWin32PostPushJson(const std::string& eventName,
                                   const std::string& rawJsonPayload);

/// Standard RFC 4648 base64 encoder for binary asset/export responses.
std::string base64Encode(std::string_view bytes);

/// Builds a restrictive Content-Security-Policy header for the local app origin.
std::string buildDesktopCspHeader(const std::string& origin);

/// Reads an uncompressed override file from `--static-dir` safely (with `/` -> `/index.html`
/// mapping and canonical path traversal containment).
bool loadStaticOverrideFile(const std::string& staticDir,
                            const std::string& requestPath,
                            std::string& contentTypeOut,
                            std::string& bytesOut);

/// Background worker pool so WebView invoke calls never block the native UI thread.
class DesktopInvokeWorker {
public:
    explicit DesktopInvokeWorker(size_t threadCount = 2);
    ~DesktopInvokeWorker();

    DesktopInvokeWorker(const DesktopInvokeWorker&) = delete;
    DesktopInvokeWorker& operator=(const DesktopInvokeWorker&) = delete;

    void enqueue(std::function<void()> task);
    void stop();

private:
    void workerLoop();

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};

}  // namespace psb::desktop
