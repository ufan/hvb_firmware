// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

#include "telemetry_store.h"

#include "store_detail.h"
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

struct StmtGuard {
    sqlite3_stmt* stmt = nullptr;
    ~StmtGuard() {
        if (stmt) {
            sqlite3_finalize(stmt);
        }
    }
};

bool isInMemoryDbPath(const std::string& path) {
    return path == ":memory:" || path.rfind("file::memory:", 0) == 0;
}

double voltageScale(int exp) {
    return std::pow(10.0, static_cast<double>(exp));
}

double currentScale(int exp) {
    return std::pow(10.0, static_cast<double>(exp));
}

std::string colText(sqlite3_stmt* stmt, int col) {
    const auto* txt = sqlite3_column_text(stmt, col);
    if (!txt) {
        return {};
    }
    return std::string(reinterpret_cast<const char*>(txt),
                       static_cast<size_t>(sqlite3_column_bytes(stmt, col)));
}

AxisHistogram computeHistogram(std::vector<double>& values, int binCount) {
    AxisHistogram out;
    const size_t n = values.size();
    out.sampleCount = static_cast<int64_t>(n);
    if (n == 0) {
        return out;
    }
    binCount = std::max(1, std::min(binCount, 200));

    // Single-pass Welford algorithm for numerically stable mean/stddev + min/max.
    double mean = 0.0;
    double m2 = 0.0;
    double minV = values[0];
    double maxV = values[0];
    for (size_t i = 0; i < n; ++i) {
        const double x = values[i];
        if (x < minV) minV = x;
        if (x > maxV) maxV = x;
        const double delta = x - mean;
        mean += delta / static_cast<double>(i + 1);
        const double delta2 = x - mean;
        m2 += delta * delta2;
    }
    out.mean = mean;
    out.stddev = (n > 1) ? std::sqrt(m2 / static_cast<double>(n - 1)) : 0.0;
    out.minVal = minV;
    out.maxVal = maxV;

    // 99th percentile via std::nth_element (O(N)).
    size_t p99Idx = static_cast<size_t>(std::floor(0.99 * static_cast<double>(n - 1)));
    if (p99Idx >= n) {
        p99Idx = n - 1;
    }
    std::nth_element(values.begin(),
                     values.begin() + static_cast<std::ptrdiff_t>(p99Idx),
                     values.end());
    out.p99 = values[p99Idx];

    out.bins.resize(static_cast<size_t>(binCount));
    const double span = maxV - minV;
    if (span <= 0.0) {
        // Constant signal: place all samples in bin 0.
        for (int b = 0; b < binCount; ++b) {
            out.bins[static_cast<size_t>(b)] = {minV, maxV, 0};
        }
        out.bins[0].count = static_cast<int64_t>(n);
        return out;
    }

    const double width = span / static_cast<double>(binCount);
    for (int b = 0; b < binCount; ++b) {
        out.bins[static_cast<size_t>(b)].lo = minV + width * static_cast<double>(b);
        out.bins[static_cast<size_t>(b)].hi =
            (b + 1 == binCount) ? maxV : (minV + width * static_cast<double>(b + 1));
        out.bins[static_cast<size_t>(b)].count = 0;
    }
    for (double x : values) {
        int idx = static_cast<int>(std::floor((x - minV) / width));
        if (idx < 0) idx = 0;
        if (idx >= binCount) idx = binCount - 1;
        out.bins[static_cast<size_t>(idx)].count++;
    }
    return out;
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

SeriesResult TelemetryStore::querySeries(const std::string& boardId,
                                         int ch,
                                         int64_t fromMs,
                                         int64_t toMs,
                                         int maxBuckets) const {
    SeriesResult out;
    out.boardId = boardId;
    out.ch = ch;
    const int64_t spanMs = std::max<int64_t>(0, toMs - fromMs);
    const bool useRaw = spanMs <= (6LL * 3600LL * 1000LL);
    out.tier = useRaw ? "raw" : "rollup_1m";

    const auto reader = openReaderScope();
    if (!reader.db) {
        return out;
    }
    const auto meta = lookupBoardMeta(reader.db, boardId);
    if (!meta.has_value()) {
        return out;
    }
    out.voltageUnitExp = meta->voltageUnitExp;
    out.currentUnitExp = meta->currentUnitExp;
    const double vScale = voltageScale(meta->voltageUnitExp);
    const double iScale = currentScale(meta->currentUnitExp);

    maxBuckets = std::max(1, std::min(maxBuckets, 10000));
    const int64_t bucketWidthMs = (spanMs > 0 && maxBuckets > 0)
        ? std::max<int64_t>(1, (spanMs + maxBuckets - 1) / maxBuckets)
        : 1;

    // Monotonic C++17 stream reducer over ordered index scan (NO SQL GROUP BY).
    struct Acc {
        bool active = false;
        int64_t bucketIdx = -1;
        int64_t tsSum = 0;
        int64_t tsCount = 0;
        int64_t sampleCount = 0;
        double vMin = 0.0;
        double vMax = 0.0;
        double vSum = 0.0;
        int64_t targetVLast = 0;
        double iMin = 0.0;
        double iMax = 0.0;
        double iSum = 0.0;
        int32_t statusOr = 0;
        int32_t faultOr = 0;
    };

    auto flushAcc = [&](const Acc& a) {
        if (!a.active || a.sampleCount <= 0) {
            return;
        }
        SeriesPoint pt;
        pt.tsMs = a.tsSum / std::max<int64_t>(1, a.tsCount);
        pt.sampleCount = a.sampleCount;
        pt.vMin = a.vMin;
        pt.vMax = a.vMax;
        pt.vAvg = a.vSum / static_cast<double>(a.sampleCount);
        pt.targetV = static_cast<double>(a.targetVLast) * vScale;
        pt.iMinA = a.iMin;
        pt.iMaxA = a.iMax;
        pt.iAvgA = a.iSum / static_cast<double>(a.sampleCount);
        pt.statusOr = a.statusOr;
        pt.faultOr = a.faultOr;
        out.points.push_back(pt);
    };

    auto stepBucket = [&](Acc& acc,
                          int64_t ts,
                          int64_t cnt,
                          double vMin,
                          double vMax,
                          double vSum,
                          int64_t tv,
                          double iMin,
                          double iMax,
                          double iSum,
                          int32_t st,
                          int32_t flt) {
        const int64_t bIdx = (ts >= fromMs) ? ((ts - fromMs) / bucketWidthMs) : 0;
        if (!acc.active || bIdx != acc.bucketIdx) {
            flushAcc(acc);
            acc = Acc{};
            acc.active = true;
            acc.bucketIdx = bIdx;
            acc.tsSum = ts;
            acc.tsCount = 1;
            acc.sampleCount = cnt;
            acc.vMin = vMin;
            acc.vMax = vMax;
            acc.vSum = vSum;
            acc.targetVLast = tv;
            acc.iMin = iMin;
            acc.iMax = iMax;
            acc.iSum = iSum;
            acc.statusOr = st;
            acc.faultOr = flt;
        } else {
            acc.tsSum += ts;
            acc.tsCount += 1;
            acc.sampleCount += cnt;
            if (vMin < acc.vMin) acc.vMin = vMin;
            if (vMax > acc.vMax) acc.vMax = vMax;
            acc.vSum += vSum;
            acc.targetVLast = tv;
            if (iMin < acc.iMin) acc.iMin = iMin;
            if (iMax > acc.iMax) acc.iMax = iMax;
            acc.iSum += iSum;
            acc.statusOr |= st;
            acc.faultOr |= flt;
        }
    };

    Acc acc;
    if (useRaw) {
        StmtGuard g;
        if (sqlite3_prepare_v2(
                reader.db,
                "SELECT ts_ms, v_raw, i_raw, target_v_raw, status_flags, active_fault "
                "FROM channel_samples "
                "WHERE board_pk = ? AND ch = ? AND ts_ms >= ? AND ts_ms <= ? "
                "ORDER BY ts_ms ASC;",
                -1, &g.stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(g.stmt, 1, meta->boardPk);
            sqlite3_bind_int(g.stmt, 2, ch);
            sqlite3_bind_int64(g.stmt, 3, fromMs);
            sqlite3_bind_int64(g.stmt, 4, toMs);

            while (sqlite3_step(g.stmt) == SQLITE_ROW) {
                const int64_t ts = sqlite3_column_int64(g.stmt, 0);
                const double vV = static_cast<double>(sqlite3_column_int64(g.stmt, 1)) * vScale;
                const double iA = static_cast<double>(sqlite3_column_int64(g.stmt, 2)) * iScale;
                const int64_t tv = sqlite3_column_int64(g.stmt, 3);
                const int32_t st = sqlite3_column_int(g.stmt, 4);
                const int32_t flt = sqlite3_column_int(g.stmt, 5);
                stepBucket(acc, ts, 1, vV, vV, vV, tv, iA, iA, iA, st, flt);
            }
            flushAcc(acc);
        }
    } else {
        StmtGuard g;
        if (sqlite3_prepare_v2(
                reader.db,
                "SELECT bucket_ms, sample_count, v_min, v_max, v_sum, target_v_last, "
                "i_min, i_max, i_sum, status_or, fault_or "
                "FROM channel_rollup_1m "
                "WHERE board_pk = ? AND ch = ? AND bucket_ms >= ? AND bucket_ms <= ? "
                "ORDER BY bucket_ms ASC;",
                -1, &g.stmt, nullptr) == SQLITE_OK) {
            const int64_t fromBucket = (fromMs / 60000LL) * 60000LL;
            sqlite3_bind_int64(g.stmt, 1, meta->boardPk);
            sqlite3_bind_int(g.stmt, 2, ch);
            sqlite3_bind_int64(g.stmt, 3, fromBucket);
            sqlite3_bind_int64(g.stmt, 4, toMs);

            while (sqlite3_step(g.stmt) == SQLITE_ROW) {
                const int64_t ts = sqlite3_column_int64(g.stmt, 0);
                const int64_t cnt = sqlite3_column_int64(g.stmt, 1);
                const double vMin = static_cast<double>(sqlite3_column_int64(g.stmt, 2)) * vScale;
                const double vMax = static_cast<double>(sqlite3_column_int64(g.stmt, 3)) * vScale;
                const double vSum = static_cast<double>(sqlite3_column_int64(g.stmt, 4)) * vScale;
                const int64_t tv = sqlite3_column_int64(g.stmt, 5);
                const double iMin = static_cast<double>(sqlite3_column_int64(g.stmt, 6)) * iScale;
                const double iMax = static_cast<double>(sqlite3_column_int64(g.stmt, 7)) * iScale;
                const double iSum = static_cast<double>(sqlite3_column_int64(g.stmt, 8)) * iScale;
                const int32_t st = sqlite3_column_int(g.stmt, 9);
                const int32_t flt = sqlite3_column_int(g.stmt, 10);
                stepBucket(acc, ts, cnt, vMin, vMax, vSum, tv, iMin, iMax, iSum, st, flt);
            }
            flushAcc(acc);
        }
    }

    // Aligned board environment series via the same monotonic bucket reducer.
    {
        StmtGuard g;
        if (sqlite3_prepare_v2(
                reader.db,
                "SELECT ts_ms, board_temp_raw, board_rh_raw, ext_temp_raw, ext_rh_raw, ext_press_raw, ext_status "
                "FROM board_samples "
                "WHERE board_pk = ? AND ts_ms >= ? AND ts_ms <= ? "
                "ORDER BY ts_ms ASC;",
                -1, &g.stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_int64(g.stmt, 1, meta->boardPk);
            sqlite3_bind_int64(g.stmt, 2, fromMs);
            sqlite3_bind_int64(g.stmt, 3, toMs);

            struct EnvAcc {
                bool active = false;
                int64_t bucketIdx = -1;
                int64_t tsSum = 0;
                int64_t count = 0;
                double bTempSum = 0.0;
                int64_t bTempCnt = 0;
                double bRhSum = 0.0;
                int64_t bRhCnt = 0;
                double eTempSum = 0.0;
                int64_t eTempCnt = 0;
                double eRhSum = 0.0;
                int64_t eRhCnt = 0;
                double ePressSum = 0.0;
                int64_t ePressCnt = 0;
                int32_t extStatusOr = 0;
            };

            auto flushEnv = [&](const EnvAcc& e) {
                if (!e.active || e.count <= 0) {
                    return;
                }
                EnvSeriesPoint pt;
                pt.tsMs = e.tsSum / e.count;
                pt.boardTempC = e.bTempCnt > 0 ? (e.bTempSum / static_cast<double>(e.bTempCnt)) * 0.1 : -3276.8;
                pt.boardRhPct = e.bRhCnt > 0 ? (e.bRhSum / static_cast<double>(e.bRhCnt)) * 0.1 : 6553.5;
                if (e.eTempCnt > 0) pt.extTempC = (e.eTempSum / static_cast<double>(e.eTempCnt)) * 0.1;
                if (e.eRhCnt > 0) pt.extRhPct = (e.eRhSum / static_cast<double>(e.eRhCnt)) * 0.1;
                if (e.ePressCnt > 0) pt.extPressHpa = (e.ePressSum / static_cast<double>(e.ePressCnt)) * 0.1;
                pt.extStatus = e.extStatusOr;
                out.env.push_back(pt);
            };

            EnvAcc ea;
            while (sqlite3_step(g.stmt) == SQLITE_ROW) {
                const int64_t ts = sqlite3_column_int64(g.stmt, 0);
                const int bTemp = sqlite3_column_int(g.stmt, 1);
                const int bRh = sqlite3_column_int(g.stmt, 2);
                const int16_t eTemp = static_cast<int16_t>(sqlite3_column_int(g.stmt, 3));
                const uint16_t eRh = static_cast<uint16_t>(sqlite3_column_int(g.stmt, 4));
                const uint16_t ePress = static_cast<uint16_t>(sqlite3_column_int(g.stmt, 5));
                const int32_t eStat = sqlite3_column_int(g.stmt, 6);
                const int64_t bIdx = (ts >= fromMs) ? ((ts - fromMs) / bucketWidthMs) : 0;

                if (!ea.active || bIdx != ea.bucketIdx) {
                    flushEnv(ea);
                    ea = EnvAcc{};
                    ea.active = true;
                    ea.bucketIdx = bIdx;
                }
                ea.tsSum += ts;
                ea.count += 1;
                if (bTemp > -1000 && bTemp < 1500) {
                    ea.bTempSum += static_cast<double>(bTemp);
                    ea.bTempCnt += 1;
                }
                if (bRh >= 0 && bRh <= 1000) {
                    ea.bRhSum += static_cast<double>(bRh);
                    ea.bRhCnt += 1;
                }
                const bool extFresh =
                    (eStat & (psb::ExtEnvStatus::FAULT | psb::ExtEnvStatus::PAUSED |
                              psb::ExtEnvStatus::STALE)) == 0;
                if (extFresh && psb::isExtEnvTempValid(eTemp)) {
                    ea.eTempSum += static_cast<double>(eTemp);
                    ea.eTempCnt += 1;
                }
                if (extFresh && psb::isExtEnvHumidityValid(eRh)) {
                    ea.eRhSum += static_cast<double>(eRh);
                    ea.eRhCnt += 1;
                }
                if (extFresh && psb::isExtEnvPressureValid(ePress)) {
                    ea.ePressSum += static_cast<double>(ePress);
                    ea.ePressCnt += 1;
                }
                ea.extStatusOr |= eStat;
            }
            flushEnv(ea);
        }
    }

    return out;
}

HistogramResult TelemetryStore::queryHistogram(const std::string& boardId,
                                               int ch,
                                               int64_t fromMs,
                                               int64_t toMs,
                                               int binCount) const {
    HistogramResult out;
    out.boardId = boardId;
    out.ch = ch;

    const auto reader = openReaderScope();
    if (!reader.db) {
        return out;
    }
    const auto meta = lookupBoardMeta(reader.db, boardId);
    if (!meta.has_value()) {
        return out;
    }
    out.voltageUnitExp = meta->voltageUnitExp;
    out.currentUnitExp = meta->currentUnitExp;
    const double vScale = voltageScale(meta->voltageUnitExp);
    const double iScale = currentScale(meta->currentUnitExp);

    StmtGuard g;
    if (sqlite3_prepare_v2(
            reader.db,
            "SELECT v_raw, i_raw FROM channel_samples "
            "WHERE board_pk = ? AND ch = ? AND ts_ms >= ? AND ts_ms <= ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    sqlite3_bind_int64(g.stmt, 1, meta->boardPk);
    sqlite3_bind_int(g.stmt, 2, ch);
    sqlite3_bind_int64(g.stmt, 3, fromMs);
    sqlite3_bind_int64(g.stmt, 4, toMs);

    std::vector<double> vVals;
    std::vector<double> iVals;
    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
        vVals.push_back(static_cast<double>(sqlite3_column_int64(g.stmt, 0)) * vScale);
        iVals.push_back(static_cast<double>(sqlite3_column_int64(g.stmt, 1)) * iScale);
    }

    out.voltage = computeHistogram(vVals, binCount);
    out.current = computeHistogram(iVals, binCount);
    return out;
}

std::vector<SearchEpisode> TelemetryStore::searchEpisodes(const std::string& boardId,
                                                          int ch,
                                                          const std::string& kind,
                                                          int64_t fromMs,
                                                          int64_t toMs,
                                                          int iThresholdRaw,
                                                          int vErrThresholdRaw,
                                                          const std::string& textQuery,
                                                          int limit) const {
    std::vector<SearchEpisode> results;
    limit = std::max(1, std::min(limit, 1000));

    const auto reader = openReaderScope();
    if (!reader.db) {
        return results;
    }

    const bool wantAll = kind.empty() || kind == "all";
    const bool wantAnomalies = kind == "anomalies";
    std::optional<BoardMeta> meta;
    if (!boardId.empty()) {
        meta = lookupBoardMeta(reader.db, boardId);
    }

    auto runChannelEpisodeQuery = [&](const std::string& epKind, const char* whereExtra, int bindExtraVal) {
        if (!meta.has_value()) {
            return;
        }
        const double vScale = voltageScale(meta->voltageUnitExp);
        const double iScale = currentScale(meta->currentUnitExp);
        std::string sql =
            "WITH matched AS ("
            "  SELECT ts_ms, v_raw, i_raw, ABS(v_raw - op_target_v_raw) AS v_err, "
            "         status_flags, active_fault, "
            "         LAG(ts_ms) OVER (ORDER BY ts_ms) AS prev_ts "
            "  FROM channel_samples "
            "  WHERE board_pk = ? AND ch = ? AND ts_ms >= ? AND ts_ms <= ? AND (";
        sql += whereExtra;
        sql +=
            ") ), "
            "grouped AS ("
            "  SELECT *, SUM(CASE WHEN prev_ts IS NULL OR (ts_ms - prev_ts) > 2500 THEN 1 ELSE 0 END) "
            "         OVER (ORDER BY ts_ms) AS ep_id "
            "  FROM matched"
            ") "
            "SELECT MIN(ts_ms), MAX(ts_ms), COUNT(*), MAX(ABS(i_raw)), MAX(v_raw), "
            "       MAX(v_err), bit_or(status_flags), bit_or(active_fault) "
            "FROM grouped "
            "GROUP BY ep_id "
            "ORDER BY MIN(ts_ms) DESC "
            "LIMIT ?;";

        StmtGuard g;
        if (sqlite3_prepare_v2(reader.db, sql.c_str(), -1, &g.stmt, nullptr) != SQLITE_OK) {
            return;
        }
        int idx = 1;
        sqlite3_bind_int64(g.stmt, idx++, meta->boardPk);
        sqlite3_bind_int(g.stmt, idx++, ch);
        sqlite3_bind_int64(g.stmt, idx++, fromMs);
        sqlite3_bind_int64(g.stmt, idx++, toMs);
        if (bindExtraVal >= 0) {
            sqlite3_bind_int(g.stmt, idx++, bindExtraVal);
        }
        sqlite3_bind_int(g.stmt, idx++, limit);

        while (sqlite3_step(g.stmt) == SQLITE_ROW) {
            SearchEpisode ep;
            ep.kind = epKind;
            ep.boardId = boardId;
            ep.ch = ch;
            ep.startMs = sqlite3_column_int64(g.stmt, 0);
            ep.endMs = sqlite3_column_int64(g.stmt, 1);
            ep.durationMs = std::max<int64_t>(0, ep.endMs - ep.startMs);
            ep.sampleCount = sqlite3_column_int64(g.stmt, 2);
            ep.peakIA = static_cast<double>(sqlite3_column_int64(g.stmt, 3)) * iScale;
            ep.peakV = static_cast<double>(sqlite3_column_int64(g.stmt, 4)) * vScale;
            ep.maxVErrV = static_cast<double>(sqlite3_column_int64(g.stmt, 5)) * vScale;
            ep.statusOr = sqlite3_column_int(g.stmt, 6);
            ep.faultOr = sqlite3_column_int(g.stmt, 7);

            std::ostringstream sum;
            if (epKind == "spike") {
                sum << "Current spike peak=" << detail::formatFloat10g(ep.peakIA)
                    << " A (" << ep.sampleCount << " samples)";
            } else if (epKind == "fault") {
                sum << "Fault/anomaly mask=0x" << std::hex << ep.faultOr
                    << " status=0x" << ep.statusOr << std::dec << " (" << ep.sampleCount << " samples)";
            } else {
                sum << "Voltage tracking error max=" << detail::formatFloat10g(ep.maxVErrV)
                    << " V (" << ep.sampleCount << " samples)";
            }
            ep.summary = sum.str();
            results.push_back(std::move(ep));
        }
    };

    const bool needSpike = wantAll || wantAnomalies || kind == "spike";
    const bool needTracking = wantAll || wantAnomalies || kind == "tracking";

    if ((needSpike || needTracking) && meta.has_value()) {
        struct RawRow {
            int64_t tsMs = 0;
            int online = 0;
            int vRaw = 0;
            int iRaw = 0;
            int targetVRaw = 0;
            int opTargetVRaw = 0;
            int statusFlags = 0;
            int activeFault = 0;
        };

        constexpr int64_t kContextPadMs = 20000LL;
        constexpr int64_t kPreRampGuardMs = 2000LL;
        constexpr int64_t kPostRampGuardMs = 5000LL;
        constexpr int kHalfMedWin = 15;
        const double vScale = voltageScale(meta->voltageUnitExp);
        const int kRampStepVRaw = std::max(1, static_cast<int>(std::llround(0.5 / vScale))); // >= 0.5 V step
        constexpr int kChOutEnableBit = 0x0002;
        constexpr int kChRampingBit = 0x0004;

        std::vector<RawRow> rows;
        {
            StmtGuard g;
            if (sqlite3_prepare_v2(
                    reader.db,
                    "SELECT ts_ms, online, v_raw, i_raw, target_v_raw, op_target_v_raw, "
                    "       status_flags, active_fault "
                    "FROM channel_samples "
                    "WHERE board_pk = ? AND ch = ? AND ts_ms >= ? AND ts_ms <= ? "
                    "ORDER BY ts_ms ASC;",
                    -1, &g.stmt, nullptr) == SQLITE_OK) {
                sqlite3_bind_int64(g.stmt, 1, meta->boardPk);
                sqlite3_bind_int(g.stmt, 2, ch);
                sqlite3_bind_int64(g.stmt, 3, fromMs - kContextPadMs);
                sqlite3_bind_int64(g.stmt, 4, toMs + kContextPadMs);
                while (sqlite3_step(g.stmt) == SQLITE_ROW) {
                    RawRow r;
                    r.tsMs = sqlite3_column_int64(g.stmt, 0);
                    r.online = sqlite3_column_int(g.stmt, 1);
                    r.vRaw = sqlite3_column_int(g.stmt, 2);
                    r.iRaw = sqlite3_column_int(g.stmt, 3);
                    r.targetVRaw = sqlite3_column_int(g.stmt, 4);
                    r.opTargetVRaw = sqlite3_column_int(g.stmt, 5);
                    r.statusFlags = sqlite3_column_int(g.stmt, 6);
                    r.activeFault = sqlite3_column_int(g.stmt, 7);
                    rows.push_back(r);
                }
            }
        }

        const size_t n = rows.size();
        if (n > 0) {
            const double iScale = currentScale(meta->currentUnitExp);

            auto expandGuard = [&](const std::vector<uint8_t>& rawMask) {
                std::vector<uint8_t> out(n, 0);
                int64_t guardUntilMs = std::numeric_limits<int64_t>::min();
                for (size_t i = 0; i < n; ++i) {
                    if (rawMask[i]) {
                        guardUntilMs = rows[i].tsMs + kPostRampGuardMs;
                        out[i] = 1;
                    } else if (rows[i].tsMs <= guardUntilMs) {
                        out[i] = 1;
                    }
                }
                int64_t guardFromMs = std::numeric_limits<int64_t>::max();
                for (size_t i = n; i-- > 0;) {
                    if (rawMask[i]) {
                        guardFromMs = rows[i].tsMs - kPreRampGuardMs;
                        out[i] = 1;
                    } else if (rows[i].tsMs >= guardFromMs) {
                        out[i] = 1;
                    }
                }
                return out;
            };

            // Step 1: Identify raw ramping / output-transition samples.
            // - trackRawTrans: firmware ramp/target/enable transitions (never masks real HV sag/collapse).
            // - spikeRawTrans: adds physical analog HV slew (|dV/dt| >= 0.5V over 1..3s, ON or OFF)
            //   so capacitive charging/discharging current I = C*dV/dt is never misclassified as a spike.
            std::vector<uint8_t> trackRawTrans(n, 0);
            std::vector<uint8_t> spikeRawTrans(n, 0);
            for (size_t i = 0; i < n; ++i) {
                const auto& r = rows[i];
                const bool rampingBit = (r.statusFlags & kChRampingBit) != 0;
                const bool outEn = (r.statusFlags & kChOutEnableBit) != 0;
                bool trackTrans = rampingBit || (outEn && r.targetVRaw != r.opTargetVRaw);
                bool spikeTrans = trackTrans;
                if (i > 0) {
                    const auto& prev = rows[i - 1];
                    const bool prevOutEn = (prev.statusFlags & kChOutEnableBit) != 0;
                    if (outEn != prevOutEn || r.opTargetVRaw != prev.opTargetVRaw) {
                        trackTrans = true;
                        spikeTrans = true;
                    }
                    if (!outEn && std::abs(r.vRaw - prev.vRaw) >= kRampStepVRaw) {
                        trackTrans = true;
                        spikeTrans = true;
                    }
                    if (std::abs(r.vRaw - prev.vRaw) >= kRampStepVRaw) {
                        spikeTrans = true;
                    }
                }
                if (i >= 3 && (r.tsMs - rows[i - 3].tsMs) <= 4500LL &&
                    std::abs(r.vRaw - rows[i - 3].vRaw) >= kRampStepVRaw) {
                    spikeTrans = true;
                }
                if (trackTrans) {
                    trackRawTrans[i] = 1;
                }
                if (spikeTrans) {
                    spikeRawTrans[i] = 1;
                }
            }

            // Step 2: Expand transition masks by [-2s, +5s] to exempt ramp edges & RC discharge tails.
            const std::vector<uint8_t> inTrackTransition = expandGuard(trackRawTrans);
            const std::vector<uint8_t> inSpikeTransition = expandGuard(spikeRawTrans);

            auto emitGrouped = [&](const std::string& epKind,
                                   const std::vector<size_t>& hitIdx,
                                   const std::vector<int>& hitDeltaI) {
                if (hitIdx.empty()) {
                    return;
                }
                std::vector<SearchEpisode> localEps;
                size_t grpStart = 0;
                while (grpStart < hitIdx.size()) {
                    size_t grpEnd = grpStart;
                    while (grpEnd + 1 < hitIdx.size() &&
                           (rows[hitIdx[grpEnd + 1]].tsMs - rows[hitIdx[grpEnd]].tsMs) <= 2500LL) {
                        ++grpEnd;
                    }
                    SearchEpisode ep;
                    ep.kind = epKind;
                    ep.boardId = boardId;
                    ep.ch = ch;
                    ep.startMs = rows[hitIdx[grpStart]].tsMs;
                    ep.endMs = rows[hitIdx[grpEnd]].tsMs;
                    ep.durationMs = std::max<int64_t>(0, ep.endMs - ep.startMs);
                    ep.sampleCount = static_cast<int64_t>(grpEnd - grpStart + 1);

                    int maxAbsI = 0;
                    int maxDeltaI = 0;
                    int maxV = std::numeric_limits<int>::min();
                    int maxVErr = 0;
                    int stOr = 0;
                    int fltOr = 0;
                    for (size_t k = grpStart; k <= grpEnd; ++k) {
                        const auto& r = rows[hitIdx[k]];
                        maxAbsI = std::max(maxAbsI, std::abs(r.iRaw));
                        if (!hitDeltaI.empty()) {
                            maxDeltaI = std::max(maxDeltaI, hitDeltaI[k]);
                        }
                        maxV = std::max(maxV, r.vRaw);
                        maxVErr = std::max(maxVErr, std::abs(r.vRaw - r.opTargetVRaw));
                        stOr |= r.statusFlags;
                        fltOr |= r.activeFault;
                    }
                    ep.peakIA = static_cast<double>(maxAbsI) * iScale;
                    ep.peakV = static_cast<double>(maxV) * vScale;
                    ep.maxVErrV = static_cast<double>(maxVErr) * vScale;
                    ep.statusOr = stOr;
                    ep.faultOr = fltOr;

                    std::ostringstream sum;
                    if (epKind == "spike") {
                        sum << "Current spike peak=" << detail::formatFloat10g(ep.peakIA)
                            << " A (Δ=" << detail::formatFloat10g(static_cast<double>(maxDeltaI) * iScale)
                            << " A, " << ep.sampleCount << " samples)";
                    } else {
                        sum << "Voltage tracking error max=" << detail::formatFloat10g(ep.maxVErrV)
                            << " V (" << ep.sampleCount << " samples)";
                    }
                    ep.summary = sum.str();
                    localEps.push_back(std::move(ep));
                    grpStart = grpEnd + 1;
                }
                // Newest first, capped to limit
                std::reverse(localEps.begin(), localEps.end());
                if (static_cast<int>(localEps.size()) > limit) {
                    localEps.resize(static_cast<size_t>(limit));
                }
                for (auto& ep : localEps) {
                    results.push_back(std::move(ep));
                }
            };

            if (needSpike) {
                const int minThresh = std::max(1, iThresholdRaw);
                std::vector<size_t> spikeIdx;
                std::vector<int> spikeDelta;
                std::vector<int> winVals;
                std::vector<int> absDevs;
                winVals.reserve(2 * kHalfMedWin + 1);
                absDevs.reserve(2 * kHalfMedWin + 1);

                for (size_t i = 0; i < n; ++i) {
                    const auto& r = rows[i];
                    if (r.tsMs < fromMs || r.tsMs > toMs || r.online == 0 || inSpikeTransition[i]) {
                        continue;
                    }
                    winVals.clear();
                    const size_t lo = (i > static_cast<size_t>(kHalfMedWin)) ? (i - kHalfMedWin) : 0;
                    const size_t hi = std::min(n - 1, i + static_cast<size_t>(kHalfMedWin));
                    for (size_t j = lo; j <= hi; ++j) {
                        if (rows[j].online != 0 && !inSpikeTransition[j]) {
                            winVals.push_back(rows[j].iRaw);
                        }
                    }
                    if (winVals.size() < 3) {
                        continue;
                    }
                    const size_t mid = winVals.size() / 2;
                    std::nth_element(winVals.begin(),
                                     winVals.begin() + static_cast<std::ptrdiff_t>(mid),
                                     winVals.end());
                    const int medI = winVals[mid];

                    absDevs.clear();
                    for (int v : winVals) {
                        absDevs.push_back(std::abs(v - medI));
                    }
                    std::nth_element(absDevs.begin(),
                                     absDevs.begin() + static_cast<std::ptrdiff_t>(mid),
                                     absDevs.end());
                    const int madI = absDevs[mid];

                    const int deltaI = std::abs(r.iRaw - medI);
                    const int effThresh = std::max(minThresh, 6 * madI);
                    if (deltaI >= effThresh) {
                        spikeIdx.push_back(i);
                        spikeDelta.push_back(deltaI);
                    }
                }
                emitGrouped("spike", spikeIdx, spikeDelta);
            }

            if (needTracking) {
                const int vErrMin = std::max(1, vErrThresholdRaw);
                std::vector<size_t> trackIdx;
                std::vector<int> emptyDelta;
                for (size_t i = 0; i < n; ++i) {
                    const auto& r = rows[i];
                    if (r.tsMs < fromMs || r.tsMs > toMs || r.online == 0 || inTrackTransition[i]) {
                        continue;
                    }
                    if ((r.statusFlags & kChOutEnableBit) != 0 &&
                        std::abs(r.vRaw - r.opTargetVRaw) >= vErrMin) {
                        trackIdx.push_back(i);
                    }
                }
                emitGrouped("tracking", trackIdx, emptyDelta);
            }
        }
    }
    if (wantAll || wantAnomalies || kind == "fault") {
        runChannelEpisodeQuery("fault", "active_fault != 0 OR (status_flags & 0x0068) != 0", -1);
    }
    if (wantAll || kind == "event") {
        StmtGuard g;
        const bool hasText = !textQuery.empty();
        const char* sql = hasText
            ? "SELECT ts_ms, source, text FROM service_events "
              "WHERE ts_ms >= ? AND ts_ms <= ? AND kind != 6 AND text != 'snapshot updated' "
              "  AND (text LIKE ? OR source LIKE ?) "
              "ORDER BY ts_ms DESC LIMIT ?;"
            : "SELECT ts_ms, source, text FROM service_events "
              "WHERE ts_ms >= ? AND ts_ms <= ? AND kind != 6 AND text != 'snapshot updated' "
              "ORDER BY ts_ms DESC LIMIT ?;";
        if (sqlite3_prepare_v2(reader.db, sql, -1, &g.stmt, nullptr) == SQLITE_OK) {
            int idx = 1;
            sqlite3_bind_int64(g.stmt, idx++, fromMs);
            sqlite3_bind_int64(g.stmt, idx++, toMs);
            std::string pattern = "%" + textQuery + "%";
            if (hasText) {
                sqlite3_bind_text(g.stmt, idx++, pattern.c_str(),
                                  static_cast<int>(pattern.size()), SQLITE_TRANSIENT);
                sqlite3_bind_text(g.stmt, idx++, pattern.c_str(),
                                  static_cast<int>(pattern.size()), SQLITE_TRANSIENT);
            }
            sqlite3_bind_int(g.stmt, idx++, limit);
            while (sqlite3_step(g.stmt) == SQLITE_ROW) {
                SearchEpisode ep;
                ep.kind = "event";
                ep.boardId = colText(g.stmt, 1);
                ep.ch = -1;
                ep.startMs = sqlite3_column_int64(g.stmt, 0);
                ep.endMs = ep.startMs;
                ep.durationMs = 0;
                ep.sampleCount = 1;
                ep.summary = colText(g.stmt, 2);
                results.push_back(std::move(ep));
            }
        }
    }

    if (wantAll || wantAnomalies) {
        std::sort(results.begin(), results.end(), [](const SearchEpisode& a, const SearchEpisode& b) {
            return a.startMs > b.startMs;
        });
        if (static_cast<int>(results.size()) > limit) {
            results.resize(static_cast<size_t>(limit));
        }
    }
    return results;
}

std::vector<StoredEvent> TelemetryStore::queryEvents(int64_t fromMs, int64_t toMs, int limit) const {
    std::vector<StoredEvent> out;
    limit = std::max(1, std::min(limit, 5000));
    const auto reader = openReaderScope();
    if (!reader.db) {
        return out;
    }
    StmtGuard g;
    if (sqlite3_prepare_v2(
            reader.db,
            "SELECT event_id, seq, ts_ms, kind, source, text FROM service_events "
            "WHERE ts_ms >= ? AND ts_ms <= ? AND kind != 6 AND text != 'snapshot updated' "
            "ORDER BY ts_ms DESC LIMIT ?;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return out;
    }
    sqlite3_bind_int64(g.stmt, 1, fromMs);
    sqlite3_bind_int64(g.stmt, 2, toMs);
    sqlite3_bind_int(g.stmt, 3, limit);
    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
        StoredEvent ev;
        ev.eventId = sqlite3_column_int64(g.stmt, 0);
        ev.seq = static_cast<uint64_t>(sqlite3_column_int64(g.stmt, 1));
        ev.tsMs = sqlite3_column_int64(g.stmt, 2);
        ev.kind = sqlite3_column_int(g.stmt, 3);
        ev.source = colText(g.stmt, 4);
        ev.text = colText(g.stmt, 5);
        out.push_back(std::move(ev));
    }
    return out;
}

std::string TelemetryStore::exportCsv(const std::string& boardId,
                                      int ch,
                                      int64_t fromMs,
                                      int64_t toMs) const {
    std::ostringstream out;
    out << "ts_ms,board_id,ch,online,v_meas_v,v_target_v,op_target_v,i_meas_a,"
           "v_raw,i_raw,target_v_raw,op_target_v_raw,status_flags,active_fault,fault_history,"
           "raw_adc_v,raw_adc_i\n";

    const auto reader = openReaderScope();
    if (!reader.db) {
        return out.str();
    }
    const auto meta = lookupBoardMeta(reader.db, boardId);
    if (!meta.has_value()) {
        return out.str();
    }
    const double vScale = voltageScale(meta->voltageUnitExp);
    const double iScale = currentScale(meta->currentUnitExp);

    StmtGuard g;
    if (sqlite3_prepare_v2(
            reader.db,
            "SELECT ts_ms, online, v_raw, i_raw, target_v_raw, op_target_v_raw, "
            "status_flags, active_fault, fault_history, raw_adc_v, raw_adc_i "
            "FROM channel_samples "
            "WHERE board_pk = ? AND ch = ? AND ts_ms >= ? AND ts_ms <= ? "
            "ORDER BY ts_ms ASC;",
            -1, &g.stmt, nullptr) != SQLITE_OK) {
        return out.str();
    }
    sqlite3_bind_int64(g.stmt, 1, meta->boardPk);
    sqlite3_bind_int(g.stmt, 2, ch);
    sqlite3_bind_int64(g.stmt, 3, fromMs);
    sqlite3_bind_int64(g.stmt, 4, toMs);

    while (sqlite3_step(g.stmt) == SQLITE_ROW) {
        const int64_t ts = sqlite3_column_int64(g.stmt, 0);
        const int online = sqlite3_column_int(g.stmt, 1);
        const int64_t vRaw = sqlite3_column_int64(g.stmt, 2);
        const int64_t iRaw = sqlite3_column_int64(g.stmt, 3);
        const int64_t tvRaw = sqlite3_column_int64(g.stmt, 4);
        const int64_t opTvRaw = sqlite3_column_int64(g.stmt, 5);
        const int st = sqlite3_column_int(g.stmt, 6);
        const int flt = sqlite3_column_int(g.stmt, 7);
        const int fltHist = sqlite3_column_int(g.stmt, 8);
        const bool hasRawV = sqlite3_column_type(g.stmt, 9) != SQLITE_NULL;
        const bool hasRawI = sqlite3_column_type(g.stmt, 10) != SQLITE_NULL;
        const int rawAdcV = hasRawV ? sqlite3_column_int(g.stmt, 9) : 0;
        const int rawAdcI = hasRawI ? sqlite3_column_int(g.stmt, 10) : 0;

        out << ts << ','
            << boardId << ','
            << ch << ','
            << online << ','
            << detail::formatFloat10g(static_cast<double>(vRaw) * vScale) << ','
            << detail::formatFloat10g(static_cast<double>(tvRaw) * vScale) << ','
            << detail::formatFloat10g(static_cast<double>(opTvRaw) * vScale) << ','
            << detail::formatFloat10g(static_cast<double>(iRaw) * iScale) << ','
            << vRaw << ','
            << iRaw << ','
            << tvRaw << ','
            << opTvRaw << ','
            << st << ','
            << flt << ','
            << fltHist << ',';
        if (hasRawV) {
            out << rawAdcV;
        }
        out << ',';
        if (hasRawI) {
            out << rawAdcI;
        }
        out << '\n';
    }
    return out.str();
}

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
