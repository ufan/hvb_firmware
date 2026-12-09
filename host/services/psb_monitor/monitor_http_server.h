#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "monitor_backend.h"
#include "monitor_config.h"
#include "telemetry_store.h"

#include <drogon/HttpResponse.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace psb::monitor {

class MonitorHttpServer {
public:
    MonitorHttpServer(MonitorConfig config,
                      IMonitorBackend& backend,
                      TelemetryStore& store,
                      IRemoteTelemetrySink* sink = nullptr);
    ~MonitorHttpServer();

    bool start();
    void stop();

    // Pure helpers exposed for unit testing.
    static std::string snapshotToJson(const psb::svc::ServiceSnapshot& snap,
                                      int64_t tsMs,
                                      const InfluxSinkStatus& influx,
                                      const psb::TopologyConfig* topoCfg = nullptr);
    static std::string formatOpenMetrics(const psb::svc::ServiceSnapshot& snap,
                                         const InfluxSinkStatus& influx,
                                         int64_t totalSamples,
                                         int64_t dbSizeBytes);
    static bool gunzipBytes(const uint8_t* data, size_t size, std::string& out);

private:
    void installRoutes();
    void samplerLoop();
    void broadcastSse(const std::string& payload);
    std::string currentSnapshotJson(int64_t tsMs) const;
    void pushSnapshotSse();

    MonitorConfig m_config;
    IMonitorBackend& m_backend;
    TelemetryStore& m_store;
    IRemoteTelemetrySink* m_sink = nullptr;

    std::chrono::steady_clock::time_point m_startedAt;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopSampler{false};
    std::thread m_httpThread;
    std::thread m_samplerThread;

    std::mutex m_sseMutex;
    std::vector<drogon::ResponseStreamPtr> m_sseClients;
};

} // namespace psb::monitor
