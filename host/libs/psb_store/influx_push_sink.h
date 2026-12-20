#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "telemetry_store.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace psb::store {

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
    int64_t droppedRows = 0;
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

    InfluxPushSink(const InfluxPushSink&) = delete;
    InfluxPushSink& operator=(const InfluxPushSink&) = delete;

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
    struct TransportState;

    void workerLoop();
    bool drainOneBatch();
    void postPayload(const std::string& payload, int& statusCodeOut, std::string& bodySnippetOut,
                     std::string& errorOut, bool& transportOkOut);
    bool isStopRequested() const;

    TelemetryStore& m_store;
    InfluxSinkConfig m_config;
    std::string m_baseUrl;
    std::string m_writePath;
    std::unique_ptr<TransportState> m_transport;

    mutable std::mutex m_wakeMutex;
    std::condition_variable m_wakeCv;
    std::thread m_workerThread;
    bool m_started = false;
    bool m_stopRequested = false;
    bool m_flushRequested = false;

    mutable std::mutex m_statusMutex;
    InfluxSinkStatus m_status;
};

} // namespace psb::store
