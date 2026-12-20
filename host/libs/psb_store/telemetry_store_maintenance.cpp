// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "telemetry_store.h"

#include "store_detail.h"
#include "telemetry_store_internal.h"

#include <sqlite3.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace psb::store {

using namespace detail;

bool TelemetryStore::createSnapshotBackup(const std::string& destPath, std::string& errorOut) {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer) {
        errorOut = "database not open";
        return false;
    }
    std::error_code ec;
    std::filesystem::remove(destPath, ec);

    StmtGuard g;
    if (sqlite3_prepare_v2(m_writer, "VACUUM INTO ?;", -1, &g.stmt, nullptr) != SQLITE_OK) {
        errorOut = sqlite3_errmsg(m_writer);
        return false;
    }
    sqlite3_bind_text(g.stmt, 1, destPath.c_str(), static_cast<int>(destPath.size()), SQLITE_TRANSIENT);
    if (sqlite3_step(g.stmt) != SQLITE_DONE) {
        errorOut = sqlite3_errmsg(m_writer);
        return false;
    }
    return true;
}

SinkCursor TelemetryStore::getSinkCursor(const std::string& sinkName) const {
    SinkCursor cur;
    const auto reader = openReaderScope();
    if (!reader.db) {
        return cur;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(
            reader.db,
            "SELECT last_sample_id, last_board_sample_id, updated_ms "
            "FROM sink_cursors WHERE sink_name = ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return cur;
    }
    sqlite3_bind_text(g.stmt, 1, sinkName.c_str(), static_cast<int>(sinkName.size()), SQLITE_TRANSIENT);
    if (sqlite3_step(g.stmt) == SQLITE_ROW) {
        cur.lastSampleId = sqlite3_column_int64(g.stmt, 0);
        cur.lastBoardSampleId = sqlite3_column_int64(g.stmt, 1);
        cur.updatedMs = sqlite3_column_int64(g.stmt, 2);
    }
    return cur;
}

std::vector<UnpushedChannelRow> TelemetryStore::readUnpushedChannelBatch(
    const std::string& sinkName, int limit) const {
    std::vector<UnpushedChannelRow> rows;
    limit = std::max(1, std::min(limit, 10000));
    const auto cur = getSinkCursor(sinkName);

    const auto reader = openReaderScope();
    if (!reader.db) {
        return rows;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(
            reader.db,
            "SELECT c.sample_id, b.board_id, c.ch, c.ts_ms, b.voltage_unit_exp, b.current_unit_exp, "
            "       c.online, c.v_raw, c.i_raw, c.target_v_raw, c.op_target_v_raw, "
            "       c.status_flags, c.active_fault, c.fault_history "
            "FROM channel_samples c "
            "JOIN boards b ON b.board_pk = c.board_pk "
            "WHERE c.sample_id > ? "
            "ORDER BY c.sample_id ASC LIMIT ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return rows;
    }
    sqlite3_bind_int64(g.stmt, 1, cur.lastSampleId);
    sqlite3_bind_int(g.stmt, 2, limit);

    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
        UnpushedChannelRow r;
        r.sampleId = sqlite3_column_int64(g.stmt, 0);
        r.boardId = colText(g.stmt, 1);
        r.ch = sqlite3_column_int(g.stmt, 2);
        r.tsMs = sqlite3_column_int64(g.stmt, 3);
        r.voltageUnitExp = sqlite3_column_int(g.stmt, 4);
        r.currentUnitExp = sqlite3_column_int(g.stmt, 5);
        r.online = sqlite3_column_int(g.stmt, 6);
        r.vRaw = sqlite3_column_int64(g.stmt, 7);
        r.iRaw = sqlite3_column_int64(g.stmt, 8);
        r.targetVRaw = sqlite3_column_int64(g.stmt, 9);
        r.opTargetVRaw = sqlite3_column_int64(g.stmt, 10);
        r.statusFlags = sqlite3_column_int(g.stmt, 11);
        r.activeFault = sqlite3_column_int(g.stmt, 12);
        r.faultHistory = sqlite3_column_int(g.stmt, 13);
        rows.push_back(std::move(r));
    }
    return rows;
}

std::vector<UnpushedBoardRow> TelemetryStore::readUnpushedBoardBatch(
    const std::string& sinkName, int limit) const {
    std::vector<UnpushedBoardRow> rows;
    limit = std::max(1, std::min(limit, 10000));
    const auto cur = getSinkCursor(sinkName);

    const auto reader = openReaderScope();
    if (!reader.db) {
        return rows;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(
            reader.db,
            "SELECT bs.sample_id, b.board_id, bs.ts_ms, bs.state, "
            "       bs.board_temp_raw, bs.board_rh_raw, bs.ext_temp_raw, "
            "       bs.ext_rh_raw, bs.ext_press_raw, bs.ext_status, "
            "       bs.uptime_s, bs.sys_status, bs.fault_cause "
            "FROM board_samples bs "
            "JOIN boards b ON b.board_pk = bs.board_pk "
            "WHERE bs.sample_id > ? "
            "ORDER BY bs.sample_id ASC LIMIT ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return rows;
    }
    sqlite3_bind_int64(g.stmt, 1, cur.lastBoardSampleId);
    sqlite3_bind_int(g.stmt, 2, limit);

    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
        UnpushedBoardRow r;
        r.sampleId = sqlite3_column_int64(g.stmt, 0);
        r.boardId = colText(g.stmt, 1);
        r.tsMs = sqlite3_column_int64(g.stmt, 2);
        r.state = sqlite3_column_int(g.stmt, 3);
        r.boardTempRaw = sqlite3_column_int(g.stmt, 4);
        r.boardRhRaw = sqlite3_column_int(g.stmt, 5);
        r.extTempRaw = sqlite3_column_int(g.stmt, 6);
        r.extRhRaw = sqlite3_column_int(g.stmt, 7);
        r.extPressRaw = sqlite3_column_int(g.stmt, 8);
        r.extStatus = sqlite3_column_int(g.stmt, 9);
        r.uptimeS = static_cast<uint32_t>(sqlite3_column_int64(g.stmt, 10));
        r.sysStatus = sqlite3_column_int(g.stmt, 11);
        r.faultCause = sqlite3_column_int(g.stmt, 12);
        rows.push_back(std::move(r));
    }
    return rows;
}

bool TelemetryStore::advanceSinkCursor(const std::string& sinkName,
                                       int64_t lastSampleId,
                                       int64_t lastBoardSampleId,
                                       int64_t updatedMs) {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer) {
        return false;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(
            m_writer,
            "INSERT INTO sink_cursors(sink_name, last_sample_id, last_board_sample_id, updated_ms) "
            "VALUES(?, ?, ?, ?) "
            "ON CONFLICT(sink_name) DO UPDATE SET "
            "  last_sample_id = MAX(last_sample_id, excluded.last_sample_id), "
            "  last_board_sample_id = MAX(last_board_sample_id, excluded.last_board_sample_id), "
            "  updated_ms = excluded.updated_ms;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(g.stmt, 1, sinkName.c_str(), static_cast<int>(sinkName.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int64(g.stmt, 2, lastSampleId);
    sqlite3_bind_int64(g.stmt, 3, lastBoardSampleId);
    sqlite3_bind_int64(g.stmt, 4, updatedMs);
    return sqlite3_step(g.stmt) == SQLITE_DONE;
}

int64_t TelemetryStore::unpushedRowCount(const std::string& sinkName) const {
    const auto cur = getSinkCursor(sinkName);
    const auto reader = openReaderScope();
    if (!reader.db) {
        return 0;
    }
    int64_t total = 0;
    {
        StmtGuard g;
        if (sqlite3_prepare_v2(reader.db, "SELECT COUNT(*) FROM channel_samples WHERE sample_id > ?;",
                               -1, &g.stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(g.stmt, 1, cur.lastSampleId);
            if (sqlite3_step(g.stmt) == SQLITE_ROW) {
                total += sqlite3_column_int64(g.stmt, 0);
            }
        }
    }
    {
        StmtGuard g;
        if (sqlite3_prepare_v2(reader.db, "SELECT COUNT(*) FROM board_samples WHERE sample_id > ?;",
                               -1, &g.stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(g.stmt, 1, cur.lastBoardSampleId);
            if (sqlite3_step(g.stmt) == SQLITE_ROW) {
                total += sqlite3_column_int64(g.stmt, 0);
            }
        }
    }
    return total;
}

int64_t TelemetryStore::maxChannelSampleIdBefore(int64_t cutoffMs) const {
    const auto reader = openReaderScope();
    if (!reader.db) {
        return 0;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(reader.db,
                           "SELECT COALESCE(MAX(sample_id), 0) FROM channel_samples WHERE ts_ms < ?;",
                           -1, &g.stmt, nullptr) != SQLITE_OK) {
        return 0;
    }
    sqlite3_bind_int64(g.stmt, 1, cutoffMs);
    if (sqlite3_step(g.stmt) == SQLITE_ROW) {
        return sqlite3_column_int64(g.stmt, 0);
    }
    return 0;
}

int64_t TelemetryStore::maxBoardSampleIdBefore(int64_t cutoffMs) const {
    const auto reader = openReaderScope();
    if (!reader.db) {
        return 0;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(reader.db,
                           "SELECT COALESCE(MAX(sample_id), 0) FROM board_samples WHERE ts_ms < ?;",
                           -1, &g.stmt, nullptr) != SQLITE_OK) {
        return 0;
    }
    sqlite3_bind_int64(g.stmt, 1, cutoffMs);
    if (sqlite3_step(g.stmt) == SQLITE_ROW) {
        return sqlite3_column_int64(g.stmt, 0);
    }
    return 0;
}

int64_t TelemetryStore::totalSampleCount() const {
    const auto reader = openReaderScope();
    if (!reader.db) {
        return 0;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(reader.db, "SELECT COUNT(*) FROM channel_samples;", -1, &g.stmt, nullptr) != SQLITE_OK) {
        return 0;
    }
    if (sqlite3_step(g.stmt) == SQLITE_ROW) {
        return sqlite3_column_int64(g.stmt, 0);
    }
    return 0;
}

int64_t TelemetryStore::dbFileSizeBytes() const {
    if (m_dbPath.empty() || m_isInMemory.load() || isInMemoryDbPath(m_dbPath)) {
        return 0;
    }
    std::error_code ec;
    int64_t size = 0;
    auto addIfExists = [&](const std::string& p) {
        if (std::filesystem::exists(p, ec)) {
            auto s = std::filesystem::file_size(p, ec);
            if (!ec) {
                size += static_cast<int64_t>(s);
            }
        }
    };
    addIfExists(m_dbPath);
    addIfExists(m_dbPath + "-wal");
    return size;
}

void TelemetryStore::initRetentionDefaults(const RetentionConfig& defaults) {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    m_retention.rawRetentionDays = std::max(0, std::min(defaults.rawRetentionDays, 3650));
    m_retention.rollupRetentionDays = std::max(0, std::min(defaults.rollupRetentionDays, 3650));
    if (!m_writer) {
        return;
    }

    StmtGuard g;
    if (sqlite3_prepare_v2(
            m_writer,
            "SELECT key, value FROM monitor_settings "
            "WHERE key IN ('raw_retention_days', 'rollup_retention_days');",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return;
    }
    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
        const std::string key = colText(g.stmt, 0);
        const std::string val = colText(g.stmt, 1);
        try {
            const int parsed = std::stoi(val);
            if (parsed >= 0 && parsed <= 3650) {
                if (key == "raw_retention_days") {
                    m_retention.rawRetentionDays = parsed;
                } else if (key == "rollup_retention_days") {
                    m_retention.rollupRetentionDays = parsed;
                }
            }
        } catch (const std::exception&) {
            // Ignore malformed persisted setting and keep default.
        }
    }
}

RetentionConfig TelemetryStore::getRetentionConfig() const {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    return m_retention;
}

bool TelemetryStore::setRetentionConfig(const RetentionConfig& cfg, std::string& errorOut) {
    if (cfg.rawRetentionDays < 0 || cfg.rawRetentionDays > 3650) {
        errorOut = "rawRetentionDays must be between 0 and 3650";
        return false;
    }
    if (cfg.rollupRetentionDays < 0 || cfg.rollupRetentionDays > 3650) {
        errorOut = "rollupRetentionDays must be between 0 and 3650";
        return false;
    }

    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer) {
        errorOut = "database not open";
        return false;
    }
    if (!beginImmediateLocked()) {
        errorOut = sqlite3_errmsg(m_writer);
        return false;
    }

    auto upsertSetting = [&](const char* key, int value) -> bool {
        StmtGuard g;
        if (sqlite3_prepare_v2(
                m_writer,
                "INSERT INTO monitor_settings(key, value) VALUES(?, ?) "
                "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
                -1, &g.stmt, nullptr) != SQLITE_OK) {
            errorOut = sqlite3_errmsg(m_writer);
            return false;
        }
        const std::string valStr = std::to_string(value);
        sqlite3_bind_text(g.stmt, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_text(g.stmt, 2, valStr.c_str(), static_cast<int>(valStr.size()), SQLITE_TRANSIENT);
        if (sqlite3_step(g.stmt) != SQLITE_DONE) {
            errorOut = sqlite3_errmsg(m_writer);
            return false;
        }
        return true;
    };

    const bool ok = upsertSetting("raw_retention_days", cfg.rawRetentionDays) &&
                    upsertSetting("rollup_retention_days", cfg.rollupRetentionDays);

    if (!commitOrRollbackLocked(ok)) {
        if (errorOut.empty()) {
            errorOut = sqlite3_errmsg(m_writer);
        }
        return false;
    }
    m_retention = cfg;
    return true;
}

PruneResult TelemetryStore::pruneOldData(int64_t nowMs,
                                         std::optional<int64_t> maxSafeChannelSampleId,
                                         std::optional<int64_t> maxSafeBoardSampleId,
                                         bool compact) {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    PruneResult res;
    res.prunedAtMs = nowMs;
    if (!m_writer || !beginImmediateLocked()) {
        return res;
    }

    const RetentionConfig cfg = m_retention;
    constexpr int64_t kDayMs = 86400000LL;

    auto execDeleteCount = [&](const char* sql,
                               int64_t cutoffMs,
                               std::optional<int64_t> maxSafeId,
                               int64_t& deletedOut) -> bool {
        StmtGuard g;
        if (sqlite3_prepare_v2(m_writer, sql, -1, &g.stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_int64(g.stmt, 1, cutoffMs);
        if (maxSafeId.has_value()) {
            sqlite3_bind_int64(g.stmt, 2, *maxSafeId);
        }
        if (sqlite3_step(g.stmt) != SQLITE_DONE) {
            return false;
        }
        deletedOut = static_cast<int64_t>(sqlite3_changes(m_writer));
        return true;
    };

    bool ok = true;
    if (cfg.rawRetentionDays > 0) {
        const int64_t rawCutoffMs = nowMs - static_cast<int64_t>(cfg.rawRetentionDays) * kDayMs;
        ok = execDeleteCount(
                 maxSafeChannelSampleId.has_value()
                     ? "DELETE FROM channel_samples WHERE ts_ms < ? AND sample_id <= ?;"
                     : "DELETE FROM channel_samples WHERE ts_ms < ?;",
                 rawCutoffMs,
                 maxSafeChannelSampleId,
                 res.deletedChannelSamples) &&
             execDeleteCount(
                 maxSafeBoardSampleId.has_value()
                     ? "DELETE FROM board_samples WHERE ts_ms < ? AND sample_id <= ?;"
                     : "DELETE FROM board_samples WHERE ts_ms < ?;",
                 rawCutoffMs,
                 maxSafeBoardSampleId,
                 res.deletedBoardSamples);
    }

    if (ok && cfg.rollupRetentionDays > 0) {
        const int64_t rollupCutoffMs = nowMs - static_cast<int64_t>(cfg.rollupRetentionDays) * kDayMs;
        ok = execDeleteCount("DELETE FROM channel_rollup_1m WHERE bucket_ms < ?;",
                             rollupCutoffMs,
                             std::nullopt,
                             res.deletedRollups) &&
             execDeleteCount("DELETE FROM service_events WHERE ts_ms < ?;",
                             rollupCutoffMs,
                             std::nullopt,
                             res.deletedEvents);
    }

    if (!commitOrRollbackLocked(ok)) {
        res = PruneResult{};
        res.prunedAtMs = nowMs;
        return res;
    }

    const int64_t totalDeleted = res.deletedChannelSamples +
                                 res.deletedBoardSamples +
                                 res.deletedRollups +
                                 res.deletedEvents;
    if (compact && totalDeleted > 0) {
        sqlite3_exec(m_writer, "PRAGMA incremental_vacuum(256);", nullptr, nullptr, nullptr);
        sqlite3_exec(m_writer, "PRAGMA wal_checkpoint(PASSIVE);", nullptr, nullptr, nullptr);
    }

    m_lastPruneResult = res;
    return res;
}

PruneResult TelemetryStore::lastPruneResult() const {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    return m_lastPruneResult;
}

} // namespace psb::store
