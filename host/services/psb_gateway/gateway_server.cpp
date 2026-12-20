// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "gateway_server.h"

#include "gateway_event_relay.h"
#include "grpc_client.h"
#include "grpc_ui_backend.h"
#include "ui_json.h"

#include <drogon/drogon.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace psb::gateway {

namespace {

using ResponseCallback = std::function<void(const drogon::HttpResponsePtr&)>;

constexpr const char* kSseContentType = "text/event-stream; charset=utf-8";

bool peerAddressIsLocal(const drogon::HttpRequestPtr& req) {
    if (!req) {
        return true;
    }
    const std::string ip = req->peerAddr().toIp();
    return ip == "127.0.0.1" || ip == "::1" || ip.empty();
}

std::string extractApiKey(const drogon::HttpRequestPtr& req) {
    if (!req) {
        return {};
    }
    const auto hdr = req->getHeader("x-psb-api-key");
    if (!hdr.empty()) {
        return hdr;
    }
    return req->getParameter("api_key");
}

uint64_t uintParam(const drogon::HttpRequestPtr& req, const char* name, uint64_t fallback) {
    const auto value = req->getParameter(name);
    if (value.empty()) {
        return fallback;
    }
    try {
        return static_cast<uint64_t>(std::stoull(value));
    } catch (const std::exception&) {
        return fallback;
    }
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::optional<std::string> extractHttpOriginAuthority(std::string_view origin) {
    const std::string lower = toLowerAscii(origin);
    std::string_view rest;
    if (lower.rfind("http://", 0) == 0) {
        rest = std::string_view(lower).substr(7);
    } else if (lower.rfind("https://", 0) == 0) {
        rest = std::string_view(lower).substr(8);
    } else {
        return std::nullopt;
    }
    if (!rest.empty() && rest.back() == '/') {
        rest.remove_suffix(1);
    }
    if (rest.empty() || rest.find_first_of("/?#@ \t\r\n") != std::string_view::npos) {
        return std::nullopt;
    }
    return std::string(rest);
}

bool isTrustedGatewayOrigin(const drogon::HttpRequestPtr& req,
                            const std::vector<std::string>& allowedOrigins,
                            std::string* trustedOriginOut = nullptr) {
    if (!req) {
        return true;
    }
    const std::string origin = req->getHeader("origin");
    if (origin.empty()) {
        return true;
    }
    const std::string lowerOrigin = toLowerAscii(origin);
    for (const auto& allowed : allowedOrigins) {
        if (!allowed.empty() && toLowerAscii(allowed) == lowerOrigin) {
            if (trustedOriginOut) *trustedOriginOut = origin;
            return true;
        }
    }
    const auto authority = extractHttpOriginAuthority(origin);
    const std::string host = toLowerAscii(req->getHeader("host"));
    if (authority.has_value() && !host.empty() && *authority == host) {
        if (trustedOriginOut) *trustedOriginOut = origin;
        return true;
    }
    return false;
}

drogon::HttpResponsePtr makeErrorJson(int status,
                                      const std::string& message,
                                      const std::string& trustedOrigin = {}) {
    auto res = drogon::HttpResponse::newHttpResponse();
    res->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
    res->setContentTypeString("application/json; charset=utf-8");
    res->setBody(psb::ui::errorToJson(message));
    res->addHeader("Cache-Control", "no-store");
    if (!trustedOrigin.empty()) {
        res->addHeader("Access-Control-Allow-Origin", trustedOrigin);
        res->addHeader("Vary", "Origin");
    }
    return res;
}

drogon::HttpResponsePtr convertUiResponse(psb::ui::UiResponse&& uiRes) {
    auto res = drogon::HttpResponse::newHttpResponse();
    res->setStatusCode(static_cast<drogon::HttpStatusCode>(uiRes.status));
    res->setContentTypeString(uiRes.contentType);
    for (const auto& [k, v] : uiRes.headers) {
        res->addHeader(k, v);
    }
    res->setBody(std::move(uiRes.body));
    return res;
}

psb::ui::UiRequest convertDrogonRequest(const drogon::HttpRequestPtr& req) {
    psb::ui::UiRequest out;
    out.method = std::string(req->methodString());
    out.path = req->path();
    for (const auto& [k, v] : req->parameters()) {
        out.query[k] = v;
    }
    for (const auto& [k, v] : req->headers()) {
        out.headers[k] = v;
    }
    const auto body = req->body();
    out.body.assign(body.data(), body.size());
    out.peerIsLocal = peerAddressIsLocal(req);
    return out;
}

} // namespace

GatewayServer::GatewayServer(GatewayConfig config)
    : m_config(std::move(config)),
      m_grpcClient(std::make_shared<psb::svc::GrpcClient>(m_config.upstreamClientOptions())),
      m_backend(std::make_unique<GrpcUiBackend>(m_config, m_grpcClient)),
      m_dispatcher(std::make_unique<psb::ui::PsbUiDispatcher>(
          *m_backend,
          psb::ui::UiDispatcherConfig{m_config.staticRoot, false, m_config.corsAllowOrigins})),
      m_eventRelay(std::make_unique<GatewayEventRelay>(m_grpcClient)) {
    installRoutes();
}

GatewayServer::~GatewayServer() { stop(); }

GrpcUiBackend& GatewayServer::backend() { return *m_backend; }

psb::ui::PsbUiDispatcher& GatewayServer::dispatcher() { return *m_dispatcher; }

bool GatewayServer::start() {
    if (m_running) {
        return true;
    }
    m_eventRelay->start();
    auto& app = drogon::app();
    app.disableSigtermHandling();
    app.addListener(m_config.listenHost, static_cast<uint16_t>(m_config.listenPort));
    app.setThreadNum(4);
    m_running = true;
    m_thread = std::thread([]() { drogon::app().run(); });
    return true;
}

void GatewayServer::stop() {
    if (m_eventRelay) {
        m_eventRelay->stop();
    }
    if (m_running) {
        drogon::app().quit();
        m_running = false;
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void GatewayServer::installRoutes() {
    auto& app = drogon::app();

    // Intercept OPTIONS before Drogon's built-in permissive CORS preflight handler.
    app.registerSyncAdvice([this](const drogon::HttpRequestPtr& req) -> drogon::HttpResponsePtr {
        if (req && req->method() == drogon::Options) {
            auto uiRes = m_dispatcher->dispatch(convertDrogonRequest(req));
            return convertUiResponse(std::move(uiRes));
        }
        return {};
    });

    app.registerHandler(
        "/api/events/stream",
        [this](const drogon::HttpRequestPtr& req, ResponseCallback&& callback) {
            std::string trustedOrigin;
            if (!isTrustedGatewayOrigin(req, m_config.corsAllowOrigins, &trustedOrigin)) {
                callback(makeErrorJson(403, "cross-origin request blocked"));
                return;
            }
            const auto auth =
                m_backend->authStatus(extractApiKey(req), peerAddressIsLocal(req));
            if (!auth.authenticated) {
                callback(makeErrorJson(401, "unauthorized", trustedOrigin));
                return;
            }
            if (!auth.canRead) {
                callback(makeErrorJson(403, "forbidden", trustedOrigin));
                return;
            }
            if (!m_eventRelay->canAcceptSubscriber()) {
                callback(makeErrorJson(503, "SSE subscriber limit reached", trustedOrigin));
                return;
            }

            uint64_t after = uintParam(req, "after", 0);
            const auto lastEventId = req->getHeader("last-event-id");
            if (!lastEventId.empty()) {
                try {
                    after = static_cast<uint64_t>(std::stoull(lastEventId));
                } catch (const std::exception&) {
                }
            }

            std::vector<psb::service::v1::ServiceEvent> replay;
            uint64_t cursor = after;
            try {
                replay = m_grpcClient->getEvents(after, 0);
                if (!replay.empty()) {
                    cursor = replay.back().sequence();
                } else if (after == 0) {
                    cursor = m_grpcClient->health().event_sequence();
                }
            } catch (const psb::svc::GrpcCommandError& err) {
                if (err.code() == grpc::StatusCode::OUT_OF_RANGE) {
                    callback(makeErrorJson(409, err.what(), trustedOrigin));
                    return;
                }
                callback(makeErrorJson(
                    503, std::string("psb-svc unavailable: ") + err.what(), trustedOrigin));
                return;
            } catch (const std::exception& err) {
                callback(makeErrorJson(
                    503, std::string("psb-svc unavailable: ") + err.what(), trustedOrigin));
                return;
            }

            const std::string initialPayload = formatSseEvents(replay);
            auto res = drogon::HttpResponse::newAsyncStreamResponse(
                [this, cursor, initialPayload](drogon::ResponseStreamPtr stream) {
                    m_eventRelay->addSubscriber(std::move(stream),
                                                cursor,
                                                initialPayload,
                                                SseStreamMode::LegacyEvents);
                });
            res->setStatusCode(drogon::k200OK);
            res->setContentTypeString(kSseContentType);
            res->addHeader("Cache-Control", "no-store");
            if (!trustedOrigin.empty()) {
                res->addHeader("Access-Control-Allow-Origin", trustedOrigin);
                res->addHeader("Vary", "Origin");
            }
            callback(res);
        },
        {drogon::Get});

    app.registerHandler(
        "/api/live/stream",
        [this](const drogon::HttpRequestPtr& req, ResponseCallback&& callback) {
            std::string trustedOrigin;
            if (!isTrustedGatewayOrigin(req, m_config.corsAllowOrigins, &trustedOrigin)) {
                callback(makeErrorJson(403, "cross-origin request blocked"));
                return;
            }
            const auto auth =
                m_backend->authStatus(extractApiKey(req), peerAddressIsLocal(req));
            if (!auth.authenticated) {
                callback(makeErrorJson(401, "unauthorized", trustedOrigin));
                return;
            }
            if (!auth.canRead) {
                callback(makeErrorJson(403, "forbidden", trustedOrigin));
                return;
            }
            if (!m_eventRelay->canAcceptSubscriber()) {
                callback(makeErrorJson(503, "SSE subscriber limit reached", trustedOrigin));
                return;
            }

            uint64_t cursor = 0;
            std::string initialPayload;
            try {
                cursor = m_grpcClient->health().event_sequence();
                initialPayload = m_eventRelay->buildLiveSnapshotFrame();
            } catch (const psb::svc::GrpcCommandError& err) {
                callback(makeErrorJson(
                    503, std::string("psb-svc unavailable: ") + err.what(), trustedOrigin));
                return;
            } catch (const std::exception& err) {
                callback(makeErrorJson(
                    503, std::string("psb-svc unavailable: ") + err.what(), trustedOrigin));
                return;
            }

            auto res = drogon::HttpResponse::newAsyncStreamResponse(
                [this, cursor, initialPayload](drogon::ResponseStreamPtr stream) {
                    m_eventRelay->addSubscriber(std::move(stream),
                                                cursor,
                                                initialPayload,
                                                SseStreamMode::LiveBundle);
                });
            res->setStatusCode(drogon::k200OK);
            res->setContentTypeString(kSseContentType);
            res->addHeader("Cache-Control", "no-store");
            if (!trustedOrigin.empty()) {
                res->addHeader("Access-Control-Allow-Origin", trustedOrigin);
                res->addHeader("Vary", "Origin");
            }
            callback(res);
        },
        {drogon::Get});

    app.registerHandlerViaRegex(
        ".*",
        [this](const drogon::HttpRequestPtr& req, ResponseCallback&& callback) {
            auto uiRes = m_dispatcher->dispatch(convertDrogonRequest(req));
            callback(convertUiResponse(std::move(uiRes)));
        },
        {drogon::Get,
         drogon::Post,
         drogon::Put,
         drogon::Patch,
         drogon::Delete,
         drogon::Options,
         drogon::Head});
}

} // namespace psb::gateway
