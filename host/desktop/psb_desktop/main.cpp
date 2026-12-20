// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "desktop_bridge.h"
#include "psb_webview_shell.h"

#include "channel_policy.h"
#include "in_process_ui_backend.h"
#include "platform_paths.h"
#include "register_map.h"
#include "service_config.h"
#include "service_runtime.h"
#include "tool_version.h"
#include "types.h"
#include "ui_dispatcher.h"
#include "ui_json.h"

#include <CLI/CLI.hpp>
#include <json/value.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#if defined(__linux__)
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

struct DesktopCliOptions {
    std::string configPath;
    std::string dbPath;
    std::string port;
    int baudRate = 115200;
    int slaveId = 1;
    std::string boardName = "jw_hvb";
    int pollMs = 1000;
    bool portable = false;
    bool ephemeral = false;
    bool devtools = false;
    std::string staticDir;
    bool selfTest = false;
    std::string influxConfigPath;
    std::string influxUrl;
    std::string influxOrg;
    std::string influxBucket;
    std::string influxToken;
    int influxIntervalMs = 0;
    int influxBatchSize = 0;
};

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string stripUrlQuery(const std::string& url) {
    const size_t q = url.find('?');
    return q == std::string::npos ? url : url.substr(0, q);
}

psb::desktop::CloseGuardDecision evaluateHvCloseGuard(psb::ui::InProcessUiBackend& backend) {
    psb::desktop::CloseGuardDecision decision;
    const auto snap = backend.snapshot();

    Json::Value channelsJson(Json::arrayValue);
    int activeCount = 0;
    for (const auto& board : snap.boards) {
        const bool isOnline = (board.state == psb::svc::BoardConnectionState::Online);
        const double iScale = std::pow(10.0, static_cast<double>(board.systemInfo.currentUnitExp));
        for (const auto& ch : board.channels) {
            if (isOnline && !ch.online) {
                continue;
            }
            const uint16_t caps =
                ch.capabilityFlags != 0 ? ch.capabilityFlags : ch.live.chCapFlags;
            const bool oeActive =
                (ch.live.status & psb::ChStatus::OUTPUT_ENABLE_ACTIVE) != 0;
            const bool driveActive =
                (ch.live.status & psb::ChStatus::OUTPUT_DRIVE_NONZERO) != 0;
            const bool logicalOn = psb::channelIsOn(
                (caps & CH_CAP_OUTPUT_ENABLE) != 0,
                (caps & CH_CAP_RAW_OUTPUT_DRIVE) != 0,
                oeActive,
                driveActive);
            if (!logicalOn && !oeActive && !driveActive) {
                continue;
            }

            ++activeCount;
            Json::Value item(Json::objectValue);
            item["boardId"] = board.boardId;
            item["ch"] = ch.channelIndex;
            if (!isOnline) {
                item["offline"] = true;
            }
            if (!ch.name.empty()) {
                item["alias"] = ch.name;
            }
            item["voltageV"] = psb::reg::voltageToV(ch.live.voltageRaw, board.systemInfo.voltageUnitExp);
            item["currentA"] = static_cast<double>(ch.live.currentRaw) * iScale;
            channelsJson.append(std::move(item));
        }
    }

    if (activeCount == 0) {
        decision.allowClose = true;
        return decision;
    }

    decision.allowClose = false;
    Json::Value blocked(Json::objectValue);
    blocked["activeCount"] = activeCount;
    blocked["message"] = "Outputs remain energized on " + std::to_string(activeCount) +
                         " active channel(s). Turn all outputs off before exiting.";
    blocked["channels"] = std::move(channelsJson);
    decision.blockedJson = psb::ui::serializeJson(blocked);
    return decision;
}

bool forceAllOutputsOff(psb::ui::InProcessUiBackend& backend) {
    const auto guard = evaluateHvCloseGuard(backend);
    if (guard.allowClose) {
        return true;
    }
    psb::svc::ServiceRequestContext ctx;
    ctx.location = psb::svc::ServiceClientLocation::Local;
    ctx.operation = psb::svc::ServiceOperationKind::MutatingCommand;
    ctx.clientIdentity = "psb-desktop-close-guard";
    ctx.clientKind = "psb-desktop";
    const auto results = backend.allOutputsOff(true, {}, {}, ctx);
    if (results.empty()) {
        return false;
    }
    for (const auto& item : results) {
        if (!item.result.completed ||
            item.result.status != psb::svc::ServiceCommandStatus::Completed) {
            return false;
        }
    }
    return true;
}

struct SocketAuditResult {
    bool ok = true;
    size_t pidSocketCount = 0;
    size_t inetSocketCount = 0;
    std::string detail;
};

SocketAuditResult auditProcessNetworkSockets() {
    SocketAuditResult res;
#if defined(__linux__)
    std::unordered_set<uint64_t> pidSocketInodes;
    DIR* dir = opendir("/proc/self/fd");
    if (!dir) {
        res.ok = false;
        res.detail = "unable to open /proc/self/fd";
        return res;
    }

    const int dirFd = dirfd(dir);
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        char* endPtr = nullptr;
        const long fdNum = std::strtol(ent->d_name, &endPtr, 10);
        if (!endPtr || *endPtr != '\0' || fdNum < 0 || fdNum == dirFd) {
            continue;
        }

        const std::string fdPath = std::string("/proc/self/fd/") + ent->d_name;
        char target[256]{};
        const ssize_t n = readlink(fdPath.c_str(), target, sizeof(target) - 1);
        if (n <= 0) {
            continue;
        }
        target[n] = '\0';
        const std::string linkStr(target, static_cast<size_t>(n));
        if (linkStr.rfind("socket:[", 0) != 0) {
            continue;
        }
        ++res.pidSocketCount;

        const size_t closeBracket = linkStr.find(']', 8);
        if (closeBracket != std::string::npos) {
            const std::string inodeStr = linkStr.substr(8, closeBracket - 8);
            const uint64_t inode = std::strtoull(inodeStr.c_str(), nullptr, 10);
            if (inode > 0) {
                pidSocketInodes.insert(inode);
            }
        }

        struct sockaddr_storage ss{};
        socklen_t sl = sizeof(ss);
        if (getsockname(static_cast<int>(fdNum),
                        reinterpret_cast<struct sockaddr*>(&ss),
                        &sl) == 0) {
            if (ss.ss_family == AF_INET || ss.ss_family == AF_INET6) {
                ++res.inetSocketCount;
                res.ok = false;
            }
        }
    }
    closedir(dir);

    for (const char* procNetFile : {"/proc/self/net/tcp",
                                    "/proc/self/net/tcp6",
                                    "/proc/self/net/udp",
                                    "/proc/self/net/udp6"}) {
        std::ifstream ifs(procNetFile);
        if (!ifs.is_open()) {
            continue;
        }
        std::string line;
        bool firstLine = true;
        while (std::getline(ifs, line)) {
            if (firstLine) {
                firstLine = false;
                continue;
            }
            // /proc/self/net/* columns: sl local_address rem_address st tx:rx tr:tm retrnsmt uid timeout inode ...
            std::istringstream iss(line);
            std::string col;
            uint64_t inode = 0;
            int idx = 0;
            while (iss >> col) {
                if (idx == 9) {
                    inode = std::strtoull(col.c_str(), nullptr, 10);
                    break;
                }
                ++idx;
            }
            if (inode > 0 && pidSocketInodes.count(inode) > 0) {
                res.ok = false;
                ++res.inetSocketCount;
            }
        }
    }

    std::ostringstream detail;
    detail << "pid_sockets=" << res.pidSocketCount
           << ", pid_inet_sockets=" << res.inetSocketCount;
    res.detail = detail.str();
#else
    res.detail = "socket audit skipped (non-Linux)";
#endif
    return res;
}

const char* selfTestEvalJs() {
    return R"JS((async () => {
  const res = {
    origin: String((window.location && window.location.origin) || ''),
    hasPsbInvoke: typeof window.psbInvoke === 'function',
    styleSheetCount: document.styleSheets ? document.styleSheets.length : 0,
    cssRuleCount: 0,
    bodyBg: '',
    bootstrapOk: false,
    bootstrapStatus: -1,
    healthOk: false,
    healthStatus: -1,
    error: ''
  };
  try {
    if (document.styleSheets) {
      for (let i = 0; i < document.styleSheets.length; ++i) {
        try {
          const rules = document.styleSheets[i].cssRules;
          if (rules) res.cssRuleCount += rules.length;
        } catch (_e) {}
      }
    }
    if (document.body && typeof window.getComputedStyle === 'function') {
      res.bodyBg = String(window.getComputedStyle(document.body).backgroundColor || '');
    }
    const b = await window.psbInvoke({ method: 'GET', url: '/api/bootstrap' });
    res.bootstrapStatus = b ? Number(b.status) : -1;
    const bj = b && b.body ? JSON.parse(b.body) : null;
    res.bootstrapOk = !!(b && b.status === 200 && bj && bj.ok !== false && Array.isArray(bj.boards));

    const h = await window.psbInvoke({ method: 'GET', url: '/api/health' });
    res.healthStatus = h ? Number(h.status) : -1;
    const hj = h && h.body ? JSON.parse(h.body) : null;
    res.healthOk = !!(h && h.status === 200 && hj && hj.ok === true);
  } catch (e) {
    res.error = String(e && e.message ? e.message : e);
  }
  if (typeof window.psbInvoke === 'function') {
    await window.psbInvoke({
      method: 'POST',
      url: '/__desktop/self-test-result',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(res)
    });
  }
})();)JS";
}

bool shouldImmediateSnapshotEvent(psb::svc::ServiceEventKind kind) {
    switch (kind) {
        case psb::svc::ServiceEventKind::TopologyLoaded:
        case psb::svc::ServiceEventKind::BoardOnline:
        case psb::svc::ServiceEventKind::BoardOffline:
        case psb::svc::ServiceEventKind::BoardRenamed:
        case psb::svc::ServiceEventKind::GroupRenamed:
        case psb::svc::ServiceEventKind::GroupChannelRenamed:
        case psb::svc::ServiceEventKind::CommandFinished:
            return true;
        default:
            return false;
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    DesktopCliOptions opts;
    CLI::App app{"Jianwei PSB Desktop (in-process WebView UI)"};
    app.set_version_flag("--version", std::string("psb-desktop ") + TOOL_VERSION_STRING);
    app.add_option("--config", opts.configPath, "Path to topology.toml");
    app.add_option("--db", opts.dbPath, "Path to SQLite telemetry database (or :memory:)");
    app.add_option("--port", opts.port, "Quick-start single-board serial port");
    app.add_option("--baud", opts.baudRate, "Quick-start serial baud rate");
    app.add_option("--slave", opts.slaveId, "Quick-start Modbus slave address");
    app.add_option("--board", opts.boardName, "Quick-start board type (jw_hvb or jw_lvb)");
    app.add_option("--poll-ms", opts.pollMs, "Polling interval in milliseconds");
    app.add_flag("--portable", opts.portable, "Store config, telemetry DB, and WebView data under <exeDir>/data");
    app.add_flag("--ephemeral", opts.ephemeral, "Run with in-memory SQLite (:memory:) and temporary topology/WebView state");
    app.add_flag("--devtools", opts.devtools, "Enable WebView developer tools inspector");
    app.add_option("--static-dir", opts.staticDir, "Optional frontend dist directory override");
    app.add_flag("--self-test", opts.selfTest, "Run headless/Xvfb bridge & zero-socket self-test then exit");
    app.add_option("--influx-config", opts.influxConfigPath, "Path to telemetry_push.toml (or TOML with [influx] section)");
    app.add_option("--influx-url", opts.influxUrl, "Override InfluxDB v2 base URL (enables push)");
    app.add_option("--influx-org", opts.influxOrg, "Override InfluxDB v2 organization");
    app.add_option("--influx-bucket", opts.influxBucket, "Override InfluxDB v2 bucket");
    app.add_option("--influx-token", opts.influxToken, "Override InfluxDB v2 API token");
    app.add_option("--influx-interval-ms", opts.influxIntervalMs, "Override InfluxDB push interval (ms)");
    app.add_option("--influx-batch-size", opts.influxBatchSize, "Override InfluxDB push batch size");
    CLI11_PARSE(app, argc, argv);

    psb::ui::InProcessUiConfig uiCfg = psb::ui::InProcessUiConfig::defaults();
    uiCfg.instanceId = "psb-desktop";
    uiCfg.port = opts.port;
    uiCfg.baudRate = opts.baudRate;
    uiCfg.slaveId = opts.slaveId;
    uiCfg.boardName = opts.boardName;
    uiCfg.pollIntervalMs = opts.pollMs > 0 ? opts.pollMs : 1000;
    uiCfg.authRequired = false;
    uiCfg.allowRemoteWrites = true;
    uiCfg.allowSharedWriteLease = true;

    psb::desktop::ShellConfig shellCfg;
    shellCfg.title = "Jianwei PSB Desktop";
    shellCfg.devtools = opts.devtools;
    shellCfg.headlessHint = opts.selfTest;
    shellCfg.staticDir = opts.staticDir;

    if (opts.ephemeral) {
        uiCfg.ephemeral = true;
        uiCfg.dbPath = ":memory:";
        uiCfg.topologyPath = opts.configPath;
        uiCfg.influxConfigPath = opts.influxConfigPath;
        shellCfg.ephemeralData = true;
    } else if (opts.portable) {
        const auto dataDir = std::filesystem::path(psb::executableDir()) / "data";
        std::error_code ec;
        std::filesystem::create_directories(dataDir, ec);
        uiCfg.topologyPath =
            opts.configPath.empty() ? (dataDir / "topology.toml").string() : opts.configPath;
        uiCfg.influxConfigPath = opts.influxConfigPath.empty()
                                     ? (dataDir / "telemetry_push.toml").string()
                                     : opts.influxConfigPath;
        uiCfg.dbPath =
            opts.dbPath.empty() ? (dataDir / "telemetry.sqlite").string() : opts.dbPath;
        shellCfg.userDataDir = (dataDir / "WebView2").string();
    } else {
        uiCfg.topologyPath =
            opts.configPath.empty() ? psb::defaultTopologyPath() : opts.configPath;
        uiCfg.influxConfigPath = opts.influxConfigPath.empty()
                                     ? psb::defaultTelemetryPushPath()
                                     : opts.influxConfigPath;
        uiCfg.dbPath = opts.dbPath.empty() ? psb::defaultTelemetryDbPath() : opts.dbPath;
        shellCfg.userDataDir =
            (std::filesystem::path(psb::defaultPsbDataDir()) / "WebView2").string();
    }

    if (!uiCfg.influxConfigPath.empty() && std::filesystem::exists(uiCfg.influxConfigPath)) {
        std::string loadErr;
        if (const auto loaded = psb::svc::ServiceInfluxConfig::load(uiCfg.influxConfigPath, &loadErr)) {
            uiCfg.influxEnabled = loaded->enabled;
            uiCfg.influx.url = loaded->url;
            uiCfg.influx.org = loaded->org;
            uiCfg.influx.bucket = loaded->bucket;
            uiCfg.influx.token = loaded->token;
            uiCfg.influx.batchSize = loaded->batchSize;
            uiCfg.influx.intervalMs = loaded->intervalMs;
            uiCfg.influx.requestTimeoutSec = static_cast<double>(loaded->requestTimeoutSec);
        } else if (!loadErr.empty()) {
            std::cerr << "[psb-desktop] warning: failed to load telemetry push config '"
                      << uiCfg.influxConfigPath << "': " << loadErr << "\n";
        }
    }
    if (!opts.influxUrl.empty()) {
        uiCfg.influx.url = opts.influxUrl;
        uiCfg.influxEnabled = true;
    }
    if (!opts.influxOrg.empty()) {
        uiCfg.influx.org = opts.influxOrg;
    }
    if (!opts.influxBucket.empty()) {
        uiCfg.influx.bucket = opts.influxBucket;
    }
    if (!opts.influxToken.empty()) {
        uiCfg.influx.token = opts.influxToken;
    }
    if (opts.influxIntervalMs > 0) {
        uiCfg.influx.intervalMs = opts.influxIntervalMs;
    }
    if (opts.influxBatchSize > 0) {
        uiCfg.influx.batchSize = opts.influxBatchSize;
    }

    psb::ui::InProcessUiBackend backend;
    std::string err;
    if (!backend.init(uiCfg, err)) {
        std::cerr << "[psb-desktop] backend init failed: " << err << "\n";
        return 1;
    }

    psb::ui::UiDispatcherConfig dispCfg;
    dispCfg.staticDir = opts.staticDir;
    dispCfg.isDesktopWebView = true;
    psb::ui::PsbUiDispatcher dispatcher(backend, dispCfg);

    auto shell = psb::desktop::createWebViewShell(shellCfg, err);
    if (!shell) {
        std::cerr << "[psb-desktop] WebView initialization failed: " << err << "\n";
        return 1;
    }

    if (!backend.start()) {
        std::cerr << "[psb-desktop] failed to start backend runtime\n";
        return 1;
    }

    std::atomic<bool> webReady{false};
    std::atomic<bool> stopPusher{false};
    std::mutex snapMutex;
    std::condition_variable snapCv;
    bool immediateSnapRequested = false;

    std::mutex selfTestMutex;
    std::condition_variable selfTestCv;
    bool selfTestDone = false;
    bool selfTestPassed = false;
    std::string selfTestSummary;

    shell->setCloseGuard([&backend]() { return evaluateHvCloseGuard(backend); });
    shell->setForceAllOffHandler([&backend]() { return forceAllOutputsOff(backend); });

    shell->setInvokeHandler([&](const psb::desktop::InvokeRequest& req)
                                -> psb::desktop::InvokeResponse {
        const std::string cleanPath = stripUrlQuery(req.url);
        if (cleanPath == "/__desktop/close-confirmed" ||
            cleanPath == "/__desktop/force-close") {
            shell->requestClose(true);
            psb::desktop::InvokeResponse okResp;
            okResp.status = 200;
            okResp.contentType = "application/json; charset=utf-8";
            okResp.body = R"({"ok":true})";
            return okResp;
        }

        if (opts.selfTest && cleanPath == "/__desktop/self-test-result") {
            Json::Value bodyJson;
            std::string parseErr;
            bool ok = psb::ui::parseJsonObject(req.body, bodyJson, &parseErr);
            const std::string origin = ok ? bodyJson.get("origin", "").asString() : "";
            const bool originOk = (origin == "psb://app" || origin == "https://psb.local");
            const bool hasPsbInvoke = ok && bodyJson.get("hasPsbInvoke", false).asBool();
            const int styleSheetCount = ok ? bodyJson.get("styleSheetCount", 0).asInt() : 0;
            const int cssRuleCount = ok ? bodyJson.get("cssRuleCount", 0).asInt() : 0;
            const std::string bodyBg = ok ? bodyJson.get("bodyBg", "").asString() : "";
            const bool stylesOk = styleSheetCount > 0 && cssRuleCount > 0;
            const bool bootstrapOk = ok && bodyJson.get("bootstrapOk", false).asBool();
            const bool healthOk = ok && bodyJson.get("healthOk", false).asBool();
            const std::string jsErr = ok ? bodyJson.get("error", "").asString() : parseErr;

            const SocketAuditResult socketAudit = auditProcessNetworkSockets();
            const bool allPass =
                ok && originOk && hasPsbInvoke && stylesOk && bootstrapOk && healthOk &&
                socketAudit.ok;

            std::ostringstream summary;
            summary << "origin=" << origin << " hasPsbInvoke=" << (hasPsbInvoke ? 1 : 0)
                    << " stylesheets=" << styleSheetCount << " cssRules=" << cssRuleCount
                    << " bodyBg=" << (bodyBg.empty() ? "none" : bodyBg)
                    << " bootstrap=" << (bootstrapOk ? "ok" : "FAIL")
                    << " health=" << (healthOk ? "ok" : "FAIL")
                    << " " << socketAudit.detail;
            if (!jsErr.empty()) {
                summary << " jsError=" << jsErr;
            }

            {
                std::lock_guard<std::mutex> lock(selfTestMutex);
                selfTestDone = true;
                selfTestPassed = allPass;
                selfTestSummary = summary.str();
            }
            selfTestCv.notify_all();
            shell->requestClose(true);

            psb::desktop::InvokeResponse resp;
            resp.status = 200;
            resp.contentType = "application/json; charset=utf-8";
            resp.body = allPass ? R"({"ok":true})" : R"({"ok":false})";
            return resp;
        }

        psb::ui::UiRequest uiReq;
        uiReq.method = req.method;
        uiReq.path = req.url;
        uiReq.headers = req.headers;
        uiReq.body = req.body;
        uiReq.peerIsLocal = true;

        psb::ui::UiResponse uiResp = dispatcher.dispatch(uiReq);
        psb::desktop::InvokeResponse out;
        out.status = uiResp.status;
        out.contentType = uiResp.contentType.empty()
                               ? "application/json; charset=utf-8"
                               : uiResp.contentType;
        out.isBase64 = uiResp.isBinary;
        out.body = uiResp.isBinary ? psb::desktop::base64Encode(uiResp.body)
                                   : std::move(uiResp.body);
        return out;
    });

    shell->setReadyHandler([&](bool ok, const std::string& readyErr) {
        if (!ok) {
            if (opts.selfTest) {
                {
                    std::lock_guard<std::mutex> lock(selfTestMutex);
                    selfTestDone = true;
                    selfTestPassed = false;
                    selfTestSummary = "WebView ready failed: " + readyErr;
                }
                selfTestCv.notify_all();
                shell->requestClose(true);
            } else {
                std::cerr << "[psb-desktop] WebView ready failed: " << readyErr << "\n";
            }
            return;
        }

        webReady.store(true);
        {
            std::lock_guard<std::mutex> lock(snapMutex);
            immediateSnapRequested = true;
        }
        snapCv.notify_all();

        if (opts.selfTest) {
            shell->evalJs(selfTestEvalJs());
        }
    });

    uint64_t eventSubId = 0;
    if (auto* rt = backend.runtime()) {
        eventSubId = rt->events().subscribe([&](const psb::svc::ServiceEvent& ev) {
            if (stopPusher.load()) {
                return;
            }
            if (webReady.load()) {
                shell->pushEvent("service_event", psb::ui::serviceEventToJson(ev));
            }
            if (shouldImmediateSnapshotEvent(ev.kind)) {
                {
                    std::lock_guard<std::mutex> lock(snapMutex);
                    immediateSnapRequested = true;
                }
                snapCv.notify_all();
            }
        });
    }

    std::thread snapshotThread([&]() {
        std::unique_lock<std::mutex> lock(snapMutex);
        while (!stopPusher.load()) {
            snapCv.wait_for(lock, std::chrono::milliseconds(1000), [&]() {
                return stopPusher.load() || immediateSnapRequested;
            });
            if (stopPusher.load()) {
                break;
            }
            immediateSnapRequested = false;
            if (!webReady.load()) {
                continue;
            }
            lock.unlock();
            const auto snap = backend.snapshot();
            const auto influx = backend.influxStatus();
            const auto topo = backend.topologyConfig();
            const std::string json = psb::ui::snapshotToJson(snap, nowMs(), influx, &topo);
            shell->pushEvent("snapshot", json);
            lock.lock();
        }
    });

    std::thread watchdogThread;
    if (opts.selfTest) {
        watchdogThread = std::thread([&]() {
            std::unique_lock<std::mutex> lock(selfTestMutex);
            const bool gotResult = selfTestCv.wait_for(
                lock, std::chrono::seconds(15), [&]() { return selfTestDone; });
            if (!gotResult) {
                selfTestDone = true;
                selfTestPassed = false;
                selfTestSummary = "timed out waiting 15s for WebView --self-test completion";
                shell->requestClose(true);
            }
        });
    }

    const int shellRc = shell->run();

    webReady.store(false);
    {
        std::lock_guard<std::mutex> lock(snapMutex);
        stopPusher.store(true);
    }
    snapCv.notify_all();
    if (snapshotThread.joinable()) {
        snapshotThread.join();
    }

    if (eventSubId != 0) {
        if (auto* rt = backend.runtime()) {
            rt->events().unsubscribe(eventSubId);
        }
    }

    if (opts.selfTest) {
        {
            std::lock_guard<std::mutex> lock(selfTestMutex);
            if (!selfTestDone) {
                selfTestDone = true;
                selfTestPassed = false;
                selfTestSummary = "window exited before self-test completed";
            }
        }
        selfTestCv.notify_all();
        if (watchdogThread.joinable()) {
            watchdogThread.join();
        }
    }

    shell.reset();
    backend.stop();

    if (opts.selfTest) {
        if (selfTestPassed) {
            std::cout << "[psb-desktop self-test] PASS (" << selfTestSummary << ")\n";
            return 0;
        }
        std::cerr << "[psb-desktop self-test] FAIL (" << selfTestSummary << ")\n";
        return 1;
    }

    return shellRc;
}
