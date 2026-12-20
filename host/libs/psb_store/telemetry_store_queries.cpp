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
#include <limits>
#include <sstream>

namespace psb::store {

using namespace detail;

namespace {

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

} // namespace psb::store
