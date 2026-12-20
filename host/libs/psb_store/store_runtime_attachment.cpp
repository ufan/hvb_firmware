// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "store_runtime_attachment.h"

#include "store_detail.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace psb::store {

namespace {

int64_t timePointToEpochMs(std::chrono::system_clock::time_point tp) {
    if (tp == std::chrono::system_clock::time_point{}) {
        return detail::nowEpochMs();
    }
    const int64_t ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count();
    return ms > 0 ? ms : detail::nowEpochMs();
}

} // namespace

StoreRuntimeAttachment::StoreRuntimeAttachment(TelemetryStore& store,
                                               InfluxPushSink* sink,
                                               std::string sinkName)
    : m_store(store),
      m_sink(sink),
      m_sinkName(sinkName.empty() ? std::string("influxdb_v2") : std::move(sinkName)) {}

StoreRuntimeAttachment::~StoreRuntimeAttachment() {
    stopPruneTimer();
}

void StoreRuntimeAttachment::setSink(std::shared_ptr<InfluxPushSink> sink, std::string sinkName) {
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    m_ownedSink = std::move(sink);
    m_sink = m_ownedSink.get();
    m_sinkName = sinkName.empty() ? std::string("influxdb_v2") : std::move(sinkName);
}

void StoreRuntimeAttachment::setMaxUnpushedHoldDays(int days) {
    std::lock_guard<std::mutex> lock(m_sinkMutex);
    m_maxUnpushedHoldDays = std::max(0, days);
}

void StoreRuntimeAttachment::startPruneTimer(std::chrono::seconds interval) {
    std::lock_guard<std::mutex> lock(m_pruneMutex);
    if (m_pruneRunning) {
        return;
    }
    m_stopPrune = false;
    m_pruneRunning = true;
    m_pruneThread = std::thread([this, interval]() { pruneLoop(interval); });
}

void StoreRuntimeAttachment::stopPruneTimer() {
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(m_pruneMutex);
        if (!m_pruneRunning && !m_pruneThread.joinable()) {
            return;
        }
        m_stopPrune = true;
        m_pruneRunning = false;
        m_pruneCv.notify_all();
        toJoin = std::move(m_pruneThread);
    }
    if (toJoin.joinable()) {
        toJoin.join();
    }
}

void StoreRuntimeAttachment::pruneLoop(std::chrono::seconds interval) {
    const auto stepInterval = std::max(std::chrono::seconds(1), interval);
    {
        std::unique_lock<std::mutex> lock(m_pruneMutex);
        if (m_pruneCv.wait_for(lock, std::chrono::seconds(10), [this]() { return m_stopPrune; })) {
            return;
        }
    }
    (void)pruneNow();

    while (true) {
        {
            std::unique_lock<std::mutex> lock(m_pruneMutex);
            if (m_pruneCv.wait_for(lock, stepInterval, [this]() { return m_stopPrune; })) {
                return;
            }
        }
        (void)pruneNow();
    }
}

PruneResult StoreRuntimeAttachment::pruneNow() {
    const int64_t nowMs = detail::nowEpochMs();
    std::optional<int64_t> maxChId;
    std::optional<int64_t> maxBdId;
    std::shared_ptr<InfluxPushSink> ownedPin;
    InfluxPushSink* sinkPtr = nullptr;
    std::string sinkNameCopy;
    int maxHoldDaysCopy = 0;
    {
        std::lock_guard<std::mutex> lock(m_sinkMutex);
        ownedPin = m_ownedSink;
        sinkPtr = m_sink;
        sinkNameCopy = m_sinkName;
        maxHoldDaysCopy = m_maxUnpushedHoldDays;
    }
    if (sinkPtr != nullptr && sinkPtr->status().enabled) {
        const auto cur = m_store.getSinkCursor(sinkNameCopy);
        const auto ret = m_store.getRetentionConfig();
        if (ret.rawRetentionDays > 0) {
            const int holdDays = (maxHoldDaysCopy > 0)
                ? maxHoldDaysCopy
                : std::max(ret.rawRetentionDays * 2, 14);
            constexpr int64_t kDayMs = 86400000LL;
            const int64_t emergencyCutoffMs = nowMs - static_cast<int64_t>(holdDays) * kDayMs;
            maxChId = std::max(cur.lastSampleId, m_store.maxChannelSampleIdBefore(emergencyCutoffMs));
            maxBdId = std::max(cur.lastBoardSampleId, m_store.maxBoardSampleIdBefore(emergencyCutoffMs));
        } else {
            maxChId = cur.lastSampleId;
            maxBdId = cur.lastBoardSampleId;
        }
    }
    return m_store.pruneOldData(nowMs, maxChId, maxBdId, true);
}

void StoreRuntimeAttachment::onBoardSampled(const psb::svc::TopologyBoardSnapshot& topo,
                                            const psb::svc::BoardSnapshot& board) {
    (void)topo;
    const int64_t tsMs = timePointToEpochMs(board.updatedAt);
    if (m_store.recordBoardSample(board, tsMs)) {
        if (board.state == psb::svc::BoardConnectionState::Online) {
            std::shared_ptr<InfluxPushSink> ownedPin;
            InfluxPushSink* sinkPtr = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_sinkMutex);
                ownedPin = m_ownedSink;
                sinkPtr = m_sink;
            }
            if (sinkPtr != nullptr) {
                sinkPtr->triggerFlush();
            }
        }
    }
}

void StoreRuntimeAttachment::onServiceEvent(const psb::svc::ServiceEvent& event) {
    if (event.kind == psb::svc::ServiceEventKind::BoardSnapshotUpdated) {
        return;
    }
    const int64_t tsMs = timePointToEpochMs(event.timestamp);
    (void)m_store.recordEvent(event, tsMs);
}

void StoreRuntimeAttachment::onBoardRenamed(const std::string& oldBoardId,
                                            const std::string& newBoardId) {
    std::string err;
    (void)m_store.renameBoard(oldBoardId, newBoardId, err);
}

} // namespace psb::store
