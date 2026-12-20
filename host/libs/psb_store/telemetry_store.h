#pragma once
// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "service_event.h"
#include "service_snapshot.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;

namespace psb::store {

struct SeriesPoint {
    int64_t tsMs = 0;
    int64_t sampleCount = 0;
    double vMin = 0.0;
    double vMax = 0.0;
    double vAvg = 0.0;
    double targetV = 0.0;
    double iMinA = 0.0;
    double iMaxA = 0.0;
    double iAvgA = 0.0;
    int32_t statusOr = 0;
    int32_t faultOr = 0;
};

struct EnvSeriesPoint {
    int64_t tsMs = 0;
    double boardTempC = 0.0;
    double boardRhPct = 0.0;
    std::optional<double> extTempC;
    std::optional<double> extRhPct;
    std::optional<double> extPressHpa;
    int32_t extStatus = 0;
};

struct SeriesResult {
    std::string boardId;
    int ch = 0;
    std::string tier; // "raw" or "rollup_1m"
    int voltageUnitExp = -3;
    int currentUnitExp = -12;
    std::vector<SeriesPoint> points;
    std::vector<EnvSeriesPoint> env;
};

struct HistogramBin {
    double lo = 0.0;
    double hi = 0.0;
    int64_t count = 0;
};

struct AxisHistogram {
    int64_t sampleCount = 0;
    double mean = 0.0;
    double stddev = 0.0;
    double minVal = 0.0;
    double maxVal = 0.0;
    double p99 = 0.0;
    std::vector<HistogramBin> bins;
};

struct HistogramResult {
    std::string boardId;
    int ch = 0;
    int voltageUnitExp = -3;
    int currentUnitExp = -12;
    AxisHistogram voltage;
    AxisHistogram current;
};

struct SearchEpisode {
    std::string kind; // "spike", "fault", "tracking", "event"
    std::string boardId;
    int ch = -1;
    int64_t startMs = 0;
    int64_t endMs = 0;
    int64_t durationMs = 0;
    int64_t sampleCount = 0;
    double peakIA = 0.0;
    double peakV = 0.0;
    double maxVErrV = 0.0;
    int32_t statusOr = 0;
    int32_t faultOr = 0;
    std::string summary;
};

struct StoredEvent {
    int64_t eventId = 0;
    uint64_t seq = 0;
    int64_t tsMs = 0;
    int32_t kind = 0;
    std::string source;
    std::string text;
};

struct UnpushedChannelRow {
    int64_t sampleId = 0;
    std::string boardId;
    int ch = 0;
    int64_t tsMs = 0;
    int voltageUnitExp = -3;
    int currentUnitExp = -12;
    int online = 0;
    int64_t vRaw = 0;
    int64_t iRaw = 0;
    int64_t targetVRaw = 0;
    int64_t opTargetVRaw = 0;
    int statusFlags = 0;
    int activeFault = 0;
    int faultHistory = 0;
};

struct UnpushedBoardRow {
    int64_t sampleId = 0;
    std::string boardId;
    int64_t tsMs = 0;
    int state = 0;
    int boardTempRaw = 0;
    int boardRhRaw = 0;
    int extTempRaw = 0;
    int extRhRaw = 0;
    int extPressRaw = 0;
    int extStatus = 0;
    uint32_t uptimeS = 0;
    int sysStatus = 0;
    int faultCause = 0;
};

struct SinkCursor {
    int64_t lastSampleId = 0;
    int64_t lastBoardSampleId = 0;
    int64_t updatedMs = 0;
};

struct RetentionConfig {
    int rawRetentionDays = 7;
    int rollupRetentionDays = 90;
};

struct PruneResult {
    int64_t deletedChannelSamples = 0;
    int64_t deletedBoardSamples = 0;
    int64_t deletedRollups = 0;
    int64_t deletedEvents = 0;
    int64_t prunedAtMs = 0;
};

class TelemetryStore {
public:
    TelemetryStore() = default;
    ~TelemetryStore();

    TelemetryStore(const TelemetryStore&) = delete;
    TelemetryStore& operator=(const TelemetryStore&) = delete;

    bool open(const std::string& dbPath, std::string& errorOut);
    void close();
    bool isOpen() const;
    const std::string& dbPath() const { return m_dbPath; }

    bool recordSnapshot(const psb::svc::ServiceSnapshot& snap, int64_t tsMs);
    bool recordBoardSample(const psb::svc::BoardSnapshot& board, int64_t tsMs);
    bool recordEvent(const psb::svc::ServiceEvent& ev, int64_t tsMs);

    bool canRenameBoard(const std::string& previousBoardId,
                        const std::string& nextBoardId,
                        std::string& errorOut) const;
    bool renameBoard(const std::string& previousBoardId,
                     const std::string& nextBoardId,
                     std::string& errorOut);

    SeriesResult querySeries(const std::string& boardId,
                             int ch,
                             int64_t fromMs,
                             int64_t toMs,
                             int maxBuckets = 1000) const;

    HistogramResult queryHistogram(const std::string& boardId,
                                   int ch,
                                   int64_t fromMs,
                                   int64_t toMs,
                                   int binCount = 40) const;

    std::vector<SearchEpisode> searchEpisodes(const std::string& boardId,
                                              int ch,
                                              const std::string& kind,
                                              int64_t fromMs,
                                              int64_t toMs,
                                              int iThresholdRaw = 50,
                                              int vErrThresholdRaw = 20,
                                              const std::string& textQuery = {},
                                              int limit = 100) const;

    std::vector<StoredEvent> queryEvents(int64_t fromMs, int64_t toMs, int limit = 200) const;

    std::string exportCsv(const std::string& boardId,
                          int ch,
                          int64_t fromMs,
                          int64_t toMs) const;

    bool createSnapshotBackup(const std::string& destPath, std::string& errorOut);

    SinkCursor getSinkCursor(const std::string& sinkName) const;
    std::vector<UnpushedChannelRow> readUnpushedChannelBatch(const std::string& sinkName,
                                                             int limit) const;
    std::vector<UnpushedBoardRow> readUnpushedBoardBatch(const std::string& sinkName,
                                                         int limit) const;
    bool advanceSinkCursor(const std::string& sinkName,
                           int64_t lastSampleId,
                           int64_t lastBoardSampleId,
                           int64_t updatedMs);
    int64_t unpushedRowCount(const std::string& sinkName) const;
    int64_t maxChannelSampleIdBefore(int64_t cutoffMs) const;
    int64_t maxBoardSampleIdBefore(int64_t cutoffMs) const;

    int64_t totalSampleCount() const;
    int64_t dbFileSizeBytes() const;

    void initRetentionDefaults(const RetentionConfig& defaults);
    RetentionConfig getRetentionConfig() const;
    bool setRetentionConfig(const RetentionConfig& cfg, std::string& errorOut);
    PruneResult pruneOldData(int64_t nowMs,
                             std::optional<int64_t> maxSafeChannelSampleId = std::nullopt,
                             std::optional<int64_t> maxSafeBoardSampleId = std::nullopt,
                             bool compact = true);
    PruneResult lastPruneResult() const;

private:
    struct BoardMeta {
        int64_t boardPk = 0;
        int currentUnitExp = -12;
        int voltageUnitExp = -3;
    };

    struct ReaderScope {
        std::unique_lock<std::mutex> writeLock;
        sqlite3* db = nullptr;
        bool ownsConnection = false;

        ReaderScope() = default;
        ReaderScope(const ReaderScope&) = delete;
        ReaderScope& operator=(const ReaderScope&) = delete;
        ReaderScope(ReaderScope&&) = default;
        ReaderScope& operator=(ReaderScope&&) = default;
        ~ReaderScope();
    };

    ReaderScope openReaderScope() const;
    sqlite3* openReader() const;
    static void registerFunctions(sqlite3* db);
    void closeLocked();
    bool execWriter(const char* sql, std::string& errorOut);
    bool beginImmediateLocked();
    bool commitOrRollbackLocked(bool ok);
    int64_t upsertBoardLocked(const psb::svc::BoardSnapshot& board);
    bool recordBoardSampleLocked(const psb::svc::BoardSnapshot& board,
                                 int64_t tsMs,
                                 int64_t bucketMs);
    std::optional<int64_t> lookupBoardPkLocked(const std::string& boardId) const;
    std::optional<BoardMeta> lookupBoardMeta(sqlite3* reader, const std::string& boardId) const;
    void finalizePreparedStatements();

    std::string m_dbPath;
    std::atomic<bool> m_isOpen{false};
    std::atomic<bool> m_isInMemory{false};
    sqlite3* m_writer = nullptr;
    mutable std::mutex m_writeMutex;

    std::unordered_map<std::string, BoardMeta> m_boardMetaCache;
    std::unordered_map<uint64_t, psb::ChannelCalConfig> m_calCache;
    RetentionConfig m_retention;
    PruneResult m_lastPruneResult;

    sqlite3_stmt* m_stmtBegin = nullptr;
    sqlite3_stmt* m_stmtCommit = nullptr;
    sqlite3_stmt* m_stmtRollback = nullptr;
    sqlite3_stmt* m_stmtUpsertBoard = nullptr;
    sqlite3_stmt* m_stmtSelectBoardPk = nullptr;
    sqlite3_stmt* m_stmtInsertBoardSample = nullptr;
    sqlite3_stmt* m_stmtInsertChannelSample = nullptr;
    sqlite3_stmt* m_stmtUpsertChannelCal = nullptr;
    sqlite3_stmt* m_stmtUpsertRollup1m = nullptr;
    sqlite3_stmt* m_stmtInsertEvent = nullptr;
};

} // namespace psb::store
