// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "ui_dispatcher.h"

#include "asset_decompress.h"
#include "embedded_assets.h"
#include "register_map.h"
#include "ui_json.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace psb::ui {

namespace {

int64_t nowEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string toUpperAscii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return out;
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

int hexDigitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::optional<std::string> urlDecode(std::string_view raw, bool plusAsSpace = false) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (plusAsSpace && c == '+') {
            out.push_back(' ');
            continue;
        }
        if (c == '%') {
            if (i + 2 >= raw.size()) {
                return std::nullopt;
            }
            const int hi = hexDigitValue(raw[i + 1]);
            const int lo = hexDigitValue(raw[i + 2]);
            if (hi < 0 || lo < 0) {
                return std::nullopt;
            }
            const unsigned char decoded = static_cast<unsigned char>((hi << 4) | lo);
            if (decoded == '\0') {
                return std::nullopt;
            }
            out.push_back(static_cast<char>(decoded));
            i += 2;
            continue;
        }
        out.push_back(c);
    }
    return out;
}

void parseQueryString(std::string_view qs, std::map<std::string, std::string>& queryOut) {
    size_t pos = 0;
    while (pos < qs.size()) {
        size_t amp = qs.find('&', pos);
        if (amp == std::string_view::npos) {
            amp = qs.size();
        }
        const std::string_view pair = qs.substr(pos, amp - pos);
        if (!pair.empty()) {
            const size_t eq = pair.find('=');
            const std::string_view rawKey = (eq == std::string_view::npos) ? pair : pair.substr(0, eq);
            const std::string_view rawVal =
                (eq == std::string_view::npos) ? std::string_view{} : pair.substr(eq + 1);
            const auto key = urlDecode(rawKey, true);
            const auto val = urlDecode(rawVal, true);
            if (key.has_value() && !key->empty() && val.has_value()) {
                queryOut.try_emplace(*key, *val);
            }
        }
        pos = amp + 1;
    }
}

bool splitAndDecodePath(std::string_view path, std::vector<std::string>& segmentsOut) {
    segmentsOut.clear();
    size_t pos = 0;
    while (pos < path.size()) {
        while (pos < path.size() && path[pos] == '/') {
            ++pos;
        }
        if (pos >= path.size()) {
            break;
        }
        size_t next = path.find('/', pos);
        if (next == std::string_view::npos) {
            next = path.size();
        }
        const auto decoded = urlDecode(path.substr(pos, next - pos), false);
        if (!decoded.has_value()) {
            return false;
        }
        segmentsOut.push_back(*decoded);
        pos = next;
    }
    return true;
}

bool isJsonIntegral(const Json::Value& val) {
    return !val.isBool() && val.isIntegral();
}

bool isJsonNumeric(const Json::Value& val) {
    return !val.isBool() && val.isNumeric();
}

UiResponse jsonResp(int status, const std::string& jsonBody) {
    UiResponse res;
    res.status = status;
    res.contentType = "application/json; charset=utf-8";
    res.body = jsonBody;
    res.headers["Cache-Control"] = "no-store";
    return res;
}

UiResponse jsonResp(int status, const Json::Value& value) {
    return jsonResp(status, serializeJson(value));
}

UiResponse errorResp(int status, const std::string& msg) {
    return jsonResp(status, errorToJsonValue(msg));
}

UiResponse corsOptionsResp() {
    UiResponse res;
    res.status = 204;
    res.contentType = "text/plain; charset=utf-8";
    res.headers["Access-Control-Allow-Methods"] = "GET, POST, PUT, PATCH, DELETE, OPTIONS";
    res.headers["Access-Control-Allow-Headers"] =
        "Content-Type, X-PSB-API-Key, X-PSB-Lease-Id, X-PSB-Participant-Id";
    return res;
}

bool isMutatingHttpMethod(std::string_view method) {
    return method == "POST" || method == "PUT" || method == "PATCH" || method == "DELETE";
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
    if (rest.empty()) {
        return std::nullopt;
    }
    if (rest.find_first_of("/?#@ \t\r\n") != std::string_view::npos) {
        return std::nullopt;
    }
    return std::string(rest);
}

bool isTrustedOrigin(std::string_view origin,
                     const UiRequest& req,
                     const UiDispatcherConfig& cfg) {
    const std::string lowerOrigin = toLowerAscii(origin);
    for (const auto& allowed : cfg.allowedCorsOrigins) {
        if (!allowed.empty() && toLowerAscii(allowed) == lowerOrigin) {
            return true;
        }
    }
    if (cfg.isDesktopWebView) {
        if (lowerOrigin == "null" || lowerOrigin == "psb://app" ||
            lowerOrigin == "https://psb.local" || lowerOrigin == "http://psb.local") {
            return true;
        }
    }
    const auto authority = extractHttpOriginAuthority(origin);
    const std::string host = toLowerAscii(req.headerValue("host"));
    if (authority.has_value() && !host.empty() && *authority == host) {
        return true;
    }
    return false;
}

int64_t queryInt64(const UiRequest& req, std::string_view name, int64_t fallback) {
    const auto val = req.findQuery(name);
    if (!val.has_value() || val->empty()) {
        return fallback;
    }
    try {
        size_t pos = 0;
        const int64_t parsed = std::stoll(*val, &pos);
        if (pos != val->size()) {
            return fallback;
        }
        return parsed;
    } catch (const std::exception&) {
        return fallback;
    }
}

uint64_t queryUint64(const UiRequest& req, std::string_view name, uint64_t fallback) {
    const auto val = req.findQuery(name);
    if (!val.has_value() || val->empty()) {
        return fallback;
    }
    try {
        size_t pos = 0;
        const uint64_t parsed = std::stoull(*val, &pos);
        if (pos != val->size()) {
            return fallback;
        }
        return parsed;
    } catch (const std::exception&) {
        return fallback;
    }
}

int queryInt(const UiRequest& req, std::string_view name, int fallback) {
    return static_cast<int>(queryInt64(req, name, fallback));
}

bool parseChannelIndex(const std::string& s, int& out) {
    if (s.empty()) {
        return false;
    }
    for (const char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    try {
        size_t pos = 0;
        const int v = std::stoi(s, &pos);
        if (pos != s.size() || v < 0 || v > 64) {
            return false;
        }
        out = v;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool isLeaseRejectionMessage(const std::string& msg) {
    return msg.find("lease") != std::string::npos;
}

int commandStatusToHttp(const psb::svc::ServiceCommandResult& res) {
    switch (res.status) {
        case psb::svc::ServiceCommandStatus::Completed: return 200;
        case psb::svc::ServiceCommandStatus::Rejected:
            return isLeaseRejectionMessage(res.message) ? 409 : 403;
        case psb::svc::ServiceCommandStatus::NotFound: return 404;
        case psb::svc::ServiceCommandStatus::Failed:   return 502;
    }
    return 500;
}

int topologyCommandStatusToHttp(const psb::svc::ServiceCommandResult& res) {
    switch (res.status) {
        case psb::svc::ServiceCommandStatus::Completed: return 200;
        case psb::svc::ServiceCommandStatus::Rejected:
            return isLeaseRejectionMessage(res.message) ? 409 : 403;
        case psb::svc::ServiceCommandStatus::NotFound: return 404;
        case psb::svc::ServiceCommandStatus::Failed:
            if (!res.accepted) {
                if (res.message.find("not found") != std::string::npos) {
                    return 404;
                }
                if (res.message.find("already") != std::string::npos ||
                    res.message.find("different baud rate") != std::string::npos ||
                    res.message.find("topology changed") != std::string::npos) {
                    return 409;
                }
                return 400;
            }
            return 500;
    }
    return 500;
}

std::string sanitizeFilenameComponent(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? std::string("board") : out;
}

bool isBinaryMimeType(std::string_view mime) {
    return mime.rfind("image/png", 0) == 0 ||
           mime.rfind("image/x-icon", 0) == 0 ||
           mime.rfind("font/", 0) == 0 ||
           mime.rfind("application/octet-stream", 0) == 0 ||
           mime.rfind("application/x-sqlite3", 0) == 0;
}

std::string extractApiKey(const UiRequest& req) {
    if (auto hdr = req.findHeader("x-psb-api-key"); hdr.has_value() && !hdr->empty()) {
        return *hdr;
    }
    if (auto q = req.findQuery("api_key"); q.has_value() && !q->empty()) {
        return *q;
    }
    return {};
}

psb::svc::ServiceRequestContext buildServiceContext(const UiAuthStatus& auth,
                                                    const UiRequest& req,
                                                    const std::string& expectedLeaseId) {
    psb::svc::ServiceRequestContext ctx;
    if (auth.authRequired) {
        ctx.location = psb::svc::ServiceClientLocation::Remote;
        ctx.clientKind = "gateway";
    } else {
        ctx.location = req.peerIsLocal ? psb::svc::ServiceClientLocation::Local
                                       : psb::svc::ServiceClientLocation::Remote;
        ctx.clientKind = "psb-ui";
    }
    ctx.operation = psb::svc::ServiceOperationKind::MutatingCommand;
    ctx.clientIdentity = "ui:" + auth.operatorIdentity.id;
    ctx.operatorId = auth.operatorIdentity.id;
    ctx.operatorDisplayName = auth.operatorIdentity.displayName;
    ctx.credentialType = psb::svc::toString(auth.operatorIdentity.credentialType);
    ctx.roles.reserve(auth.operatorIdentity.roles.size());
    for (const auto role : auth.operatorIdentity.roles) {
        ctx.roles.emplace_back(psb::svc::toString(role));
    }
    ctx.expectedLeaseId = expectedLeaseId;
    return ctx;
}

struct LeaseExtractionResult {
    bool ok = true;
    int errorStatus = 0;
    std::string errorMessage;
    std::string expectedLeaseId;
    std::string participantId;
};

LeaseExtractionResult extractLeaseFields(const UiRequest& req,
                                         const Json::Value* bodyObj,
                                         const psb::svc::OperatorIdentity& identity) {
    LeaseExtractionResult out;
    const std::string hdrLease = req.headerValue("x-psb-lease-id");
    std::string bodyLease;
    bool hasBodyLease = false;

    if (bodyObj != nullptr && bodyObj->isObject()) {
        if (bodyObj->isMember("expectedLeaseId")) {
            const auto& fld = (*bodyObj)["expectedLeaseId"];
            if (!fld.isString() || fld.asString().empty()) {
                out.ok = false;
                out.errorStatus = 409;
                out.errorMessage = "lease precondition failed: expectedLeaseId must be a non-empty string";
                return out;
            }
            bodyLease = fld.asString();
            hasBodyLease = true;
        }
        if (bodyObj->isMember("participantId") && (*bodyObj)["participantId"].isString() &&
            !(*bodyObj)["participantId"].asString().empty()) {
            out.participantId = (*bodyObj)["participantId"].asString();
        }
    }

    if (hasBodyLease && !hdrLease.empty() && bodyLease != hdrLease) {
        out.ok = false;
        out.errorStatus = 409;
        out.errorMessage = "lease precondition failed: conflicting lease IDs";
        return out;
    }

    out.expectedLeaseId = hasBodyLease ? bodyLease : hdrLease;
    if (out.participantId.empty()) {
        out.participantId = req.headerValue("x-psb-participant-id");
    }
    if (out.participantId.empty()) {
        out.participantId = identity.id.empty() ? std::string("local-operator") : identity.id;
    }
    return out;
}

UiResponse serveStaticOrEmbedded(const UiRequest& req,
                                 const std::string& path,
                                 const std::string& staticDir) {
    if (path.find("..") != std::string::npos) {
        return errorResp(400, "invalid path");
    }
    const bool isHead = (req.method == "HEAD");
    std::string effectivePath = path;
    if (effectivePath.empty() || effectivePath == "/") {
        effectivePath = "/index.html";
    }

    if (!staticDir.empty()) {
        const std::string rel = effectivePath.substr(1);
        std::error_code ec;
        const auto root = std::filesystem::weakly_canonical(std::filesystem::path(staticDir), ec);
        const auto candidate = std::filesystem::weakly_canonical(root / rel, ec);
        if (!ec) {
            const auto rootStr = root.string();
            const auto candStr = candidate.string();
            const bool insideRoot =
                candStr.size() > rootStr.size() &&
                candStr.rfind(rootStr, 0) == 0 &&
                (rootStr.back() == '/' || rootStr.back() == '\\' ||
                 candStr[rootStr.size()] == '/' || candStr[rootStr.size()] == '\\');
            if (insideRoot && std::filesystem::is_regular_file(candidate, ec)) {
                UiResponse res;
                res.status = 200;
                res.contentType = guessMimeType(effectivePath);
                res.headers["Cache-Control"] = "no-cache";
                res.isBinary = isBinaryMimeType(res.contentType);
                if (!isHead) {
                    std::ifstream ifs(candidate, std::ios::binary);
                    std::ostringstream oss;
                    oss << ifs.rdbuf();
                    res.body = oss.str();
                }
                return res;
            }
        }
    }

    const EmbeddedAsset* asset = findEmbeddedAsset(effectivePath);
    if (!asset) {
        UiResponse res;
        res.status = 404;
        res.contentType = "text/plain; charset=utf-8";
        res.body = "not found";
        return res;
    }

    const std::string ifNoneMatch = req.headerValue("if-none-match");
    if (!ifNoneMatch.empty() && ifNoneMatch == asset->etag) {
        UiResponse res;
        res.status = 304;
        res.contentType = asset->contentType;
        res.headers["ETag"] = asset->etag;
        return res;
    }

    const std::string acceptEnc = toLowerAscii(req.headerValue("accept-encoding"));
    const bool acceptsGzip = (acceptEnc.find("gzip") != std::string::npos);

    UiResponse res;
    res.status = 200;
    res.contentType = asset->contentType;
    res.headers["ETag"] = asset->etag;
    res.headers["Vary"] = "Accept-Encoding";
    if (effectivePath.rfind("/assets/", 0) == 0) {
        res.headers["Cache-Control"] = "public, max-age=31536000, immutable";
    } else {
        res.headers["Cache-Control"] = "no-cache";
    }

    if (acceptsGzip) {
        res.headers["Content-Encoding"] = "gzip";
        res.isBinary = true;
        if (!isHead) {
            res.body.assign(reinterpret_cast<const char*>(asset->gzipData), asset->gzipSize);
        }
    } else {
        res.isBinary = isBinaryMimeType(res.contentType);
        if (!isHead) {
            if (!gunzipAssetBytes(asset->gzipData, asset->gzipSize, res.body)) {
                return errorResp(500, "failed to inflate embedded asset");
            }
        }
    }
    return res;
}

} // namespace

PsbUiDispatcher::PsbUiDispatcher(IPsbUiBackend& backend, UiDispatcherConfig config)
    : m_backend(backend),
      m_config(std::move(config)) {}

UiResponse PsbUiDispatcher::dispatch(const UiRequest& rawReq) const {
    const std::string method = toUpperAscii(rawReq.method.empty() ? "GET" : rawReq.method);
    const bool mutatingOrOptions = isMutatingHttpMethod(method) || method == "OPTIONS";
    const auto originOpt = rawReq.findHeader("origin");
    const bool hasOrigin = originOpt.has_value() && !originOpt->empty();
    bool trustedOrigin = false;

    if (!hasOrigin) {
        if (mutatingOrOptions &&
            toLowerAscii(rawReq.headerValue("sec-fetch-site")) == "cross-site") {
            return errorResp(403, "cross-origin request blocked");
        }
    } else {
        trustedOrigin = isTrustedOrigin(*originOpt, rawReq, m_config);
        if (!trustedOrigin && mutatingOrOptions) {
            return errorResp(403, "cross-origin request blocked");
        }
    }

    UiResponse res = dispatchInner(rawReq);
    if (trustedOrigin && hasOrigin) {
        res.headers["Access-Control-Allow-Origin"] = *originOpt;
        res.headers["Vary"] = "Origin";
    }
    return res;
}

UiResponse PsbUiDispatcher::dispatchInner(const UiRequest& rawReq) const {
    UiRequest req = rawReq;
    req.method = toUpperAscii(rawReq.method.empty() ? "GET" : rawReq.method);

    std::string path = rawReq.path.empty() ? "/" : rawReq.path;
    const auto qPos = path.find('?');
    if (qPos != std::string::npos) {
        parseQueryString(std::string_view(path).substr(qPos + 1), req.query);
        path = path.substr(0, qPos);
    }
    req.path = path;

    if (req.method == "OPTIONS") {
        return corsOptionsResp();
    }

    // Calibration routes remain permanently disabled through UI/gateway paths.
    if (path.rfind("/api/calibration", 0) == 0) {
        return errorResp(501, "calibration is permanently unsupported");
    }

    std::vector<std::string> segs;
    if (!splitAndDecodePath(path, segs)) {
        return errorResp(400, "invalid URL encoding");
    }

    // Static / embedded web UI routes (always public so browsers can load login UI).
    if ((req.method == "GET" || req.method == "HEAD") &&
        (path == "/" || path == "/index.html" || (!segs.empty() && segs[0] == "assets"))) {
        return serveStaticOrEmbedded(req, path, m_config.staticDir);
    }

    const std::string apiKey = extractApiKey(req);
    const UiAuthStatus auth = m_backend.authStatus(apiKey, req.peerIsLocal);

    // GET /api/auth/status is always callable so clients can discover auth requirements.
    if (req.method == "GET" && path == "/api/auth/status") {
        if (!auth.authRequired || auth.authenticated) {
            const auto lease = m_backend.writeLeaseStatus();
            return jsonResp(200, authStatusToJson(auth, &lease));
        }
        return jsonResp(200, authStatusToJson(auth, nullptr));
    }

    // GET /api/me requires authentication when auth is enabled.
    if (req.method == "GET" && path == "/api/me") {
        if (!auth.authenticated) {
            return errorResp(401, "unauthorized");
        }
        return jsonResp(200, meToJson(auth.operatorIdentity));
    }

    // All remaining /api/* and /metrics routes require valid authentication when enabled.
    const bool isApiOrMetrics = (path.rfind("/api/", 0) == 0 || path == "/api" || path == "/metrics");
    if (!isApiOrMetrics) {
        UiResponse res;
        res.status = 404;
        res.contentType = "text/plain; charset=utf-8";
        res.body = "not found";
        return res;
    }

    if (!auth.authenticated) {
        return errorResp(401, "unauthorized");
    }

    // Read-only routes
    if (req.method == "GET") {
        if (!auth.canRead) {
            return errorResp(403, "forbidden");
        }

        if (path == "/metrics") {
            UiResponse res;
            res.status = 200;
            res.contentType = "text/plain; version=0.0.4; charset=utf-8";
            res.headers["Cache-Control"] = "no-store";
            res.body = m_backend.formatMetrics();
            return res;
        }

        if (path == "/api/health") {
            return jsonResp(200, healthToJsonValue(m_backend.health()));
        }

        if (path == "/api/storage/influx") {
            Json::Value v(Json::objectValue);
            v["ok"] = true;
            v["config"] = influxConfigToJsonValue(m_backend.getInfluxConfig());
            v["status"] = influxStatusToJsonValue(m_backend.influxStatus());
            return jsonResp(200, v);
        }

        if (path == "/api/snapshot") {
            const auto snap = m_backend.snapshot();
            const auto topo = m_backend.topologyConfig();
            const auto influx = m_backend.influxStatus();
            return jsonResp(200, snapshotToJson(snap, nowEpochMs(), influx, &topo));
        }

        if (path == "/api/bootstrap") {
            const auto snap = m_backend.snapshot();
            const auto topo = m_backend.topologyConfig();
            const auto influx = m_backend.influxStatus();
            const auto lease = m_backend.writeLeaseStatus();
            return jsonResp(200, bootstrapToJson(snap, nowEpochMs(), influx, &topo, auth, lease));
        }

        if (path == "/api/lease" || path == "/api/write-lease") {
            return jsonResp(200, writeLeaseToJson(m_backend.writeLeaseStatus()));
        }

        if (path == "/api/history/series") {
            const std::string board = req.queryParam("board");
            if (board.empty()) {
                return errorResp(400, "board parameter is required");
            }
            const int ch = queryInt(req, "ch", 0);
            const int64_t nowMs = nowEpochMs();
            const int64_t toMs = queryInt64(req, "to", nowMs);
            const int64_t fromMs = queryInt64(req, "from", toMs - 3600LL * 1000LL);
            const int buckets = queryInt(req, "buckets", 1000);
            return jsonResp(200, seriesToJsonValue(m_backend.querySeries(board, ch, fromMs, toMs, buckets)));
        }

        if (path == "/api/history/histogram") {
            const std::string board = req.queryParam("board");
            if (board.empty()) {
                return errorResp(400, "board parameter is required");
            }
            const int ch = queryInt(req, "ch", 0);
            const int64_t nowMs = nowEpochMs();
            const int64_t toMs = queryInt64(req, "to", nowMs);
            const int64_t fromMs = queryInt64(req, "from", toMs - 3600LL * 1000LL);
            const int bins = queryInt(req, "bins", 40);
            return jsonResp(200, histogramToJsonValue(m_backend.queryHistogram(board, ch, fromMs, toMs, bins)));
        }

        if (path == "/api/history/search") {
            const std::string board = req.queryParam("board");
            const int ch = queryInt(req, "ch", 0);
            const std::string kind = req.queryParam("kind");
            const int64_t nowMs = nowEpochMs();
            const int64_t toMs = queryInt64(req, "to", nowMs);
            const int64_t fromMs = queryInt64(req, "from", toMs - 24LL * 3600LL * 1000LL);
            const int iThresh = queryInt(req, "i_threshold_raw", 50);
            const int vErrThresh = queryInt(req, "v_err_threshold_raw", 20);
            const std::string q = req.queryParam("q");
            const int limit = queryInt(req, "limit", 100);
            return jsonResp(200, episodesToJsonValue(m_backend.searchEpisodes(
                                     board, ch, kind, fromMs, toMs, iThresh, vErrThresh, q, limit)));
        }

        if (path == "/api/events") {
            const bool hasAfter = req.findQuery("after").has_value();
            const bool hasRange =
                req.findQuery("from").has_value() || req.findQuery("to").has_value();
            if (hasAfter && !hasRange) {
                const uint64_t after = queryUint64(req, "after", 0);
                const int limit = std::max(1, queryInt(req, "limit", 50));
                const auto replay = m_backend.eventsAfter(after);
                if (replay.status == psb::svc::EventReplayStatus::OutOfRange) {
                    return errorResp(409, "requested event sequence is out of range");
                }
                Json::Value v(Json::objectValue);
                v["ok"] = true;
                Json::Value arr(Json::arrayValue);
                const size_t count =
                    std::min<size_t>(replay.events.size(), static_cast<size_t>(limit));
                for (size_t i = 0; i < count; ++i) {
                    arr.append(serviceEventToJsonValue(replay.events[i]));
                }
                v["events"] = std::move(arr);
                return jsonResp(200, v);
            }

            const int64_t nowMs = nowEpochMs();
            const int64_t toMs = queryInt64(req, "to", nowMs);
            const int64_t fromMs = queryInt64(req, "from", 0);
            const int limit = queryInt(req, "limit", 200);
            return jsonResp(200, storedEventsToJsonValue(m_backend.queryEvents(fromMs, toMs, limit)));
        }

        if (path == "/api/export/csv") {
            const std::string board = req.queryParam("board");
            if (board.empty()) {
                return errorResp(400, "board parameter is required");
            }
            const int ch = queryInt(req, "ch", 0);
            const int64_t nowMs = nowEpochMs();
            const int64_t toMs = queryInt64(req, "to", nowMs);
            const int64_t fromMs = queryInt64(req, "from", toMs - 24LL * 3600LL * 1000LL);

            UiResponse res;
            res.status = 200;
            res.contentType = "text/csv; charset=utf-8";
            res.headers["Content-Disposition"] = "attachment; filename=\"psb_" +
                                                 sanitizeFilenameComponent(board) + "_ch" +
                                                 std::to_string(ch) + ".csv\"";
            res.headers["Cache-Control"] = "no-store";
            res.body = m_backend.exportCsv(board, ch, fromMs, toMs);
            return res;
        }

        if (path == "/api/export/sqlite") {
            std::string bytes;
            std::string err;
            if (!m_backend.exportSqliteSnapshot(bytes, err)) {
                return errorResp(500, "SQLite snapshot backup failed: " + err);
            }
            UiResponse res;
            res.status = 200;
            res.contentType = "application/x-sqlite3";
            res.headers["Content-Disposition"] =
                "attachment; filename=\"psb_monitor_snapshot.sqlite\"";
            res.headers["Cache-Control"] = "no-store";
            res.isBinary = true;
            res.body = std::move(bytes);
            return res;
        }

        if (path == "/api/export/topology.toml") {
            UiResponse res;
            res.status = 200;
            res.contentType = "application/toml; charset=utf-8";
            res.headers["Content-Disposition"] = "attachment; filename=\"topology.toml\"";
            res.headers["Cache-Control"] = "no-store";
            res.body = m_backend.topologyConfig().toTomlString();
            return res;
        }

        if (path == "/api/serial/ports") {
            const auto ports = m_backend.listSerialPorts();
            auto bauds = m_backend.availableBaudRates();
            if (bauds.empty()) {
                bauds = psb::svc::ServiceRuntime::availableBaudRates();
            }
            return jsonResp(200, serialPortsToJsonValue(ports, bauds));
        }

        if (path == "/api/topology") {
            const auto snap = m_backend.snapshot();
            const auto topo = m_backend.topologyConfig();
            const std::string topoPath =
                !snap.topologyPath.empty() ? snap.topologyPath : m_backend.topologyPath();
            return jsonResp(200, topologyToJsonValue(topo, topoPath, snap.topologyRevision));
        }

        return errorResp(404, "not found");
    }

    // Mutating routes require write permission.
    const bool isMutatingMethod =
        (req.method == "POST" || req.method == "PUT" || req.method == "PATCH" || req.method == "DELETE");
    if (!isMutatingMethod) {
        return errorResp(405, "method not allowed");
    }
    if (!auth.allowWrites) {
        return errorResp(403, "write operations are disabled");
    }
    if (!auth.canWrite) {
        return errorResp(403, "forbidden");
    }

    // Parse JSON body up front when Content-Type is not application/toml.
    const std::string contentTypeLower = toLowerAscii(req.headerValue("content-type"));
    const bool isTomlBody =
        (req.method == "PUT" && path == "/api/topology" &&
         contentTypeLower.find("application/toml") != std::string::npos);

    Json::Value jsonBody(Json::objectValue);
    bool hasValidJsonBody = false;
    std::string jsonParseErr;
    if (!isTomlBody) {
        hasValidJsonBody = parseJsonObject(req.body, jsonBody, &jsonParseErr);
    }

    auto makeBaseMutationReq = [&]() -> UiMutationRequest {
        UiMutationRequest m;
        m.apiKey = apiKey;
        m.operatorIdentity = auth.operatorIdentity;
        m.peerIsLocal = req.peerIsLocal;
        m.clientIdentity = "ui:" + auth.operatorIdentity.id;
        return m;
    };

    // 1. Lease management routes (POST /api/lease/* & /api/write-lease/*)
    if (req.method == "POST" && segs.size() == 3 && segs[0] == "api" &&
        (segs[1] == "lease" || segs[1] == "write-lease")) {
        if (!hasValidJsonBody) {
            return errorResp(400, jsonParseErr);
        }
        const auto& action = segs[2];
        const auto leaseFields = extractLeaseFields(req, &jsonBody, auth.operatorIdentity);
        if (!leaseFields.ok && action != "release" && action != "close") {
            return errorResp(leaseFields.errorStatus, leaseFields.errorMessage);
        }

        UiMutationRequest m = makeBaseMutationReq();
        m.expectedLeaseId = leaseFields.expectedLeaseId;
        m.participantId = leaseFields.participantId;

        if (action == "acquire") {
            if (auth.authRequired &&
                auth.operatorIdentity.credentialType == psb::svc::CredentialType::Shared &&
                !auth.allowSharedWriteLease) {
                return errorResp(403, "shared credentials cannot acquire or renew write leases");
            }
            const auto res = m_backend.acquireWriteLease(m);
            return jsonResp(res.ok ? 200 : 409, writeLeaseToJson(res));
        }
        if (action == "renew") {
            if (auth.authRequired &&
                auth.operatorIdentity.credentialType == psb::svc::CredentialType::Shared &&
                !auth.allowSharedWriteLease) {
                return errorResp(403, "shared credentials cannot acquire or renew write leases");
            }
            if (m.expectedLeaseId.empty()) {
                return errorResp(409, "lease precondition failed: expectedLeaseId is required");
            }
            const auto res = m_backend.renewWriteLease(m);
            return jsonResp(res.ok ? 200 : 409, writeLeaseToJson(res));
        }
        if (action == "release") {
            const auto res = m_backend.releaseWriteLease(m);
            return jsonResp(res.ok ? 200 : 409, writeLeaseToJson(res));
        }
        if (action == "close") {
            const auto res = m_backend.closeWriteLeaseParticipant(m);
            return jsonResp(res.ok ? 200 : 409, writeLeaseToJson(res));
        }
        if (action == "force-acquire") {
            if (!auth.canForceLease) {
                return errorResp(403, "admin role required");
            }
            std::string reason;
            if (jsonBody.isMember("reason") && jsonBody["reason"].isString()) {
                reason = jsonBody["reason"].asString();
            }
            const auto res = m_backend.forceAcquireWriteLease(m, reason);
            return jsonResp(res.ok ? 200 : 409, writeLeaseToJson(res));
        }
        if (action == "force-release") {
            if (!auth.canForceLease) {
                return errorResp(403, "admin role required");
            }
            std::string reason;
            if (jsonBody.isMember("reason") && jsonBody["reason"].isString()) {
                reason = jsonBody["reason"].asString();
            }
            const auto res = m_backend.forceReleaseWriteLease(m, reason);
            return jsonResp(res.ok ? 200 : 409, writeLeaseToJson(res));
        }
        return errorResp(404, "not found");
    }

    // 2. Lease-exempt emergency all-off routes (POST /api/hv/all-off & POST /api/safety/all-off)
    if (req.method == "POST" && (path == "/api/hv/all-off" || path == "/api/safety/all-off")) {
        if (!hasValidJsonBody) {
            return errorResp(400, jsonParseErr);
        }
        bool immediate = (path == "/api/safety/all-off");
        std::string boardId;
        std::string groupId;
        if (jsonBody.isMember("immediate")) {
            if (!jsonBody["immediate"].isBool()) {
                return errorResp(400, "immediate must be a boolean");
            }
            immediate = jsonBody["immediate"].asBool();
        }
        if (jsonBody.isMember("boardId") && jsonBody["boardId"].isString()) {
            boardId = jsonBody["boardId"].asString();
        }
        if (jsonBody.isMember("groupId") && jsonBody["groupId"].isString()) {
            groupId = jsonBody["groupId"].asString();
        }

        const auto ctx = buildServiceContext(auth, req, "");
        const auto items = m_backend.allOutputsOff(immediate, boardId, groupId, ctx);
        if (items.size() == 1 && items[0].channelIndex == -1 &&
            items[0].result.status == psb::svc::ServiceCommandStatus::Rejected) {
            return errorResp(403, items[0].result.message);
        }
        if (items.size() == 1 && items[0].channelIndex == -1 &&
            items[0].result.status == psb::svc::ServiceCommandStatus::NotFound) {
            return errorResp(404, items[0].result.message);
        }

        Json::Value v(Json::objectValue);
        bool allOk = true;
        Json::Value arr(Json::arrayValue);
        for (const auto& item : items) {
            Json::Value iv = commandResultToJsonValue(item.result);
            iv["boardId"] = item.boardId;
            iv["ch"] = item.channelIndex;
            if (item.result.status != psb::svc::ServiceCommandStatus::Completed) {
                allOk = false;
            }
            arr.append(std::move(iv));
        }
        v["ok"] = allOk;
        v["immediate"] = immediate;
        v["results"] = std::move(arr);
        return jsonResp(200, v);
    }

    // Helper: enforce/auto-acquire write lease when authRequired == true BEFORE mutating.
    auto ensureWriteLease = [&](UiMutationRequest& outReq, UiResponse& errResp) -> bool {
        const auto fields = extractLeaseFields(req, isTomlBody ? nullptr : &jsonBody, auth.operatorIdentity);
        if (!fields.ok) {
            errResp = errorResp(fields.errorStatus, fields.errorMessage);
            return false;
        }
        outReq = makeBaseMutationReq();
        outReq.expectedLeaseId = fields.expectedLeaseId;
        outReq.participantId = fields.participantId;

        if (!auth.authRequired) {
            return true;
        }

        const auto currentLease = m_backend.writeLeaseStatus();
        if (!outReq.expectedLeaseId.empty()) {
            if (!currentLease.held) {
                errResp = jsonResp(
                    409,
                    writeLeaseToJsonValue(false, "write lease required", currentLease));
                return false;
            }
            if (currentLease.ownerId != auth.operatorIdentity.id) {
                errResp = jsonResp(
                    409,
                    writeLeaseToJsonValue(false, "lease held by another operator", currentLease));
                return false;
            }
            if (currentLease.leaseId != outReq.expectedLeaseId) {
                errResp = jsonResp(
                    409,
                    writeLeaseToJsonValue(false, "lease precondition failed", currentLease));
                return false;
            }
            return true;
        }

        if (currentLease.held) {
            const std::string msg = (currentLease.ownerId != auth.operatorIdentity.id)
                ? "lease held by another operator"
                : "write lease already held; expectedLeaseId required";
            errResp = jsonResp(409, writeLeaseToJsonValue(false, msg, currentLease));
            return false;
        }

        if (auth.operatorIdentity.credentialType == psb::svc::CredentialType::Shared &&
            !auth.allowSharedWriteLease) {
            errResp = errorResp(403, "shared credentials cannot acquire or renew write leases");
            return false;
        }

        const auto acq = m_backend.acquireWriteLease(outReq);
        if (!acq.ok) {
            errResp = jsonResp(409, writeLeaseToJson(acq));
            return false;
        }
        outReq.expectedLeaseId = acq.state.leaseId;
        return true;
    };

    if (!isTomlBody && !hasValidJsonBody) {
        return errorResp(400, jsonParseErr);
    }

    // 3. Storage routes
    if (req.method == "POST" && path == "/api/storage/retention") {
        const bool hasRaw = jsonBody.isMember("rawRetentionDays");
        const bool hasRollup = jsonBody.isMember("rollupRetentionDays");
        if (!hasRaw && !hasRollup) {
            return errorResp(400, "rawRetentionDays or rollupRetentionDays integer field is required");
        }
        psb::store::RetentionConfig nextCfg = m_backend.getRetentionConfig();
        if (hasRaw) {
            if (!isJsonIntegral(jsonBody["rawRetentionDays"])) {
                return errorResp(400, "rawRetentionDays must be an integer");
            }
            nextCfg.rawRetentionDays = static_cast<int>(jsonBody["rawRetentionDays"].asInt64());
        }
        if (hasRollup) {
            if (!isJsonIntegral(jsonBody["rollupRetentionDays"])) {
                return errorResp(400, "rollupRetentionDays must be an integer");
            }
            nextCfg.rollupRetentionDays = static_cast<int>(jsonBody["rollupRetentionDays"].asInt64());
        }

        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }
        std::string err;
        if (!m_backend.setRetentionConfig(nextCfg, mutReq, err)) {
            return errorResp(400, err);
        }
        Json::Value v(Json::objectValue);
        v["ok"] = true;
        v["retention"] = retentionStatusToJsonValue(m_backend.getRetentionConfig(),
                                                    m_backend.lastPruneResult());
        return jsonResp(200, v);
    }

    if (req.method == "POST" && path == "/api/storage/prune") {
        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }
        const auto res = m_backend.pruneStorageNow(mutReq);
        const auto h = m_backend.health();
        return jsonResp(200, pruneResultToJsonValue(res, h.dbSizeBytes, h.sampleCount));
    }

    if (req.method == "POST" && path == "/api/storage/influx") {
        const UiInfluxConfig cur = m_backend.getInfluxConfig();
        UiInfluxConfigUpdate nextCfg;
        nextCfg.enabled = cur.enabled;
        nextCfg.url = cur.url;
        nextCfg.org = cur.org;
        nextCfg.bucket = cur.bucket;
        nextCfg.batchSize = cur.batchSize;
        nextCfg.intervalMs = cur.intervalMs;
        nextCfg.requestTimeoutSec = cur.requestTimeoutSec;
        nextCfg.persist = true;

        if (jsonBody.isMember("enabled")) {
            if (!jsonBody["enabled"].isBool()) {
                return errorResp(400, "enabled must be a boolean");
            }
            nextCfg.enabled = jsonBody["enabled"].asBool();
        }
        if (jsonBody.isMember("url")) {
            if (!jsonBody["url"].isString()) {
                return errorResp(400, "url must be a string");
            }
            nextCfg.url = jsonBody["url"].asString();
        }
        if (jsonBody.isMember("org")) {
            if (!jsonBody["org"].isString()) {
                return errorResp(400, "org must be a string");
            }
            nextCfg.org = jsonBody["org"].asString();
        }
        if (jsonBody.isMember("bucket")) {
            if (!jsonBody["bucket"].isString()) {
                return errorResp(400, "bucket must be a string");
            }
            nextCfg.bucket = jsonBody["bucket"].asString();
        }
        if (jsonBody.isMember("clearToken")) {
            if (!jsonBody["clearToken"].isBool()) {
                return errorResp(400, "clearToken must be a boolean");
            }
            if (jsonBody["clearToken"].asBool()) {
                nextCfg.updateToken = true;
                nextCfg.token.clear();
            }
        }
        if (jsonBody.isMember("token")) {
            if (!jsonBody["token"].isString()) {
                return errorResp(400, "token must be a string");
            }
            const std::string tok = jsonBody["token"].asString();
            if (!tok.empty()) {
                nextCfg.updateToken = true;
                nextCfg.token = tok;
            }
        }
        if (jsonBody.isMember("batchSize")) {
            if (!isJsonIntegral(jsonBody["batchSize"])) {
                return errorResp(400, "batchSize must be an integer");
            }
            nextCfg.batchSize = static_cast<int>(jsonBody["batchSize"].asInt64());
        }
        if (jsonBody.isMember("intervalMs")) {
            if (!isJsonIntegral(jsonBody["intervalMs"])) {
                return errorResp(400, "intervalMs must be an integer");
            }
            nextCfg.intervalMs = static_cast<int>(jsonBody["intervalMs"].asInt64());
        }
        if (jsonBody.isMember("requestTimeoutSec")) {
            if (!isJsonNumeric(jsonBody["requestTimeoutSec"])) {
                return errorResp(400, "requestTimeoutSec must be a number");
            }
            nextCfg.requestTimeoutSec = jsonBody["requestTimeoutSec"].asDouble();
        }
        if (jsonBody.isMember("persist")) {
            if (!jsonBody["persist"].isBool()) {
                return errorResp(400, "persist must be a boolean");
            }
            nextCfg.persist = jsonBody["persist"].asBool();
        }

        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }
        std::string err;
        if (!m_backend.setInfluxConfig(nextCfg, mutReq, err)) {
            return errorResp(400, err);
        }
        Json::Value v(Json::objectValue);
        v["ok"] = true;
        v["config"] = influxConfigToJsonValue(m_backend.getInfluxConfig());
        v["status"] = influxStatusToJsonValue(m_backend.influxStatus());
        return jsonResp(200, v);
    }

    // 4. Serial scan
    if (req.method == "POST" && path == "/api/serial/scan") {
        if (!jsonBody.isMember("port") || !jsonBody["port"].isString() ||
            jsonBody["port"].asString().empty()) {
            return errorResp(400, "port string is required");
        }
        const std::string port = jsonBody["port"].asString();
        int baudRate = 115200;
        if (jsonBody.isMember("baudRate")) {
            if (!isJsonIntegral(jsonBody["baudRate"]) || jsonBody["baudRate"].asInt64() <= 0) {
                return errorResp(400, "baudRate must be a positive integer");
            }
            baudRate = static_cast<int>(jsonBody["baudRate"].asInt64());
        }
        int startSlaveId = 1;
        if (jsonBody.isMember("startSlaveId")) {
            if (!isJsonIntegral(jsonBody["startSlaveId"])) {
                return errorResp(400, "startSlaveId must be an integer");
            }
            startSlaveId = static_cast<int>(jsonBody["startSlaveId"].asInt64());
        }
        int endSlaveId = 16;
        if (jsonBody.isMember("endSlaveId")) {
            if (!isJsonIntegral(jsonBody["endSlaveId"])) {
                return errorResp(400, "endSlaveId must be an integer");
            }
            endSlaveId = static_cast<int>(jsonBody["endSlaveId"].asInt64());
        }
        if (startSlaveId > endSlaveId) {
            return errorResp(400, "startSlaveId must be <= endSlaveId");
        }

        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }
        const auto res = m_backend.scanSerialPort(port, baudRate, startSlaveId, endSlaveId, mutReq);
        if (!res.ok) {
            int status = 500;
            if (res.error.find("different baud rate") != std::string::npos ||
                res.error.find("in use") != std::string::npos ||
                res.error.find("lease") != std::string::npos) {
                status = 409;
            } else if (res.error.find("required") != std::string::npos ||
                       res.error.find("startSlaveId") != std::string::npos) {
                status = 400;
            } else if (res.error.find("disabled") != std::string::npos ||
                       res.error.find("forbidden") != std::string::npos) {
                status = 403;
            }
            return errorResp(status, res.error);
        }
        return jsonResp(200, serialScanToJsonValue(res.discovered));
    }

    // 5. Topology routes
    if (req.method == "PUT" && path == "/api/topology") {
        psb::TopologyConfig nextTopo;
        if (isTomlBody) {
            std::string parseErr;
            auto loaded = psb::TopologyConfig::parseToml(req.body, &parseErr);
            if (!loaded.has_value()) {
                return errorResp(400, parseErr.empty() ? "invalid topology TOML" : parseErr);
            }
            nextTopo = std::move(*loaded);
        } else if (jsonBody.isMember("toml")) {
            if (!jsonBody["toml"].isString()) {
                return errorResp(400, "toml field must be a string");
            }
            std::string parseErr;
            auto loaded = psb::TopologyConfig::parseToml(jsonBody["toml"].asString(), &parseErr);
            if (!loaded.has_value()) {
                return errorResp(400, parseErr.empty() ? "invalid topology TOML" : parseErr);
            }
            nextTopo = std::move(*loaded);
        } else if (jsonBody.isMember("buses") || jsonBody.isMember("groups")) {
            std::string parseErr;
            if (!parseTopologyFromJson(jsonBody, nextTopo, parseErr)) {
                return errorResp(400, parseErr);
            }
        } else {
            return errorResp(400, "expected 'toml' string or 'buses'/'groups' arrays");
        }

        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }
        const auto r = m_backend.replaceTopology(std::move(nextTopo), true, mutReq);
        return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
    }

    if (req.method == "POST" && path == "/api/topology/boards") {
        if (!jsonBody.isMember("port") || !jsonBody["port"].isString() ||
            jsonBody["port"].asString().empty()) {
            return errorResp(400, "port string is required");
        }
        if (!jsonBody.isMember("boardId") || !jsonBody["boardId"].isString() ||
            jsonBody["boardId"].asString().empty()) {
            return errorResp(400, "boardId string is required");
        }
        if (!jsonBody.isMember("slaveId") || !isJsonIntegral(jsonBody["slaveId"])) {
            return errorResp(400, "slaveId integer is required");
        }
        int baudRate = 115200;
        if (jsonBody.isMember("baudRate")) {
            if (!isJsonIntegral(jsonBody["baudRate"]) || jsonBody["baudRate"].asInt64() <= 0) {
                return errorResp(400, "baudRate must be a positive integer");
            }
            baudRate = static_cast<int>(jsonBody["baudRate"].asInt64());
        }
        std::string reqBusName;
        if (jsonBody.isMember("busName") && !jsonBody["busName"].isNull()) {
            if (!jsonBody["busName"].isString()) {
                return errorResp(400, "busName must be a string");
            }
            reqBusName = jsonBody["busName"].asString();
        }
        std::vector<std::string> aliases;
        bool hasAliases = false;
        if (jsonBody.isMember("channelAliases") && !jsonBody["channelAliases"].isNull()) {
            if (!parseStringArray(jsonBody["channelAliases"], aliases)) {
                return errorResp(400, "channelAliases must be an array of strings");
            }
            hasAliases = true;
        }

        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }

        const std::string port = jsonBody["port"].asString();
        const std::string boardId = jsonBody["boardId"].asString();
        const int slaveId = static_cast<int>(jsonBody["slaveId"].asInt64());
        const std::string busName = chooseBusNameForPort(m_backend.topologyConfig(), reqBusName, port);

        auto r = m_backend.addBoard(busName, port, baudRate, slaveId, boardId, true, mutReq);
        if (r.status == psb::svc::ServiceCommandStatus::Completed && hasAliases && !aliases.empty()) {
            const auto aliasRes = m_backend.setBoardChannelAliases(boardId, aliases, true, mutReq);
            if (aliasRes.status != psb::svc::ServiceCommandStatus::Completed) {
                r = aliasRes;
            }
        }
        return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
    }

    if (segs.size() == 4 && segs[0] == "api" && segs[1] == "topology" && segs[2] == "boards") {
        const std::string& board = segs[3];
        if (req.method == "DELETE") {
            UiMutationRequest mutReq;
            UiResponse leaseErr;
            if (!ensureWriteLease(mutReq, leaseErr)) {
                return leaseErr;
            }
            const auto r = m_backend.removeBoard(board, true, mutReq);
            return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
        }
        if (req.method == "PATCH") {
            const bool hasNextIdField =
                jsonBody.isMember("nextBoardId") && !jsonBody["nextBoardId"].isNull();
            std::string nextBoardId;
            if (hasNextIdField) {
                if (!jsonBody["nextBoardId"].isString() ||
                    jsonBody["nextBoardId"].asString().empty()) {
                    return errorResp(400, "nextBoardId must be a non-empty string");
                }
                nextBoardId = jsonBody["nextBoardId"].asString();
            }
            const bool hasAliases =
                jsonBody.isMember("channelAliases") && !jsonBody["channelAliases"].isNull();
            std::vector<std::string> aliases;
            if (hasAliases && !parseStringArray(jsonBody["channelAliases"], aliases)) {
                return errorResp(400, "channelAliases must be an array of strings");
            }
            if (!hasNextIdField && !hasAliases) {
                return errorResp(400, "nextBoardId or channelAliases is required");
            }

            UiMutationRequest mutReq;
            UiResponse leaseErr;
            if (!ensureWriteLease(mutReq, leaseErr)) {
                return leaseErr;
            }

            std::string effectiveId = board;
            psb::svc::ServiceCommandResult r{
                psb::svc::ServiceCommandStatus::Completed, true, true, "topology updated"};
            if (hasNextIdField && nextBoardId != board) {
                r = m_backend.renameBoard(board, nextBoardId, true, mutReq);
                if (r.status != psb::svc::ServiceCommandStatus::Completed) {
                    return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
                }
                effectiveId = nextBoardId;
            }
            if (hasAliases) {
                r = m_backend.setBoardChannelAliases(effectiveId, aliases, true, mutReq);
                if (r.status != psb::svc::ServiceCommandStatus::Completed) {
                    return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
                }
            }
            return jsonResp(200, commandResultToJsonValue(r));
        }
        return errorResp(405, "method not allowed");
    }

    if (req.method == "POST" && path == "/api/topology/groups") {
        if (!jsonBody.isMember("groupId") || !jsonBody["groupId"].isString() ||
            jsonBody["groupId"].asString().empty()) {
            return errorResp(400, "groupId string is required");
        }
        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }
        const auto r = m_backend.addGroup(jsonBody["groupId"].asString(), true, mutReq);
        return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
    }

    if (segs.size() == 4 && segs[0] == "api" && segs[1] == "topology" && segs[2] == "groups") {
        const std::string& group = segs[3];
        if (req.method == "DELETE") {
            UiMutationRequest mutReq;
            UiResponse leaseErr;
            if (!ensureWriteLease(mutReq, leaseErr)) {
                return leaseErr;
            }
            const auto r = m_backend.removeGroup(group, true, mutReq);
            return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
        }
        if (req.method == "PATCH") {
            if (!jsonBody.isMember("nextGroupId") || !jsonBody["nextGroupId"].isString() ||
                jsonBody["nextGroupId"].asString().empty()) {
                return errorResp(400, "nextGroupId string is required");
            }
            UiMutationRequest mutReq;
            UiResponse leaseErr;
            if (!ensureWriteLease(mutReq, leaseErr)) {
                return leaseErr;
            }
            const auto r =
                m_backend.renameGroup(group, jsonBody["nextGroupId"].asString(), true, mutReq);
            return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
        }
        return errorResp(405, "method not allowed");
    }

    if (req.method == "POST" && segs.size() == 5 && segs[0] == "api" &&
        segs[1] == "topology" && segs[2] == "groups" && segs[4] == "channels") {
        const std::string& group = segs[3];
        if (!jsonBody.isMember("boardId") || !jsonBody["boardId"].isString() ||
            jsonBody["boardId"].asString().empty() ||
            !jsonBody.isMember("ch") || !isJsonIntegral(jsonBody["ch"])) {
            return errorResp(400, "boardId string and ch integer are required");
        }
        std::string alias;
        if (jsonBody.isMember("alias") && !jsonBody["alias"].isNull()) {
            if (!jsonBody["alias"].isString()) {
                return errorResp(400, "alias must be a string");
            }
            alias = jsonBody["alias"].asString();
        }
        UiMutationRequest mutReq;
        UiResponse leaseErr;
        if (!ensureWriteLease(mutReq, leaseErr)) {
            return leaseErr;
        }
        const auto r = m_backend.addGroupChannel(
            group,
            jsonBody["boardId"].asString(),
            static_cast<int>(jsonBody["ch"].asInt64()),
            alias,
            true,
            mutReq);
        return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
    }

    if (segs.size() == 6 && segs[0] == "api" && segs[1] == "topology" &&
        segs[2] == "groups" && segs[4] == "channels") {
        const std::string& group = segs[3];
        const std::string& alias = segs[5];
        if (req.method == "DELETE") {
            UiMutationRequest mutReq;
            UiResponse leaseErr;
            if (!ensureWriteLease(mutReq, leaseErr)) {
                return leaseErr;
            }
            const auto r = m_backend.removeGroupChannel(group, alias, true, mutReq);
            return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
        }
        if (req.method == "PATCH") {
            if (!jsonBody.isMember("nextAlias") || !jsonBody["nextAlias"].isString() ||
                jsonBody["nextAlias"].asString().empty()) {
                return errorResp(400, "nextAlias string is required");
            }
            UiMutationRequest mutReq;
            UiResponse leaseErr;
            if (!ensureWriteLease(mutReq, leaseErr)) {
                return leaseErr;
            }
            const auto r = m_backend.renameGroupChannel(
                group, alias, jsonBody["nextAlias"].asString(), true, mutReq);
            return jsonResp(topologyCommandStatusToHttp(r), commandResultToJsonValue(r));
        }
        return errorResp(405, "method not allowed");
    }

    // 6. Board & channel controls
    if (req.method == "POST" && segs.size() >= 4 && segs[0] == "api" && segs[1] == "boards") {
        const std::string& board = segs[2];

        // /api/boards/<board>/<action>
        if (segs.size() == 4) {
            const std::string& act = segs[3];
            if (act == "connect") {
                UiMutationRequest mutReq;
                UiResponse leaseErr;
                if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                const auto r = m_backend.connectBoard(board, mutReq);
                return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
            }
            if (act == "reconnect") {
                UiMutationRequest mutReq;
                UiResponse leaseErr;
                if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                const auto r = m_backend.reconnectBoard(board, mutReq);
                return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
            }
            if (act == "disconnect") {
                UiMutationRequest mutReq;
                UiResponse leaseErr;
                if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                const auto r = m_backend.disconnectBoard(board, mutReq);
                return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
            }
            if (act == "startup-policy") {
                if (!jsonBody.isMember("startupChannelPolicy") ||
                    !isJsonIntegral(jsonBody["startupChannelPolicy"])) {
                    return errorResp(400, "startupChannelPolicy integer field (0 or 1) is required");
                }
                const auto pol = jsonBody["startupChannelPolicy"].asInt64();
                if (pol < 0 || pol > 1) {
                    return errorResp(400, "startupChannelPolicy must be 0 or 1");
                }
                UiMutationRequest mutReq;
                UiResponse leaseErr;
                if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                const auto r =
                    m_backend.setStartupChannelPolicy(board, static_cast<uint16_t>(pol), mutReq);
                return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
            }
            return errorResp(404, "not found");
        }

        // /api/boards/<board>/<sub1>/<sub2>
        if (segs.size() == 5) {
            if (segs[3] == "mode") {
                psb::OpMode mode = psb::OpMode::Normal;
                if (segs[4] == "normal") {
                    mode = psb::OpMode::Normal;
                } else if (segs[4] == "automatic") {
                    mode = psb::OpMode::Automatic;
                } else if (segs[4] == "calibration") {
                    mode = psb::OpMode::Calibration;
                } else {
                    return errorResp(404, "not found");
                }
                if (mode == psb::OpMode::Calibration) {
                    return errorResp(403, "calibration mode is permanently disabled");
                }
                UiMutationRequest mutReq;
                UiResponse leaseErr;
                if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                const auto r = m_backend.setOperatingMode(board, mode, mutReq);
                return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
            }
            if (segs[3] == "ext-env" && segs[4] == "poll-interval") {
                const Json::Value* secVal = nullptr;
                if (jsonBody.isMember("seconds")) {
                    secVal = &jsonBody["seconds"];
                } else if (jsonBody.isMember("interval_sec")) {
                    secVal = &jsonBody["interval_sec"];
                }
                if (secVal == nullptr || !isJsonIntegral(*secVal)) {
                    return errorResp(400, "seconds integer field is required");
                }
                const auto sec = secVal->asInt64();
                if (sec < 0 || sec > psb::EXT_ENV_POLL_INTERVAL_MAX_SEC) {
                    return errorResp(400, "seconds out of range");
                }
                UiMutationRequest mutReq;
                UiResponse leaseErr;
                if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                const auto r =
                    m_backend.setExtEnvPollInterval(board, static_cast<uint16_t>(sec), mutReq);
                return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
            }
            if (segs[3] == "params") {
                psb::ParamAction act = psb::ParamAction::None;
                if (segs[4] == "save") {
                    act = psb::ParamAction::Save;
                } else if (segs[4] == "load") {
                    act = psb::ParamAction::Load;
                } else if (segs[4] == "software-reset") {
                    act = psb::ParamAction::SoftwareReset;
                } else {
                    return errorResp(404, "not found");
                }
                if (act == psb::ParamAction::SoftwareReset) {
                    return errorResp(403, "software reset is not permitted through UI API");
                }
                UiMutationRequest mutReq;
                UiResponse leaseErr;
                if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                const auto r = m_backend.sendParamAction(board, std::nullopt, act, mutReq);
                return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
            }
            return errorResp(404, "not found");
        }

        // /api/boards/<board>/channels/<ch>/...
        if (segs.size() >= 6 && segs[3] == "channels") {
            int ch = 0;
            if (!parseChannelIndex(segs[4], ch)) {
                return errorResp(400, "invalid channel index");
            }

            auto resolveVoltageUnitExp = [&]() -> int16_t {
                const auto snap = m_backend.snapshot();
                for (const auto& b : snap.boards) {
                    if (b.boardId == board) {
                        return b.systemInfo.voltageUnitExp;
                    }
                }
                return -3;
            };

            if (segs.size() == 6) {
                const std::string& sub = segs[5];
                if (sub == "target-voltage") {
                    int64_t rawVal = 0;
                    if (jsonBody.isMember("targetVoltageRaw") &&
                        isJsonIntegral(jsonBody["targetVoltageRaw"])) {
                        rawVal = jsonBody["targetVoltageRaw"].asInt64();
                    } else if (jsonBody.isMember("targetVoltageV") &&
                               isJsonNumeric(jsonBody["targetVoltageV"])) {
                        rawVal = static_cast<int64_t>(psb::reg::voltageFromV(
                            jsonBody["targetVoltageV"].asDouble(), resolveVoltageUnitExp()));
                    } else {
                        return errorResp(400, "targetVoltageRaw or targetVoltageV is required");
                    }
                    if (rawVal < std::numeric_limits<int32_t>::min() ||
                        rawVal > std::numeric_limits<int32_t>::max()) {
                        return errorResp(400, "target voltage out of int32 range");
                    }
                    UiMutationRequest mutReq;
                    UiResponse leaseErr;
                    if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                    const auto r = m_backend.setConfiguredTargetVoltage(
                        board, ch, static_cast<int32_t>(rawVal), mutReq);
                    return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
                }

                if (sub == "ramp") {
                    if (!jsonBody.isMember("rampUpStepRaw") ||
                        !isJsonIntegral(jsonBody["rampUpStepRaw"]) ||
                        !jsonBody.isMember("rampUpInterval") ||
                        !isJsonIntegral(jsonBody["rampUpInterval"]) ||
                        !jsonBody.isMember("rampDownStepRaw") ||
                        !isJsonIntegral(jsonBody["rampDownStepRaw"]) ||
                        !jsonBody.isMember("rampDownInterval") ||
                        !isJsonIntegral(jsonBody["rampDownInterval"])) {
                        return errorResp(400,
                                         "rampUpStepRaw, rampUpInterval, rampDownStepRaw, "
                                         "rampDownInterval are required");
                    }
                    const auto upStep = jsonBody["rampUpStepRaw"].asInt64();
                    const auto upInt = jsonBody["rampUpInterval"].asInt64();
                    const auto downStep = jsonBody["rampDownStepRaw"].asInt64();
                    const auto downInt = jsonBody["rampDownInterval"].asInt64();
                    if (upStep < 0 ||
                        upStep > static_cast<int64_t>(std::numeric_limits<uint32_t>::max()) ||
                        upInt < 0 || upInt > 65535 ||
                        downStep < 0 ||
                        downStep > static_cast<int64_t>(std::numeric_limits<uint32_t>::max()) ||
                        downInt < 0 || downInt > 65535) {
                        return errorResp(400, "ramp parameters out of range");
                    }
                    UiMutationRequest mutReq;
                    UiResponse leaseErr;
                    if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                    const auto r = m_backend.setChannelRampConfig(
                        board,
                        ch,
                        static_cast<uint32_t>(upStep),
                        static_cast<uint16_t>(upInt),
                        static_cast<uint32_t>(downStep),
                        static_cast<uint16_t>(downInt),
                        mutReq);
                    return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
                }

                if (sub == "protection") {
                    if (!jsonBody.isMember("iProtMode") || !jsonBody["iProtMode"].isString() ||
                        !jsonBody.isMember("iProtOutputAction") ||
                        !jsonBody["iProtOutputAction"].isString() ||
                        !jsonBody.isMember("iLimitThresholdRaw") ||
                        !isJsonIntegral(jsonBody["iLimitThresholdRaw"]) ||
                        !jsonBody.isMember("currentSafeBandPct") ||
                        !isJsonIntegral(jsonBody["currentSafeBandPct"]) ||
                        !jsonBody.isMember("derateStepRaw") ||
                        !isJsonIntegral(jsonBody["derateStepRaw"])) {
                        return errorResp(400,
                                         "iProtMode, iProtOutputAction, iLimitThresholdRaw, "
                                         "currentSafeBandPct, derateStepRaw are required");
                    }
                    const std::string modeStr = jsonBody["iProtMode"].asString();
                    psb::ProtectionMode mode = psb::ProtectionMode::Disabled;
                    if (modeStr == "Disabled") {
                        mode = psb::ProtectionMode::Disabled;
                    } else if (modeStr == "FlagOnly") {
                        mode = psb::ProtectionMode::FlagOnly;
                    } else if (modeStr == "ApplyAction" || modeStr == "ApplyOutputAction") {
                        mode = psb::ProtectionMode::ApplyOutputAction;
                    } else {
                        return errorResp(400, "invalid iProtMode");
                    }

                    const std::string actStr = jsonBody["iProtOutputAction"].asString();
                    psb::OutputAction act = psb::OutputAction::None;
                    if (actStr == "None") {
                        act = psb::OutputAction::None;
                    } else if (actStr == "DisableGraceful") {
                        act = psb::OutputAction::DisableGraceful;
                    } else if (actStr == "DisableImmediate") {
                        act = psb::OutputAction::DisableImmediate;
                    } else if (actStr == "ForceZero" || actStr == "ForceOutputZero") {
                        act = psb::OutputAction::ForceOutputZero;
                    } else {
                        return errorResp(400, "invalid iProtOutputAction");
                    }

                    const auto thresh = jsonBody["iLimitThresholdRaw"].asInt64();
                    const auto safeBand = jsonBody["currentSafeBandPct"].asInt64();
                    const auto derate = jsonBody["derateStepRaw"].asInt64();
                    if (thresh < std::numeric_limits<int32_t>::min() ||
                        thresh > std::numeric_limits<int32_t>::max() ||
                        safeBand < 0 || safeBand > 100 ||
                        derate < 0 ||
                        derate > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
                        return errorResp(400, "protection parameter out of range");
                    }

                    UiMutationRequest mutReq;
                    UiResponse leaseErr;
                    if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                    const auto r = m_backend.setChannelCurrentProtection(
                        board,
                        ch,
                        mode,
                        act,
                        static_cast<int32_t>(thresh),
                        static_cast<uint16_t>(safeBand),
                        static_cast<uint32_t>(derate),
                        mutReq);
                    return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
                }

                if (sub == "recovery") {
                    if (!jsonBody.isMember("recoveryPolicy") ||
                        !jsonBody["recoveryPolicy"].isString() ||
                        !jsonBody.isMember("autoRetryDelay") ||
                        !isJsonIntegral(jsonBody["autoRetryDelay"]) ||
                        !jsonBody.isMember("autoRetryMaxCount") ||
                        !isJsonIntegral(jsonBody["autoRetryMaxCount"]) ||
                        !jsonBody.isMember("autoRetryWindow") ||
                        !isJsonIntegral(jsonBody["autoRetryWindow"])) {
                        return errorResp(400,
                                         "recoveryPolicy, autoRetryDelay, autoRetryMaxCount, "
                                         "autoRetryWindow are required");
                    }
                    const std::string polStr = jsonBody["recoveryPolicy"].asString();
                    psb::RecoveryPolicy recPol = psb::RecoveryPolicy::ManualLatch;
                    if (polStr == "ManualLatch") {
                        recPol = psb::RecoveryPolicy::ManualLatch;
                    } else if (polStr == "AutoRetry") {
                        recPol = psb::RecoveryPolicy::AutoRetry;
                    } else if (polStr == "AutoDerate" || polStr == "AutoDerateRetry") {
                        recPol = psb::RecoveryPolicy::AutoDerateRetry;
                    } else if (polStr == "NeverRetry") {
                        recPol = psb::RecoveryPolicy::NeverRetry;
                    } else {
                        return errorResp(400, "invalid recoveryPolicy");
                    }

                    const auto delay = jsonBody["autoRetryDelay"].asInt64();
                    const auto maxCount = jsonBody["autoRetryMaxCount"].asInt64();
                    const auto window = jsonBody["autoRetryWindow"].asInt64();
                    if (delay < 0 || delay > 65535 || maxCount < 0 || maxCount > 65535 ||
                        window < 0 || window > 65535) {
                        return errorResp(400, "recovery parameter out of uint16 range");
                    }

                    UiMutationRequest mutReq;
                    UiResponse leaseErr;
                    if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                    const auto r = m_backend.setChannelRecovery(
                        board,
                        ch,
                        recPol,
                        static_cast<uint16_t>(delay),
                        static_cast<uint16_t>(maxCount),
                        static_cast<uint16_t>(window),
                        mutReq);
                    return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
                }

                return errorResp(404, "not found");
            }

            if (segs.size() == 7) {
                const std::string& groupSeg = segs[5];
                const std::string& actionSeg = segs[6];
                if (groupSeg == "output") {
                    psb::OutputAction act = psb::OutputAction::None;
                    if (actionSeg == "enable") {
                        act = psb::OutputAction::Enable;
                    } else if (actionSeg == "disable") {
                        act = psb::OutputAction::DisableGraceful;
                    } else if (actionSeg == "kill") {
                        act = psb::OutputAction::DisableImmediate;
                    } else {
                        return errorResp(404, "not found");
                    }
                    UiMutationRequest mutReq;
                    UiResponse leaseErr;
                    if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                    const auto r = m_backend.sendOutputAction(board, ch, act, mutReq);
                    return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
                }
                if (groupSeg == "fault") {
                    psb::ChannelFaultCommand cmd = psb::ChannelFaultCommand::None;
                    if (actionSeg == "clear-active") {
                        cmd = psb::ChannelFaultCommand::ClearActiveFaultBlock;
                    } else if (actionSeg == "clear-history") {
                        cmd = psb::ChannelFaultCommand::ClearFaultHistory;
                    } else {
                        return errorResp(404, "not found");
                    }
                    UiMutationRequest mutReq;
                    UiResponse leaseErr;
                    if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                    const auto r = m_backend.sendChannelFaultCommand(board, ch, cmd, mutReq);
                    return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
                }
                if (groupSeg == "params") {
                    psb::ParamAction act = psb::ParamAction::None;
                    if (actionSeg == "save") {
                        act = psb::ParamAction::Save;
                    } else if (actionSeg == "load") {
                        act = psb::ParamAction::Load;
                    } else if (actionSeg == "software-reset") {
                        act = psb::ParamAction::SoftwareReset;
                    } else {
                        return errorResp(404, "not found");
                    }
                    if (act == psb::ParamAction::SoftwareReset) {
                        return errorResp(403, "software reset is not permitted through UI API");
                    }
                    UiMutationRequest mutReq;
                    UiResponse leaseErr;
                    if (!ensureWriteLease(mutReq, leaseErr)) return leaseErr;
                    const auto r = m_backend.sendParamAction(board, ch, act, mutReq);
                    return jsonResp(commandStatusToHttp(r), commandResultToJsonValue(r));
                }
            }
        }
    }

    return errorResp(404, "not found");
}

} // namespace psb::ui
