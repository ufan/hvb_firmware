# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

"""Read-only SQLite ingestion, sentinel audit, and quantization dither gate."""

from __future__ import annotations

from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
import sqlite3
from typing import Dict, List, Optional, Sequence, Tuple
from urllib.parse import quote

import numpy as np

# Register sentinel and status constants from include/reg_store/reg_map.h
ENV_TEMP_INVALID_RAW = -32768
ENV_HUMIDITY_INVALID_RAW = 65535
ENV_PRESSURE_INVALID_RAW = 65535

EXT_ENV_STATUS_PRESENT = 0x0001
EXT_ENV_STATUS_VALID = 0x0002
EXT_ENV_STATUS_STALE = 0x0004
EXT_ENV_STATUS_FAULT = 0x0008
EXT_ENV_STATUS_PAUSED = 0x0010

CH_STATUS_OUTPUT_ENABLE_ACTIVE = 0x0002
CH_STATUS_RAMPING_ACTIVE = 0x0004
CH_STATUS_ACTIVE_FAULT = 0x0008
CH_STATUS_MEASUREMENT_STALE = 0x0040


@dataclass(frozen=True)
class BoardMeta:
    board_pk: int
    board_id: str
    variant_id: Optional[int]
    hw_revision: Optional[int]
    current_unit_exp: int
    supported_channels: int
    voltage_unit_exp: int = -1

    @property
    def current_lsb_a(self) -> float:
        return float(10.0 ** self.current_unit_exp)

    @property
    def voltage_lsb_v(self) -> float:
        return float(10.0 ** self.voltage_unit_exp)


@dataclass
class SentinelAudit:
    signal: str
    total_samples: int
    sentinel_count: int
    dropout_fraction: float
    dropout_timestamps_s: np.ndarray = field(repr=False)
    median_interval_s: Optional[float] = None
    iqr_interval_s: Optional[float] = None
    min_interval_s: Optional[float] = None
    max_interval_s: Optional[float] = None


@dataclass
class QuantizationAudit:
    signal: str
    lsb: float
    unit: str
    valid_samples: int
    unique_levels: int
    mode_value: float
    mode_fraction: float
    sigma_hf: float
    dither_ratio: float
    under_dithered: bool
    recommendation: str


@dataclass
class ChannelRawSeries:
    ch: int
    v_v: np.ndarray
    i_a: np.ndarray
    target_v_v: np.ndarray
    op_target_v_v: np.ndarray
    status_flags: np.ndarray
    active_fault: np.ndarray
    online: np.ndarray
    raw_adc_v: Optional[np.ndarray] = None
    raw_adc_i: Optional[np.ndarray] = None
    using_24bit_v: bool = False
    using_24bit_i: bool = False
    v_lsb_v: float = 0.1
    i_lsb_a: float = 1e-10


@dataclass
class TelemetryDataset:
    board: BoardMeta
    ts_ms: np.ndarray
    t_rel_s: np.ndarray
    board_temp_c: np.ndarray
    board_rh_pct: np.ndarray
    ext_temp_c: np.ndarray
    ext_rh_pct: np.ndarray
    ext_press_hpa: np.ndarray
    ext_status: np.ndarray
    uptime_s: np.ndarray
    channels: Dict[int, ChannelRawSeries]
    sentinel_audits: Dict[str, SentinelAudit]
    quantization_audits: Dict[str, QuantizationAudit]
    filter_summary: Dict[str, int]


def open_sqlite_readonly(db_path: Path | str, timeout_s: float = 5.0) -> sqlite3.Connection:
    """Open SQLite database strictly read-only via URI mode=ro."""
    path = Path(db_path).resolve()
    if not path.exists():
        raise FileNotFoundError(f"SQLite database not found: {path}")
    uri = f"file:{quote(str(path))}?mode=ro"
    return sqlite3.connect(uri, uri=True, timeout=timeout_s)


def parse_iso_to_ms(ts_str: str) -> int:
    """Parse ISO-8601 timestamp string into Unix epoch milliseconds."""
    dt = datetime.fromisoformat(ts_str)
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    return int(round(dt.timestamp() * 1000.0))


def resolve_board(
    conn: sqlite3.Connection,
    board_pk: Optional[int] = None,
    board_id: Optional[str] = None,
) -> BoardMeta:
    """Resolve board metadata from the boards table."""
    cur = conn.cursor()
    board_cols = {
        str(r[1]) for r in cur.execute("PRAGMA table_info(boards)").fetchall()
    }
    v_exp_sql = (
        "COALESCE(voltage_unit_exp, -1)" if "voltage_unit_exp" in board_cols else "-1"
    )
    if board_pk is not None:
        row = cur.execute(
            "SELECT board_pk, board_id, variant_id, hw_revision, "
            f"COALESCE(current_unit_exp, -10), COALESCE(supported_channels, 2), {v_exp_sql} "
            "FROM boards WHERE board_pk = ?",
            (board_pk,),
        ).fetchone()
    elif board_id is not None:
        row = cur.execute(
            "SELECT board_pk, board_id, variant_id, hw_revision, "
            f"COALESCE(current_unit_exp, -10), COALESCE(supported_channels, 2), {v_exp_sql} "
            "FROM boards WHERE board_id = ?",
            (board_id,),
        ).fetchone()
    else:
        row = cur.execute(
            "SELECT board_pk, board_id, variant_id, hw_revision, "
            f"COALESCE(current_unit_exp, -10), COALESCE(supported_channels, 2), {v_exp_sql} "
            "FROM boards ORDER BY board_pk ASC LIMIT 1"
        ).fetchone()

    if row is None:
        raise ValueError(
            f"No matching board found (board_pk={board_pk}, board_id={board_id})"
        )
    return BoardMeta(
        board_pk=int(row[0]),
        board_id=str(row[1]),
        variant_id=int(row[2]) if row[2] is not None else None,
        hw_revision=int(row[3]) if row[3] is not None else None,
        current_unit_exp=int(row[4]),
        supported_channels=int(row[5]),
        voltage_unit_exp=int(row[6]),
    )


def audit_sentinels(
    signal: str,
    ts_s: np.ndarray,
    invalid_mask: np.ndarray,
) -> SentinelAudit:
    """Compute sentinel dropout counts and inter-dropout interval statistics."""
    n = int(len(ts_s))
    bad_idx = np.flatnonzero(invalid_mask)
    count = int(len(bad_idx))
    drop_ts = ts_s[bad_idx] if count > 0 else np.array([], dtype=float)
    median_dt: Optional[float] = None
    iqr_dt: Optional[float] = None
    min_dt: Optional[float] = None
    max_dt: Optional[float] = None
    if count >= 2:
        # Collapse consecutive-second dropouts into event start times
        event_starts = [drop_ts[0]]
        for t in drop_ts[1:]:
            if t - event_starts[-1] > 2.5:
                event_starts.append(t)
        if len(event_starts) >= 2:
            diffs = np.diff(np.asarray(event_starts, dtype=float))
            median_dt = float(np.median(diffs))
            q75, q25 = np.percentile(diffs, [75, 25])
            iqr_dt = float(q75 - q25)
            min_dt = float(np.min(diffs))
            max_dt = float(np.max(diffs))
    return SentinelAudit(
        signal=signal,
        total_samples=n,
        sentinel_count=count,
        dropout_fraction=(count / n) if n > 0 else 0.0,
        dropout_timestamps_s=drop_ts,
        median_interval_s=median_dt,
        iqr_interval_s=iqr_dt,
        min_interval_s=min_dt,
        max_interval_s=max_dt,
    )


def audit_quantization(
    signal: str,
    values: np.ndarray,
    lsb: float,
    unit: str,
    dither_threshold: float = 0.5,
) -> QuantizationAudit:
    """Evaluate high-frequency noise relative to LSB (Widrow-Kollar dither gate).

    When sigma_hf / LSB < 0.5, quantization error is strongly correlated with the
    underlying signal and time-averaging cannot reliably recover sub-LSB drift.
    """
    valid = values[np.isfinite(values)]
    n = int(len(valid))
    if n < 2 or lsb <= 0:
        return QuantizationAudit(
            signal=signal,
            lsb=lsb,
            unit=unit,
            valid_samples=n,
            unique_levels=0,
            mode_value=float("nan"),
            mode_fraction=0.0,
            sigma_hf=float("nan"),
            dither_ratio=float("nan"),
            under_dithered=True,
            recommendation="Insufficient valid samples for quantization audit.",
        )

    # Quantize to integer LSB counts to avoid floating-point bin splitting
    q_int = np.rint(valid / lsb).astype(np.int64)
    uniq, counts = np.unique(q_int, return_counts=True)
    mode_idx = int(np.argmax(counts))
    mode_val = float(uniq[mode_idx] * lsb)
    mode_frac = float(counts[mode_idx] / n)

    # Estimate high-frequency noise from first differences of adjacent finite samples
    finite_mask = np.isfinite(values)
    adj_valid = finite_mask[:-1] & finite_mask[1:]
    if np.any(adj_valid):
        diffs = values[1:][adj_valid] - values[:-1][adj_valid]
        sigma_hf = float(np.std(diffs, ddof=1) / np.sqrt(2.0)) if len(diffs) > 1 else 0.0
    else:
        sigma_hf = 0.0

    dither_ratio = sigma_hf / lsb
    under_dithered = bool(dither_ratio < dither_threshold)
    if under_dithered:
        rec = (
            f"UNDER-DITHERED (sigma_hf/LSB={dither_ratio:.3f} < {dither_threshold}): "
            "avoid forming ratios or sub-LSB regressions from this quantized channel."
        )
    else:
        rec = (
            f"ADEQUATELY DITHERED (sigma_hf/LSB={dither_ratio:.3f} >= {dither_threshold}): "
            "sub-LSB averaging is statistically valid."
        )

    return QuantizationAudit(
        signal=signal,
        lsb=lsb,
        unit=unit,
        valid_samples=n,
        unique_levels=int(len(uniq)),
        mode_value=mode_val,
        mode_fraction=mode_frac,
        sigma_hf=sigma_hf,
        dither_ratio=float(dither_ratio),
        under_dithered=under_dithered,
        recommendation=rec,
    )


def load_telemetry(
    db_path: Path | str,
    board_pk: Optional[int] = None,
    board_id: Optional[str] = None,
    channels: Optional[Sequence[int]] = None,
    start_ms: Optional[int] = None,
    end_ms: Optional[int] = None,
    min_target_v: Optional[float] = None,
    exclude_ramping: bool = True,
    v_settle_tol_v: float = 2.0,
) -> TelemetryDataset:
    """Load and audit aligned board + channel telemetry from psb_monitor SQLite DB."""
    conn = open_sqlite_readonly(db_path)
    try:
        board = resolve_board(conn, board_pk=board_pk, board_id=board_id)
        cur = conn.cursor()

        if channels is None:
            ch_rows = cur.execute(
                "SELECT DISTINCT ch FROM channel_samples WHERE board_pk = ? ORDER BY ch ASC",
                (board.board_pk,),
            ).fetchall()
            ch_list = [int(r[0]) for r in ch_rows]
        else:
            ch_list = sorted(set(int(c) for c in channels))

        if not ch_list:
            raise ValueError(f"No channel_samples found for board_pk={board.board_pk}")

        where_clauses = ["board_pk = ?"]
        params: List[object] = [board.board_pk]
        if start_ms is not None:
            where_clauses.append("ts_ms >= ?")
            params.append(int(start_ms))
        if end_ms is not None:
            where_clauses.append("ts_ms <= ?")
            params.append(int(end_ms))
        where_sql = " AND ".join(where_clauses)

        b_rows = cur.execute(
            f"SELECT ts_ms, board_temp_raw, board_rh_raw, ext_temp_raw, ext_rh_raw, "
            f"ext_press_raw, ext_status, uptime_s "
            f"FROM board_samples WHERE {where_sql} ORDER BY ts_ms ASC",
            params,
        ).fetchall()

        if not b_rows:
            raise ValueError(
                f"No board_samples found for board_pk={board.board_pk} in requested window."
            )

        b_arr = np.asarray(b_rows, dtype=np.float64)
        b_ts = b_arr[:, 0].astype(np.int64)
        b_ts_index = {int(t): idx for idx, t in enumerate(b_ts)}

        # Inspect optional Option-C 24-bit raw_adc columns & channel_cal_configs table
        ch_col_names = {
            str(r[1]) for r in cur.execute("PRAGMA table_info(channel_samples)").fetchall()
        }
        has_raw_adc_cols = ("raw_adc_v" in ch_col_names) and ("raw_adc_i" in ch_col_names)

        cal_configs: Dict[int, Tuple[int, int, int, int, int, int]] = {}
        has_cal_table = (
            cur.execute(
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name='channel_cal_configs'"
            ).fetchone()
            is not None
        )
        if has_cal_table:
            for crow in cur.execute(
                "SELECT ch, meas_v_cal_k, meas_v_cal_k_exp, meas_v_cal_b, "
                "meas_i_cal_k, meas_i_cal_k_exp, meas_i_cal_b "
                "FROM channel_cal_configs WHERE board_pk = ?",
                (board.board_pk,),
            ).fetchall():
                cal_configs[int(crow[0])] = (
                    int(crow[1]),
                    int(crow[2]),
                    int(crow[3]),
                    int(crow[4]),
                    int(crow[5]),
                    int(crow[6]),
                )

        # Load channel samples and intersect timestamps across all requested channels
        raw_ch_maps: Dict[int, Dict[int, Tuple[float, ...]]] = {}
        common_ts: Optional[set[int]] = set(b_ts_index.keys())
        extra_cols = ", raw_adc_v, raw_adc_i" if has_raw_adc_cols else ""
        for ch in ch_list:
            c_rows = cur.execute(
                f"SELECT ts_ms, online, v_raw, i_raw, target_v_raw, op_target_v_raw, "
                f"status_flags, active_fault{extra_cols} "
                f"FROM channel_samples WHERE {where_sql} AND ch = ? ORDER BY ts_ms ASC",
                [*params, ch],
            ).fetchall()
            ch_map = {int(r[0]): r[1:] for r in c_rows}
            raw_ch_maps[ch] = ch_map
            common_ts &= set(ch_map.keys())
    finally:
        conn.close()

    if not common_ts:
        raise ValueError("No overlapping timestamps between board_samples and channel_samples.")

    aligned_ts = np.asarray(sorted(common_ts), dtype=np.int64)
    total_aligned = int(len(aligned_ts))

    # Build raw channel arrays on aligned timestamps
    keep_mask = np.ones(total_aligned, dtype=bool)
    ch_arrays_raw: Dict[int, np.ndarray] = {}
    for ch in ch_list:
        ch_map = raw_ch_maps[ch]
        mat = np.asarray([ch_map[int(t)] for t in aligned_ts], dtype=np.float64)
        ch_arrays_raw[ch] = mat

        fin_ch = np.all(np.isfinite(mat[:, [0, 1, 2, 3, 5, 6]]), axis=1)
        online = np.where(np.isfinite(mat[:, 0]), mat[:, 0], 0).astype(np.int64)
        v_v = mat[:, 1] * board.voltage_lsb_v
        target_v = mat[:, 3] * board.voltage_lsb_v
        status = np.where(np.isfinite(mat[:, 5]), mat[:, 5], 0).astype(np.int64)
        active_fault = np.where(np.isfinite(mat[:, 6]), mat[:, 6], 1).astype(np.int64)

        keep_mask &= fin_ch
        keep_mask &= online == 1
        keep_mask &= active_fault == 0
        keep_mask &= (status & CH_STATUS_ACTIVE_FAULT) == 0
        keep_mask &= (status & CH_STATUS_MEASUREMENT_STALE) == 0

        if min_target_v is not None:
            keep_mask &= target_v >= min_target_v
        if exclude_ramping:
            keep_mask &= (status & CH_STATUS_RAMPING_ACTIVE) == 0
            keep_mask &= np.abs(v_v - target_v) <= v_settle_tol_v

    kept_idx = np.flatnonzero(keep_mask)
    if len(kept_idx) == 0:
        raise ValueError(
            "All samples were filtered out by channel status / target voltage / ramp criteria."
        )

    ts_ms = aligned_ts[kept_idx]
    b_idx = np.asarray([b_ts_index[int(t)] for t in ts_ms], dtype=np.int64)
    b_sub = b_arr[b_idx]
    t_rel_s = (ts_ms - ts_ms[0]).astype(np.float64) / 1000.0

    # Raw env columns
    bt_raw = b_sub[:, 1]
    brh_raw = b_sub[:, 2]
    et_raw = b_sub[:, 3]
    erh_raw = b_sub[:, 4]
    ep_raw = b_sub[:, 5]
    ext_status = np.where(np.isfinite(b_sub[:, 6]), b_sub[:, 6], 0).astype(np.int64)
    uptime_s = b_sub[:, 7]

    ext_bad_status = (~np.isfinite(b_sub[:, 6])) | ((ext_status & EXT_ENV_STATUS_VALID) == 0) | (
        (ext_status & EXT_ENV_STATUS_FAULT) != 0
    )

    bt_invalid = (~np.isfinite(bt_raw)) | (bt_raw == ENV_TEMP_INVALID_RAW) | (bt_raw < -500) | (bt_raw > 1250)
    brh_invalid = (~np.isfinite(brh_raw)) | (brh_raw == ENV_HUMIDITY_INVALID_RAW) | (brh_raw < 0) | (brh_raw > 1000)
    et_invalid = ext_bad_status | (~np.isfinite(et_raw)) | (et_raw == ENV_TEMP_INVALID_RAW) | (et_raw < -500) | (et_raw > 1250)
    erh_invalid = ext_bad_status | (~np.isfinite(erh_raw)) | (erh_raw == ENV_HUMIDITY_INVALID_RAW) | (erh_raw < 0) | (erh_raw > 1000)
    ep_invalid = ext_bad_status | (~np.isfinite(ep_raw)) | (ep_raw == ENV_PRESSURE_INVALID_RAW) | (ep_raw <= 0)

    board_temp_c = np.where(bt_invalid, np.nan, bt_raw * 0.1)
    board_rh_pct = np.where(brh_invalid, np.nan, brh_raw * 0.1)
    ext_temp_c = np.where(et_invalid, np.nan, et_raw * 0.1)
    ext_rh_pct = np.where(erh_invalid, np.nan, erh_raw * 0.1)
    ext_press_hpa = np.where(ep_invalid, np.nan, ep_raw * 0.1)

    sentinel_audits = {
        "board_temp_c": audit_sentinels("board_temp_c", t_rel_s, bt_invalid),
        "board_rh_pct": audit_sentinels("board_rh_pct", t_rel_s, brh_invalid),
        "ext_temp_c": audit_sentinels("ext_temp_c", t_rel_s, et_invalid),
        "ext_rh_pct": audit_sentinels("ext_rh_pct", t_rel_s, erh_invalid),
        "ext_press_hpa": audit_sentinels("ext_press_hpa", t_rel_s, ep_invalid),
    }

    channels_out: Dict[int, ChannelRawSeries] = {}
    quantization_audits: Dict[str, QuantizationAudit] = {
        "board_temp_c": audit_quantization("board_temp_c", board_temp_c, 0.1, "degC"),
        "board_rh_pct": audit_quantization("board_rh_pct", board_rh_pct, 0.1, "%RH"),
        "ext_temp_c": audit_quantization("ext_temp_c", ext_temp_c, 0.1, "degC"),
        "ext_rh_pct": audit_quantization("ext_rh_pct", ext_rh_pct, 0.1, "%RH"),
        "ext_press_hpa": audit_quantization("ext_press_hpa", ext_press_hpa, 0.1, "hPa"),
    }

    for ch in ch_list:
        mat = ch_arrays_raw[ch][kept_idx]
        v_v_q16 = mat[:, 1] * board.voltage_lsb_v
        i_a_q16 = mat[:, 2] * board.current_lsb_a
        raw_adc_v: Optional[np.ndarray] = mat[:, 7] if mat.shape[1] >= 9 else None
        raw_adc_i: Optional[np.ndarray] = mat[:, 8] if mat.shape[1] >= 9 else None

        v_v = v_v_q16
        i_a = i_a_q16
        v_lsb = board.voltage_lsb_v
        i_lsb = board.current_lsb_a
        using_24bit_v = False
        using_24bit_i = False

        # Promote archived coarse v3 rows (> -3 V / > -12 A) to 24-bit float using raw_adc
        # when >= 95% of kept rows carry valid raw_adc counts; v4 native precision uses
        # v_raw / i_raw directly.
        if (
            board.voltage_unit_exp > -3
            and raw_adc_v is not None
            and float(np.mean(np.isfinite(raw_adc_v))) >= 0.95
        ):
            if ch in cal_configs:
                vk, vk_exp, vb, _, _, _ = cal_configs[ch]
                gain_v = float(vk) * (10.0 ** int(vk_exp))
                if gain_v > 0:
                    v_hires = (raw_adc_v * gain_v + float(vb)) * board.voltage_lsb_v
                    v_v = np.where(np.isfinite(raw_adc_v), v_hires, v_v_q16)
                    v_lsb = gain_v * board.voltage_lsb_v
                    using_24bit_v = True
            else:
                nz = np.isfinite(raw_adc_v) & (np.abs(raw_adc_v) > 100)
                if np.any(nz):
                    scale_v = float(np.median(v_v_q16[nz] / raw_adc_v[nz]))
                    if abs(scale_v) > 0:
                        v_v = np.where(np.isfinite(raw_adc_v), raw_adc_v * scale_v, v_v_q16)
                        v_lsb = abs(scale_v)
                        using_24bit_v = True

        if (
            board.current_unit_exp > -12
            and raw_adc_i is not None
            and float(np.mean(np.isfinite(raw_adc_i))) >= 0.95
        ):
            if ch in cal_configs:
                _, _, _, ik, ik_exp, ib = cal_configs[ch]
                gain_i = float(ik) * (10.0 ** int(ik_exp))
                if gain_i > 0:
                    i_hires = (raw_adc_i * gain_i + float(ib)) * board.current_lsb_a
                    i_a = np.where(np.isfinite(raw_adc_i), i_hires, i_a_q16)
                    i_lsb = gain_i * board.current_lsb_a
                    using_24bit_i = True
            else:
                nz = np.isfinite(raw_adc_i) & (np.abs(raw_adc_i) > 100)
                if np.any(nz):
                    scale_i = float(np.median(i_a_q16[nz] / raw_adc_i[nz]))
                    if abs(scale_i) > 0:
                        i_a = np.where(np.isfinite(raw_adc_i), raw_adc_i * scale_i, i_a_q16)
                        i_lsb = abs(scale_i)
                        using_24bit_i = True

        channels_out[ch] = ChannelRawSeries(
            ch=ch,
            v_v=v_v,
            i_a=i_a,
            target_v_v=mat[:, 3] * board.voltage_lsb_v,
            op_target_v_v=mat[:, 4] * board.voltage_lsb_v,
            status_flags=mat[:, 5].astype(np.int64),
            active_fault=mat[:, 6].astype(np.int64),
            online=mat[:, 0].astype(np.int64),
            raw_adc_v=raw_adc_v,
            raw_adc_i=raw_adc_i,
            using_24bit_v=using_24bit_v,
            using_24bit_i=using_24bit_i,
            v_lsb_v=v_lsb,
            i_lsb_a=i_lsb,
        )
        quantization_audits[f"ch{ch}_v_v"] = audit_quantization(
            f"ch{ch}_v_v", v_v, v_lsb, "V"
        )
        quantization_audits[f"ch{ch}_i_a"] = audit_quantization(
            f"ch{ch}_i_a", i_a, i_lsb, "A"
        )

    return TelemetryDataset(
        board=board,
        ts_ms=ts_ms,
        t_rel_s=t_rel_s,
        board_temp_c=board_temp_c,
        board_rh_pct=board_rh_pct,
        ext_temp_c=ext_temp_c,
        ext_rh_pct=ext_rh_pct,
        ext_press_hpa=ext_press_hpa,
        ext_status=ext_status,
        uptime_s=uptime_s,
        channels=channels_out,
        sentinel_audits=sentinel_audits,
        quantization_audits=quantization_audits,
        filter_summary={
            "total_aligned_samples": total_aligned,
            "kept_samples": int(len(kept_idx)),
            "filtered_out_samples": int(total_aligned - len(kept_idx)),
        },
    )
