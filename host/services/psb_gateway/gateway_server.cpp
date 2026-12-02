#include "gateway_server.h"

#include "gateway_event_relay.h"
#include "gateway_json.h"
#include "gateway_request_json.h"
#include "grpc_client.h"

#include <drogon/drogon.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace psb::gateway {

namespace {

constexpr const char* kJsonContentType = "application/json; charset=utf-8";
constexpr const char* kSseContentType = "text/event-stream; charset=utf-8";

const char* kFallbackIndex = R"(<!doctype html>
<html lang="en">
<head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>PSB Gateway</title></head>
<body><pre id="out">PSB Gateway</pre></body>
</html>
)";

using ResponseCallback = std::function<void(const drogon::HttpResponsePtr&)>;

drogon::HttpStatusCode httpStatus(int status) {
    return static_cast<drogon::HttpStatusCode>(status);
}

drogon::HttpResponsePtr jsonResponse(int status, const std::string& body) {
    auto res = drogon::HttpResponse::newHttpResponse();
    res->setStatusCode(httpStatus(status));
    res->setContentTypeString(kJsonContentType);
    res->setBody(body);
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("Access-Control-Allow-Origin", "*");
    return res;
}

drogon::HttpResponsePtr textResponse(int status, const std::string& body, const std::string& contentType) {
    auto res = drogon::HttpResponse::newHttpResponse();
    res->setStatusCode(httpStatus(status));
    res->setContentTypeString(contentType);
    res->setBody(body);
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("Access-Control-Allow-Origin", "*");
    return res;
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

size_t sizeParam(const drogon::HttpRequestPtr& req, const char* name, size_t fallback) {
    const auto value = req->getParameter(name);
    if (value.empty()) {
        return fallback;
    }
    try {
        return static_cast<size_t>(std::stoull(value));
    } catch (const std::exception&) {
        return fallback;
    }
}

std::string requestBody(const drogon::HttpRequestPtr& req) {
    const auto body = req->body();
    return std::string(body.data(), body.size());
}

std::string eventsToJson(const std::vector<psb::service::v1::ServiceEvent>& events) {
    std::ostringstream out;
    out << "{\"ok\":true,\"events\":[";
    for (size_t i = 0; i < events.size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        out << eventToJson(events[i]);
    }
    out << "]}";
    return out.str();
}

std::string eventsToSse(const std::vector<psb::service::v1::ServiceEvent>& events) {
    return formatSseEvents(events);
}

std::string readIndex(const std::string& staticRoot) {
    if (!staticRoot.empty()) {
        const auto path = std::filesystem::path(staticRoot) / "index.html";
        std::ifstream file(path);
        if (file) {
            std::ostringstream out;
            out << file.rdbuf();
            return out.str();
        }
    }
    return kFallbackIndex;
}

int commandStatusToHttp(const psb::service::v1::ServiceCommandResponse& command) {
    switch (command.status()) {
    case psb::service::v1::SERVICE_COMMAND_STATUS_COMPLETED:
        return command.completed() ? 200 : 202;
    case psb::service::v1::SERVICE_COMMAND_STATUS_REJECTED:
        return 409;
    case psb::service::v1::SERVICE_COMMAND_STATUS_NOT_FOUND:
        return 404;
    case psb::service::v1::SERVICE_COMMAND_STATUS_FAILED:
        return 500;
    default:
        return 500;
    }
}

psb::svc::GatewayCommandContext commandContextFromOperator(const OperatorIdentity& identity,
                                                           const std::string& expectedLeaseId) {
    psb::svc::GatewayCommandContext ctx;
    ctx.operatorId = identity.id;
    ctx.displayName = identity.displayName;
    ctx.credentialType = toString(identity.credentialType);
    ctx.expectedLeaseId = expectedLeaseId;
    ctx.roles.reserve(identity.roles.size());
    for (const auto role : identity.roles) {
        ctx.roles.push_back(toString(role));
    }
    return ctx;
}

std::string participantIdFromBody(const std::string& body, const OperatorIdentity& identity) {
    return optionalStringFromBody(body, "participantId").value_or(identity.id);
}

std::string routeBodyWithParticipant(const drogon::HttpRequestPtr& req, const OperatorIdentity& identity) {
    const auto body = requestBody(req);
    if (!body.empty()) {
        return body;
    }
    std::ostringstream out;
    out << "{\"participantId\":\"" << identity.id << "\"}";
    return out.str();
}

std::optional<OperatorAuthResult> writerAuth(const drogon::HttpRequestPtr& req,
                                             const GatewayConfig& cfg,
                                             const ResponseCallback& callback) {
    const auto auth = authenticateApiKey(req->getHeader("x-psb-api-key"), cfg);
    if (!auth.authenticated) {
        callback(jsonResponse(401, errorToJson(false, "unauthorized")));
        return std::nullopt;
    }
    if (!canWrite(auth.identity)) {
        callback(jsonResponse(403, errorToJson(false, "forbidden")));
        return std::nullopt;
    }
    return auth;
}

std::optional<psb::svc::GatewayCommandContext> writeCommandContext(const drogon::HttpRequestPtr& req,
                                                                   const GatewayConfig& cfg,
                                                                   const OperatorIdentity& identity,
                                                                   psb::svc::GrpcClient& client,
                                                                   const ResponseCallback& callback) {
    const auto body = routeBodyWithParticipant(req, identity);
    const auto expectedLeaseId = expectedLeaseIdParseFromBody(body);
    if (expectedLeaseId.status == RequestJsonStringStatus::Present) {
        return commandContextFromOperator(identity, expectedLeaseId.value);
    }
    if (expectedLeaseId.status == RequestJsonStringStatus::Invalid) {
        const auto plan = planWriteLeasePrecondition(expectedLeaseId, {});
        callback(jsonResponse(plan.response.status, plan.response.body));
        return std::nullopt;
    }

    const auto currentLease = client.getWriteLease();
    const auto plan = planWriteLeasePrecondition(expectedLeaseId, currentLease);
    if (plan.kind == GatewayWriteLeasePlanKind::Reject) {
        callback(jsonResponse(plan.response.status, plan.response.body));
        return std::nullopt;
    }
    if (plan.kind == GatewayWriteLeasePlanKind::UseExpectedLease) {
        return commandContextFromOperator(identity, plan.expectedLeaseId);
    }

    const auto shared = classifyLeaseAcquireOrRenewAccess(identity, cfg.allowSharedWriteLease);
    if (shared.status != 0) {
        callback(jsonResponse(shared.status, shared.body));
        return std::nullopt;
    }

    auto ctx = commandContextFromOperator(identity, "");
    const auto lease = client.acquireWriteLease(ctx, participantIdFromBody(body, identity));
    if (!lease.ok()) {
        callback(jsonResponse(409, writeLeaseToJson(lease)));
        return std::nullopt;
    }
    ctx.expectedLeaseId = lease.lease_id();
    return ctx;
}

void handleGrpcError(const psb::svc::GrpcCommandError& error, const ResponseCallback& callback) {
    const auto response = commandRpcErrorToResponse(error.code(), error.what());
    callback(jsonResponse(response.status, response.body));
}

void handleServiceUnavailable(const std::exception& error, const ResponseCallback& callback) {
    callback(jsonResponse(503, errorToJson(false, std::string("psb-svc unavailable: ") + error.what())));
}

std::string methodName(const drogon::HttpRequestPtr& req) {
    return std::string(req->methodString());
}

} // namespace

StaticResponse classifyUnsupportedPath(const std::string& method, const std::string& path) {
    if (path.rfind("/api/calibration", 0) == 0) {
        return {501, errorToJson(false, "calibration is permanently unsupported through psb-gateway")};
    }
    if (method == "POST" || method == "PUT" || method == "PATCH" || method == "DELETE") {
        return {501, errorToJson(false, "normal writes are deferred to the write-enabled gateway slice")};
    }
    return {404, errorToJson(false, "not found")};
}

StaticResponse classifyWriteGate(bool allowWrites) {
    if (!allowWrites) {
        return {403, errorToJson(false, "write operations are disabled by gateway configuration")};
    }
    return {0, {}};
}

StaticResponse classifyLeaseAcquireOrRenewAccess(const OperatorIdentity& identity, bool allowSharedWriteLease) {
    if (identity.credentialType == CredentialType::Shared && !allowSharedWriteLease) {
        return {403, errorToJson(false, "shared credentials cannot acquire or renew write leases")};
    }
    return {0, {}};
}

StaticResponse commandRpcErrorToResponse(grpc::StatusCode code, const std::string& message) {
    switch (code) {
    case grpc::StatusCode::INVALID_ARGUMENT:
        return {400, errorToJson(false, message)};
    case grpc::StatusCode::PERMISSION_DENIED:
        return {403, errorToJson(false, message)};
    case grpc::StatusCode::NOT_FOUND:
        return {404, errorToJson(false, message)};
    case grpc::StatusCode::FAILED_PRECONDITION:
    case grpc::StatusCode::OUT_OF_RANGE:
        return {409, errorToJson(false, message)};
    case grpc::StatusCode::UNAVAILABLE:
        return {503, errorToJson(false, std::string("psb-svc unavailable: ") + message)};
    default:
        return {500, errorToJson(false, message)};
    }
}

int leaseResponseStatus(const psb::service::v1::WriteLeaseResponse& lease) {
    return lease.ok() ? 200 : 409;
}

OperatorAuthResult authenticateApiKey(const std::string& apiKey, const GatewayConfig& cfg) {
    return authenticateOperator(cfg, apiKey);
}

GatewayWriteLeasePlan planWriteLeasePrecondition(
    const RequestJsonStringParse& expectedLeaseId,
    const psb::service::v1::WriteLeaseResponse& currentLease) {
    if (expectedLeaseId.status == RequestJsonStringStatus::Invalid) {
        return {GatewayWriteLeasePlanKind::Reject,
                {},
                {409, errorToJson(false, "lease precondition failed: expectedLeaseId must be a non-empty string")}};
    }
    if (expectedLeaseId.status == RequestJsonStringStatus::Present) {
        return {GatewayWriteLeasePlanKind::UseExpectedLease, expectedLeaseId.value, {}};
    }
    if (!currentLease.ok() || currentLease.held()) {
        return {GatewayWriteLeasePlanKind::Reject, {}, {409, writeLeaseToJson(currentLease)}};
    }
    return {GatewayWriteLeasePlanKind::AutoAcquire, {}, {}};
}

std::optional<GatewayWriteRoute> parseWriteRoute(const std::string& method, const std::string& path) {
    if (method != "POST" || path.rfind("/api/calibration", 0) == 0) {
        return std::nullopt;
    }

    static const std::regex boardPattern(R"(^/api/boards/([^/]+)/(connect|reconnect|disconnect)$)");
    std::smatch match;
    if (std::regex_match(path, match, boardPattern)) {
        GatewayWriteRoute route;
        route.boardId = match[1].str();
        const auto action = match[2].str();
        if (action == "connect") {
            route.kind = GatewayWriteKind::ConnectBoard;
        } else if (action == "reconnect") {
            route.kind = GatewayWriteKind::ReconnectBoard;
        } else {
            route.kind = GatewayWriteKind::DisconnectBoard;
        }
        return route;
    }

    static const std::regex outputPattern(
        R"(^/api/boards/([^/]+)/channels/([0-9]+)/output/(enable|disable|kill|zero)$)");
    if (std::regex_match(path, match, outputPattern)) {
        GatewayWriteRoute route;
        route.kind = GatewayWriteKind::OutputAction;
        route.boardId = match[1].str();
        route.channelIndex = std::stoi(match[2].str());
        const auto action = match[3].str();
        if (action == "enable") {
            route.outputAction = psb::OutputAction::Enable;
        } else if (action == "disable") {
            route.outputAction = psb::OutputAction::DisableGraceful;
        } else if (action == "kill") {
            route.outputAction = psb::OutputAction::DisableImmediate;
        } else {
            route.outputAction = psb::OutputAction::ForceOutputZero;
        }
        return route;
    }

    static const std::regex modePattern(R"(^/api/boards/([^/]+)/mode/(normal|automatic)$)");
    if (std::regex_match(path, match, modePattern)) {
        GatewayWriteRoute route;
        route.kind = GatewayWriteKind::SetOperatingMode;
        route.boardId = match[1].str();
        route.operatingMode = match[2].str() == "automatic" ? psb::OpMode::Automatic : psb::OpMode::Normal;
        return route;
    }

    static const std::regex extEnvIntervalPattern(R"(^/api/boards/([^/]+)/ext-env/poll-interval$)");
    if (std::regex_match(path, match, extEnvIntervalPattern)) {
        GatewayWriteRoute route;
        route.kind = GatewayWriteKind::SetExtEnvPollInterval;
        route.boardId = match[1].str();
        return route;
    }

    static const std::regex targetPattern(R"(^/api/boards/([^/]+)/channels/([0-9]+)/target-voltage$)");
    if (std::regex_match(path, match, targetPattern)) {
        GatewayWriteRoute route;
        route.kind = GatewayWriteKind::SetConfiguredTargetVoltage;
        route.boardId = match[1].str();
        route.channelIndex = std::stoi(match[2].str());
        return route;
    }

    static const std::regex faultPattern(
        R"(^/api/boards/([^/]+)/channels/([0-9]+)/fault/(clear-active|clear-history)$)");
    if (std::regex_match(path, match, faultPattern)) {
        GatewayWriteRoute route;
        route.kind = GatewayWriteKind::ChannelFaultCommand;
        route.boardId = match[1].str();
        route.channelIndex = std::stoi(match[2].str());
        route.faultCommand = match[3].str() == "clear-history"
                                 ? psb::ChannelFaultCommand::ClearFaultHistory
                                 : psb::ChannelFaultCommand::ClearActiveFaultBlock;
        return route;
    }

    static const std::regex systemParamPattern(R"(^/api/boards/([^/]+)/params/(save|load|factory-reset)$)");
    if (std::regex_match(path, match, systemParamPattern)) {
        GatewayWriteRoute route;
        route.kind = GatewayWriteKind::ParamAction;
        route.boardId = match[1].str();
        const auto action = match[2].str();
        if (action == "save") {
            route.paramAction = psb::ParamAction::Save;
        } else if (action == "load") {
            route.paramAction = psb::ParamAction::Load;
        } else {
            route.paramAction = psb::ParamAction::FactoryReset;
        }
        route.paramChannelIndex = std::nullopt;
        return route;
    }

    static const std::regex channelParamPattern(
        R"(^/api/boards/([^/]+)/channels/([0-9]+)/params/(save|load|factory-reset)$)");
    if (std::regex_match(path, match, channelParamPattern)) {
        GatewayWriteRoute route;
        route.kind = GatewayWriteKind::ParamAction;
        route.boardId = match[1].str();
        route.channelIndex = std::stoi(match[2].str());
        route.paramChannelIndex = route.channelIndex;
        const auto action = match[3].str();
        if (action == "save") {
            route.paramAction = psb::ParamAction::Save;
        } else if (action == "load") {
            route.paramAction = psb::ParamAction::Load;
        } else {
            route.paramAction = psb::ParamAction::FactoryReset;
        }
        return route;
    }

    return std::nullopt;
}

GatewayServer::GatewayServer(GatewayConfig config)
    : m_config(std::move(config)),
      m_grpcClient(std::make_shared<psb::svc::GrpcClient>(m_config.serviceSocketPath)),
      m_eventRelay(std::make_unique<GatewayEventRelay>(m_grpcClient)) {
    installRoutes();
}

GatewayServer::~GatewayServer() {
    stop();
}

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
    m_thread = std::thread([]() {
        drogon::app().run();
    });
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

    app.registerHandler("/", [this](const drogon::HttpRequestPtr&, ResponseCallback&& callback) {
        callback(textResponse(200, readIndex(m_config.staticRoot), "text/html; charset=utf-8"));
    }, {drogon::Get});
    app.registerHandler("/index.html", [this](const drogon::HttpRequestPtr&, ResponseCallback&& callback) {
        callback(textResponse(200, readIndex(m_config.staticRoot), "text/html; charset=utf-8"));
    }, {drogon::Get});

    auto readOnly = [this](auto handler) {
        return [this, handler](const drogon::HttpRequestPtr& req, ResponseCallback&& callback) {
            const auto auth = authenticateApiKey(req->getHeader("x-psb-api-key"), m_config);
            if (!auth.authenticated) {
                callback(jsonResponse(401, errorToJson(false, "unauthorized")));
                return;
            }
            if (!canRead(auth.identity)) {
                callback(jsonResponse(403, errorToJson(false, "forbidden")));
                return;
            }
            try {
                callback(jsonResponse(200, handler(req, *m_grpcClient)));
            } catch (const psb::svc::GrpcCommandError& error) {
                handleGrpcError(error, callback);
            } catch (const std::exception& error) {
                handleServiceUnavailable(error, callback);
            }
        };
    };

    app.registerHandler("/api/health", readOnly([](const drogon::HttpRequestPtr&, psb::svc::GrpcClient& client) {
        return healthToJson(client.health());
    }), {drogon::Get});
    app.registerHandler("/api/topology", readOnly([](const drogon::HttpRequestPtr&, psb::svc::GrpcClient& client) {
        return topologyToJson(client.topology());
    }), {drogon::Get});
    app.registerHandler("/api/snapshot", readOnly([](const drogon::HttpRequestPtr&, psb::svc::GrpcClient& client) {
        return snapshotToJson(client.snapshot());
    }), {drogon::Get});
    app.registerHandler("/api/events", readOnly([](const drogon::HttpRequestPtr& req, psb::svc::GrpcClient& client) {
        const auto after = uintParam(req, "after", 0);
        const auto limit = sizeParam(req, "limit", 50);
        return eventsToJson(client.getEvents(after, limit));
    }), {drogon::Get});
    app.registerHandler("/api/write-lease", readOnly([](const drogon::HttpRequestPtr&, psb::svc::GrpcClient& client) {
        return writeLeaseToJson(client.getWriteLease());
    }), {drogon::Get});

    app.registerHandler("/api/me", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& callback) {
        const auto auth = authenticateApiKey(req->getHeader("x-psb-api-key"), m_config);
        if (!auth.authenticated) {
            callback(jsonResponse(401, errorToJson(false, "unauthorized")));
            return;
        }
        callback(jsonResponse(200, meToJson(auth.identity)));
    }, {drogon::Get});

    app.registerHandler("/api/events/stream", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& callback) {
        const auto auth = authenticateApiKey(req->getHeader("x-psb-api-key"), m_config);
        if (!auth.authenticated) {
            callback(jsonResponse(401, errorToJson(false, "unauthorized")));
            return;
        }
        if (!canRead(auth.identity)) {
            callback(jsonResponse(403, errorToJson(false, "forbidden")));
            return;
        }
        try {
            const std::string afterParam = req->getParameter("after");
            const std::string lastEventHeader = req->getHeader("last-event-id");
            const bool hasExplicitCursor = !afterParam.empty() || !lastEventHeader.empty();

            uint64_t after = 0;
            if (!afterParam.empty()) {
                after = uintParam(req, "after", 0);
            } else if (!lastEventHeader.empty()) {
                try {
                    after = static_cast<uint64_t>(std::stoull(lastEventHeader));
                } catch (const std::exception&) {
                    after = 0;
                }
            }

            std::vector<psb::service::v1::ServiceEvent> initialEvents;
            uint64_t lastSeq = after;
            try {
                initialEvents = m_grpcClient->getEvents(after, 50);
            } catch (const psb::svc::GrpcCommandError& err) {
                if (err.code() == grpc::StatusCode::OUT_OF_RANGE && !hasExplicitCursor) {
                    lastSeq = m_grpcClient->health().event_sequence();
                } else {
                    throw;
                }
            }
            for (const auto& ev : initialEvents) {
                if (ev.sequence() > lastSeq) {
                    lastSeq = ev.sequence();
                }
            }
            const std::string initialPayload = eventsToSse(initialEvents);

            const auto onceParam = req->getParameter("once");
            if (onceParam == "1" || onceParam == "true") {
                callback(textResponse(200, initialPayload, kSseContentType));
                return;
            }

            auto streamResp = drogon::HttpResponse::newAsyncStreamResponse(
                [this, lastSeq, initialPayload](drogon::ResponseStreamPtr stream) {
                    m_eventRelay->addSubscriber(std::move(stream), lastSeq, initialPayload);
                },
                /*disableKickoffTimeout=*/true);
            streamResp->setContentTypeString(kSseContentType);
            streamResp->addHeader("Cache-Control", "no-store");
            streamResp->addHeader("X-Accel-Buffering", "no");
            streamResp->addHeader("Access-Control-Allow-Origin", "*");
            callback(streamResp);
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Get});

    app.registerHandler("/api/write-lease/acquire", [this](const drogon::HttpRequestPtr& req,
                                                           ResponseCallback&& callback) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto shared = classifyLeaseAcquireOrRenewAccess(auth->identity, m_config.allowSharedWriteLease);
        if (shared.status != 0) {
            callback(jsonResponse(shared.status, shared.body));
            return;
        }
        try {
            const auto body = routeBodyWithParticipant(req, auth->identity);
            const auto ctx = commandContextFromOperator(auth->identity, "");
            const auto lease = m_grpcClient->acquireWriteLease(ctx, participantIdFromBody(body, auth->identity));
            callback(jsonResponse(leaseResponseStatus(lease), writeLeaseToJson(lease)));
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/write-lease/renew", [this](const drogon::HttpRequestPtr& req,
                                                         ResponseCallback&& callback) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto shared = classifyLeaseAcquireOrRenewAccess(auth->identity, m_config.allowSharedWriteLease);
        if (shared.status != 0) {
            callback(jsonResponse(shared.status, shared.body));
            return;
        }
        const auto body = requestBody(req);
        const auto expectedLeaseId = expectedLeaseIdParseFromBody(body);
        if (expectedLeaseId.status != RequestJsonStringStatus::Present) {
            callback(jsonResponse(409, errorToJson(false, "lease precondition failed: expectedLeaseId is required")));
            return;
        }
        try {
            const auto ctx = commandContextFromOperator(auth->identity, expectedLeaseId.value);
            const auto lease = m_grpcClient->renewWriteLease(ctx, participantIdFromBody(body, auth->identity));
            callback(jsonResponse(leaseResponseStatus(lease), writeLeaseToJson(lease)));
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/write-lease/release", [this](const drogon::HttpRequestPtr& req,
                                                           ResponseCallback&& callback) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        try {
            const auto ctx = commandContextFromOperator(auth->identity, expectedLeaseIdFromBody(requestBody(req)));
            const auto lease = m_grpcClient->releaseWriteLease(ctx);
            callback(jsonResponse(leaseResponseStatus(lease), writeLeaseToJson(lease)));
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/write-lease/force-release", [this](const drogon::HttpRequestPtr& req,
                                                                 ResponseCallback&& callback) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        if (!canForceLease(auth->identity)) {
            callback(jsonResponse(403, errorToJson(false, "admin role required")));
            return;
        }
        try {
            const auto ctx = commandContextFromOperator(auth->identity, "");
            const auto reason = optionalStringFromBody(requestBody(req), "reason").value_or("");
            const auto lease = m_grpcClient->forceReleaseWriteLease(ctx, reason);
            callback(jsonResponse(leaseResponseStatus(lease), writeLeaseToJson(lease)));
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/write-lease/force-acquire", [this](const drogon::HttpRequestPtr& req,
                                                                 ResponseCallback&& callback) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        if (!canForceLease(auth->identity)) {
            callback(jsonResponse(403, errorToJson(false, "admin role required")));
            return;
        }
        try {
            const auto ctx = commandContextFromOperator(auth->identity, "");
            const auto reason = optionalStringFromBody(requestBody(req), "reason").value_or("");
            const auto lease = m_grpcClient->forceAcquireWriteLease(ctx, reason);
            callback(jsonResponse(leaseResponseStatus(lease), writeLeaseToJson(lease)));
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    auto boardCommand = [this](const drogon::HttpRequestPtr& req,
                               ResponseCallback&& callback,
                               const std::string& boardId,
                               const std::string& action) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            callback(jsonResponse(gate.status, gate.body));
            return;
        }
        const auto route = parseWriteRoute("POST", "/api/boards/" + boardId + "/" + action);
        if (!route) {
            callback(jsonResponse(404, errorToJson(false, "not found")));
            return;
        }
        try {
            const auto ctx = writeCommandContext(req, m_config, auth->identity, *m_grpcClient, callback);
            if (!ctx.has_value()) {
                return;
            }
            psb::service::v1::ServiceCommandResponse command;
            switch (route->kind) {
            case GatewayWriteKind::ConnectBoard:
                command = m_grpcClient->connectBoard(route->boardId, *ctx);
                break;
            case GatewayWriteKind::ReconnectBoard:
                command = m_grpcClient->reconnectBoard(route->boardId, *ctx);
                break;
            case GatewayWriteKind::DisconnectBoard:
                command = m_grpcClient->disconnectBoard(route->boardId, *ctx);
                break;
            case GatewayWriteKind::SetOperatingMode:
            case GatewayWriteKind::SetExtEnvPollInterval:
            case GatewayWriteKind::SetConfiguredTargetVoltage:
            case GatewayWriteKind::OutputAction:
            case GatewayWriteKind::ChannelFaultCommand:
            case GatewayWriteKind::ParamAction:
                callback(jsonResponse(404, errorToJson(false, "not found")));
                return;
            }
            callback(jsonResponse(commandStatusToHttp(command), commandToJson(command)));
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    };

    app.registerHandler("/api/boards/{1}/connect", [boardCommand](const drogon::HttpRequestPtr& req,
                                                                  ResponseCallback&& callback,
                                                                  const std::string& boardId) {
        boardCommand(req, std::move(callback), boardId, "connect");
    }, {drogon::Post});
    app.registerHandler("/api/boards/{1}/reconnect", [boardCommand](const drogon::HttpRequestPtr& req,
                                                                    ResponseCallback&& callback,
                                                                    const std::string& boardId) {
        boardCommand(req, std::move(callback), boardId, "reconnect");
    }, {drogon::Post});
    app.registerHandler("/api/boards/{1}/disconnect", [boardCommand](const drogon::HttpRequestPtr& req,
                                                                     ResponseCallback&& callback,
                                                                     const std::string& boardId) {
        boardCommand(req, std::move(callback), boardId, "disconnect");
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/output/{3}",
                        [this](const drogon::HttpRequestPtr& req,
                               ResponseCallback&& callback,
                               const std::string& boardId,
                               const std::string& channelIndex,
                               const std::string& action) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            callback(jsonResponse(gate.status, gate.body));
            return;
        }
        const auto route = parseWriteRoute("POST", "/api/boards/" + boardId + "/channels/" + channelIndex +
                                                       "/output/" + action);
        if (!route || route->kind != GatewayWriteKind::OutputAction) {
            callback(jsonResponse(404, errorToJson(false, "not found")));
            return;
        }
        try {
            const auto ctx = writeCommandContext(req, m_config, auth->identity, *m_grpcClient, callback);
            if (!ctx.has_value()) {
                return;
            }
            const auto command =
                m_grpcClient->sendOutputAction(route->boardId, route->channelIndex, route->outputAction, *ctx);
            callback(jsonResponse(commandStatusToHttp(command), commandToJson(command)));
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/mode/{2}",
                        [this](const drogon::HttpRequestPtr& req,
                               ResponseCallback&& callback,
                               const std::string& boardId,
                               const std::string& mode) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            callback(jsonResponse(gate.status, gate.body));
            return;
        }
        const auto route = parseWriteRoute("POST", "/api/boards/" + boardId + "/mode/" + mode);
        if (!route || route->kind != GatewayWriteKind::SetOperatingMode) {
            callback(jsonResponse(404, errorToJson(false, "not found")));
            return;
        }
        try {
            const auto ctx = writeCommandContext(req, m_config, auth->identity, *m_grpcClient, callback);
            if (!ctx.has_value()) {
                return;
            }
            const auto command = m_grpcClient->setOperatingMode(route->boardId, route->operatingMode, *ctx);
            callback(jsonResponse(commandStatusToHttp(command), commandToJson(command)));
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/ext-env/poll-interval",
                        [this](const drogon::HttpRequestPtr& req,
                               ResponseCallback&& callback,
                               const std::string& boardId) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            callback(jsonResponse(gate.status, gate.body));
            return;
        }
        const auto route = parseWriteRoute("POST", "/api/boards/" + boardId + "/ext-env/poll-interval");
        if (!route || route->kind != GatewayWriteKind::SetExtEnvPollInterval) {
            callback(jsonResponse(404, errorToJson(false, "not found")));
            return;
        }
        const auto intervalSec = optionalIntFromBody(requestBody(req), "interval_sec");
        if (!intervalSec.has_value()) {
            callback(jsonResponse(400, errorToJson(false, "interval_sec is required")));
            return;
        }
        if (*intervalSec < 0 || *intervalSec > static_cast<int>(psb::EXT_ENV_POLL_INTERVAL_MAX_SEC)) {
            callback(jsonResponse(400, errorToJson(false, "interval_sec must be between 0 and 3600")));
            return;
        }
        try {
            const auto ctx = writeCommandContext(req, m_config, auth->identity, *m_grpcClient, callback);
            if (!ctx.has_value()) {
                return;
            }
            const auto command = m_grpcClient->setExtEnvPollInterval(
                route->boardId,
                static_cast<uint16_t>(*intervalSec),
                *ctx);
            callback(jsonResponse(commandStatusToHttp(command), commandToJson(command)));
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/target-voltage",
                        [this](const drogon::HttpRequestPtr& req,
                               ResponseCallback&& callback,
                               const std::string& boardId,
                               const std::string& channelIndex) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            callback(jsonResponse(gate.status, gate.body));
            return;
        }
        const auto route = parseWriteRoute("POST", "/api/boards/" + boardId + "/channels/" + channelIndex +
                                                       "/target-voltage");
        if (!route || route->kind != GatewayWriteKind::SetConfiguredTargetVoltage) {
            callback(jsonResponse(404, errorToJson(false, "not found")));
            return;
        }
        const auto raw = optionalIntFromBody(requestBody(req), "targetVoltageRaw");
        if (!raw.has_value()) {
            callback(jsonResponse(400, errorToJson(false, "targetVoltageRaw is required")));
            return;
        }
        if (*raw < std::numeric_limits<int16_t>::min() || *raw > std::numeric_limits<int16_t>::max()) {
            callback(jsonResponse(400, errorToJson(false, "targetVoltageRaw must fit int16")));
            return;
        }
        try {
            const auto ctx = writeCommandContext(req, m_config, auth->identity, *m_grpcClient, callback);
            if (!ctx.has_value()) {
                return;
            }
            const auto command = m_grpcClient->setConfiguredTargetVoltage(route->boardId,
                                                                          route->channelIndex,
                                                                          static_cast<int16_t>(*raw),
                                                                          *ctx);
            callback(jsonResponse(commandStatusToHttp(command), commandToJson(command)));
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/fault/{3}",
                        [this](const drogon::HttpRequestPtr& req,
                               ResponseCallback&& callback,
                               const std::string& boardId,
                               const std::string& channelIndex,
                               const std::string& action) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            callback(jsonResponse(gate.status, gate.body));
            return;
        }
        const auto route = parseWriteRoute("POST", "/api/boards/" + boardId + "/channels/" + channelIndex +
                                                       "/fault/" + action);
        if (!route || route->kind != GatewayWriteKind::ChannelFaultCommand) {
            callback(jsonResponse(404, errorToJson(false, "not found")));
            return;
        }
        try {
            const auto ctx = writeCommandContext(req, m_config, auth->identity, *m_grpcClient, callback);
            if (!ctx.has_value()) {
                return;
            }
            const auto command =
                m_grpcClient->sendChannelFaultCommand(route->boardId, route->channelIndex, route->faultCommand, *ctx);
            callback(jsonResponse(commandStatusToHttp(command), commandToJson(command)));
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    }, {drogon::Post});

    auto paramCommand = [this](const drogon::HttpRequestPtr& req,
                               ResponseCallback&& callback,
                               const std::string& path) {
        const auto auth = writerAuth(req, m_config, callback);
        if (!auth.has_value()) {
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            callback(jsonResponse(gate.status, gate.body));
            return;
        }
        const auto route = parseWriteRoute("POST", path);
        if (!route || route->kind != GatewayWriteKind::ParamAction) {
            callback(jsonResponse(404, errorToJson(false, "not found")));
            return;
        }
        try {
            const auto ctx = writeCommandContext(req, m_config, auth->identity, *m_grpcClient, callback);
            if (!ctx.has_value()) {
                return;
            }
            const auto command =
                m_grpcClient->sendParamAction(route->boardId, route->paramChannelIndex, route->paramAction, *ctx);
            callback(jsonResponse(commandStatusToHttp(command), commandToJson(command)));
        } catch (const psb::svc::GrpcCommandError& error) {
            handleGrpcError(error, callback);
        } catch (const std::exception& error) {
            handleServiceUnavailable(error, callback);
        }
    };

    app.registerHandler("/api/boards/{1}/params/{2}",
                        [paramCommand](const drogon::HttpRequestPtr& req,
                                       ResponseCallback&& callback,
                                       const std::string& boardId,
                                       const std::string& action) {
        paramCommand(req, std::move(callback), "/api/boards/" + boardId + "/params/" + action);
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/params/{3}",
                        [paramCommand](const drogon::HttpRequestPtr& req,
                                       ResponseCallback&& callback,
                                       const std::string& boardId,
                                       const std::string& channelIndex,
                                       const std::string& action) {
        paramCommand(req,
                     std::move(callback),
                     "/api/boards/" + boardId + "/channels/" + channelIndex + "/params/" + action);
    }, {drogon::Post});

    app.registerHandlerViaRegex(R"(^/api/.*)",
                                [](const drogon::HttpRequestPtr& req, ResponseCallback&& callback) {
        const auto response = classifyUnsupportedPath(methodName(req), req->path());
        callback(jsonResponse(response.status, response.body));
    }, {drogon::Post, drogon::Put, drogon::Patch, drogon::Delete});

    app.setCustomErrorHandler([](drogon::HttpStatusCode code, const drogon::HttpRequestPtr& req) {
        if (req && req->path().rfind("/api/", 0) == 0) {
            return jsonResponse(static_cast<int>(code), errorToJson(false, "not found"));
        }
        return textResponse(static_cast<int>(code), "not found", "text/plain; charset=utf-8");
    });
}

} // namespace psb::gateway
