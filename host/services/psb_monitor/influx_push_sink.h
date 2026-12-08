#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "telemetry_store.h"

#include <drogon/HttpClient.h>
#include <trantor/net/EventLoopThread.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace psb::monitor {

struct InfluxSinkConfig {
    std::string url;
    std::string org = "jianwei";
    std::string bucket = "psb_test";
    std::string token;
    int batchSize = 500;
    int intervalMs = 2000;
    double requestTimeoutSec = 5.0;
    std::string sinkName = "influxdb_v2";
};

struct InfluxSinkStatus {
    bool enabled = false;
    bool connected = false;
    int64_t pushedRows = 0;
    int64_t lagRows = 0;
    int64_t lastPushMs = 0;
    std::string lastError;
};

class IRemoteTelemetrySink {
public:
    virtual ~IRemoteTelemetrySink() = default;
    virtual void start() = 0;
    virtual void stop() = 0;
    virtual void triggerFlush() = 0;
    virtual InfluxSinkStatus status() const = 0;
};

class InfluxPushSink final : public IRemoteTelemetrySink {
public:
    InfluxPushSink(TelemetryStore& store, InfluxSinkConfig config);
    ~InfluxPushSink() override;

    void start() override;
    void stop() override;
    void triggerFlush() override;
    InfluxSinkStatus status() const override;

    // Pure formatting helpers exposed for deterministic unit testing.
    static std::string extractBaseUrl(const std::string& fullUrl);
    static std::string escapeTagValue(const std::string& val);
    static std::string formatChannelLine(const UnpushedChannelRow& row);
    static std::string formatBoardLine(const UnpushedBoardRow& row);

private:
    void drainNextBatchOnLoop();
    void resetClientOnLoop();
    std::string buildWritePath() const;

    TelemetryStore& m_store;
    InfluxSinkConfig m_config;
    std::string m_baseUrl;
    std::string m_writePath;

    std::unique_ptr<trantor::EventLoopThread> m_loopThread;
    drogon::HttpClientPtr m_client;
    trantor::TimerId m_timerId = 0;
    bool m_inFlight = false;
    bool m_started = false;
    std::shared_ptr<std::atomic<bool>> m_alive;

    mutable std::mutex m_statusMutex;
    InfluxSinkStatus m_status;
};

} // namespace psb::monitor
