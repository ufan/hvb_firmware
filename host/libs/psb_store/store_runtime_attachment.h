#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "influx_push_sink.h"
#include "service_runtime.h"
#include "telemetry_store.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace psb::store {

class StoreRuntimeAttachment final : public psb::svc::IRuntimeObserver {
public:
    explicit StoreRuntimeAttachment(TelemetryStore& store,
                                    InfluxPushSink* sink = nullptr,
                                    std::string sinkName = "influxdb_v2");
    ~StoreRuntimeAttachment() override;

    StoreRuntimeAttachment(const StoreRuntimeAttachment&) = delete;
    StoreRuntimeAttachment& operator=(const StoreRuntimeAttachment&) = delete;

    // Thread-safe runtime swap for backends that dynamically reconfigure InfluxPushSink.
    void setSink(std::shared_ptr<InfluxPushSink> sink, std::string sinkName = "influxdb_v2");
    void setMaxUnpushedHoldDays(int days);

    void startPruneTimer(std::chrono::seconds interval = std::chrono::seconds(3600));
    void stopPruneTimer();
    PruneResult pruneNow();

    void onBoardSampled(const psb::svc::TopologyBoardSnapshot& topo,
                        const psb::svc::BoardSnapshot& board) override;
    void onServiceEvent(const psb::svc::ServiceEvent& event) override;
    void onBoardRenamed(const std::string& oldBoardId,
                        const std::string& newBoardId) override;

private:
    void pruneLoop(std::chrono::seconds interval);

    TelemetryStore& m_store;
    mutable std::mutex m_sinkMutex;
    std::shared_ptr<InfluxPushSink> m_ownedSink;
    InfluxPushSink* m_sink = nullptr;
    std::string m_sinkName;
    int m_maxUnpushedHoldDays = 0; // 0 = auto: max(2 * rawRetentionDays, 14)

    mutable std::mutex m_pruneMutex;
    std::condition_variable m_pruneCv;
    std::thread m_pruneThread;
    bool m_pruneRunning = false;
    bool m_stopPrune = false;
};

} // namespace psb::store
