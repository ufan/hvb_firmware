// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "monitor_http_server.h"

#include "board_catalog.h"
#include "channel_policy.h"
#include "embedded_assets.h"
#include "types.h"

#include <drogon/drogon.h>
#include <json/json.h>
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <unistd.h>

namespace psb::monitor {

namespace {

constexpr const char* kJsonContentType = "application/json; charset=utf-8";
constexpr const char* kSseContentType = "text/event-stream; charset=utf-8";
constexpr const char* kMetricsContentType = "text/plain; version=0.0.4; charset=utf-8";

using ResponseCallback = std::function<void(const drogon::HttpResponsePtr&)>;

int64_t nowEpochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string formatFloat10g(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.10g", v);
    return std::string(buf);
}

std::string serializeJson(const Json::Value& v) {
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    builder["precision"] = 10;
    return Json::writeString(builder, v);
}

drogon::HttpResponsePtr jsonResponse(int status, const Json::Value& body) {
    auto res = drogon::HttpResponse::newHttpResponse();
    res->setStatusCode(static_cast<drogon::HttpStatusCode>(status));
    res->setContentTypeString(kJsonContentType);
    res->setBody(serializeJson(body));
    res->addHeader("Cache-Control", "no-store");
    res->addHeader("Access-Control-Allow-Origin", "*");
    return res;
}

drogon::HttpResponsePtr errorJson(int status, const std::string& msg) {
    Json::Value v(Json::objectValue);
    v["ok"] = false;
    v["error"] = msg;
    return jsonResponse(status, v);
}

int commandStatusToHttp(const psb::svc::ServiceCommandResult& res) {
    switch (res.status) {
        case psb::svc::ServiceCommandStatus::Completed: return 200;
        case psb::svc::ServiceCommandStatus::Rejected:  return 403;
        case psb::svc::ServiceCommandStatus::NotFound:  return 404;
        case psb::svc::ServiceCommandStatus::Failed:    return 502;
    }
    return 500;
}

const char* commandStatusName(psb::svc::ServiceCommandStatus st) {
    switch (st) {
        case psb::svc::ServiceCommandStatus::Completed: return "completed";
        case psb::svc::ServiceCommandStatus::Rejected:  return "rejected";
        case psb::svc::ServiceCommandStatus::NotFound:  return "not_found";
        case psb::svc::ServiceCommandStatus::Failed:    return "failed";
    }
    return "unknown";
}

Json::Value commandResultToJson(const psb::svc::ServiceCommandResult& res) {
    Json::Value v(Json::objectValue);
    v["ok"] = (res.status == psb::svc::ServiceCommandStatus::Completed);
    v["status"] = commandStatusName(res.status);
    v["accepted"] = res.accepted;
    v["completed"] = res.completed;
    v["message"] = res.message;
    return v;
}

const char* boardStateName(psb::svc::BoardConnectionState st) {
    switch (st) {
        case psb::svc::BoardConnectionState::Offline:    return "offline";
        case psb::svc::BoardConnectionState::Connecting: return "connecting";
        case psb::svc::BoardConnectionState::Online:     return "online";
    }
    return "offline";
}

Json::Value influxStatusToJson(const InfluxSinkStatus& s) {
    Json::Value v(Json::objectValue);
    v["enabled"] = s.enabled;
    v["connected"] = s.connected;
    v["pushedRows"] = static_cast<Json::Int64>(s.pushedRows);
    v["lagRows"] = static_cast<Json::Int64>(s.lagRows);
    v["lastPushMs"] = static_cast<Json::Int64>(s.lastPushMs);
    v["lastError"] = s.lastError;
    return v;
}

Json::Value parseJsonBody(const drogon::HttpRequestPtr& req) {
    const auto body = req->body();
    if (body.empty()) {
        return Json::Value(Json::objectValue);
    }
    Json::CharReaderBuilder rb;
    Json::Value parsed;
    std::string errs;
    std::unique_ptr<Json::CharReader> reader(rb.newCharReader());
    if (!reader->parse(body.data(), body.data() + body.size(), &parsed, &errs)) {
        return Json::Value(Json::nullValue);
    }
    return parsed;
}

int64_t int64Param(const drogon::HttpRequestPtr& req, const char* name, int64_t fallback) {
    const auto val = req->getParameter(name);
    if (val.empty()) {
        return fallback;
    }
    try {
        return std::stoll(val);
    } catch (const std::exception&) {
        return fallback;
    }
}

int intParam(const drogon::HttpRequestPtr& req, const char* name, int fallback) {
    return static_cast<int>(int64Param(req, name, fallback));
}

bool parseChannelIndex(const std::string& s, int& out) {
    if (s.empty()) {
        return false;
    }
    try {
        size_t pos = 0;
        int v = std::stoi(s, &pos);
        if (pos != s.size() || v < 0 || v > 64) {
            return false;
        }
        out = v;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::string escapePromLabel(const std::string& val) {
    std::string out;
    out.reserve(val.size());
    for (char c : val) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
        }
        if (c == '\n') {
            out += "\\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string guessStaticMime(const std::filesystem::path& p) {
    const auto ext = p.extension().string();
    if (ext == ".html") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".png") return "image/png";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".woff2") return "font/woff2";
    return "application/octet-stream";
}

} // namespace

bool MonitorHttpServer::gunzipBytes(const uint8_t* data, size_t size, std::string& out) {
    if (!data || size == 0) {
        return false;
    }
    z_stream zs{};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
        return false;
    }
    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(data));
    zs.avail_in = static_cast<uInt>(size);

    out.clear();
    char buf[8192];
    int ret = Z_OK;
    while (ret == Z_OK) {
        zs.next_out = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = sizeof(buf);
        ret = inflate(&zs, Z_NO_FLUSH);
        const size_t produced = sizeof(buf) - zs.avail_out;
        if (produced > 0) {
            out.append(buf, produced);
        }
    }
    inflateEnd(&zs);
    return ret == Z_STREAM_END;
}

std::string MonitorHttpServer::snapshotToJson(const psb::svc::ServiceSnapshot& snap,
                                              int64_t tsMs,
                                              const InfluxSinkStatus& influx) {
    Json::Value root(Json::objectValue);
    root["ok"] = true;
    root["tsMs"] = static_cast<Json::Int64>(tsMs);
    root["serviceInstanceId"] = snap.serviceInstanceId;
    root["topologyRevision"] = static_cast<Json::UInt64>(snap.topologyRevision);
    root["eventSequence"] = static_cast<Json::UInt64>(snap.eventSequence);
    root["influx"] = influxStatusToJson(influx);

    Json::Value boards(Json::arrayValue);
    for (const auto& b : snap.boards) {
        Json::Value bv(Json::objectValue);
        bv["boardId"] = b.boardId;
        bv["port"] = b.port;
        bv["baudRate"] = b.baudRate;
        bv["slaveId"] = b.slaveId;
        bv["state"] = boardStateName(b.state);
        bv["lastError"] = b.lastError;

        const auto& si = b.systemInfo;
        const double iScale = std::pow(10.0, static_cast<double>(si.currentUnitExp));

        Json::Value sys(Json::objectValue);
        sys["protoMajor"] = si.protoMajor;
        sys["protoMinor"] = si.protoMinor;
        sys["variantId"] = si.variantId;
        sys["variantName"] = psb::catalog::variantName(si.variantId);
        sys["hwRevision"] = si.boardHwRevision;
        sys["hwRevisionLabel"] = psb::catalog::hwRevisionLabel(si.boardHwRevision);
        sys["sysCapFlags"] = si.sysCapFlags;
        sys["supportedChannels"] = si.supportedChannels;
        sys["activeChMask"] = si.activeChMask;
        sys["boardTempC"] = static_cast<double>(si.boardTempRaw) * 0.1;
        sys["boardTempRaw"] = si.boardTempRaw;
        sys["boardHumidityPct"] = static_cast<double>(si.boardHumidityRaw) * 0.1;
        sys["boardHumidityRaw"] = si.boardHumidityRaw;
        sys["uptimeSec"] = static_cast<Json::UInt64>(si.uptimeSec);
        sys["fwVersion"] = static_cast<Json::UInt64>(si.fwVersion);
        sys["activeOpMode"] = psb::opModeName(si.activeOpMode);
        sys["sysStatus"] = si.sysStatus;
        sys["faultCause"] = si.faultCause;
        sys["currentUnitExp"] = si.currentUnitExp;
        bv["system"] = std::move(sys);

        const auto ext = b.extEnv();
        Json::Value ev(Json::objectValue);
        ev["supported"] = ext.supported;
        ev["valid"] = si.hasExtEnvValidData();
        ev["status"] = ext.status;
        ev["statusText"] = psb::formatExtEnvStatus(ext.status);
        ev["pollIntervalSec"] = ext.pollIntervalSec;
        ev["temperatureRaw"] = ext.temperatureRaw;
        ev["humidityRaw"] = ext.humidityRaw;
        ev["pressureRaw"] = ext.pressureRaw;
        if (auto tc = si.extEnvTempC()) ev["temperatureC"] = *tc; else ev["temperatureC"] = Json::nullValue;
        if (auto rh = si.extEnvHumidityPct()) ev["humidityPct"] = *rh; else ev["humidityPct"] = Json::nullValue;
        if (auto pr = si.extEnvPressureHpa()) ev["pressureHpa"] = *pr; else ev["pressureHpa"] = Json::nullValue;
        bv["extEnv"] = std::move(ev);

        Json::Value scfg(Json::objectValue);
        scfg["operatingMode"] = psb::opModeName(b.systemConfig.operatingMode);
        scfg["startupChannelPolicy"] = b.systemConfig.startupChannelPolicy;
        scfg["slaveAddr"] = b.systemConfig.slaveAddr;
        scfg["baudRateCode"] = b.systemConfig.baudRateCode;
        scfg["extEnvPollIntervalSec"] = b.systemConfig.extEnvPollIntervalSec;
        bv["systemConfig"] = std::move(scfg);

        Json::Value chs(Json::arrayValue);
        for (const auto& ch : b.channels) {
            Json::Value cv(Json::objectValue);
            const uint16_t caps = ch.capabilityFlags != 0 ? ch.capabilityFlags : ch.live.chCapFlags;
            const bool isOn = psb::channelIsOn(
                (caps & CH_CAP_OUTPUT_ENABLE) != 0,
                (caps & CH_CAP_RAW_OUTPUT_DRIVE) != 0,
                (ch.live.status & psb::ChStatus::OUTPUT_ENABLE_ACTIVE) != 0,
                (ch.live.status & psb::ChStatus::OUTPUT_DRIVE_NONZERO) != 0);

            cv["ch"] = ch.channelIndex;
            cv["name"] = ch.name;
            cv["online"] = ch.online;
            cv["capabilityFlags"] = caps;
            cv["isOn"] = isOn;
            cv["voltageV"] = static_cast<double>(ch.live.voltageRaw) * 0.1;
            cv["voltageRaw"] = ch.live.voltageRaw;
            cv["currentA"] = static_cast<double>(ch.live.currentRaw) * iScale;
            cv["currentRaw"] = ch.live.currentRaw;
            cv["targetVoltageV"] = static_cast<double>(ch.config.configuredTargetVRaw) * 0.1;
            cv["targetVoltageRaw"] = ch.config.configuredTargetVRaw;
            cv["opTargetVoltageV"] = static_cast<double>(ch.live.operationalTargetVoltageRaw) * 0.1;
            cv["opTargetVoltageRaw"] = ch.live.operationalTargetVoltageRaw;
            cv["status"] = ch.live.status;
            cv["activeFault"] = ch.live.activeFault;
            cv["faultHistory"] = ch.live.faultHistory;
            cv["lastProtOutputAction"] = ch.live.lastProtOutputAction;
            cv["retryCount"] = ch.live.retryCount;
            cv["cooldownSec"] = ch.live.cooldownSec;
            cv["lastFaultTimestamp"] = static_cast<Json::UInt64>(ch.live.lastFaultTimestamp);
            cv["rawAdcVoltage"] = ch.live.rawAdcVoltage;
            cv["rawAdcCurrent"] = ch.live.rawAdcCurrent;

            Json::Value cfg(Json::objectValue);
            cfg["configuredTargetVRaw"] = ch.config.configuredTargetVRaw;
            cfg["outputEnabledCfg"] = ch.config.outputEnabledCfg;
            cfg["rampUpStepRaw"] = ch.config.rampUpStepRaw;
            cfg["rampUpInterval"] = ch.config.rampUpInterval;
            cfg["rampDownStepRaw"] = ch.config.rampDownStepRaw;
            cfg["rampDownInterval"] = ch.config.rampDownInterval;
            cfg["recoveryPolicy"] = psb::recoveryPolicyName(ch.config.recoveryPolicyMode);
            cfg["autoRetryDelay"] = ch.config.autoRetryDelay;
            cfg["autoRetryMaxCount"] = ch.config.autoRetryMaxCount;
            cfg["autoRetryWindow"] = ch.config.autoRetryWindow;
            cfg["currentSafeBandPct"] = ch.config.currentSafeBandPct;
            cfg["iProtMode"] = psb::protectionModeName(ch.config.iProtMode);
            cfg["iProtOutputAction"] = psb::outputActionName(ch.config.iProtOutputAction);
            cfg["iLimitThresholdRaw"] = ch.config.iLimitThresholdRaw;
            cfg["iLimitThresholdA"] = static_cast<double>(ch.config.iLimitThresholdRaw) * iScale;
            cfg["derateStepRaw"] = ch.config.derateStepRaw;
            cv["config"] = std::move(cfg);

            Json::Value cal(Json::objectValue);
            cal["outCalK"] = ch.calibration.outCalK;
            cal["outCalKExp"] = ch.calibration.outCalKExp;
            cal["outCalB"] = ch.calibration.outCalB;
            cal["measVCalK"] = ch.calibration.measVCalK;
            cal["measVCalKExp"] = ch.calibration.measVCalKExp;
            cal["measVCalB"] = ch.calibration.measVCalB;
            cal["measICalK"] = ch.calibration.measICalK;
            cal["measICalKExp"] = ch.calibration.measICalKExp;
            cal["measICalB"] = ch.calibration.measICalB;
            cv["calibration"] = std::move(cal);

            chs.append(std::move(cv));
        }
        bv["channels"] = std::move(chs);
        boards.append(std::move(bv));
    }
    root["boards"] = std::move(boards);

    Json::Value groups(Json::arrayValue);
    for (const auto& grp : snap.topology.groups) {
        Json::Value gv(Json::objectValue);
        gv["groupId"] = grp.groupId;
        Json::Value gchs(Json::arrayValue);
        for (const auto& gc : grp.channels) {
            Json::Value gcv(Json::objectValue);
            gcv["groupChannelId"] = gc.groupChannelId;
            gcv["alias"] = gc.alias;
            gcv["boardId"] = gc.boardId;
            gcv["ch"] = gc.channelIndex;
            gchs.append(std::move(gcv));
        }
        gv["channels"] = std::move(gchs);
        groups.append(std::move(gv));
    }
    root["groups"] = std::move(groups);

    return serializeJson(root);
}

std::string MonitorHttpServer::formatOpenMetrics(const psb::svc::ServiceSnapshot& snap,
                                                 const InfluxSinkStatus& influx,
                                                 int64_t totalSamples,
                                                 int64_t dbSizeBytes) {
    std::ostringstream out;
    out << "# HELP psb_channel_voltage_volts Measured channel voltage in Volts\n"
        << "# TYPE psb_channel_voltage_volts gauge\n"
        << "# HELP psb_channel_target_voltage_volts Configured target voltage in Volts\n"
        << "# TYPE psb_channel_target_voltage_volts gauge\n"
        << "# HELP psb_channel_current_amperes Measured channel current in Amperes\n"
        << "# TYPE psb_channel_current_amperes gauge\n"
        << "# HELP psb_channel_status_flags Channel status bitmask\n"
        << "# TYPE psb_channel_status_flags gauge\n"
        << "# HELP psb_channel_active_fault Channel active fault bitmask\n"
        << "# TYPE psb_channel_active_fault gauge\n"
        << "# HELP psb_board_temperature_celsius Board SHT31 temperature in Celsius\n"
        << "# TYPE psb_board_temperature_celsius gauge\n"
        << "# HELP psb_board_humidity_percent Board SHT31 relative humidity in percent\n"
        << "# TYPE psb_board_humidity_percent gauge\n";

    for (const auto& b : snap.boards) {
        const std::string bid = escapePromLabel(b.boardId);
        const double iScale = std::pow(10.0, static_cast<double>(b.systemInfo.currentUnitExp));
        out << "psb_board_online{board=\"" << bid << "\"} "
            << (b.state == psb::svc::BoardConnectionState::Online ? 1 : 0) << "\n";
        out << "psb_board_temperature_celsius{board=\"" << bid << "\"} "
            << formatFloat10g(static_cast<double>(b.systemInfo.boardTempRaw) * 0.1) << "\n";
        out << "psb_board_humidity_percent{board=\"" << bid << "\"} "
            << formatFloat10g(static_cast<double>(b.systemInfo.boardHumidityRaw) * 0.1) << "\n";
        if (auto tc = b.systemInfo.extEnvTempC()) {
            out << "psb_ext_env_temperature_celsius{board=\"" << bid << "\"} "
                << formatFloat10g(*tc) << "\n";
        }
        if (auto rh = b.systemInfo.extEnvHumidityPct()) {
            out << "psb_ext_env_humidity_percent{board=\"" << bid << "\"} "
                << formatFloat10g(*rh) << "\n";
        }
        if (auto pr = b.systemInfo.extEnvPressureHpa()) {
            out << "psb_ext_env_pressure_hpa{board=\"" << bid << "\"} "
                << formatFloat10g(*pr) << "\n";
        }

        for (const auto& ch : b.channels) {
            const std::string lbl = "{board=\"" + bid + "\",ch=\"" + std::to_string(ch.channelIndex) + "\"}";
            out << "psb_channel_voltage_volts" << lbl << " "
                << formatFloat10g(static_cast<double>(ch.live.voltageRaw) * 0.1) << "\n";
            out << "psb_channel_target_voltage_volts" << lbl << " "
                << formatFloat10g(static_cast<double>(ch.config.configuredTargetVRaw) * 0.1) << "\n";
            out << "psb_channel_current_amperes" << lbl << " "
                << formatFloat10g(static_cast<double>(ch.live.currentRaw) * iScale) << "\n";
            out << "psb_channel_status_flags" << lbl << " " << ch.live.status << "\n";
            out << "psb_channel_active_fault" << lbl << " " << ch.live.activeFault << "\n";
        }
    }

    out << "# HELP psb_monitor_store_samples_total Total channel samples stored in SQLite\n"
        << "# TYPE psb_monitor_store_samples_total counter\n"
        << "psb_monitor_store_samples_total " << totalSamples << "\n"
        << "# HELP psb_monitor_store_size_bytes SQLite database size in bytes\n"
        << "# TYPE psb_monitor_store_size_bytes gauge\n"
        << "psb_monitor_store_size_bytes " << dbSizeBytes << "\n"
        << "# HELP psb_monitor_influx_pushed_rows_total Rows pushed to InfluxDB\n"
        << "# TYPE psb_monitor_influx_pushed_rows_total counter\n"
        << "psb_monitor_influx_pushed_rows_total " << influx.pushedRows << "\n"
        << "# HELP psb_monitor_influx_lag_rows Pending unpushed rows for InfluxDB\n"
        << "# TYPE psb_monitor_influx_lag_rows gauge\n"
        << "psb_monitor_influx_lag_rows " << influx.lagRows << "\n";
    return out.str();
}

MonitorHttpServer::MonitorHttpServer(MonitorConfig config,
                                     IMonitorBackend& backend,
                                     TelemetryStore& store,
                                     IRemoteTelemetrySink* sink)
    : m_config(std::move(config)),
      m_backend(backend),
      m_store(store),
      m_sink(sink),
      m_startedAt(std::chrono::steady_clock::now()) {}

MonitorHttpServer::~MonitorHttpServer() {
    stop();
}

bool MonitorHttpServer::start() {
    if (m_running.exchange(true)) {
        return true;
    }
    m_startedAt = std::chrono::steady_clock::now();
    m_stopSampler.store(false);

    installRoutes();

    auto& app = drogon::app();
    // Mandatory host/AGENTS.md guardrail: allow main() SIGINT/SIGTERM handler to shut down cleanly.
    app.disableSigtermHandling();
    app.addListener(m_config.listenHost, static_cast<uint16_t>(m_config.listenPort));
    app.setThreadNum(4);

    m_httpThread = std::thread([]() {
        drogon::app().run();
    });

    m_samplerThread = std::thread([this]() {
        samplerLoop();
    });

    return true;
}

void MonitorHttpServer::stop() {
    if (!m_running.exchange(false)) {
        return;
    }
    m_stopSampler.store(true);
    if (m_samplerThread.joinable()) {
        m_samplerThread.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_sseMutex);
        for (auto& stream : m_sseClients) {
            if (stream) {
                stream->close();
            }
        }
        m_sseClients.clear();
    }
    drogon::app().quit();
    if (m_httpThread.joinable()) {
        m_httpThread.join();
    }
}

void MonitorHttpServer::broadcastSse(const std::string& payload) {
    std::lock_guard<std::mutex> lock(m_sseMutex);
    auto it = m_sseClients.begin();
    while (it != m_sseClients.end()) {
        if (!(*it) || !(*it)->send(payload)) {
            it = m_sseClients.erase(it);
        } else {
            ++it;
        }
    }
}

void MonitorHttpServer::samplerLoop() {
    uint64_t lastEventSeq = m_backend.latestEventSequence();
    const int pollMs = std::max(100, m_config.pollIntervalMs);
    auto lastKeepalive = std::chrono::steady_clock::now();
    auto lastReconnectTry = std::chrono::steady_clock::now();

    while (!m_stopSampler.load()) {
        const auto tickStart = std::chrono::steady_clock::now();
        const int64_t tsMs = nowEpochMs();

        auto snap = m_backend.snapshot();
        if (tickStart - lastReconnectTry >= std::chrono::seconds(5)) {
            lastReconnectTry = tickStart;
            bool reconnectedAny = false;
            for (const auto& b : snap.boards) {
                if (m_stopSampler.load()) break;
                if (b.state == psb::svc::BoardConnectionState::Offline) {
                    const auto res = m_backend.reconnectBoard(b.boardId);
                    if (res.completed) {
                        reconnectedAny = true;
                    }
                }
            }
            if (reconnectedAny) {
                snap = m_backend.snapshot();
            }
        }
        m_store.recordSnapshot(snap, tsMs);

        const InfluxSinkStatus influx = m_sink ? m_sink->status() : InfluxSinkStatus{};
        {
            std::string frame = "event: snapshot\ndata: ";
            frame += snapshotToJson(snap, tsMs, influx);
            frame += "\n\n";
            broadcastSse(frame);
        }

        const auto replay = m_backend.eventsAfter(lastEventSeq);
        for (const auto& ev : replay.events) {
            if (ev.sequence > lastEventSeq) {
                lastEventSeq = ev.sequence;
            }
            // Skip high-frequency 1 Hz poll heartbeat events so service_events stays
            // strictly operator commands, faults, and connection transitions.
            if (ev.kind == psb::svc::ServiceEventKind::BoardSnapshotUpdated) {
                continue;
            }
            const int64_t evMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     ev.timestamp.time_since_epoch())
                                     .count();
            const int64_t useMs = evMs > 0 ? evMs : tsMs;
            m_store.recordEvent(ev, useMs);

            Json::Value j(Json::objectValue);
            j["sequence"] = static_cast<Json::UInt64>(ev.sequence);
            j["tsMs"] = static_cast<Json::Int64>(useMs);
            j["kind"] = static_cast<int>(ev.kind);
            j["source"] = ev.source;
            j["text"] = ev.text;

            std::string frame = "id: " + std::to_string(ev.sequence) +
                                "\nevent: service_event\ndata: " + serializeJson(j) + "\n\n";
            broadcastSse(frame);
        }

        const auto nowSteady = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(nowSteady - lastKeepalive).count() >= 15) {
            broadcastSse(": keepalive\n\n");
            lastKeepalive = nowSteady;
        }

        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - tickStart)
                                   .count();
        const int64_t remainMs = static_cast<int64_t>(pollMs) - elapsedMs;
        for (int64_t slept = 0; slept < remainMs && !m_stopSampler.load(); slept += 50) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<int64_t>(50, remainMs - slept)));
        }
    }
}

void MonitorHttpServer::installRoutes() {
    auto& app = drogon::app();

    // GET /api/health
    app.registerHandler("/api/health", [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb) {
        const auto snap = m_backend.snapshot();
        int online = 0;
        for (const auto& b : snap.boards) {
            if (b.state == psb::svc::BoardConnectionState::Online) {
                online++;
            }
        }
        const auto uptimeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - m_startedAt)
                                  .count();
        const InfluxSinkStatus influx = m_sink ? m_sink->status() : InfluxSinkStatus{};

        Json::Value v(Json::objectValue);
        v["ok"] = true;
        v["status"] = "ok";
        v["uptimeMs"] = static_cast<Json::Int64>(uptimeMs);
        v["boardsOnline"] = online;
        v["boardsTotal"] = static_cast<int>(snap.boards.size());
        v["sampleCount"] = static_cast<Json::Int64>(m_store.totalSampleCount());
        v["dbSizeBytes"] = static_cast<Json::Int64>(m_store.dbFileSizeBytes());
        v["influx"] = influxStatusToJson(influx);
        cb(jsonResponse(200, v));
    }, {drogon::Get});

    // GET /api/snapshot
    app.registerHandler("/api/snapshot", [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb) {
        const auto snap = m_backend.snapshot();
        const InfluxSinkStatus influx = m_sink ? m_sink->status() : InfluxSinkStatus{};
        auto res = drogon::HttpResponse::newHttpResponse();
        res->setStatusCode(drogon::k200OK);
        res->setContentTypeString(kJsonContentType);
        res->setBody(snapshotToJson(snap, nowEpochMs(), influx));
        res->addHeader("Cache-Control", "no-store");
        res->addHeader("Access-Control-Allow-Origin", "*");
        cb(res);
    }, {drogon::Get});

    // GET /api/live/stream (SSE)
    app.registerHandler("/api/live/stream", [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb) {
        const auto snap = m_backend.snapshot();
        const InfluxSinkStatus influx = m_sink ? m_sink->status() : InfluxSinkStatus{};
        std::string initial = "event: snapshot\ndata: " + snapshotToJson(snap, nowEpochMs(), influx) + "\n\n";

        auto streamResp = drogon::HttpResponse::newAsyncStreamResponse(
            [this, initial = std::move(initial)](drogon::ResponseStreamPtr stream) {
                if (!stream || !stream->send(initial)) {
                    return;
                }
                std::lock_guard<std::mutex> lock(m_sseMutex);
                m_sseClients.push_back(std::move(stream));
            },
            /*disableKickoffTimeout=*/true);
        streamResp->setContentTypeString(kSseContentType);
        streamResp->addHeader("Cache-Control", "no-store");
        streamResp->addHeader("X-Accel-Buffering", "no");
        streamResp->addHeader("Access-Control-Allow-Origin", "*");
        cb(streamResp);
    }, {drogon::Get});

    // GET /api/history/series
    app.registerHandler("/api/history/series", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb) {
        const std::string board = req->getParameter("board");
        if (board.empty()) {
            cb(errorJson(400, "board parameter is required"));
            return;
        }
        const int ch = intParam(req, "ch", 0);
        const int64_t nowMs = nowEpochMs();
        const int64_t toMs = int64Param(req, "to", nowMs);
        const int64_t fromMs = int64Param(req, "from", toMs - 3600LL * 1000LL);
        const int buckets = intParam(req, "buckets", 1000);

        const auto series = m_store.querySeries(board, ch, fromMs, toMs, buckets);
        Json::Value v(Json::objectValue);
        v["ok"] = true;
        v["boardId"] = series.boardId;
        v["ch"] = series.ch;
        v["tier"] = series.tier;
        v["currentUnitExp"] = series.currentUnitExp;

        Json::Value pts(Json::arrayValue);
        for (const auto& p : series.points) {
            Json::Value pv(Json::objectValue);
            pv["tsMs"] = static_cast<Json::Int64>(p.tsMs);
            pv["sampleCount"] = static_cast<Json::Int64>(p.sampleCount);
            pv["vMin"] = p.vMin;
            pv["vMax"] = p.vMax;
            pv["vAvg"] = p.vAvg;
            pv["targetV"] = p.targetV;
            pv["iMinA"] = p.iMinA;
            pv["iMaxA"] = p.iMaxA;
            pv["iAvgA"] = p.iAvgA;
            pv["statusOr"] = p.statusOr;
            pv["faultOr"] = p.faultOr;
            pts.append(std::move(pv));
        }
        v["points"] = std::move(pts);

        Json::Value env(Json::arrayValue);
        for (const auto& e : series.env) {
            Json::Value ev(Json::objectValue);
            ev["tsMs"] = static_cast<Json::Int64>(e.tsMs);
            ev["boardTempC"] = e.boardTempC;
            ev["boardRhPct"] = e.boardRhPct;
            if (e.extTempC) ev["extTempC"] = *e.extTempC; else ev["extTempC"] = Json::nullValue;
            if (e.extRhPct) ev["extRhPct"] = *e.extRhPct; else ev["extRhPct"] = Json::nullValue;
            if (e.extPressHpa) ev["extPressHpa"] = *e.extPressHpa; else ev["extPressHpa"] = Json::nullValue;
            ev["extStatus"] = e.extStatus;
            env.append(std::move(ev));
        }
        v["env"] = std::move(env);
        cb(jsonResponse(200, v));
    }, {drogon::Get});

    // GET /api/history/histogram
    app.registerHandler("/api/history/histogram", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb) {
        const std::string board = req->getParameter("board");
        if (board.empty()) {
            cb(errorJson(400, "board parameter is required"));
            return;
        }
        const int ch = intParam(req, "ch", 0);
        const int64_t nowMs = nowEpochMs();
        const int64_t toMs = int64Param(req, "to", nowMs);
        const int64_t fromMs = int64Param(req, "from", toMs - 3600LL * 1000LL);
        const int bins = intParam(req, "bins", 40);

        const auto h = m_store.queryHistogram(board, ch, fromMs, toMs, bins);
        auto axisToJson = [](const AxisHistogram& a) {
            Json::Value av(Json::objectValue);
            av["sampleCount"] = static_cast<Json::Int64>(a.sampleCount);
            av["mean"] = a.mean;
            av["stddev"] = a.stddev;
            av["min"] = a.minVal;
            av["max"] = a.maxVal;
            av["p99"] = a.p99;
            Json::Value bs(Json::arrayValue);
            for (const auto& b : a.bins) {
                Json::Value bv(Json::objectValue);
                bv["lo"] = b.lo;
                bv["hi"] = b.hi;
                bv["count"] = static_cast<Json::Int64>(b.count);
                bs.append(std::move(bv));
            }
            av["bins"] = std::move(bs);
            return av;
        };

        Json::Value v(Json::objectValue);
        v["ok"] = true;
        v["boardId"] = h.boardId;
        v["ch"] = h.ch;
        v["currentUnitExp"] = h.currentUnitExp;
        v["voltage"] = axisToJson(h.voltage);
        v["current"] = axisToJson(h.current);
        cb(jsonResponse(200, v));
    }, {drogon::Get});

    // GET /api/history/search
    app.registerHandler("/api/history/search", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb) {
        const std::string board = req->getParameter("board");
        const int ch = intParam(req, "ch", 0);
        const std::string kind = req->getParameter("kind");
        const int64_t nowMs = nowEpochMs();
        const int64_t toMs = int64Param(req, "to", nowMs);
        const int64_t fromMs = int64Param(req, "from", toMs - 24LL * 3600LL * 1000LL);
        const int iThresh = intParam(req, "i_threshold_raw", 100);
        const int vErrThresh = intParam(req, "v_err_threshold_raw", 20);
        const std::string q = req->getParameter("q");
        const int limit = intParam(req, "limit", 100);

        const auto episodes = m_store.searchEpisodes(board, ch, kind, fromMs, toMs,
                                                     iThresh, vErrThresh, q, limit);
        Json::Value v(Json::objectValue);
        v["ok"] = true;
        Json::Value arr(Json::arrayValue);
        for (const auto& ep : episodes) {
            Json::Value ev(Json::objectValue);
            ev["kind"] = ep.kind;
            ev["boardId"] = ep.boardId;
            ev["ch"] = ep.ch;
            ev["startMs"] = static_cast<Json::Int64>(ep.startMs);
            ev["endMs"] = static_cast<Json::Int64>(ep.endMs);
            ev["durationMs"] = static_cast<Json::Int64>(ep.durationMs);
            ev["sampleCount"] = static_cast<Json::Int64>(ep.sampleCount);
            ev["peakIA"] = ep.peakIA;
            ev["peakV"] = ep.peakV;
            ev["maxVErrV"] = ep.maxVErrV;
            ev["statusOr"] = ep.statusOr;
            ev["faultOr"] = ep.faultOr;
            ev["summary"] = ep.summary;
            arr.append(std::move(ev));
        }
        v["episodes"] = std::move(arr);
        cb(jsonResponse(200, v));
    }, {drogon::Get});

    // GET /api/events
    app.registerHandler("/api/events", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb) {
        const int64_t nowMs = nowEpochMs();
        const int64_t toMs = int64Param(req, "to", nowMs);
        const int64_t fromMs = int64Param(req, "from", 0);
        const int limit = intParam(req, "limit", 200);

        const auto events = m_store.queryEvents(fromMs, toMs, limit);
        Json::Value v(Json::objectValue);
        v["ok"] = true;
        Json::Value arr(Json::arrayValue);
        for (const auto& ev : events) {
            Json::Value j(Json::objectValue);
            j["eventId"] = static_cast<Json::Int64>(ev.eventId);
            j["sequence"] = static_cast<Json::UInt64>(ev.seq);
            j["tsMs"] = static_cast<Json::Int64>(ev.tsMs);
            j["kind"] = ev.kind;
            j["source"] = ev.source;
            j["text"] = ev.text;
            arr.append(std::move(j));
        }
        v["events"] = std::move(arr);
        cb(jsonResponse(200, v));
    }, {drogon::Get});

    // GET /api/export/csv
    app.registerHandler("/api/export/csv", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb) {
        const std::string board = req->getParameter("board");
        if (board.empty()) {
            cb(errorJson(400, "board parameter is required"));
            return;
        }
        const int ch = intParam(req, "ch", 0);
        const int64_t nowMs = nowEpochMs();
        const int64_t toMs = int64Param(req, "to", nowMs);
        const int64_t fromMs = int64Param(req, "from", toMs - 24LL * 3600LL * 1000LL);

        std::string csv = m_store.exportCsv(board, ch, fromMs, toMs);
        auto res = drogon::HttpResponse::newHttpResponse();
        res->setStatusCode(drogon::k200OK);
        res->setContentTypeString("text/csv; charset=utf-8");
        res->addHeader("Content-Disposition",
                       "attachment; filename=\"psb_" + board + "_ch" + std::to_string(ch) + ".csv\"");
        res->addHeader("Cache-Control", "no-store");
        res->setBody(std::move(csv));
        cb(res);
    }, {drogon::Get});

    // GET /api/export/sqlite
    app.registerHandler("/api/export/sqlite", [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb) {
        const auto tmpPath = (std::filesystem::temp_directory_path() /
                              ("psb_monitor_export_" + std::to_string(::getpid()) + "_" +
                               std::to_string(nowEpochMs()) + ".sqlite"))
                                 .string();
        std::string err;
        if (!m_store.createSnapshotBackup(tmpPath, err)) {
            cb(errorJson(500, "SQLite snapshot backup failed: " + err));
            return;
        }
        std::ifstream ifs(tmpPath, std::ios::binary);
        std::ostringstream oss;
        oss << ifs.rdbuf();
        ifs.close();
        std::error_code ec;
        std::filesystem::remove(tmpPath, ec);

        auto res = drogon::HttpResponse::newHttpResponse();
        res->setStatusCode(drogon::k200OK);
        res->setContentTypeString("application/x-sqlite3");
        res->addHeader("Content-Disposition", "attachment; filename=\"psb_monitor_snapshot.sqlite\"");
        res->addHeader("Cache-Control", "no-store");
        res->setBody(oss.str());
        cb(res);
    }, {drogon::Get});

    // GET /metrics (Custom OpenMetrics — NEVER drogon::plugin::PromExporter)
    app.registerHandler("/metrics", [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb) {
        const auto snap = m_backend.snapshot();
        const InfluxSinkStatus influx = m_sink ? m_sink->status() : InfluxSinkStatus{};
        auto res = drogon::HttpResponse::newHttpResponse();
        res->setStatusCode(drogon::k200OK);
        res->setContentTypeString(kMetricsContentType);
        res->addHeader("Cache-Control", "no-store");
        res->setBody(formatOpenMetrics(snap, influx, m_store.totalSampleCount(), m_store.dbFileSizeBytes()));
        cb(res);
    }, {drogon::Get});

    // POST /api/hv/all-off
    app.registerHandler("/api/hv/all-off", [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb) {
        bool immediate = false;
        const auto body = parseJsonBody(req);
        if (body.isObject() && body.isMember("immediate") && body["immediate"].isBool()) {
            immediate = body["immediate"].asBool();
        }
        const auto items = m_backend.allHvOff(immediate);
        Json::Value v(Json::objectValue);
        bool allOk = true;
        Json::Value arr(Json::arrayValue);
        for (const auto& item : items) {
            Json::Value iv = commandResultToJson(item.result);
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
        cb(jsonResponse(200, v));
    }, {drogon::Post});

    // Board control routes
    app.registerHandler("/api/boards/{1}/connect",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb, const std::string& board) {
        const auto r = m_backend.connectBoard(board);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/reconnect",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb, const std::string& board) {
        const auto r = m_backend.reconnectBoard(board);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/disconnect",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb, const std::string& board) {
        const auto r = m_backend.disconnectBoard(board);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/mode/normal",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb, const std::string& board) {
        const auto r = m_backend.setOperatingMode(board, psb::OpMode::Normal);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/mode/automatic",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb, const std::string& board) {
        const auto r = m_backend.setOperatingMode(board, psb::OpMode::Automatic);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/ext-env/poll-interval",
                        [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb, const std::string& board) {
        const auto body = parseJsonBody(req);
        if (!body.isObject() || !body.isMember("seconds") || !body["seconds"].isIntegral()) {
            cb(errorJson(400, "seconds integer field is required"));
            return;
        }
        const auto sec = body["seconds"].asInt64();
        if (sec < 0 || sec > psb::EXT_ENV_POLL_INTERVAL_MAX_SEC) {
            cb(errorJson(400, "seconds out of range"));
            return;
        }
        const auto r = m_backend.setExtEnvPollInterval(board, static_cast<uint16_t>(sec));
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/params/save",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb, const std::string& board) {
        const auto r = m_backend.sendParamAction(board, std::nullopt, psb::ParamAction::Save);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/params/load",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb, const std::string& board) {
        const auto r = m_backend.sendParamAction(board, std::nullopt, psb::ParamAction::Load);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    // Channel control routes
    app.registerHandler("/api/boards/{1}/channels/{2}/target-voltage",
                        [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb,
                               const std::string& board, const std::string& chStr) {
        int ch = 0;
        if (!parseChannelIndex(chStr, ch)) {
            cb(errorJson(400, "invalid channel index"));
            return;
        }
        const auto body = parseJsonBody(req);
        if (!body.isObject()) {
            cb(errorJson(400, "JSON object body required"));
            return;
        }
        int64_t rawVal = 0;
        if (body.isMember("targetVoltageRaw") && body["targetVoltageRaw"].isIntegral()) {
            rawVal = body["targetVoltageRaw"].asInt64();
        } else if (body.isMember("targetVoltageV") && body["targetVoltageV"].isNumeric()) {
            rawVal = static_cast<int64_t>(std::llround(body["targetVoltageV"].asDouble() * 10.0));
        } else {
            cb(errorJson(400, "targetVoltageRaw or targetVoltageV is required"));
            return;
        }
        if (rawVal < std::numeric_limits<int16_t>::min() || rawVal > std::numeric_limits<int16_t>::max()) {
            cb(errorJson(400, "target voltage out of int16 range"));
            return;
        }
        const auto r = m_backend.setConfiguredTargetVoltage(board, ch, static_cast<int16_t>(rawVal));
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    auto handleOutput = [this](psb::OutputAction action) {
        return [this, action](const drogon::HttpRequestPtr&, ResponseCallback&& cb,
                              const std::string& board, const std::string& chStr) {
            int ch = 0;
            if (!parseChannelIndex(chStr, ch)) {
                cb(errorJson(400, "invalid channel index"));
                return;
            }
            const auto r = m_backend.sendOutputAction(board, ch, action);
            cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
        };
    };

    app.registerHandler("/api/boards/{1}/channels/{2}/output/enable",
                        handleOutput(psb::OutputAction::Enable), {drogon::Post});
    app.registerHandler("/api/boards/{1}/channels/{2}/output/disable",
                        handleOutput(psb::OutputAction::DisableGraceful), {drogon::Post});
    app.registerHandler("/api/boards/{1}/channels/{2}/output/kill",
                        handleOutput(psb::OutputAction::DisableImmediate), {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/fault/clear-active",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb,
                               const std::string& board, const std::string& chStr) {
        int ch = 0;
        if (!parseChannelIndex(chStr, ch)) {
            cb(errorJson(400, "invalid channel index"));
            return;
        }
        const auto r = m_backend.sendChannelFaultCommand(
            board, ch, psb::ChannelFaultCommand::ClearActiveFaultBlock);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/fault/clear-history",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb,
                               const std::string& board, const std::string& chStr) {
        int ch = 0;
        if (!parseChannelIndex(chStr, ch)) {
            cb(errorJson(400, "invalid channel index"));
            return;
        }
        const auto r = m_backend.sendChannelFaultCommand(
            board, ch, psb::ChannelFaultCommand::ClearFaultHistory);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/params/save",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb,
                               const std::string& board, const std::string& chStr) {
        int ch = 0;
        if (!parseChannelIndex(chStr, ch)) {
            cb(errorJson(400, "invalid channel index"));
            return;
        }
        const auto r = m_backend.sendParamAction(board, ch, psb::ParamAction::Save);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    app.registerHandler("/api/boards/{1}/channels/{2}/params/load",
                        [this](const drogon::HttpRequestPtr&, ResponseCallback&& cb,
                               const std::string& board, const std::string& chStr) {
        int ch = 0;
        if (!parseChannelIndex(chStr, ch)) {
            cb(errorJson(400, "invalid channel index"));
            return;
        }
        const auto r = m_backend.sendParamAction(board, ch, psb::ParamAction::Load);
        cb(jsonResponse(commandStatusToHttp(r), commandResultToJson(r)));
    }, {drogon::Post});

    // Embedded + --static-dir static asset handler
    auto serveAsset = [this](const drogon::HttpRequestPtr& req, ResponseCallback&& cb) {
        std::string path = req->path();
        if (path.empty() || path == "/") {
            path = "/index.html";
        }
        if (path.find("..") != std::string::npos) {
            cb(errorJson(400, "invalid path"));
            return;
        }

        // 1. Live override from --static-dir
        if (!m_config.staticDir.empty()) {
            const auto rel = path.substr(1); // strip leading '/'
            const auto fullPath = std::filesystem::path(m_config.staticDir) / rel;
            std::error_code ec;
            if (std::filesystem::is_regular_file(fullPath, ec)) {
                std::ifstream ifs(fullPath, std::ios::binary);
                std::ostringstream oss;
                oss << ifs.rdbuf();
                auto res = drogon::HttpResponse::newHttpResponse();
                res->setStatusCode(drogon::k200OK);
                res->setContentTypeString(guessStaticMime(fullPath));
                res->addHeader("Cache-Control", "no-cache");
                res->setBody(oss.str());
                cb(res);
                return;
            }
        }

        // 2. Embedded gzipped assets in .rodata
        const EmbeddedAsset* asset = findEmbeddedAsset(path);
        if (!asset) {
            auto res = drogon::HttpResponse::newHttpResponse();
            res->setStatusCode(drogon::k404NotFound);
            res->setContentTypeString("text/plain; charset=utf-8");
            res->setBody("not found");
            cb(res);
            return;
        }

        const std::string ifNoneMatch = req->getHeader("if-none-match");
        if (!ifNoneMatch.empty() && ifNoneMatch == asset->etag) {
            auto res = drogon::HttpResponse::newHttpResponse();
            res->setStatusCode(drogon::k304NotModified);
            res->addHeader("ETag", asset->etag);
            cb(res);
            return;
        }

        const std::string acceptEnc = req->getHeader("accept-encoding");
        const bool acceptsGzip = (acceptEnc.find("gzip") != std::string::npos);

        auto res = drogon::HttpResponse::newHttpResponse();
        res->setStatusCode(drogon::k200OK);
        res->setContentTypeString(asset->contentType);
        res->addHeader("ETag", asset->etag);
        res->addHeader("Vary", "Accept-Encoding");
        if (path.rfind("/assets/", 0) == 0) {
            res->addHeader("Cache-Control", "public, max-age=31536000, immutable");
        } else {
            res->addHeader("Cache-Control", "no-cache");
        }

        if (acceptsGzip) {
            res->addHeader("Content-Encoding", "gzip");
            res->setBody(std::string(reinterpret_cast<const char*>(asset->gzipData), asset->gzipSize));
        } else {
            std::string raw;
            if (!gunzipBytes(asset->gzipData, asset->gzipSize, raw)) {
                cb(errorJson(500, "failed to inflate embedded asset"));
                return;
            }
            res->setBody(std::move(raw));
        }
        cb(res);
    };

    auto makeServeAsset = [serveAsset]() { return serveAsset; };
    app.registerHandler("/", makeServeAsset(), {drogon::Get});
    app.registerHandler("/index.html", makeServeAsset(), {drogon::Get});
    app.registerHandlerViaRegex(R"(^/assets/.*)", makeServeAsset(), {drogon::Get});
}

} // namespace psb::monitor
