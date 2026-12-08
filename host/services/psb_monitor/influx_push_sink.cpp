// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"

#include "types.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <iomanip>
#include <sstream>

namespace psb::monitor {

namespace {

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

std::string urlEncode(const std::string& in) {
    std::ostringstream out;
    for (unsigned char c : in) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out << static_cast<char>(c);
        } else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", c);
            out << hex;
        }
    }
    return out.str();
}

} // namespace

std::string InfluxPushSink::extractBaseUrl(const std::string& fullUrl) {
    if (fullUrl.empty()) {
        return {};
    }
    const auto schemeEnd = fullUrl.find("://");
    if (schemeEnd == std::string::npos) {
        // Assume http:// if scheme omitted
        const auto slash = fullUrl.find('/');
        return "http://" + (slash == std::string::npos ? fullUrl : fullUrl.substr(0, slash));
    }
    const auto hostStart = schemeEnd + 3;
    const auto pathStart = fullUrl.find('/', hostStart);
    if (pathStart == std::string::npos) {
        return fullUrl;
    }
    return fullUrl.substr(0, pathStart);
}

std::string InfluxPushSink::escapeTagValue(const std::string& val) {
    std::string out;
    out.reserve(val.size() + 4);
    for (char c : val) {
        if (c == ',' || c == '=' || c == ' ') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

std::string InfluxPushSink::formatChannelLine(const UnpushedChannelRow& row) {
    const double vMeas = static_cast<double>(row.vRaw) * 0.1;
    const double vTarget = static_cast<double>(row.targetVRaw) * 0.1;
    const double iMeasA = static_cast<double>(row.iRaw) * std::pow(10.0, static_cast<double>(row.currentUnitExp));

    std::string line;
    line.reserve(160);
    line += "psb_channel,board=";
    line += escapeTagValue(row.boardId);
    line += ",ch=";
    line += std::to_string(row.ch);
    line += " v_meas=";
    line += formatFloat10g(vMeas);
    line += ",v_target=";
    line += formatFloat10g(vTarget);
    line += ",i_meas_a=";
    line += formatFloat10g(iMeasA);
    line += ",status=";
    line += std::to_string(row.statusFlags);
    line += "i,fault=";
    line += std::to_string(row.activeFault);
    line += "i ";
    line += std::to_string(row.tsMs);
    return line;
}

std::string InfluxPushSink::formatBoardLine(const UnpushedBoardRow& row) {
    const double bTemp = static_cast<double>(row.boardTempRaw) * 0.1;
    const double bRh = static_cast<double>(row.boardRhRaw) * 0.1;

    std::string line;
    line.reserve(192);
    line += "psb_board,board=";
    line += escapeTagValue(row.boardId);
    line += " board_temp_c=";
    line += formatFloat10g(bTemp);
    line += ",board_rh_pct=";
    line += formatFloat10g(bRh);

    const auto extTempRaw = static_cast<int16_t>(row.extTempRaw);
    const auto extRhRaw = static_cast<uint16_t>(row.extRhRaw);
    const auto extPressRaw = static_cast<uint16_t>(row.extPressRaw);
    if (psb::isExtEnvTempValid(extTempRaw)) {
        line += ",ext_temp_c=";
        line += formatFloat10g(static_cast<double>(extTempRaw) * 0.1);
    }
    if (psb::isExtEnvHumidityValid(extRhRaw)) {
        line += ",ext_rh_pct=";
        line += formatFloat10g(static_cast<double>(extRhRaw) * 0.1);
    }
    if (psb::isExtEnvPressureValid(extPressRaw)) {
        line += ",ext_press_hpa=";
        line += formatFloat10g(static_cast<double>(extPressRaw) * 0.1);
    }
    line += " ";
    line += std::to_string(row.tsMs);
    return line;
}

InfluxPushSink::InfluxPushSink(TelemetryStore& store, InfluxSinkConfig config)
    : m_store(store),
      m_config(std::move(config)),
      m_alive(std::make_shared<std::atomic<bool>>(true)) {
    m_baseUrl = extractBaseUrl(m_config.url);
    m_writePath = buildWritePath();
    m_status.enabled = !m_baseUrl.empty();
}

InfluxPushSink::~InfluxPushSink() {
    stop();
}

std::string InfluxPushSink::buildWritePath() const {
    return "/api/v2/write?org=" + urlEncode(m_config.org) +
           "&bucket=" + urlEncode(m_config.bucket) +
           "&precision=ms";
}

void InfluxPushSink::start() {
    if (m_started || m_baseUrl.empty()) {
        return;
    }
    m_started = true;
    m_alive->store(true);
    m_loopThread = std::make_unique<trantor::EventLoopThread>("psb_influx_sink");
    m_loopThread->run();

    auto* loop = m_loopThread->getLoop();
    const double intervalSec = std::max(0.05, static_cast<double>(m_config.intervalMs) / 1000.0);
    auto alive = m_alive;
    loop->runInLoop([this, alive, loop, intervalSec]() {
        if (!alive->load()) {
            return;
        }
        resetClientOnLoop();
        m_timerId = loop->runEvery(intervalSec, [this, alive]() {
            if (!alive->load()) {
                return;
            }
            drainNextBatchOnLoop();
        });
        drainNextBatchOnLoop();
    });
}

void InfluxPushSink::stop() {
    if (!m_started) {
        return;
    }
    m_started = false;
    m_alive->store(false);
    if (m_loopThread) {
        auto* loop = m_loopThread->getLoop();
        if (loop) {
            std::promise<void> done;
            auto fut = done.get_future();
            loop->runInLoop([this, loop, &done]() {
                if (m_timerId != 0) {
                    loop->invalidateTimer(m_timerId);
                    m_timerId = 0;
                }
                m_client.reset();
                m_inFlight = false;
                done.set_value();
            });
            fut.wait_for(std::chrono::seconds(2));
        }
        m_loopThread.reset();
    }
}

void InfluxPushSink::triggerFlush() {
    if (!m_started || !m_loopThread) {
        return;
    }
    auto* loop = m_loopThread->getLoop();
    auto alive = m_alive;
    if (loop) {
        loop->queueInLoop([this, alive]() {
            if (!alive->load()) {
                return;
            }
            drainNextBatchOnLoop();
        });
    }
}

InfluxSinkStatus InfluxPushSink::status() const {
    InfluxSinkStatus copy;
    {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        copy = m_status;
    }
    if (copy.enabled && m_store.isOpen()) {
        copy.lagRows = m_store.unpushedRowCount(m_config.sinkName);
    }
    return copy;
}

void InfluxPushSink::resetClientOnLoop() {
    auto* loop = m_loopThread ? m_loopThread->getLoop() : nullptr;
    if (!loop || m_baseUrl.empty()) {
        return;
    }
    // Mandatory Drogon guardrail: pass ONLY scheme://host[:port] to newHttpClient
    // and recreate HttpClientPtr on any transport error or timeout.
    m_client.reset();
    m_client = drogon::HttpClient::newHttpClient(m_baseUrl, loop);
}

void InfluxPushSink::drainNextBatchOnLoop() {
    if (!m_alive->load() || m_inFlight || !m_store.isOpen()) {
        return;
    }
    if (!m_client) {
        resetClientOnLoop();
        if (!m_client) {
            return;
        }
    }

    const int batchSize = std::max(1, m_config.batchSize);
    auto chRows = m_store.readUnpushedChannelBatch(m_config.sinkName, batchSize);
    auto bdRows = m_store.readUnpushedBoardBatch(m_config.sinkName, batchSize);

    if (chRows.empty() && bdRows.empty()) {
        std::lock_guard<std::mutex> lock(m_statusMutex);
        m_status.lagRows = 0;
        return;
    }

    std::string payload;
    payload.reserve((chRows.size() + bdRows.size()) * 140);
    int64_t maxChId = 0;
    for (const auto& r : chRows) {
        payload += formatChannelLine(r);
        payload.push_back('\n');
        if (r.sampleId > maxChId) maxChId = r.sampleId;
    }
    int64_t maxBdId = 0;
    for (const auto& r : bdRows) {
        payload += formatBoardLine(r);
        payload.push_back('\n');
        if (r.sampleId > maxBdId) maxBdId = r.sampleId;
    }

    const int64_t batchRowCount = static_cast<int64_t>(chRows.size() + bdRows.size());
    const bool hitBatchLimit = (static_cast<int>(chRows.size()) >= batchSize) ||
                               (static_cast<int>(bdRows.size()) >= batchSize);

    auto req = drogon::HttpRequest::newHttpRequest();
    req->setMethod(drogon::Post);
    req->setPath(m_writePath);
    req->setContentTypeString("text/plain; charset=utf-8");
    if (!m_config.token.empty()) {
        req->addHeader("Authorization", "Token " + m_config.token);
    }
    req->setBody(std::move(payload));

    m_inFlight = true;
    auto alive = m_alive;
    auto* loop = m_loopThread->getLoop();
    m_client->sendRequest(
        req,
        [this, alive, loop, maxChId, maxBdId, batchRowCount, hitBatchLimit](
            drogon::ReqResult res, const drogon::HttpResponsePtr& resp) {
            if (!alive->load()) {
                return;
            }
            m_inFlight = false;

            if (res != drogon::ReqResult::Ok || !resp) {
                // Mandatory Drogon guardrail: recreate HttpClientPtr on ANY ReqResult != Ok (incl. Timeout).
                resetClientOnLoop();
                std::lock_guard<std::mutex> lock(m_statusMutex);
                m_status.connected = false;
                m_status.lastError = "HTTP transport error (ReqResult=" +
                                     std::to_string(static_cast<int>(res)) + ")";
                return;
            }

            const int code = static_cast<int>(resp->statusCode());
            if (code == 204 || code == 200) {
                const int64_t nowMs = nowEpochMs();
                const auto cur = m_store.getSinkCursor(m_config.sinkName);
                const int64_t nextChId = std::max(cur.lastSampleId, maxChId);
                const int64_t nextBdId = std::max(cur.lastBoardSampleId, maxBdId);
                m_store.advanceSinkCursor(m_config.sinkName, nextChId, nextBdId, nowMs);

                {
                    std::lock_guard<std::mutex> lock(m_statusMutex);
                    m_status.connected = true;
                    m_status.pushedRows += batchRowCount;
                    m_status.lastPushMs = nowMs;
                    m_status.lastError.clear();
                }

                if (hitBatchLimit && loop && alive->load()) {
                    loop->queueInLoop([this, alive]() {
                        if (alive->load()) {
                            drainNextBatchOnLoop();
                        }
                    });
                }
            } else {
                std::lock_guard<std::mutex> lock(m_statusMutex);
                m_status.connected = false;
                std::string body(resp->body().data(), std::min<size_t>(resp->body().size(), 160));
                m_status.lastError = "InfluxDB HTTP " + std::to_string(code) +
                                     (body.empty() ? "" : (": " + body));
            }
        },
        m_config.requestTimeoutSec);
}

} // namespace psb::monitor
