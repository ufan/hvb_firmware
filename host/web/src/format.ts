// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import type { BoardSnapshot, ChannelSnapshot } from './types';

// Synced with host/libs/psb_modbus_core/types.h
export const CH_STATUS = {
  OUTPUT_DRIVE_NONZERO: 0x0001,
  OUTPUT_ENABLE_ACTIVE: 0x0002,
  RAMPING_ACTIVE: 0x0004,
  ACTIVE_FAULT: 0x0008,
  FAULT_HISTORY: 0x0010,
  COOLDOWN_ACTIVE: 0x0020,
  MEASUREMENT_STALE: 0x0040,
} as const;

export const FAULT_CAUSE = {
  CURRENT: 0x0002,
  MEASUREMENT: 0x0004,
  HARDWARE: 0x0008,
  INTERLOCK: 0x0010,
  RETRY_EXHAUST: 0x0020,
  CFG_INVALID: 0x0040,
  STALE: 0x0080,
} as const;

// Synced with include/reg_store/reg_map.h
export const SYS_CAP = {
  AUTOMATIC_MODE: 0x0001,
  ENV_SENSOR: 0x0002,
  EXT_ENV_SENSOR: 0x0008,
} as const;

export const EXT_ENV_STATUS = {
  PRESENT: 0x0001,
  VALID: 0x0002,
  STALE: 0x0004,
  FAULT: 0x0008,
  PAUSED: 0x0010,
} as const;

export interface BoardEnvCapabilities {
  hasBoardEnv: boolean;
  /** Board firmware advertises SYS_CAP_EXT_ENV_SENSOR (e.g. jw_hvb@B). */
  extEnvSupported: boolean;
  /** External BME280 is currently detected or reporting valid live readings. */
  hasExtEnv: boolean;
  hasAnyEnv: boolean;
}

export function getBoardEnvCapabilities(
  board: BoardSnapshot | null | undefined,
): BoardEnvCapabilities {
  const hasBoardEnv = Boolean(board && (board.system.sysCapFlags & SYS_CAP.ENV_SENSOR) !== 0);
  const extEnvSupported = Boolean(
    board &&
      ((board.system.sysCapFlags & SYS_CAP.EXT_ENV_SENSOR) !== 0 || board.extEnv.supported),
  );
  const extPresent = Boolean(
    board &&
      (board.extEnv.valid ||
        (board.extEnv.status & EXT_ENV_STATUS.PRESENT) !== 0 ||
        (board.extEnv as { present?: boolean }).present === true),
  );
  const hasExtEnv = Boolean(extEnvSupported && extPresent);
  return {
    hasBoardEnv,
    extEnvSupported,
    hasExtEnv,
    hasAnyEnv: hasBoardEnv || extEnvSupported || hasExtEnv,
  };
}

export function isBoardTempValid(tempC: number | null | undefined): tempC is number {
  return typeof tempC === 'number' && Number.isFinite(tempC) && tempC > -100 && tempC < 150;
}

export function isBoardRhValid(rhPct: number | null | undefined): rhPct is number {
  return typeof rhPct === 'number' && Number.isFinite(rhPct) && rhPct >= 0 && rhPct <= 100;
}

/**
 * Computes water vapor partial pressure e (in hPa) from temperature (°C) and
 * relative humidity (%RH) using the WMO / Sensirion SHT3x Magnus formula over
 * liquid water: e_sat(T) = 6.112 * exp(17.62 * T / (243.12 + T)) [hPa].
 * Returns null if either input is missing or fails sensor validity bounds.
 */
export function computeWaterVaporPressureHpa(
  tempC: number | null | undefined,
  rhPct: number | null | undefined,
): number | null {
  if (!isBoardTempValid(tempC) || !isBoardRhValid(rhPct)) {
    return null;
  }
  const eSatHpa = 6.112 * Math.exp((17.62 * tempC) / (243.12 + tempC));
  const eHpa = (rhPct / 100) * eSatHpa;
  return Number.isFinite(eHpa) ? eHpa : null;
}

export function isExtEnvLiveFresh(board: BoardSnapshot | null | undefined): boolean {
  if (!board || board.state !== 'online' || !board.extEnv.valid) {
    return false;
  }
  const st = board.extEnv.status ?? 0;
  return (st & (EXT_ENV_STATUS.FAULT | EXT_ENV_STATUS.STALE | EXT_ENV_STATUS.PAUSED)) === 0;
}

export type ExtEnvDisplayTone = 'ok' | 'stale' | 'fault' | 'off';
export type ExtEnvBadgeLabel = 'OFFLINE' | 'FAULT' | 'PAUSED' | 'STALE' | 'ABSENT' | 'INIT';

export interface ExtEnvDisplayInfo {
  supported: boolean;
  hasValues: boolean;
  dimValues: boolean;
  badge: ExtEnvBadgeLabel | null;
  tone: ExtEnvDisplayTone;
}

export function getExtEnvDisplayInfo(
  board: BoardSnapshot | null | undefined,
): ExtEnvDisplayInfo {
  const { extEnvSupported } = getBoardEnvCapabilities(board);
  if (!board || !extEnvSupported) {
    return { supported: false, hasValues: false, dimValues: false, badge: null, tone: 'off' };
  }
  const st = board.extEnv.status ?? 0;
  const isFault = (st & EXT_ENV_STATUS.FAULT) !== 0;
  const isPaused = (st & EXT_ENV_STATUS.PAUSED) !== 0;
  const isStale = (st & EXT_ENV_STATUS.STALE) !== 0;
  const isPresent =
    (st & EXT_ENV_STATUS.PRESENT) !== 0 ||
    (board.extEnv as { present?: boolean }).present === true;
  const hasAnyNumber =
    board.extEnv.temperatureC !== null ||
    board.extEnv.humidityPct !== null ||
    board.extEnv.pressureHpa !== null;
  const hasValues = Boolean(board.extEnv.valid && hasAnyNumber);

  if (board.state !== 'online') {
    return { supported: true, hasValues, dimValues: true, badge: 'OFFLINE', tone: 'off' };
  }
  if (isFault) {
    return { supported: true, hasValues, dimValues: true, badge: 'FAULT', tone: 'fault' };
  }
  if (isPaused) {
    return { supported: true, hasValues, dimValues: true, badge: 'PAUSED', tone: 'off' };
  }
  if (!isPresent && !hasValues) {
    return { supported: true, hasValues: false, dimValues: true, badge: 'ABSENT', tone: 'off' };
  }
  if (isStale) {
    return { supported: true, hasValues, dimValues: true, badge: 'STALE', tone: 'stale' };
  }
  if (!hasValues) {
    return { supported: true, hasValues: false, dimValues: true, badge: 'INIT', tone: 'off' };
  }
  return { supported: true, hasValues: true, dimValues: false, badge: null, tone: 'ok' };
}

export type ChannelDisplayState = 'fault' | 'stale' | 'offline' | 'ramping' | 'hv_on' | 'off';

export function getChannelDisplayState(board: BoardSnapshot | null, ch: ChannelSnapshot): ChannelDisplayState {
  if (!board || board.state !== 'online' || !ch.online) return 'offline';
  if ((ch.status & CH_STATUS.ACTIVE_FAULT) !== 0 || ch.activeFault !== 0) return 'fault';
  if ((ch.status & CH_STATUS.MEASUREMENT_STALE) !== 0) return 'stale';
  if ((ch.status & CH_STATUS.RAMPING_ACTIVE) !== 0) return 'ramping';
  if (ch.isOn) return 'hv_on';
  return 'off';
}

export function channelStateLabel(st: ChannelDisplayState): string {
  switch (st) {
    case 'hv_on': return 'HV ON';
    case 'ramping': return 'RAMPING';
    case 'fault': return 'FAULT';
    case 'stale': return 'STALE';
    case 'offline': return 'OFFLINE';
    case 'off': return 'OFF';
  }
}

export function decodeChStatus(mask: number): string[] {
  const flags: string[] = [];
  if (mask & CH_STATUS.OUTPUT_DRIVE_NONZERO) flags.push('DRIVE_NZ');
  if (mask & CH_STATUS.OUTPUT_ENABLE_ACTIVE) flags.push('OUT_EN');
  if (mask & CH_STATUS.RAMPING_ACTIVE) flags.push('RAMPING');
  if (mask & CH_STATUS.ACTIVE_FAULT) flags.push('ACTIVE_FAULT');
  if (mask & CH_STATUS.FAULT_HISTORY) flags.push('FAULT_HIST');
  if (mask & CH_STATUS.COOLDOWN_ACTIVE) flags.push('COOLDOWN');
  if (mask & CH_STATUS.MEASUREMENT_STALE) flags.push('MEAS_STALE');
  return flags.length ? flags : ['NONE'];
}

export function decodeFaultCause(mask: number): string[] {
  const flags: string[] = [];
  if (mask & FAULT_CAUSE.CURRENT) flags.push('OCP_CURRENT');
  if (mask & FAULT_CAUSE.MEASUREMENT) flags.push('MEASUREMENT');
  if (mask & FAULT_CAUSE.HARDWARE) flags.push('HARDWARE');
  if (mask & FAULT_CAUSE.INTERLOCK) flags.push('INTERLOCK');
  if (mask & FAULT_CAUSE.RETRY_EXHAUST) flags.push('RETRY_EXHAUST');
  if (mask & FAULT_CAUSE.CFG_INVALID) flags.push('CFG_INVALID');
  if (mask & FAULT_CAUSE.STALE) flags.push('STALE');
  return flags.length ? flags : ['NONE'];
}

export function formatHex16(v: number): string {
  return '0x' + ((v >>> 0) & 0xffff).toString(16).toUpperCase().padStart(4, '0');
}

export function voltageDecimals(voltageUnitExp = -3): number {
  return voltageUnitExp <= -3 ? 3 : 1;
}

export function voltageStepString(voltageUnitExp = -3): string {
  return voltageUnitExp <= -3 ? '0.001' : '0.1';
}

export function formatSignedVoltage(v: number, decimals = 3): string {
  if (!Number.isFinite(v)) return '—';
  const sign = v < 0 ? '-' : '+';
  return `${sign}${Math.abs(v).toFixed(decimals)}`;
}

export function formatVoltagePlain(v: number, decimals = 3): string {
  if (!Number.isFinite(v)) return '—';
  return `${v.toFixed(decimals)} V`;
}

export interface CurrentUnitSpec {
  unit: 'nA' | 'µA' | 'mA' | 'A';
  scale: number; // multiply Amperes by scale to get unit value
  decimals: number;
}

export interface CurrentInputUnitSpec {
  label: 'nA' | 'µA' | 'mA' | 'A';
  scaleFromA: number;
  decimals: number;
  step: string;
}

export function currentInputUnitSpec(currentUnitExp = -12): CurrentInputUnitSpec {
  if (currentUnitExp <= -11) return { label: 'nA', scaleFromA: 1e9, decimals: 3, step: '0.001' };
  if (currentUnitExp <= -7)  return { label: 'nA', scaleFromA: 1e9, decimals: 1, step: '0.1' };
  if (currentUnitExp <= -5)  return { label: 'mA', scaleFromA: 1e3, decimals: 3, step: '0.001' };
  if (currentUnitExp <= -2)  return { label: 'mA', scaleFromA: 1e3, decimals: 0, step: '1' };
  return { label: 'A', scaleFromA: 1, decimals: 3, step: '0.001' };
}

export function pickCurrentUnit(currentUnitExp: number, maxAbsA?: number): CurrentUnitSpec {
  // Firmware currentUnitExp:
  //   v4: -12 => 1 pA/LSB (jw_hvb), -6 => 1 µA/LSB (jw_lvb)
  //   v3: -10 => 0.1 nA/LSB (jw_hvb), -3 => 1 mA/LSB (jw_lvb)
  const mag = maxAbsA !== undefined && Number.isFinite(maxAbsA) ? Math.abs(maxAbsA) : 0;
  if (currentUnitExp <= -11) {
    if (mag >= 1e-3) return { unit: 'mA', scale: 1e3, decimals: 3 };
    if (mag >= 1e-6) return { unit: 'µA', scale: 1e6, decimals: 3 };
    return { unit: 'nA', scale: 1e9, decimals: 3 };
  }
  if (currentUnitExp <= -7) {
    if (mag >= 1e-3) return { unit: 'mA', scale: 1e3, decimals: 2 };
    if (mag >= 1e-6) return { unit: 'µA', scale: 1e6, decimals: 2 };
    return { unit: 'nA', scale: 1e9, decimals: 1 };
  }
  if (currentUnitExp <= -5) {
    if (mag >= 1.0) return { unit: 'A', scale: 1, decimals: 6 };
    if (mag >= 1e-3) return { unit: 'mA', scale: 1e3, decimals: 3 };
    return { unit: 'µA', scale: 1e6, decimals: 0 };
  }
  if (mag >= 1.0) return { unit: 'A', scale: 1, decimals: 3 };
  return { unit: 'mA', scale: 1e3, decimals: 1 };
}

export function formatSignedCurrentParts(
  amps: number,
  currentUnitExp: number,
): { value: string; unit: string } {
  if (!Number.isFinite(amps)) return { value: '—', unit: '' };
  const spec = pickCurrentUnit(currentUnitExp, Math.abs(amps));
  const scaled = amps * spec.scale;
  const sign = scaled < 0 ? '-' : '+';
  return {
    value: `${sign}${Math.abs(scaled).toFixed(spec.decimals)}`,
    unit: spec.unit,
  };
}

export function formatCurrentValue(
  amps: number,
  currentUnitExp: number,
  fixedSpec?: CurrentUnitSpec,
): string {
  if (!Number.isFinite(amps)) return '—';
  const spec = fixedSpec ?? pickCurrentUnit(currentUnitExp, Math.abs(amps));
  return `${(amps * spec.scale).toFixed(spec.decimals)} ${spec.unit}`;
}

export function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes < 0) return '0 B';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  if (bytes < 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
  return `${(bytes / (1024 * 1024 * 1024)).toFixed(2)} GB`;
}

export function formatCount(n: number): string {
  if (!Number.isFinite(n)) return '0';
  return Math.round(n).toLocaleString('en-US');
}

export function formatDurationMs(ms: number): string {
  if (!Number.isFinite(ms) || ms < 0) return '0s';
  const sec = Math.round(ms / 1000);
  if (sec < 60) return `${sec}s`;
  const min = Math.floor(sec / 60);
  const remS = sec % 60;
  if (min < 60) return remS > 0 ? `${min}m ${remS}s` : `${min}m`;
  const hr = Math.floor(min / 60);
  const remM = min % 60;
  if (hr < 24) return remM > 0 ? `${hr}h ${remM}m` : `${hr}h`;
  const days = Math.floor(hr / 24);
  const remH = hr % 24;
  return remH > 0 ? `${days}d ${remH}h` : `${days}d`;
}

export function formatTimeHms(tsMs: number): string {
  if (!Number.isFinite(tsMs) || tsMs <= 0) return '--:--:--';
  const d = new Date(tsMs);
  const hh = String(d.getHours()).padStart(2, '0');
  const mm = String(d.getMinutes()).padStart(2, '0');
  const ss = String(d.getSeconds()).padStart(2, '0');
  return `${hh}:${mm}:${ss}`;
}

export function formatDateTimeShort(tsMs: number): string {
  if (!Number.isFinite(tsMs) || tsMs <= 0) return '—';
  const d = new Date(tsMs);
  const mon = String(d.getMonth() + 1).padStart(2, '0');
  const day = String(d.getDate()).padStart(2, '0');
  return `${mon}-${day} ${formatTimeHms(tsMs)}`;
}

export function formatFwVersion(v: number): string {
  if (!v) return '—';
  const major = (v >>> 24) & 0xff;
  const minor = (v >>> 16) & 0xff;
  const patch = (v >>> 8) & 0xff;
  return `v${major}.${minor}.${patch}`;
}

export interface PlotHorizontalInsets {
  leftAxisSize: number;
  rightAxisSize: number;
  rightPadding: number;
  totalLeftInset: number;
  totalRightInset: number;
}

/**
 * Computes consistent left/right uPlot axis sizes and right padding so stacked
 * time-series panes (e.g. single-Y Voltage/Current/Pressure and dual-Y Temp/RH)
 * share the exact same horizontal plot area and vertically aligned datetime ticks.
 */
export function computePlotHorizontalInsets(opts: {
  leftAxisSize: number;
  rightAxisSize: number;
  baseRightPad: number;
  hasRightAxis: boolean;
  reserveRightAxis: boolean;
}): PlotHorizontalInsets {
  const leftAxisSize = opts.leftAxisSize;
  const rightAxisSize = opts.hasRightAxis ? opts.rightAxisSize : 0;
  const rightPadding = opts.hasRightAxis
    ? opts.baseRightPad
    : opts.reserveRightAxis
      ? opts.baseRightPad + opts.rightAxisSize
      : opts.baseRightPad;
  return {
    leftAxisSize,
    rightAxisSize,
    rightPadding,
    totalLeftInset: leftAxisSize,
    totalRightInset: rightAxisSize + rightPadding,
  };
}
