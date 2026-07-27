#include "gateway_server.h"

#include "gateway_json.h"
#include "grpc_client.h"

#include <httplib.h>

#include <chrono>
#include <filesystem>
#include <fstream>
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

bool authorized(const httplib::Request& req, const GatewayConfig& cfg) {
    if (!cfg.requireApiKey) {
        return true;
    }
    const auto header = req.get_header_value("x-psb-api-key");
    return !cfg.apiKey.empty() && header == cfg.apiKey;
}

void setJson(httplib::Response& res, int status, const std::string& body) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(body, kJsonContentType);
}

uint64_t uintParam(const httplib::Request& req, const char* name, uint64_t fallback) {
    if (!req.has_param(name)) {
        return fallback;
    }
    try {
        return static_cast<uint64_t>(std::stoull(req.get_param_value(name)));
    } catch (const std::exception&) {
        return fallback;
    }
}

size_t sizeParam(const httplib::Request& req, const char* name, size_t fallback) {
    if (!req.has_param(name)) {
        return fallback;
    }
    try {
        return static_cast<size_t>(std::stoull(req.get_param_value(name)));
    } catch (const std::exception&) {
        return fallback;
    }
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
    std::ostringstream out;
    for (const auto& event : events) {
        out << "id: " << event.sequence() << "\n";
        out << "event: psb\n";
        out << "data: " << eventToJson(event) << "\n\n";
    }
    if (events.empty()) {
        out << ": keepalive\n\n";
    }
    return out.str();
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

StaticResponse commandRpcErrorToResponse(grpc::StatusCode code, const std::string& message) {
    switch (code) {
    case grpc::StatusCode::PERMISSION_DENIED:
        return {403, errorToJson(false, message)};
    case grpc::StatusCode::NOT_FOUND:
        return {404, errorToJson(false, message)};
    case grpc::StatusCode::FAILED_PRECONDITION:
        return {409, errorToJson(false, message)};
    case grpc::StatusCode::UNAVAILABLE:
        return {503, errorToJson(false, std::string("psb-svc unavailable: ") + message)};
    default:
        return {500, errorToJson(false, message)};
    }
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

    return std::nullopt;
}

GatewayServer::GatewayServer(GatewayConfig config)
    : m_config(std::move(config)),
      m_server(std::make_unique<httplib::Server>()) {
    installRoutes();
}

GatewayServer::~GatewayServer() {
    stop();
}

bool GatewayServer::start() {
    if (!m_server->bind_to_port(m_config.listenHost, m_config.listenPort)) {
        return false;
    }
    m_thread = std::thread([this]() {
        m_server->listen_after_bind();
    });
    return true;
}

void GatewayServer::stop() {
    if (m_server) {
        m_server->stop();
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void GatewayServer::installRoutes() {
    m_server->Options(".*", [](const httplib::Request&, httplib::Response& res) {
        res.status = 204;
        res.set_header("Access-Control-Allow-Origin", "*");
        res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
        res.set_header("Access-Control-Allow-Headers", "content-type, x-psb-api-key");
    });

    auto readOnly = [this](auto handler) {
        return [this, handler](const httplib::Request& req, httplib::Response& res) {
            res.set_header("Access-Control-Allow-Origin", "*");
            if (!authorized(req, m_config)) {
                setJson(res, 401, errorToJson(false, "unauthorized"));
                return;
            }
            try {
                psb::svc::GrpcClient client(m_config.serviceSocketPath);
                setJson(res, 200, handler(req, client));
            } catch (const std::exception& error) {
                setJson(res, 503, errorToJson(false, std::string("psb-svc unavailable: ") + error.what()));
            }
        };
    };

    m_server->Get("/", [this](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "no-store");
        res.set_content(readIndex(m_config.staticRoot), "text/html; charset=utf-8");
    });
    m_server->Get("/index.html", [this](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "no-store");
        res.set_content(readIndex(m_config.staticRoot), "text/html; charset=utf-8");
    });

    m_server->Get("/api/health", readOnly([](const httplib::Request&, psb::svc::GrpcClient& client) {
        return healthToJson(client.health());
    }));
    m_server->Get("/api/topology", readOnly([](const httplib::Request&, psb::svc::GrpcClient& client) {
        return topologyToJson(client.topology());
    }));
    m_server->Get("/api/snapshot", readOnly([](const httplib::Request&, psb::svc::GrpcClient& client) {
        return snapshotToJson(client.snapshot());
    }));
    m_server->Get("/api/events", readOnly([](const httplib::Request& req, psb::svc::GrpcClient& client) {
        const auto after = uintParam(req, "after", 0);
        const auto limit = sizeParam(req, "limit", 50);
        return eventsToJson(client.events(after, limit, std::chrono::milliseconds(300)));
    }));

    m_server->Get("/api/events/stream", [this](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        res.set_header("Cache-Control", "no-store");
        if (!authorized(req, m_config)) {
            setJson(res, 401, errorToJson(false, "unauthorized"));
            return;
        }
        try {
            psb::svc::GrpcClient client(m_config.serviceSocketPath);
            const auto after = uintParam(req, "after", 0);
            const auto events = client.events(after, 50, std::chrono::milliseconds(1000));
            res.set_content(eventsToSse(events), kSseContentType);
        } catch (const std::exception& error) {
            setJson(res, 503, errorToJson(false, std::string("psb-svc unavailable: ") + error.what()));
        }
    });

    m_server->Post(R"(/api/boards/[^/]+/(connect|reconnect|disconnect))",
                   [this](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        if (!authorized(req, m_config)) {
            setJson(res, 401, errorToJson(false, "unauthorized"));
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            setJson(res, gate.status, gate.body);
            return;
        }
        const auto route = parseWriteRoute(req.method, req.path);
        if (!route) {
            setJson(res, 404, errorToJson(false, "not found"));
            return;
        }
        try {
            psb::svc::GrpcClient client(m_config.serviceSocketPath);
            psb::service::v1::ServiceCommandResponse command;
            switch (route->kind) {
            case GatewayWriteKind::ConnectBoard:
                command = client.connectBoard(route->boardId);
                break;
            case GatewayWriteKind::ReconnectBoard:
                command = client.reconnectBoard(route->boardId);
                break;
            case GatewayWriteKind::DisconnectBoard:
                command = client.disconnectBoard(route->boardId);
                break;
            case GatewayWriteKind::OutputAction:
                setJson(res, 404, errorToJson(false, "not found"));
                return;
            }
            setJson(res, commandStatusToHttp(command), commandToJson(command));
        } catch (const psb::svc::GrpcCommandError& error) {
            const auto response = commandRpcErrorToResponse(error.code(), error.what());
            setJson(res, response.status, response.body);
        } catch (const std::exception& error) {
            setJson(res, 503, errorToJson(false, std::string("psb-svc unavailable: ") + error.what()));
        }
    });

    m_server->Post(R"(/api/boards/[^/]+/channels/[0-9]+/output/(enable|disable|kill|zero))",
                   [this](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        if (!authorized(req, m_config)) {
            setJson(res, 401, errorToJson(false, "unauthorized"));
            return;
        }
        const auto gate = classifyWriteGate(m_config.allowWrites);
        if (gate.status != 0) {
            setJson(res, gate.status, gate.body);
            return;
        }
        const auto route = parseWriteRoute(req.method, req.path);
        if (!route || route->kind != GatewayWriteKind::OutputAction) {
            setJson(res, 404, errorToJson(false, "not found"));
            return;
        }
        try {
            psb::svc::GrpcClient client(m_config.serviceSocketPath);
            const auto command =
                client.sendOutputAction(route->boardId, route->channelIndex, route->outputAction);
            setJson(res, commandStatusToHttp(command), commandToJson(command));
        } catch (const psb::svc::GrpcCommandError& error) {
            const auto response = commandRpcErrorToResponse(error.code(), error.what());
            setJson(res, response.status, response.body);
        } catch (const std::exception& error) {
            setJson(res, 503, errorToJson(false, std::string("psb-svc unavailable: ") + error.what()));
        }
    });

    auto unsupported = [](const httplib::Request& req, httplib::Response& res) {
        const auto response = classifyUnsupportedPath(req.method, req.path);
        setJson(res, response.status, response.body);
    };
    m_server->Post(R"(/api/.*)", unsupported);
    m_server->Put(R"(/api/.*)", unsupported);
    m_server->Patch(R"(/api/.*)", unsupported);
    m_server->Delete(R"(/api/.*)", unsupported);

    m_server->set_error_handler([](const httplib::Request&, httplib::Response& res) {
        if (res.status == 404) {
            setJson(res, 404, errorToJson(false, "not found"));
        }
    });
}

} // namespace psb::gateway
