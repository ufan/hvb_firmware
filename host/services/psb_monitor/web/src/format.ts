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

export interface BoardEnvCapabilities {
  hasBoardEnv: boolean;
  hasExtEnv: boolean;
  hasAnyEnv: boolean;
}

export function getBoardEnvCapabilities(
  board: BoardSnapshot | null | undefined,
): BoardEnvCapabilities {
  const hasBoardEnv = Boolean(board && (board.system.sysCapFlags & SYS_CAP.ENV_SENSOR) !== 0);
  const extPresent = Boolean(
    board &&
      (board.extEnv.valid ||
        (board.extEnv.status & 0x0001) !== 0 ||
        (board.extEnv as { present?: boolean }).present === true),
  );
  const hasExtEnv = Boolean(
    board && (board.system.sysCapFlags & SYS_CAP.EXT_ENV_SENSOR) !== 0 && extPresent,
  );
  return {
    hasBoardEnv,
    hasExtEnv,
    hasAnyEnv: hasBoardEnv || hasExtEnv,
  };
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

export function formatSignedVoltage(v: number, decimals = 1): string {
  if (!Number.isFinite(v)) return '—';
  const sign = v < 0 ? '-' : '+';
  return `${sign}${Math.abs(v).toFixed(decimals)}`;
}

export function formatVoltagePlain(v: number, decimals = 1): string {
  if (!Number.isFinite(v)) return '—';
  return `${v.toFixed(decimals)} V`;
}

export interface CurrentUnitSpec {
  unit: 'nA' | 'µA' | 'mA' | 'A';
  scale: number; // multiply Amperes by scale to get unit value
  decimals: number;
}

export function pickCurrentUnit(currentUnitExp: number, maxAbsA?: number): CurrentUnitSpec {
  // Firmware currentUnitExp: -10 => 0.1 nA/LSB (jw_hvb), -3 => 1 mA/LSB (jw_lvb)
  const mag = maxAbsA !== undefined && Number.isFinite(maxAbsA) ? Math.abs(maxAbsA) : 0;
  if (currentUnitExp <= -7) {
    if (mag >= 1e-3) return { unit: 'mA', scale: 1e3, decimals: 2 };
    if (mag >= 1e-6) return { unit: 'µA', scale: 1e6, decimals: 2 };
    return { unit: 'nA', scale: 1e9, decimals: 2 };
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
