#!/usr/bin/env python3
"""
jw_hvb self-calibration — NO EXTERNAL INSTRUMENTS.

*** THIS IS A FALLBACK, NOT THE OFFICIAL CALIBRATION PROCEDURE. ***
Official calibration always uses a real DMM/reference load against the
raw ADC codes, per docs/guide/calibration-theory.md. Use THIS tool
only when professional instruments genuinely aren't available.

*** THIS COMMANDS REAL HIGH VOLTAGE (up to ~90% of the board's rated
max, ~1800V at default settings) ON THE CHANNEL'S HV OUTPUT TERMINALS.
Ensure the output is safely terminated/isolated and no one can contact
it before running this. ***

What it does, per channel:
  1. Reads the channel's CURRENT output calibration (k/k_exp/b) — left
     completely untouched — and uses it to convert each test voltage
     into the raw DAC code that calibration would already produce for
     a normal Vset command of that voltage. This is what makes the
     calibration "self-referenced": there's no DMM, so the DAC's own
     existing (assumed-accurate, factory or previously-calibrated)
     voltage mapping stands in for ground truth.
  2. Steps through 5 voltages (default 10/30/50/70/90% of the board's
     rated max) via Calibration Mode's cal-enable/cal-dac/cal-sample
     path (the same mechanism the manual procedure uses), sampling
     raw ADC voltage and current at each. More samples at the lower
     (safer) voltages, fewer at the higher ones — deliberately
     minimizes total time spent at the top of the range.
  3. Voltage axis: least-squares fit of (raw_adc, target_voltage)
     across all 5 points, keeping k_exp unless the fit falls outside
     uint16 range (same accommodation as the manual worked example in
     docs/guide/calibration-theory.md §2). Reports the fit's residual — near-zero
     means the measurement path is genuinely linear across the range;
     a large one means something is off that a 2-point fit could never
     have revealed.
  4. Current axis: k/k_exp are NOT touched (left at their
     circuit-derived factory default, per design intent — this board's
     current sensing is a physical shunt + precision ADC, not something
     that needs a field gain correction). Only the offset b is derived,
     from the lowest (safest, most-sampled) voltage point. Also reports
     the per-point implied offset across all 5 points — HV leakage
     current can genuinely scale with voltage, which a single constant
     b can never fully correct for regardless of which point you pick,
     so seeing that spread explicitly matters more here than for a
     low-voltage board.

Source of truth for register addresses: docs/guide/modbus-reference.md.
"""

import argparse
import datetime
import json
import pathlib
import statistics
import sys
import time

import minimalmodbus

# ---------------------------------------------------------------------------
# Register map (absolute Modbus addresses, 0-based).
# ---------------------------------------------------------------------------
SYS_PROTO_MAJOR = 0
SYS_PROTO_MINOR = 1
SYS_VARIANT_ID = 2
SYS_SUPPORTED_CH = 4
SYS_FW_VERSION_HI = 10
SYS_ACTIVE_MODE = 12
SYS_CURRENT_UNIT_EXP = 15
SYS_BOARD_HW_REV = 16
SYS_OPERATING_MODE = 0  # holding

CH_BASE = lambda c: 40 + c * 40
CH_STATUS = lambda c: CH_BASE(c) + 0             # input
CH_CAPABILITIES = lambda c: CH_BASE(c) + 9       # input
CH_MEASURED_VOLTAGE = lambda c: CH_BASE(c) + 10  # input, INT16 (×0.1 V)
CH_MEASURED_CURRENT = lambda c: CH_BASE(c) + 11  # input, INT16 (×10^exp A)
CH_RAW_ADC_VOLTAGE_HI = lambda c: CH_BASE(c) + 12  # input, INT32 (hi,lo)
CH_RAW_ADC_CURRENT_HI = lambda c: CH_BASE(c) + 14  # input, INT32 (hi,lo)

CH_OUTPUT_CAL_K = lambda c: CH_BASE(c) + 20      # holding
CH_OUTPUT_CAL_B = lambda c: CH_BASE(c) + 21      # holding
CH_MEASURED_V_CAL_K = lambda c: CH_BASE(c) + 22  # holding
CH_MEASURED_V_CAL_B = lambda c: CH_BASE(c) + 23  # holding
CH_MEASURED_I_CAL_K = lambda c: CH_BASE(c) + 24  # holding
CH_MEASURED_I_CAL_B = lambda c: CH_BASE(c) + 25  # holding
CH_OUTPUT_CAL_K_EXP = lambda c: CH_BASE(c) + 26  # holding
CH_MEASURED_V_CAL_K_EXP = lambda c: CH_BASE(c) + 27  # holding
CH_MEASURED_I_CAL_K_EXP = lambda c: CH_BASE(c) + 28  # holding

CH_CAL_OUTPUT_ENABLE = lambda c: CH_BASE(c) + 30  # holding
CH_CAL_DAC_CODE = lambda c: CH_BASE(c) + 31       # holding
CH_CAL_SAMPLE_CMD = lambda c: CH_BASE(c) + 32     # holding
CH_CAL_COMMIT_CMD = lambda c: CH_BASE(c) + 33     # holding

EXT_CAL_UNLOCK = 680
EXT_CAL_EXIT = 681

JW_HVB_VARIANT_ID = 1

STATUS_MEASUREMENT_STALE = 0x0040

CH_CAP_RAW_OUTPUT_DRIVE = 0x0002
CH_CAP_VOLTAGE_MEASUREMENT = 0x0004
CH_CAP_CURRENT_MEASUREMENT = 0x0008

CAL_UNLOCK_STEP1 = 0xCA1B
CAL_UNLOCK_STEP2 = 0xA11B
OPERATING_MODE_CALIBRATION = 2

# Board's rated max output voltage (raw ×0.1V units) — not a Modbus register
# (VC_MAX_TARGET_VOLTAGE is compile-time only), so this is the confirmed
# hardware spec (ref/jw_hvb/board_design.md: Vadj 0-5V -> 0-2000V).
JW_HVB_MAX_TARGET_VOLTAGE_RAW = 20000  # 2000.0 V

# Test points as a fraction of max, and how many samples to average at each —
# deliberately front-loaded: more dwell time/statistics at the low (safer)
# end, fewer quick samples at the high end.
DEFAULT_FRACTIONS = [0.10, 0.30, 0.50, 0.70, 0.90]
DEFAULT_SAMPLES_PER_POINT = [8, 5, 4, 3, 2]

# A "looks like a real load/detector" guard, mirroring tools/factory/06_self_cal/jw_lvb's
# real-load guard but checking every test point (not just one) — see
# calibrate_channel(). Default fraction of the int16 register range above
# which a current reading is "too large to be leakage."
DEFAULT_LOAD_SUSPECT_FRACTION = 0.05

# Default max acceptable voltage-fit residual (volts) before refusing to
# commit the fit — a 2-point fit always passes through both points exactly
# and so can never reveal this; with 5+ points, a residual this large means
# the 5 points don't actually lie on one line, so the fit isn't trustworthy
# regardless of how it was computed.
DEFAULT_MAX_RESIDUAL_V = 20.0

RETRIES = 3
RETRY_BACKOFF_S = 0.3


def connect(args):
    instr = minimalmodbus.Instrument(args.port, args.slave)
    instr.serial.baudrate = args.baud
    instr.serial.timeout = args.timeout
    instr.mode = minimalmodbus.MODE_RTU
    instr.clear_buffers_before_each_transaction = True
    instr.close_port_after_each_call = False
    return instr


def _with_retries(fn):
    last_exc = None
    for _ in range(RETRIES):
        try:
            return fn()
        except (minimalmodbus.ModbusException, OSError) as exc:
            last_exc = exc
            time.sleep(RETRY_BACKOFF_S)
    raise last_exc


def read_input(instr, addr, signed=False):
    return _with_retries(lambda: instr.read_register(addr, 0, functioncode=4, signed=signed))


def read_input32(instr, addr_hi, signed=True):
    hi, lo = _with_retries(lambda: instr.read_registers(addr_hi, 2, functioncode=4))
    val = (hi << 16) | lo
    if signed and val >= 0x80000000:
        return val - 0x100000000
    return val


def read_holding(instr, addr, signed=False):
    return _with_retries(lambda: instr.read_register(addr, 0, functioncode=3, signed=signed))


def write_holding(instr, addr, value, signed=False):
    _with_retries(lambda: instr.write_register(
        addr, value, number_of_decimals=0, functioncode=6, signed=signed))


def read_board_info(instr):
    proto_major = read_input(instr, SYS_PROTO_MAJOR)
    proto_minor = read_input(instr, SYS_PROTO_MINOR)
    variant = read_input(instr, SYS_VARIANT_ID)
    supported_ch = read_input(instr, SYS_SUPPORTED_CH) or 0
    fw_raw = read_input32(instr, SYS_FW_VERSION_HI, signed=False)
    fw_ver = f"{(fw_raw >> 24) & 0xFF}.{(fw_raw >> 16) & 0xFF}.{fw_raw & 0xFFFF}"
    current_unit_exp = -10
    if (proto_major, proto_minor) >= (3, 2):
        current_unit_exp = read_input(instr, SYS_CURRENT_UNIT_EXP, signed=True)
    hw_rev = None
    if (proto_major, proto_minor) >= (3, 3):
        hw_rev = read_input(instr, SYS_BOARD_HW_REV)
    return {
        "protocol": f"{proto_major}.{proto_minor}",
        "proto_major": proto_major,
        "proto_minor": proto_minor,
        "variant_id": variant,
        "supported_channels": supported_ch,
        "fw_version": fw_ver,
        "fw_version_hex": f"0x{fw_raw:08X}",
        "current_unit_exp": current_unit_exp,
        "hw_rev": hw_rev,
    }


def check_board_is_jw_hvb(instr):
    info = read_board_info(instr)
    if info["variant_id"] != JW_HVB_VARIANT_ID:
        print(f"ERROR: connected board reports VARIANT_ID={info['variant_id']}, "
              f"not {JW_HVB_VARIANT_ID} (jw_hvb). This tool is jw_hvb-only. "
              f"Aborting.")
        sys.exit(1)
    return info


def apply_gain(raw, k, k_exp):
    return raw * k * (10.0 ** k_exp)


def dac_code_for_voltage_raw(target_v_raw, out_k, out_k_exp, out_b):
    code = round(apply_gain(target_v_raw, out_k, out_k_exp) + out_b)
    return max(0, min(65535, code))


def least_squares(xs, ys):
    n = len(xs)
    sum_x = sum(xs)
    sum_y = sum(ys)
    sum_xy = sum(x * y for x, y in zip(xs, ys))
    sum_xx = sum(x * x for x in xs)
    denom = n * sum_xx - sum_x * sum_x
    if denom == 0:
        raise ValueError("degenerate fit (all raw ADC samples identical)")
    slope = (n * sum_xy - sum_x * sum_y) / denom
    intercept = (sum_y - slope * sum_x) / n
    residuals = [y - (slope * x + intercept) for x, y in zip(xs, ys)]
    return slope, intercept, max(abs(r) for r in residuals)


def k_kexp_from_gain(gain, k_exp_hint):
    """Pick k (uint16) + k_exp (int16, -9..4) reproducing `gain` as closely as
    possible, preferring to keep k_exp_hint (the channel's current exponent)
    if k lands in uint16 range there — same accommodation as the manual
    worked example in docs/guide/calibration-theory.md §2."""
    k_exp = k_exp_hint
    for _ in range(20):
        d = 10.0 ** (-k_exp)
        k = round(gain * d)
        if 1 <= k <= 65535:
            return k, k_exp
        if k > 65535:
            k_exp -= 1
        else:
            k_exp += 1
        if k_exp < -9 or k_exp > 4:
            break
    k_exp = max(-9, min(4, k_exp))
    d = 10.0 ** (-k_exp)
    k = max(1, min(65535, round(gain * d)))
    return k, k_exp


def unlock_calibration(instr):
    write_holding(instr, EXT_CAL_UNLOCK, CAL_UNLOCK_STEP1)
    write_holding(instr, EXT_CAL_UNLOCK, CAL_UNLOCK_STEP2)
    write_holding(instr, SYS_OPERATING_MODE, OPERATING_MODE_CALIBRATION)
    mode = read_input(instr, SYS_ACTIVE_MODE)
    if mode != OPERATING_MODE_CALIBRATION:
        print(f"ERROR: expected Calibration mode, board reports {mode}. Aborting.")
        sys.exit(1)


def exit_calibration(instr):
    write_holding(instr, EXT_CAL_EXIT, 1)


def wait_for_stable_voltage(instr, ch, timeout_s, poll_s, tolerance_frac, tolerance_floor,
                             stable_needed, verbose=False):
    """Poll raw ADC voltage after a DAC step until it stops moving, instead
    of sleeping a fixed guessed duration.

    Diagnosed on real hardware: a direct DAC jump to a test voltage settles
    cleanly within ~1.5s (confirmed by logging raw_v continuously for 25s —
    flat from the very first sample). The real bug was an earlier version
    of this function comparing consecutive raw_v samples (which sit in the
    millions, e.g. ~5,930,000 raw counts at 1400V) against a tiny *absolute*
    tolerance (50 raw counts) — meaninglessly tight at that scale, so it
    reported "never stabilized" on literally every point even though the
    reading was already flat. Tolerance is now a fraction of the reading's
    own magnitude (with an absolute floor for when it's near zero).
    """
    t0 = time.monotonic()
    deadline = t0 + timeout_s
    prev = None
    stable = 0
    last = None
    while time.monotonic() < deadline:
        write_holding(instr, CH_CAL_SAMPLE_CMD(ch), 1)
        status = read_input(instr, CH_STATUS(ch))
        stale = status is not None and (status & STATUS_MEASUREMENT_STALE)
        if stale:
            if verbose:
                print(f"      [poll t={time.monotonic()-t0:5.2f}s] STALE, status={status}")
            time.sleep(poll_s)
            continue
        v = read_input32(instr, CH_RAW_ADC_VOLTAGE_HI(ch))
        last = v
        tolerance = max(tolerance_floor, abs(v) * tolerance_frac)
        if prev is not None and abs(v - prev) <= tolerance:
            stable += 1
            if verbose:
                print(f"      [poll t={time.monotonic()-t0:5.2f}s] v={v} "
                      f"tol={tolerance:.0f} stable={stable}/{stable_needed}")
            if stable >= stable_needed:
                return v, True
        else:
            if verbose:
                print(f"      [poll t={time.monotonic()-t0:5.2f}s] v={v} "
                      f"tol={tolerance:.0f} prev={prev} -> reset (stable=0)")
            stable = 0
        prev = v
        time.sleep(poll_s)
    return last, False


def sample_point(instr, ch, n_samples, inter_sample_s):
    """Trigger and average n_samples raw ADC voltage+current readings."""
    vs, ins = [], []
    for i in range(n_samples):
        write_holding(instr, CH_CAL_SAMPLE_CMD(ch), 1)
        status = read_input(instr, CH_STATUS(ch))
        if status is None or not (status & STATUS_MEASUREMENT_STALE):
            vs.append(read_input32(instr, CH_RAW_ADC_VOLTAGE_HI(ch)))
            ins.append(read_input32(instr, CH_RAW_ADC_CURRENT_HI(ch)))
        if i < n_samples - 1:
            time.sleep(inter_sample_s)
    return vs, ins


def ramp_down_channel(instr, ch, visited_codes, step_delay_s):
    """Step back down through visited DAC codes in reverse order before
    zeroing and disabling output, avoiding an abrupt HV drop."""
    descent = sorted({c for c in visited_codes[:-1] if c > 0}, reverse=True)
    for code in descent:
        try:
            print(f"    <- ramping down CH{ch} to DAC code {code}...")
            write_holding(instr, CH_CAL_DAC_CODE(ch), code)
            if step_delay_s > 0:
                time.sleep(step_delay_s)
        except Exception as exc:
            print(f"    WARNING: ramp-down step to {code} failed: {exc}")
    try:
        if visited_codes:
            print(f"    <- ramping down CH{ch} to DAC code 0...")
        write_holding(instr, CH_CAL_DAC_CODE(ch), 0)
        if visited_codes and step_delay_s > 0:
            time.sleep(step_delay_s)
    except Exception as exc:
        print(f"    WARNING: failed to zero CH{ch} DAC code: {exc}")
    try:
        write_holding(instr, CH_CAL_OUTPUT_ENABLE(ch), 0)
    except Exception as exc:
        print(f"    WARNING: failed to disable CH{ch} cal output: {exc}")


def calibrate_channel(instr, ch, args, dry_run):
    caps = read_input(instr, CH_CAPABILITIES(ch))
    if caps is None or not (caps & CH_CAP_RAW_OUTPUT_DRIVE):
        print(f"  CH{ch}: SKIP — no RAW_OUTPUT_DRIVE capability")
        return None
    if not (caps & CH_CAP_VOLTAGE_MEASUREMENT) or not (caps & CH_CAP_CURRENT_MEASUREMENT):
        print(f"  CH{ch}: SKIP — missing voltage/current measurement capability")
        return None

    out_k = read_holding(instr, CH_OUTPUT_CAL_K(ch))
    out_k_exp = read_holding(instr, CH_OUTPUT_CAL_K_EXP(ch), signed=True)
    out_b = read_holding(instr, CH_OUTPUT_CAL_B(ch), signed=True)
    v_k_old = read_holding(instr, CH_MEASURED_V_CAL_K(ch))
    v_kexp_old = read_holding(instr, CH_MEASURED_V_CAL_K_EXP(ch), signed=True)
    v_b_old = read_holding(instr, CH_MEASURED_V_CAL_B(ch), signed=True)
    i_k = read_holding(instr, CH_MEASURED_I_CAL_K(ch))
    i_kexp = read_holding(instr, CH_MEASURED_I_CAL_K_EXP(ch), signed=True)
    i_b_old = read_holding(instr, CH_MEASURED_I_CAL_B(ch), signed=True)

    before_cal = {
        "out_k": out_k, "out_k_exp": out_k_exp, "out_b": out_b,
        "v_k": v_k_old, "v_kexp": v_kexp_old, "v_b": v_b_old,
        "i_k": i_k, "i_kexp": i_kexp, "i_b": i_b_old,
    }

    points_v_raw = [round(f * args.max_voltage_raw) for f in args.fractions]
    dac_codes = [dac_code_for_voltage_raw(v, out_k, out_k_exp, out_b) for v in points_v_raw]

    print(f"\n  CH{ch} plan (output cal k={out_k} k_exp={out_k_exp} b={out_b} — unchanged):")
    for v_raw, code, n in zip(points_v_raw, dac_codes, args.samples_per_point):
        print(f"    {v_raw/10:7.1f} V -> DAC code {code:5d}  ({n} samples)")

    if dry_run:
        print("  Dry run — no output commanded, nothing written.")
        return None

    print(f"\n  *** About to drive CH{ch} up to {max(points_v_raw)/10:.1f} V. ***")
    if not args.yes:
        resp = input("  Type 'yes' to proceed with this channel, anything else skips it: ")
        if resp.strip().lower() != "yes":
            print("  Skipped.")
            return None

    write_holding(instr, CH_CAL_OUTPUT_ENABLE(ch), 1)

    raw_v_avg, raw_i_avg = [], []
    visited_codes = []
    point_records = []
    try:
        for v_raw, code, n in zip(points_v_raw, dac_codes, args.samples_per_point):
            write_holding(instr, CH_CAL_DAC_CODE(ch), code)
            visited_codes.append(code)
            print(f"    -> {v_raw/10:.1f} V (code {code}), waiting for settle "
                  f"(up to {args.settle_timeout_s:.0f}s)...")
            settled_v, settled = wait_for_stable_voltage(
                instr, ch, args.settle_timeout_s, args.settle_poll_s,
                args.settle_tolerance_frac, args.settle_tolerance_floor,
                args.settle_stable_count)
            if not settled:
                print(f"    WARNING: voltage never stabilized within "
                      f"{args.settle_timeout_s:.0f}s (last raw_v={settled_v}) "
                      f"— sampling anyway, expect a bad residual.")
            vs, ins = sample_point(instr, ch, n, args.inter_sample_s)
            if not vs:
                print(f"    WARNING: no valid samples at {v_raw/10:.1f}V, skipping channel")
                raw_v_avg, raw_i_avg = [], []
                break
            mean_v = statistics.mean(vs)
            mean_i = statistics.mean(ins)
            raw_v_avg.append(mean_v)
            raw_i_avg.append(mean_i)
            point_records.append({
                "target_v": v_raw / 10.0,
                "target_v_raw": v_raw,
                "dac_code": code,
                "settled": settled,
                "n_samples": len(vs),
                "raw_v_mean": mean_v,
                "raw_i_mean": mean_i,
            })
            print(f"       raw_v={mean_v:.1f}  raw_i={mean_i:.1f}  (n={len(vs)})")
    finally:
        ramp_down_channel(instr, ch, visited_codes, args.ramp_down_step_s)

    if not raw_v_avg:
        return None

    # ---- Real-load guard: check EVERY point, not just the lowest ----
    # A real load (e.g. an actually-connected detector) can draw negligible
    # current at low bias and only become significant well into the range —
    # checking only the first/lowest point (as an earlier version of this
    # tool did) missed exactly that case on real hardware: a connected
    # detector read near-zero at 200V and exploded to a huge, wildly
    # non-monotonic value by 1800V, and a lowest-point-only guard let it
    # through. A real load invalidates BOTH axes' "no load connected"
    # assumption (the voltage self-cal also assumes a clean, lightly-loaded
    # output — a real load can pull the achieved voltage away from what the
    # DAC-code mapping alone would predict), so this aborts the whole
    # channel, not just the current axis.
    int16_span = 65535
    load_threshold = args.load_suspect_fraction * int16_span
    per_point_calibrated_i = [apply_gain(raw_i, i_k, i_kexp) + i_b_old for raw_i in raw_i_avg]
    offending = [(v_raw / 10, ci) for v_raw, ci in zip(points_v_raw, per_point_calibrated_i)
                 if abs(ci) > load_threshold]
    # A real load's current can grow with voltage rather than being uniformly
    # large — confirmed on real hardware: an attached detector read small at
    # the lowest test point (well under any sane absolute threshold) and
    # enormous by the highest, and only the highest point alone would have
    # tripped a pure per-point check. Flat, small leakage shouldn't show a
    # large SPREAD across points either, so check that independently.
    i_span = max(per_point_calibrated_i) - min(per_point_calibrated_i)
    spread_suspect = i_span > load_threshold
    if offending or spread_suspect:
        if offending:
            print(f"  CH{ch}: current reads too large to be leakage at "
                  f"{[f'{v:.0f}V={ci:.0f}' for v, ci in offending]} (raw "
                  f"register units, under the OLD calibration).")
        if spread_suspect:
            print(f"  CH{ch}: current spread across test points ({i_span:.0f}) "
                  f"is too large for flat leakage — "
                  f"{[f'{v_raw/10:.0f}V={ci:.0f}' for v_raw, ci in zip(points_v_raw, per_point_calibrated_i)]}.")
        print(f"  CH{ch}: looks like a real load is connected. ABORTING "
              f"calibration for this channel entirely (both axes) rather "
              f"than fitting against it. Disconnect any load/detector and "
              f"rerun.")
        return None

    # ---- Voltage axis: least-squares fit, gated on fit quality ----
    slope, intercept, max_resid = least_squares(raw_v_avg, points_v_raw)
    v_k_new, v_kexp_new = k_kexp_from_gain(slope, v_kexp_old)
    v_b_new = round(intercept)
    max_resid_v = max_resid / 10
    print(f"\n  CH{ch} voltage fit: k={v_k_new} k_exp={v_kexp_new} b={v_b_new}  "
          f"(was k={v_k_old} k_exp={v_kexp_old} b={v_b_old})  "
          f"max residual = {max_resid_v:.2f} V")
    if not (-32768 <= v_b_new <= 32767):
        print(f"  CH{ch}: voltage fit B={v_b_new} out of int16 range — SKIPPING voltage axis")
        v_k_new = None
    elif max_resid_v > args.max_residual_v:
        print(f"  CH{ch}: residual {max_resid_v:.2f}V exceeds --max-residual-v "
              f"({args.max_residual_v}V) — the 5 points don't fit a line well "
              f"enough to trust. SKIPPING voltage axis for this channel "
              f"(not committing a bad fit).")
        v_k_new = None

    # ---- Current axis: offset only, from the lowest (most-sampled) point ----
    # (Already confirmed above that every point looks like leakage, not a
    # real load, so it's safe to use any of them — the lowest gets the most
    # samples and is closest to typical operating conditions.)
    implied_b_per_point = [-apply_gain(raw_i, i_k, i_kexp) for raw_i in raw_i_avg]
    i_b_new = round(implied_b_per_point[0])
    i_spread = max(implied_b_per_point) - min(implied_b_per_point)

    print(f"    Current: b={i_b_new}  (was b={i_b_old}, k/k_exp unchanged: "
          f"k={i_k} k_exp={i_kexp})")
    print(f"    Per-point implied current offset: "
          f"{[round(b) for b in implied_b_per_point]}"
          f"  (spread={i_spread:.0f} — large spread suggests voltage-dependent "
          f"leakage, which a single offset can't fully correct)")

    if not (-32768 <= i_b_new <= 32767):
        print(f"  CH{ch}: current fit B={i_b_new} out of int16 range — SKIPPING current axis")
        i_b_new = None

    if v_k_new is None and i_b_new is None:
        print(f"  CH{ch}: nothing passed quality gates — not committing anything.")
        return None

    return {
        "ch": ch,
        "v_k": v_k_new, "v_kexp": v_kexp_new, "v_b": v_b_new,
        "i_b": i_b_new, "i_k": i_k, "i_kexp": i_kexp,
        "before": before_cal,
        "points": point_records,
        "max_resid_v": max_resid_v,
        "implied_i_b_per_point": [round(b) for b in implied_b_per_point],
        "i_spread": i_spread,
        "committed": False,
        "post_cal": None,
    }


def commit_channel(instr, plan):
    ch = plan["ch"]
    if plan["v_k"] is not None:
        write_holding(instr, CH_MEASURED_V_CAL_K(ch), plan["v_k"])
        write_holding(instr, CH_MEASURED_V_CAL_K_EXP(ch), plan["v_kexp"], signed=True)
        write_holding(instr, CH_MEASURED_V_CAL_B(ch), plan["v_b"], signed=True)
    if plan["i_b"] is not None:
        write_holding(instr, CH_MEASURED_I_CAL_B(ch), plan["i_b"], signed=True)
    write_holding(instr, CH_CAL_COMMIT_CMD(ch), 1)
    plan["committed"] = True
    print(f"  CH{ch}: committed.")


def verify_post_cal(instr, plans, current_unit_exp, settle_s):
    """After exiting Calibration Mode, read back committed calibration
    registers and check Normal-mode zero-point status/measurements."""
    if not plans:
        return
    if settle_s > 0:
        time.sleep(settle_s)
    print("\nPost-calibration Normal-mode verification (0.0 V OFF):")
    i_scale_na = 10.0 ** (current_unit_exp + 9)  # convert raw LSB -> nA
    for plan in plans:
        ch = plan["ch"]
        v_k_rb = read_holding(instr, CH_MEASURED_V_CAL_K(ch))
        v_kexp_rb = read_holding(instr, CH_MEASURED_V_CAL_K_EXP(ch), signed=True)
        v_b_rb = read_holding(instr, CH_MEASURED_V_CAL_B(ch), signed=True)
        i_k_rb = read_holding(instr, CH_MEASURED_I_CAL_K(ch))
        i_kexp_rb = read_holding(instr, CH_MEASURED_I_CAL_K_EXP(ch), signed=True)
        i_b_rb = read_holding(instr, CH_MEASURED_I_CAL_B(ch), signed=True)

        status = read_input(instr, CH_STATUS(ch))
        meas_v_raw = read_input(instr, CH_MEASURED_VOLTAGE(ch), signed=True)
        meas_i_raw = read_input(instr, CH_MEASURED_CURRENT(ch), signed=True)

        readback_ok = True
        if plan["v_k"] is not None:
            readback_ok &= (v_k_rb == plan["v_k"] and v_kexp_rb == plan["v_kexp"]
                            and v_b_rb == plan["v_b"])
        if plan["i_b"] is not None:
            readback_ok &= (i_b_rb == plan["i_b"])

        stale = bool(status & STATUS_MEASUREMENT_STALE)
        meas_v = meas_v_raw / 10.0
        meas_i_na = meas_i_raw * i_scale_na

        plan["post_cal"] = {
            "v_k": v_k_rb, "v_kexp": v_kexp_rb, "v_b": v_b_rb,
            "i_k": i_k_rb, "i_kexp": i_kexp_rb, "i_b": i_b_rb,
            "readback_ok": readback_ok,
            "status_hex": f"0x{status:04X}",
            "status": status,
            "meas_stale": stale,
            "meas_v_raw": meas_v_raw,
            "meas_v": meas_v,
            "meas_i_raw": meas_i_raw,
            "meas_i_na": meas_i_na,
        }
        rb_tag = "OK" if readback_ok else "MISMATCH"
        stale_tag = "STALE!" if stale else "fresh"
        print(f"  CH{ch}: readback={rb_tag}  status=0x{status:04X} ({stale_tag})  "
              f"V={meas_v:+.1f} V  I={meas_i_na:+.1f} nA")


def write_reports(report_dir, board_info, args, plans):
    ts = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d_%H%M%S")
    out_dir = pathlib.Path(report_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    stem = f"jw_hvb_selfcal_slave{args.slave}_{ts}"
    json_path = out_dir / f"{stem}.json"
    md_path = out_dir / f"{stem}.md"

    payload = {
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "port": args.port,
        "baud": args.baud,
        "slave": args.slave,
        "max_voltage": args.max_voltage,
        "fractions": args.fractions,
        "samples_per_point": args.samples_per_point,
        "board": board_info,
        "channels": plans,
    }
    json_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")

    hw_rev_str = f"rev {chr(ord('A') + board_info['hw_rev'])}" if board_info["hw_rev"] is not None else "unknown"
    lines = [
        f"# jw_hvb Self-Calibration Report",
        "",
        f"- **Timestamp (UTC)**: {payload['timestamp_utc']}",
        f"- **Port / Baud / Slave**: `{args.port}` / `{args.baud}` / `{args.slave}`",
        f"- **Board**: `jw_hvb` ({hw_rev_str}), Protocol `{board_info['protocol']}`, FW `{board_info['fw_version']}` (`{board_info['fw_version_hex']}`)",
        f"- **Test Points**: `{[round(f * args.max_voltage) for f in args.fractions]}` V (max `{args.max_voltage:.0f}` V)",
        "",
    ]
    for plan in plans:
        ch = plan["ch"]
        b = plan["before"]
        pc = plan.get("post_cal") or {}
        v_after = (f"`({plan['v_k']}, {plan['v_kexp']}, {plan['v_b']})`"
                   if plan["v_k"] is not None else "unchanged (skipped)")
        i_after = (f"`({plan['i_k']}, {plan['i_kexp']}, {plan['i_b']})`"
                   if plan["i_b"] is not None else "unchanged (skipped)")
        lines += [
            f"## Channel {ch}",
            "",
            "| Axis | Before (k, k_exp, b) | After (k, k_exp, b) | Metric |",
            "|---|---|---|---|",
            f"| Output DAC | `({b['out_k']}, {b['out_k_exp']}, {b['out_b']})` | unchanged | — |",
            f"| Measured V | `({b['v_k']}, {b['v_kexp']}, {b['v_b']})` | {v_after} | max resid `{plan['max_resid_v']:.2f} V` |",
            f"| Measured I | `({b['i_k']}, {b['i_kexp']}, {b['i_b']})` | {i_after} | spread `{plan['i_spread']:.0f}` raw (`{plan['implied_i_b_per_point']}`) |",
            "",
            "| Target V (V) | DAC Code | Settled | Samples | Mean Raw V | Mean Raw I |",
            "|---:|---:|:---:|---:|---:|---:|",
        ]
        for pt in plan["points"]:
            lines.append(
                f"| {pt['target_v']:.1f} | {pt['dac_code']} | {'yes' if pt['settled'] else 'NO'} | "
                f"{pt['n_samples']} | {pt['raw_v_mean']:.1f} | {pt['raw_i_mean']:.1f} |"
            )
        if pc:
            lines += [
                "",
                f"- **Post-cal Normal mode (0 V OFF)**: readback `{'OK' if pc['readback_ok'] else 'MISMATCH'}`, "
                f"status `{pc['status_hex']}` (`{'STALE' if pc['meas_stale'] else 'fresh'}`), "
                f"V = `{pc['meas_v']:+.1f} V`, I = `{pc['meas_i_na']:+.1f} nA`",
            ]
        lines.append("")

    md_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"\nSaved calibration reports:\n  JSON: {json_path}\n  MD:   {md_path}")
    return json_path, md_path


def main():
    default_report_dir = str(pathlib.Path(__file__).resolve().parent / "reports")
    parser = argparse.ArgumentParser(
        description="jw_hvb self-calibration (no external instruments) — "
                     "FALLBACK ONLY, drives real high voltage.")
    parser.add_argument("--port", default="/dev/ttyUSB0", help="Serial port")
    parser.add_argument("--baud", type=int, default=115200, help="Baud rate")
    parser.add_argument("--slave", type=int, default=1, help="Slave ID")
    parser.add_argument("--timeout", type=float, default=3.0,
                         help="Modbus timeout (s) — Cal Sample Command is "
                              "synchronous (blocks until a real ADC "
                              "conversion completes) and can occasionally "
                              "take longer than a plain register read/write, "
                              "confirmed on real hardware; 1.0s was too "
                              "short and caused spurious failures")
    parser.add_argument("--channels", default=None,
                         help="Comma-separated channels to calibrate (default: all)")
    parser.add_argument("--fractions", default=",".join(str(f) for f in DEFAULT_FRACTIONS),
                         help="Comma-separated fractions of max voltage to test")
    parser.add_argument("--samples-per-point",
                         default=",".join(str(n) for n in DEFAULT_SAMPLES_PER_POINT),
                         help="Comma-separated sample count per test point")
    parser.add_argument("--max-voltage", type=float, default=JW_HVB_MAX_TARGET_VOLTAGE_RAW / 10,
                         help="Board's rated max output voltage in volts (default 2000)")
    parser.add_argument("--settle-timeout-s", type=float, default=8.0,
                         help="Max time to wait for the voltage reading to "
                              "stabilize after each DAC step before giving "
                              "up and sampling anyway (default 8.0)")
    parser.add_argument("--settle-poll-s", type=float, default=0.3,
                         help="Interval between stabilization polls while "
                              "waiting to settle (default 0.3)")
    parser.add_argument("--settle-tolerance-frac", type=float, default=0.001,
                         help="Max fractional change (of the reading's own "
                              "magnitude) between consecutive polls to "
                              "consider the voltage settled (default 0.001, "
                              "i.e. 0.1%%) — raw ADC voltage readings are on "
                              "the order of millions of counts, so a fixed "
                              "absolute tolerance doesn't scale")
    parser.add_argument("--settle-tolerance-floor", type=int, default=200,
                         help="Absolute raw ADC count floor for the settle "
                              "tolerance, used when the reading itself is "
                              "near zero (default 200)")
    parser.add_argument("--settle-stable-count", type=int, default=3,
                         help="Consecutive polls within tolerance required "
                              "before considering the voltage settled "
                              "(default 3)")
    parser.add_argument("--inter-sample-s", type=float, default=0.3,
                         help="Delay between samples at the same point")
    parser.add_argument("--ramp-down-step-s", type=float, default=1.0,
                         help="Delay (s) at each reverse step while ramping "
                              "DAC back down to 0 after a channel finishes or "
                              "errors out (default 1.0)")
    parser.add_argument("--post-cal-settle-s", type=float, default=2.0,
                         help="Delay (s) after exiting Calibration Mode before "
                              "reading Normal-mode zero-point verification "
                              "(default 2.0)")
    parser.add_argument("--load-suspect-fraction", type=float,
                         default=DEFAULT_LOAD_SUSPECT_FRACTION,
                         help="Fraction of the int16 register range above "
                              "which a current reading (or the spread across "
                              "test points) is treated as a real connected "
                              "load rather than leakage, aborting that "
                              "channel entirely (default 0.05)")
    parser.add_argument("--max-residual-v", type=float,
                         default=DEFAULT_MAX_RESIDUAL_V,
                         help="Max acceptable voltage-fit residual in volts "
                              "before refusing to commit it (default 20.0)")
    parser.add_argument("--report-dir", default=default_report_dir,
                         help="Directory for JSON/Markdown calibration reports "
                              "(default: tools/factory/06_self_cal/jw_hvb/reports)")
    parser.add_argument("--no-report", action="store_true",
                         help="Do not write JSON/Markdown calibration reports")
    parser.add_argument("--dry-run", action="store_true",
                         help="Print the plan (DAC codes, voltages) for every "
                              "channel, command nothing")
    parser.add_argument("-y", "--yes", action="store_true",
                         help="Skip the per-channel typed HV confirmation")
    args = parser.parse_args()

    fractions = [float(f) for f in args.fractions.split(",")]
    samples = [int(n) for n in args.samples_per_point.split(",")]
    if len(fractions) != len(samples):
        print("ERROR: --fractions and --samples-per-point must have the same length")
        sys.exit(1)
    # calibrate_channel assumes ascending order (index 0 = lowest/safest/most-
    # sampled point, used as the current-axis offset source) — sort here so
    # that holds regardless of the order --fractions was given in.
    fractions, samples = zip(*sorted(zip(fractions, samples)))
    args.fractions = list(fractions)
    args.samples_per_point = list(samples)
    args.max_voltage_raw = args.max_voltage * 10

    instr = connect(args)
    board_info = check_board_is_jw_hvb(instr)

    if args.channels:
        channels = [int(c) for c in args.channels.split(",")]
    else:
        channels = list(range(board_info["supported_channels"]))

    hw_rev = (f"rev {chr(ord('A') + board_info['hw_rev'])}"
              if board_info["hw_rev"] is not None else "rev ?")
    print(f"jw_hvb ({hw_rev}, proto {board_info['protocol']}, fw {board_info['fw_version']}) "
          f"self-calibration — {args.port}, slave {args.slave}, channels {channels}")
    print(f"Test points: {[f'{f*100:.0f}%' for f in args.fractions]} of "
          f"{args.max_voltage:.0f}V = "
          f"{[round(f*args.max_voltage) for f in args.fractions]} V")
    print("*** This is a fallback for when professional instruments are not "
          "available. Official calibration always uses a real DMM/reference "
          "load (see docs/guide/calibration-theory.md). ***")

    plans = []
    if not args.dry_run:
        unlock_calibration(instr)
        print("Calibration Mode active.")
        try:
            for ch in channels:
                plan = calibrate_channel(instr, ch, args, args.dry_run)
                if plan is not None:
                    plans.append(plan)
            for plan in plans:
                commit_channel(instr, plan)
        finally:
            # Always try to leave Calibration Mode, even if a channel raised
            # partway through — don't strand the board in Cal Mode (which
            # force-disables every channel's output) on an error.
            exit_calibration(instr)
            print("\nExited Calibration Mode.")
        if plans:
            verify_post_cal(instr, plans, board_info["current_unit_exp"], args.post_cal_settle_s)
            if not args.no_report:
                write_reports(args.report_dir, board_info, args, plans)
    else:
        for ch in channels:
            calibrate_channel(instr, ch, args, args.dry_run)

    instr.serial.close()
    print("\nDone." if not args.dry_run else "\nDry run complete — nothing written.")


if __name__ == "__main__":
    main()
