// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "telemetry_store.h"

#include "store_detail.h"
#include "telemetry_store_internal.h"
#include "types.h"

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <limits>
#include <sstream>

namespace psb::store {

using namespace detail;

namespace {

struct BitOrCtx {
    int64_t acc = 0;
    int hasValue = 0;
};

void bitOrStep(sqlite3_context* ctx, int argc, sqlite3_value** argv) {
    if (argc < 1 || sqlite3_value_type(argv[0]) == SQLITE_NULL) {
        return;
    }
    auto* state = static_cast<BitOrCtx*>(sqlite3_aggregate_context(ctx, sizeof(BitOrCtx)));
    if (!state) {
        return;
    }
    state->acc |= sqlite3_value_int64(argv[0]);
    state->hasValue = 1;
}

void bitOrFinal(sqlite3_context* ctx) {
    auto* state = static_cast<BitOrCtx*>(sqlite3_aggregate_context(ctx, 0));
    if (!state || !state->hasValue) {
        sqlite3_result_int64(ctx, 0);
        return;
    }
    sqlite3_result_int64(ctx, state->acc);
}

} // namespace

TelemetryStore::ReaderScope::~ReaderScope() {
    if (ownsConnection && db) {
        sqlite3_close_v2(db);
    }
}

TelemetryStore::~TelemetryStore() {
    close();
}

void TelemetryStore::registerFunctions(sqlite3* db) {
    sqlite3_create_function_v2(
        db,
        "bit_or",
        1,
        SQLITE_UTF8 | SQLITE_DETERMINISTIC,
        nullptr,
        nullptr,
        bitOrStep,
        bitOrFinal,
        nullptr);
}

bool TelemetryStore::execWriter(const char* sql, std::string& errorOut) {
    char* errMsg = nullptr;
    const int rc = sqlite3_exec(m_writer, sql, nullptr, nullptr, &errMsg);
    if (rc != SQLITE_OK) {
        errorOut = errMsg ? errMsg : sqlite3_errmsg(m_writer);
        if (errMsg) {
            sqlite3_free(errMsg);
        }
        return false;
    }
    return true;
}

void TelemetryStore::finalizePreparedStatements() {
    auto fin = [](sqlite3_stmt*& s) {
        if (s) {
            sqlite3_finalize(s);
            s = nullptr;
        }
    };
    fin(m_stmtBegin);
    fin(m_stmtCommit);
    fin(m_stmtRollback);
    fin(m_stmtUpsertBoard);
    fin(m_stmtSelectBoardPk);
    fin(m_stmtInsertBoardSample);
    fin(m_stmtInsertChannelSample);
    fin(m_stmtUpsertChannelCal);
    fin(m_stmtUpsertRollup1m);
    fin(m_stmtInsertEvent);
}

void TelemetryStore::closeLocked() {
    m_isOpen.store(false);
    finalizePreparedStatements();
    if (m_writer) {
        sqlite3_close_v2(m_writer);
        m_writer = nullptr;
    }
    m_boardMetaCache.clear();
    m_calCache.clear();
    m_lastPruneResult = PruneResult{};
}

bool TelemetryStore::open(const std::string& dbPath, std::string& errorOut) {
    if (dbPath.empty()) {
        errorOut = "database path cannot be empty";
        return false;
    }

    std::lock_guard<std::mutex> lock(m_writeMutex);
    closeLocked();
    m_retention = RetentionConfig{};
    m_dbPath = dbPath;
    const bool inMemory = isInMemoryDbPath(dbPath);
    m_isInMemory.store(inMemory);

    if (!inMemory) {
        // Ensure parent directory exists if specified.
        std::error_code ec;
        const auto parent = std::filesystem::path(dbPath).parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
        }
    }

    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX;
    if (dbPath.rfind("file:", 0) == 0) {
        flags |= SQLITE_OPEN_URI;
    }
    if (sqlite3_open_v2(dbPath.c_str(), &m_writer, flags, nullptr) != SQLITE_OK) {
        errorOut = m_writer ? sqlite3_errmsg(m_writer) : "sqlite3_open_v2 failed";
        closeLocked();
        m_dbPath.clear();
        m_isInMemory.store(false);
        return false;
    }

    registerFunctions(m_writer);

    static constexpr const char* kPragmas = R"sql(
        PRAGMA journal_mode=WAL;
        PRAGMA synchronous=NORMAL;
        PRAGMA busy_timeout=5000;
        PRAGMA temp_store=MEMORY;
        PRAGMA cache_size=-16000;
        PRAGMA wal_autocheckpoint=1000;
        PRAGMA auto_vacuum=INCREMENTAL;
    )sql";
    if (!execWriter(kPragmas, errorOut)) {
        closeLocked();
        m_dbPath.clear();
        m_isInMemory.store(false);
        return false;
    }

    static constexpr const char* kSchema = R"sql(
        CREATE TABLE IF NOT EXISTS boards (
            board_pk INTEGER PRIMARY KEY,
            board_id TEXT UNIQUE NOT NULL,
            variant_id INTEGER,
            hw_revision INTEGER,
            current_unit_exp INTEGER DEFAULT -12,
            voltage_unit_exp INTEGER NOT NULL DEFAULT -3,
            supported_channels INTEGER
        );

        CREATE TABLE IF NOT EXISTS board_samples (
            sample_id INTEGER PRIMARY KEY,
            board_pk INTEGER NOT NULL,
            ts_ms INTEGER NOT NULL,
            state INTEGER,
            board_temp_raw INTEGER,
            board_rh_raw INTEGER,
            ext_temp_raw INTEGER,
            ext_rh_raw INTEGER,
            ext_press_raw INTEGER,
            ext_status INTEGER,
            uptime_s INTEGER,
            sys_status INTEGER,
            fault_cause INTEGER
        );
        CREATE INDEX IF NOT EXISTS idx_board_samples_pk_ts
            ON board_samples(board_pk, ts_ms);

        CREATE TABLE IF NOT EXISTS channel_samples (
            sample_id INTEGER PRIMARY KEY,
            board_pk INTEGER NOT NULL,
            ch INTEGER NOT NULL,
            ts_ms INTEGER NOT NULL,
            online INTEGER,
            v_raw INTEGER,
            i_raw INTEGER,
            target_v_raw INTEGER,
            op_target_v_raw INTEGER,
            status_flags INTEGER,
            active_fault INTEGER,
            fault_history INTEGER,
            raw_adc_v INTEGER,
            raw_adc_i INTEGER
        );
        CREATE INDEX IF NOT EXISTS idx_ch_samples_pk_ch_ts
            ON channel_samples(board_pk, ch, ts_ms);
        CREATE INDEX IF NOT EXISTS idx_ch_samples_anomaly
            ON channel_samples(board_pk, ch, ts_ms)
            WHERE active_fault != 0 OR (status_flags & 0x0068) != 0;

        CREATE TABLE IF NOT EXISTS channel_cal_configs (
            board_pk INTEGER NOT NULL,
            ch INTEGER NOT NULL,
            updated_ms INTEGER NOT NULL,
            out_cal_k INTEGER NOT NULL,
            out_cal_k_exp INTEGER NOT NULL,
            out_cal_b INTEGER NOT NULL,
            meas_v_cal_k INTEGER NOT NULL,
            meas_v_cal_k_exp INTEGER NOT NULL,
            meas_v_cal_b INTEGER NOT NULL,
            meas_i_cal_k INTEGER NOT NULL,
            meas_i_cal_k_exp INTEGER NOT NULL,
            meas_i_cal_b INTEGER NOT NULL,
            PRIMARY KEY(board_pk, ch)
        ) WITHOUT ROWID;

        CREATE TABLE IF NOT EXISTS channel_rollup_1m (
            board_pk INTEGER,
            ch INTEGER,
            bucket_ms INTEGER,
            sample_count INTEGER,
            v_min INTEGER,
            v_max INTEGER,
            v_sum INTEGER,
            target_v_last INTEGER,
            i_min INTEGER,
            i_max INTEGER,
            i_sum INTEGER,
            status_or INTEGER,
            fault_or INTEGER,
            PRIMARY KEY(board_pk, ch, bucket_ms)
        ) WITHOUT ROWID;

        CREATE TABLE IF NOT EXISTS service_events (
            event_id INTEGER PRIMARY KEY,
            seq INTEGER,
            ts_ms INTEGER NOT NULL,
            kind INTEGER,
            source TEXT,
            text TEXT
        );
        CREATE INDEX IF NOT EXISTS idx_service_events_ts
            ON service_events(ts_ms);

        CREATE TABLE IF NOT EXISTS sink_cursors (
            sink_name TEXT PRIMARY KEY,
            last_sample_id INTEGER NOT NULL,
            last_board_sample_id INTEGER NOT NULL,
            updated_ms INTEGER NOT NULL
        );

        CREATE TABLE IF NOT EXISTS monitor_settings (
            key TEXT PRIMARY KEY,
            value TEXT NOT NULL
        );
    )sql";

    if (!execWriter(kSchema, errorOut)) {
        closeLocked();
        m_dbPath.clear();
        m_isInMemory.store(false);
        return false;
    }

    // Idempotent non-destructive migration for existing databases created prior to Option C.
    {
        bool hasRawAdcV = false;
        bool hasRawAdcI = false;
        sqlite3_stmt* pragmaStmt = nullptr;
        if (sqlite3_prepare_v2(m_writer, "PRAGMA table_info(channel_samples);", -1, &pragmaStmt, nullptr) == SQLITE_OK) {
            while (sqlite3_step(pragmaStmt) == SQLITE_ROW) {
                const unsigned char* colText = sqlite3_column_text(pragmaStmt, 1);
                if (colText) {
                    const std::string colName(reinterpret_cast<const char*>(colText));
                    if (colName == "raw_adc_v") hasRawAdcV = true;
                    if (colName == "raw_adc_i") hasRawAdcI = true;
                }
            }
            sqlite3_finalize(pragmaStmt);
        }
        if ((!hasRawAdcV && !execWriter("ALTER TABLE channel_samples ADD COLUMN raw_adc_v INTEGER;", errorOut)) ||
            (!hasRawAdcI && !execWriter("ALTER TABLE channel_samples ADD COLUMN raw_adc_i INTEGER;", errorOut))) {
            closeLocked();
            m_dbPath.clear();
            m_isInMemory.store(false);
            return false;
        }

        bool hasVoltageUnitExp = false;
        if (sqlite3_prepare_v2(m_writer, "PRAGMA table_info(boards);", -1, &pragmaStmt, nullptr) == SQLITE_OK) {
            while (sqlite3_step(pragmaStmt) == SQLITE_ROW) {
                const unsigned char* colText = sqlite3_column_text(pragmaStmt, 1);
                if (colText && std::string(reinterpret_cast<const char*>(colText)) == "voltage_unit_exp") {
                    hasVoltageUnitExp = true;
                }
            }
            sqlite3_finalize(pragmaStmt);
        }
        if (!hasVoltageUnitExp &&
            !execWriter("ALTER TABLE boards ADD COLUMN voltage_unit_exp INTEGER NOT NULL DEFAULT -1;", errorOut)) {
            closeLocked();
            m_dbPath.clear();
            m_isInMemory.store(false);
            return false;
        }
    }

    auto prep = [&](const char* sql, sqlite3_stmt*& outStmt) -> bool {
        if (sqlite3_prepare_v2(m_writer, sql, -1, &outStmt, nullptr) != SQLITE_OK) {
            errorOut = sqlite3_errmsg(m_writer);
            return false;
        }
        return true;
    };

    if (!prep("BEGIN IMMEDIATE;", m_stmtBegin) ||
        !prep("COMMIT;", m_stmtCommit) ||
        !prep("ROLLBACK;", m_stmtRollback) ||
        !prep(R"sql(
            INSERT INTO boards(board_id, variant_id, hw_revision, current_unit_exp, voltage_unit_exp, supported_channels)
            VALUES(?, ?, ?, ?, ?, ?)
            ON CONFLICT(board_id) DO UPDATE SET
                variant_id = excluded.variant_id,
                hw_revision = excluded.hw_revision,
                current_unit_exp = excluded.current_unit_exp,
                voltage_unit_exp = excluded.voltage_unit_exp,
                supported_channels = excluded.supported_channels;
        )sql", m_stmtUpsertBoard) ||
        !prep("SELECT board_pk FROM boards WHERE board_id = ?;", m_stmtSelectBoardPk) ||
        !prep(R"sql(
            INSERT INTO board_samples(
                board_pk, ts_ms, state, board_temp_raw, board_rh_raw,
                ext_temp_raw, ext_rh_raw, ext_press_raw, ext_status,
                uptime_s, sys_status, fault_cause
            ) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);
        )sql", m_stmtInsertBoardSample) ||
        !prep(R"sql(
            INSERT INTO channel_samples(
                board_pk, ch, ts_ms, online, v_raw, i_raw,
                target_v_raw, op_target_v_raw, status_flags, active_fault, fault_history,
                raw_adc_v, raw_adc_i
            ) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);
        )sql", m_stmtInsertChannelSample) ||
        !prep(R"sql(
            INSERT INTO channel_cal_configs(
                board_pk, ch, updated_ms,
                out_cal_k, out_cal_k_exp, out_cal_b,
                meas_v_cal_k, meas_v_cal_k_exp, meas_v_cal_b,
                meas_i_cal_k, meas_i_cal_k_exp, meas_i_cal_b
            ) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(board_pk, ch) DO UPDATE SET
                updated_ms = excluded.updated_ms,
                out_cal_k = excluded.out_cal_k,
                out_cal_k_exp = excluded.out_cal_k_exp,
                out_cal_b = excluded.out_cal_b,
                meas_v_cal_k = excluded.meas_v_cal_k,
                meas_v_cal_k_exp = excluded.meas_v_cal_k_exp,
                meas_v_cal_b = excluded.meas_v_cal_b,
                meas_i_cal_k = excluded.meas_i_cal_k,
                meas_i_cal_k_exp = excluded.meas_i_cal_k_exp,
                meas_i_cal_b = excluded.meas_i_cal_b;
        )sql", m_stmtUpsertChannelCal) ||
        !prep(R"sql(
            INSERT INTO channel_rollup_1m(
                board_pk, ch, bucket_ms, sample_count,
                v_min, v_max, v_sum, target_v_last,
                i_min, i_max, i_sum, status_or, fault_or
            ) VALUES(?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(board_pk, ch, bucket_ms) DO UPDATE SET
                sample_count = sample_count + 1,
                v_min = MIN(v_min, excluded.v_min),
                v_max = MAX(v_max, excluded.v_max),
                v_sum = v_sum + excluded.v_sum,
                target_v_last = excluded.target_v_last,
                i_min = MIN(i_min, excluded.i_min),
                i_max = MAX(i_max, excluded.i_max),
                i_sum = i_sum + excluded.i_sum,
                status_or = status_or | excluded.status_or,
                fault_or = fault_or | excluded.fault_or;
        )sql", m_stmtUpsertRollup1m) ||
        !prep(R"sql(
            INSERT INTO service_events(seq, ts_ms, kind, source, text)
            VALUES(?, ?, ?, ?, ?);
        )sql", m_stmtInsertEvent)) {
        closeLocked();
        m_dbPath.clear();
        m_isInMemory.store(false);
        return false;
    }

    m_isOpen.store(true);
    return true;
}

void TelemetryStore::close() {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    closeLocked();
}

bool TelemetryStore::isOpen() const {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    return m_writer != nullptr;
}

sqlite3* TelemetryStore::openReader() const {
    if (!m_isOpen.load() || m_dbPath.empty() || m_isInMemory.load()) {
        return nullptr;
    }
    sqlite3* db = nullptr;
    int flags = SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX;
    if (m_dbPath.rfind("file:", 0) == 0) {
        flags |= SQLITE_OPEN_URI;
    }
    if (sqlite3_open_v2(m_dbPath.c_str(), &db, flags, nullptr) != SQLITE_OK) {
        if (db) {
            sqlite3_close_v2(db);
        }
        return nullptr;
    }
    registerFunctions(db);
    sqlite3_exec(db,
                 "PRAGMA busy_timeout=5000; PRAGMA temp_store=MEMORY; PRAGMA cache_size=-16000;",
                 nullptr, nullptr, nullptr);
    return db;
}

TelemetryStore::ReaderScope TelemetryStore::openReaderScope() const {
    ReaderScope scope;
    if (!m_isOpen.load()) {
        return scope;
    }
    if (m_isInMemory.load()) {
        scope.writeLock = std::unique_lock<std::mutex>(m_writeMutex);
        scope.db = m_writer;
        scope.ownsConnection = false;
        return scope;
    }
    scope.db = openReader();
    scope.ownsConnection = (scope.db != nullptr);
    return scope;
}

bool TelemetryStore::beginImmediateLocked() {
    sqlite3_reset(m_stmtBegin);
    if (sqlite3_step(m_stmtBegin) != SQLITE_DONE) {
        sqlite3_reset(m_stmtBegin);
        return false;
    }
    return true;
}

bool TelemetryStore::commitOrRollbackLocked(bool ok) {
    if (ok) {
        sqlite3_reset(m_stmtCommit);
        ok = (sqlite3_step(m_stmtCommit) == SQLITE_DONE);
        sqlite3_reset(m_stmtCommit);
    } else {
        sqlite3_reset(m_stmtRollback);
        sqlite3_step(m_stmtRollback);
        sqlite3_reset(m_stmtRollback);
    }
    sqlite3_reset(m_stmtBegin);
    return ok;
}

int64_t TelemetryStore::upsertBoardLocked(const psb::svc::BoardSnapshot& board) {
    const int newIExp = board.systemInfo.currentUnitExp;
    const int newVExp = board.systemInfo.voltageUnitExp;

    auto scaleColumnExpr = [](const char* col, int delta) -> std::string {
        if (delta == 0) {
            return col;
        }
        int64_t factor = 1;
        const int mag = std::abs(delta);
        for (int i = 0; i < mag; ++i) {
            factor *= 10;
        }
        if (delta > 0) {
            const int64_t lim = std::numeric_limits<int64_t>::max() / factor;
            std::ostringstream oss;
            oss << "CASE WHEN " << col << " > " << lim << " THEN " << std::numeric_limits<int64_t>::max()
                << " WHEN " << col << " < -" << lim << " THEN -" << std::numeric_limits<int64_t>::max()
                << " ELSE " << col << " * " << factor << " END";
            return oss.str();
        }
        const int64_t half = factor / 2;
        std::ostringstream oss;
        oss << "CASE WHEN " << col << " >= 0 THEN (" << col << " + " << half << ") / " << factor
            << " ELSE (" << col << " - " << half << ") / " << factor << " END";
        return oss.str();
    };

    auto runRescaleUpdate = [&](const std::string& sql, int64_t boardPk) -> bool {
        StmtGuard upd;
        if (sqlite3_prepare_v2(m_writer, sql.c_str(), -1, &upd.stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        sqlite3_bind_int64(upd.stmt, 1, boardPk);
        return sqlite3_step(upd.stmt) == SQLITE_DONE;
    };

    auto it = m_boardMetaCache.find(board.boardId);
    std::optional<BoardMeta> existingMeta;
    if (it != m_boardMetaCache.end()) {
        existingMeta = it->second;
    } else {
        existingMeta = lookupBoardMeta(m_writer, board.boardId);
    }

    if (existingMeta.has_value()) {
        const int oldIExp = existingMeta->currentUnitExp;
        const int oldVExp = existingMeta->voltageUnitExp;
        if (oldVExp != newVExp || oldIExp != newIExp) {
            auto inRange = [](int e) { return e >= -18 && e <= 6; };
            const int deltaV = oldVExp - newVExp;
            const int deltaI = oldIExp - newIExp;
            if (!inRange(oldVExp) || !inRange(newVExp) ||
                !inRange(oldIExp) || !inRange(newIExp) ||
                std::abs(deltaV) > 12 || std::abs(deltaI) > 12) {
                return 0;
            }
            if (deltaV != 0 || deltaI != 0) {
                std::ostringstream chSql;
                chSql << "UPDATE channel_samples SET ";
                bool first = true;
                if (deltaV != 0) {
                    chSql << "v_raw = " << scaleColumnExpr("v_raw", deltaV)
                          << ", target_v_raw = " << scaleColumnExpr("target_v_raw", deltaV)
                          << ", op_target_v_raw = " << scaleColumnExpr("op_target_v_raw", deltaV);
                    first = false;
                }
                if (deltaI != 0) {
                    if (!first) chSql << ", ";
                    chSql << "i_raw = " << scaleColumnExpr("i_raw", deltaI);
                }
                chSql << " WHERE board_pk = ?;";
                if (!runRescaleUpdate(chSql.str(), existingMeta->boardPk)) {
                    return 0;
                }

                std::ostringstream ruSql;
                ruSql << "UPDATE channel_rollup_1m SET ";
                first = true;
                if (deltaV != 0) {
                    ruSql << "v_min = " << scaleColumnExpr("v_min", deltaV)
                          << ", v_max = " << scaleColumnExpr("v_max", deltaV)
                          << ", v_sum = " << scaleColumnExpr("v_sum", deltaV)
                          << ", target_v_last = " << scaleColumnExpr("target_v_last", deltaV);
                    first = false;
                }
                if (deltaI != 0) {
                    if (!first) ruSql << ", ";
                    ruSql << "i_min = " << scaleColumnExpr("i_min", deltaI)
                          << ", i_max = " << scaleColumnExpr("i_max", deltaI)
                          << ", i_sum = " << scaleColumnExpr("i_sum", deltaI);
                }
                ruSql << " WHERE board_pk = ?;";
                if (!runRescaleUpdate(ruSql.str(), existingMeta->boardPk)) {
                    return 0;
                }
            }
        }
    }

    sqlite3_reset(m_stmtUpsertBoard);
    sqlite3_clear_bindings(m_stmtUpsertBoard);
    sqlite3_bind_text(m_stmtUpsertBoard, 1, board.boardId.c_str(),
                      static_cast<int>(board.boardId.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int(m_stmtUpsertBoard, 2, board.systemInfo.variantId);
    sqlite3_bind_int(m_stmtUpsertBoard, 3, board.systemInfo.boardHwRevision);
    sqlite3_bind_int(m_stmtUpsertBoard, 4, newIExp);
    sqlite3_bind_int(m_stmtUpsertBoard, 5, newVExp);
    sqlite3_bind_int(m_stmtUpsertBoard, 6, board.systemInfo.supportedChannels);
    const bool upsertOk = (sqlite3_step(m_stmtUpsertBoard) == SQLITE_DONE);
    sqlite3_reset(m_stmtUpsertBoard);
    if (!upsertOk) {
        return 0;
    }

    if (existingMeta.has_value()) {
        existingMeta->currentUnitExp = newIExp;
        existingMeta->voltageUnitExp = newVExp;
        m_boardMetaCache[board.boardId] = *existingMeta;
        return existingMeta->boardPk;
    }

    sqlite3_reset(m_stmtSelectBoardPk);
    sqlite3_clear_bindings(m_stmtSelectBoardPk);
    sqlite3_bind_text(m_stmtSelectBoardPk, 1, board.boardId.c_str(),
                      static_cast<int>(board.boardId.size()), SQLITE_TRANSIENT);
    int64_t pk = 0;
    if (sqlite3_step(m_stmtSelectBoardPk) == SQLITE_ROW) {
        pk = sqlite3_column_int64(m_stmtSelectBoardPk, 0);
        m_boardMetaCache[board.boardId] = BoardMeta{pk, newIExp, newVExp};
    }
    sqlite3_reset(m_stmtSelectBoardPk);
    return pk;
}

bool TelemetryStore::recordBoardSampleLocked(const psb::svc::BoardSnapshot& board,
                                             int64_t tsMs,
                                             int64_t bucketMs) {
    if (board.state != psb::svc::BoardConnectionState::Online) {
        return true;
    }
    const int64_t boardPk = upsertBoardLocked(board);
    if (boardPk <= 0) {
        return false;
    }

    const auto ext = board.extEnv();
    sqlite3_reset(m_stmtInsertBoardSample);
    sqlite3_clear_bindings(m_stmtInsertBoardSample);
    sqlite3_bind_int64(m_stmtInsertBoardSample, 1, boardPk);
    sqlite3_bind_int64(m_stmtInsertBoardSample, 2, tsMs);
    sqlite3_bind_int(m_stmtInsertBoardSample, 3, static_cast<int>(board.state));
    sqlite3_bind_int(m_stmtInsertBoardSample, 4, board.systemInfo.boardTempRaw);
    sqlite3_bind_int(m_stmtInsertBoardSample, 5, board.systemInfo.boardHumidityRaw);
    sqlite3_bind_int(m_stmtInsertBoardSample, 6, ext.temperatureRaw);
    sqlite3_bind_int(m_stmtInsertBoardSample, 7, ext.humidityRaw);
    sqlite3_bind_int(m_stmtInsertBoardSample, 8, ext.pressureRaw);
    sqlite3_bind_int(m_stmtInsertBoardSample, 9, ext.status);
    sqlite3_bind_int64(m_stmtInsertBoardSample, 10, static_cast<int64_t>(board.systemInfo.uptimeSec));
    sqlite3_bind_int(m_stmtInsertBoardSample, 11, board.systemInfo.sysStatus);
    sqlite3_bind_int(m_stmtInsertBoardSample, 12, board.systemInfo.faultCause);
    const bool boardOk = (sqlite3_step(m_stmtInsertBoardSample) == SQLITE_DONE);
    sqlite3_reset(m_stmtInsertBoardSample);
    if (!boardOk) {
        return false;
    }

    for (const auto& ch : board.channels) {
        sqlite3_reset(m_stmtInsertChannelSample);
        sqlite3_clear_bindings(m_stmtInsertChannelSample);
        sqlite3_bind_int64(m_stmtInsertChannelSample, 1, boardPk);
        sqlite3_bind_int(m_stmtInsertChannelSample, 2, ch.channelIndex);
        sqlite3_bind_int64(m_stmtInsertChannelSample, 3, tsMs);
        sqlite3_bind_int(m_stmtInsertChannelSample, 4, ch.online ? 1 : 0);
        sqlite3_bind_int(m_stmtInsertChannelSample, 5, ch.live.voltageRaw);
        sqlite3_bind_int(m_stmtInsertChannelSample, 6, ch.live.currentRaw);
        sqlite3_bind_int(m_stmtInsertChannelSample, 7, ch.config.configuredTargetVRaw);
        sqlite3_bind_int(m_stmtInsertChannelSample, 8, ch.live.operationalTargetVoltageRaw);
        sqlite3_bind_int(m_stmtInsertChannelSample, 9, ch.live.status);
        sqlite3_bind_int(m_stmtInsertChannelSample, 10, ch.live.activeFault);
        sqlite3_bind_int(m_stmtInsertChannelSample, 11, ch.live.faultHistory);
        if (ch.live.hasRawAdcVoltage) {
            sqlite3_bind_int(m_stmtInsertChannelSample, 12, ch.live.rawAdcVoltage);
        } else {
            sqlite3_bind_null(m_stmtInsertChannelSample, 12);
        }
        if (ch.live.hasRawAdcCurrent) {
            sqlite3_bind_int(m_stmtInsertChannelSample, 13, ch.live.rawAdcCurrent);
        } else {
            sqlite3_bind_null(m_stmtInsertChannelSample, 13);
        }
        const bool chOk = (sqlite3_step(m_stmtInsertChannelSample) == SQLITE_DONE);
        sqlite3_reset(m_stmtInsertChannelSample);
        if (!chOk) {
            return false;
        }

        const uint64_t calKey = (static_cast<uint64_t>(boardPk) << 16) |
                                (static_cast<uint64_t>(ch.channelIndex) & 0xFFFFULL);
        const auto& cal = ch.calibration;
        auto calIt = m_calCache.find(calKey);
        const bool calChanged = (calIt == m_calCache.end()) ||
                                calIt->second.outCalK != cal.outCalK ||
                                calIt->second.outCalKExp != cal.outCalKExp ||
                                calIt->second.outCalB != cal.outCalB ||
                                calIt->second.measVCalK != cal.measVCalK ||
                                calIt->second.measVCalKExp != cal.measVCalKExp ||
                                calIt->second.measVCalB != cal.measVCalB ||
                                calIt->second.measICalK != cal.measICalK ||
                                calIt->second.measICalKExp != cal.measICalKExp ||
                                calIt->second.measICalB != cal.measICalB;
        if (calChanged) {
            sqlite3_reset(m_stmtUpsertChannelCal);
            sqlite3_clear_bindings(m_stmtUpsertChannelCal);
            sqlite3_bind_int64(m_stmtUpsertChannelCal, 1, boardPk);
            sqlite3_bind_int(m_stmtUpsertChannelCal, 2, ch.channelIndex);
            sqlite3_bind_int64(m_stmtUpsertChannelCal, 3, tsMs);
            sqlite3_bind_int64(m_stmtUpsertChannelCal, 4, static_cast<int64_t>(cal.outCalK));
            sqlite3_bind_int(m_stmtUpsertChannelCal, 5, cal.outCalKExp);
            sqlite3_bind_int(m_stmtUpsertChannelCal, 6, cal.outCalB);
            sqlite3_bind_int64(m_stmtUpsertChannelCal, 7, static_cast<int64_t>(cal.measVCalK));
            sqlite3_bind_int(m_stmtUpsertChannelCal, 8, cal.measVCalKExp);
            sqlite3_bind_int(m_stmtUpsertChannelCal, 9, cal.measVCalB);
            sqlite3_bind_int64(m_stmtUpsertChannelCal, 10, static_cast<int64_t>(cal.measICalK));
            sqlite3_bind_int(m_stmtUpsertChannelCal, 11, cal.measICalKExp);
            sqlite3_bind_int(m_stmtUpsertChannelCal, 12, cal.measICalB);
            const bool calOk = (sqlite3_step(m_stmtUpsertChannelCal) == SQLITE_DONE);
            sqlite3_reset(m_stmtUpsertChannelCal);
            if (!calOk) {
                return false;
            }
            m_calCache[calKey] = cal;
        }

        sqlite3_reset(m_stmtUpsertRollup1m);
        sqlite3_clear_bindings(m_stmtUpsertRollup1m);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 1, boardPk);
        sqlite3_bind_int(m_stmtUpsertRollup1m, 2, ch.channelIndex);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 3, bucketMs);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 4, ch.live.voltageRaw);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 5, ch.live.voltageRaw);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 6, ch.live.voltageRaw);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 7, ch.config.configuredTargetVRaw);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 8, ch.live.currentRaw);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 9, ch.live.currentRaw);
        sqlite3_bind_int64(m_stmtUpsertRollup1m, 10, ch.live.currentRaw);
        sqlite3_bind_int(m_stmtUpsertRollup1m, 11, ch.live.status);
        sqlite3_bind_int(m_stmtUpsertRollup1m, 12, ch.live.activeFault);
        const bool rollupOk = (sqlite3_step(m_stmtUpsertRollup1m) == SQLITE_DONE);
        sqlite3_reset(m_stmtUpsertRollup1m);
        if (!rollupOk) {
            return false;
        }
    }
    return true;
}

bool TelemetryStore::recordSnapshot(const psb::svc::ServiceSnapshot& snap, int64_t tsMs) {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer || !beginImmediateLocked()) {
        return false;
    }

    const int64_t bucketMs = (tsMs / 60000LL) * 60000LL;
    bool ok = true;
    for (const auto& board : snap.boards) {
        if (!recordBoardSampleLocked(board, tsMs, bucketMs)) {
            ok = false;
            break;
        }
    }
    return commitOrRollbackLocked(ok);
}

bool TelemetryStore::recordBoardSample(const psb::svc::BoardSnapshot& board, int64_t tsMs) {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer) {
        return false;
    }
    if (board.state != psb::svc::BoardConnectionState::Online) {
        return true;
    }
    if (!beginImmediateLocked()) {
        return false;
    }

    const int64_t bucketMs = (tsMs / 60000LL) * 60000LL;
    const bool ok = recordBoardSampleLocked(board, tsMs, bucketMs);
    return commitOrRollbackLocked(ok);
}

bool TelemetryStore::recordEvent(const psb::svc::ServiceEvent& ev, int64_t tsMs) {
    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer) {
        return false;
    }
    sqlite3_reset(m_stmtInsertEvent);
    sqlite3_clear_bindings(m_stmtInsertEvent);
    sqlite3_bind_int64(m_stmtInsertEvent, 1, static_cast<int64_t>(ev.sequence));
    sqlite3_bind_int64(m_stmtInsertEvent, 2, tsMs);
    sqlite3_bind_int(m_stmtInsertEvent, 3, static_cast<int>(ev.kind));
    sqlite3_bind_text(m_stmtInsertEvent, 4, ev.source.c_str(),
                      static_cast<int>(ev.source.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(m_stmtInsertEvent, 5, ev.text.c_str(),
                      static_cast<int>(ev.text.size()), SQLITE_TRANSIENT);
    const bool ok = (sqlite3_step(m_stmtInsertEvent) == SQLITE_DONE);
    sqlite3_reset(m_stmtInsertEvent);
    return ok;
}

std::optional<int64_t> TelemetryStore::lookupBoardPkLocked(const std::string& boardId) const {
    sqlite3_reset(m_stmtSelectBoardPk);
    sqlite3_clear_bindings(m_stmtSelectBoardPk);
    sqlite3_bind_text(m_stmtSelectBoardPk, 1, boardId.c_str(),
                      static_cast<int>(boardId.size()), SQLITE_TRANSIENT);
    std::optional<int64_t> pk;
    if (sqlite3_step(m_stmtSelectBoardPk) == SQLITE_ROW) {
        pk = sqlite3_column_int64(m_stmtSelectBoardPk, 0);
    }
    sqlite3_reset(m_stmtSelectBoardPk);
    return pk;
}

bool TelemetryStore::canRenameBoard(const std::string& previousBoardId,
                                    const std::string& nextBoardId,
                                    std::string& errorOut) const {
    if (nextBoardId.empty()) {
        errorOut = "target board name cannot be empty";
        return false;
    }
    if (previousBoardId == nextBoardId) {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer) {
        errorOut = "database not open";
        return false;
    }

    const auto prevPk = lookupBoardPkLocked(previousBoardId);
    if (!prevPk.has_value()) {
        return true;
    }
    const auto nextPk = lookupBoardPkLocked(nextBoardId);
    if (nextPk.has_value() && *nextPk != *prevPk) {
        errorOut = "target board name already exists in telemetry database";
        return false;
    }
    return true;
}

bool TelemetryStore::renameBoard(const std::string& previousBoardId,
                                 const std::string& nextBoardId,
                                 std::string& errorOut) {
    if (nextBoardId.empty()) {
        errorOut = "target board name cannot be empty";
        return false;
    }
    if (previousBoardId == nextBoardId) {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_writeMutex);
    if (!m_writer) {
        errorOut = "database not open";
        return false;
    }

    const auto prevPk = lookupBoardPkLocked(previousBoardId);
    if (!prevPk.has_value()) {
        m_boardMetaCache.erase(previousBoardId);
        return true;
    }
    const auto nextPk = lookupBoardPkLocked(nextBoardId);
    if (nextPk.has_value() && *nextPk != *prevPk) {
        errorOut = "target board name already exists in telemetry database";
        return false;
    }

    StmtGuard upd;
    if (sqlite3_prepare_v2(m_writer,
                           "UPDATE boards SET board_id = ? WHERE board_id = ?;",
                           -1,
                           &upd.stmt,
                           nullptr) != SQLITE_OK) {
        errorOut = sqlite3_errmsg(m_writer);
        return false;
    }
    sqlite3_bind_text(upd.stmt, 1, nextBoardId.c_str(),
                      static_cast<int>(nextBoardId.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(upd.stmt, 2, previousBoardId.c_str(),
                      static_cast<int>(previousBoardId.size()), SQLITE_TRANSIENT);
    if (sqlite3_step(upd.stmt) != SQLITE_DONE) {
        errorOut = sqlite3_errmsg(m_writer);
        return false;
    }

    auto prevMetaIt = m_boardMetaCache.find(previousBoardId);
    BoardMeta movedMeta{};
    bool hasMovedMeta = (prevMetaIt != m_boardMetaCache.end());
    if (hasMovedMeta) {
        movedMeta = prevMetaIt->second;
        m_boardMetaCache.erase(prevMetaIt);
    }
    if (hasMovedMeta) {
        m_boardMetaCache[nextBoardId] = movedMeta;
    } else if (auto meta = lookupBoardMeta(m_writer, nextBoardId)) {
        m_boardMetaCache[nextBoardId] = *meta;
    }
    return true;
}

std::optional<TelemetryStore::BoardMeta> TelemetryStore::lookupBoardMeta(
    sqlite3* reader, const std::string& boardId) const {
    StmtGuard g;
    if (sqlite3_prepare_v2(reader,
                           "SELECT board_pk, current_unit_exp, voltage_unit_exp FROM boards WHERE board_id = ?;",
                           -1, &g.stmt, nullptr) != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_bind_text(g.stmt, 1, boardId.c_str(), static_cast<int>(boardId.size()), SQLITE_TRANSIENT);
    if (sqlite3_step(g.stmt) != SQLITE_ROW) {
        return std::nullopt;
    }
    BoardMeta meta;
    meta.boardPk = sqlite3_column_int64(g.stmt, 0);
    meta.currentUnitExp = sqlite3_column_int(g.stmt, 1);
    meta.voltageUnitExp = sqlite3_column_int(g.stmt, 2);
    return meta;
}

} // namespace psb::store
