// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import test from 'node:test';
import {
  EXT_ENV_STATUS,
  SYS_CAP,
  computePlotHorizontalInsets,
  computeWaterVaporPressureHpa,
  currentInputUnitSpec,
  formatCurrentValue,
  formatSignedCurrentParts,
  getBoardEnvCapabilities,
  getExtEnvDisplayInfo,
  isBoardRhValid,
  isBoardTempValid,
  isExtEnvLiveFresh,
  pickCurrentUnit,
  voltageDecimals,
  voltageStepString,
} from '../src/format.ts';
import type { BoardSnapshot } from '../src/types.ts';

function makeBoard(overrides: {
  state?: BoardSnapshot['state'];
  sysCapFlags?: number;
  supported?: boolean;
  valid?: boolean;
  status?: number;
  statusText?: string;
  pollIntervalSec?: number;
  temperatureC?: number | null;
  humidityPct?: number | null;
  pressureHpa?: number | null;
}): BoardSnapshot {
  const sysCapFlags = overrides.sysCapFlags ?? (SYS_CAP.ENV_SENSOR | SYS_CAP.EXT_ENV_SENSOR);
  const supported = overrides.supported ?? (sysCapFlags & SYS_CAP.EXT_ENV_SENSOR) !== 0;
  return {
    boardId: 'jw_hvb',
    port: '/dev/ttyUSB2',
    baudRate: 115200,
    slaveId: 1,
    state: overrides.state ?? 'online',
    lastError: '',
    system: {
      protoMajor: 4,
      protoMinor: 0,
      variantId: 1,
      variantName: 'jw_hvb',
      hwRevision: 1,
      hwRevisionLabel: 'Rev B',
      sysCapFlags,
      supportedChannels: 2,
      activeChMask: 3,
      boardTempC: 21.5,
      boardTempRaw: 215,
      boardHumidityPct: 37.4,
      boardHumidityRaw: 374,
      uptimeSec: 400,
      fwVersion: 92,
      activeOpMode: 'Normal',
      sysStatus: 0,
      faultCause: 0,
      currentUnitExp: -10,
    },
    extEnv: {
      supported,
      valid: overrides.valid ?? false,
      status: overrides.status ?? 0,
      statusText: overrides.statusText ?? 'ABSENT',
      pollIntervalSec: overrides.pollIntervalSec ?? 5,
      temperatureRaw: -32768,
      humidityRaw: 65535,
      pressureRaw: 65535,
      temperatureC: overrides.temperatureC ?? null,
      humidityPct: overrides.humidityPct ?? null,
      pressureHpa: overrides.pressureHpa ?? null,
    },
    systemConfig: {
      operatingMode: 'Normal',
      startupChannelPolicy: 0,
      slaveAddr: 1,
      baudRateCode: 0,
      extEnvPollIntervalSec: overrides.pollIntervalSec ?? 5,
    },
    channels: [],
  };
}

test('getExtEnvDisplayInfo hides BME280 completely on boards without SYS_CAP_EXT_ENV_SENSOR', () => {
  const revA = makeBoard({ sysCapFlags: SYS_CAP.ENV_SENSOR, supported: false });
  const caps = getBoardEnvCapabilities(revA);
  assert.equal(caps.hasBoardEnv, true);
  assert.equal(caps.extEnvSupported, false);
  assert.equal(caps.hasExtEnv, false);
  assert.equal(caps.hasAnyEnv, true);

  const info = getExtEnvDisplayInfo(revA);
  assert.deepEqual(info, {
    supported: false,
    hasValues: false,
    dimValues: false,
    badge: null,
    tone: 'off',
  });
});

test('getExtEnvDisplayInfo surfaces ABSENT badge on jw_hvb@B when BME280 is not detected (status=0)', () => {
  const absent = makeBoard({
    status: 0,
    statusText: 'ABSENT',
    valid: false,
    pollIntervalSec: 5,
  });
  const caps = getBoardEnvCapabilities(absent);
  assert.equal(caps.extEnvSupported, true);
  assert.equal(caps.hasExtEnv, false);
  assert.equal(caps.hasAnyEnv, true);

  const info = getExtEnvDisplayInfo(absent);
  assert.deepEqual(info, {
    supported: true,
    hasValues: false,
    dimValues: true,
    badge: 'ABSENT',
    tone: 'off',
  });
});

test('getExtEnvDisplayInfo renders clean live values without badge when PRESENT | VALID', () => {
  const healthy = makeBoard({
    status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID,
    statusText: 'PRESENT,VALID',
    valid: true,
    temperatureC: 18.0,
    humidityPct: 13.6,
    pressureHpa: 1012.6,
  });
  const caps = getBoardEnvCapabilities(healthy);
  assert.equal(caps.extEnvSupported, true);
  assert.equal(caps.hasExtEnv, true);

  const info = getExtEnvDisplayInfo(healthy);
  assert.deepEqual(info, {
    supported: true,
    hasValues: true,
    dimValues: false,
    badge: null,
    tone: 'ok',
  });
});

test('getExtEnvDisplayInfo surfaces FAULT badge even when firmware clears VALID on I2C fault', () => {
  const faulted = makeBoard({
    status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.FAULT | EXT_ENV_STATUS.STALE,
    statusText: 'PRESENT,STALE,FAULT',
    valid: false,
    temperatureC: null,
    humidityPct: null,
    pressureHpa: null,
  });
  const info = getExtEnvDisplayInfo(faulted);
  assert.deepEqual(info, {
    supported: true,
    hasValues: false,
    dimValues: true,
    badge: 'FAULT',
    tone: 'fault',
  });
});

test('getExtEnvDisplayInfo dims stale readings and attaches STALE badge', () => {
  const stale = makeBoard({
    status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID | EXT_ENV_STATUS.STALE,
    statusText: 'PRESENT,VALID,STALE',
    valid: true,
    temperatureC: 22.4,
    humidityPct: 48.1,
    pressureHpa: 1009.8,
  });
  const info = getExtEnvDisplayInfo(stale);
  assert.deepEqual(info, {
    supported: true,
    hasValues: true,
    dimValues: true,
    badge: 'STALE',
    tone: 'stale',
  });
});

test('getExtEnvDisplayInfo surfaces PAUSED badge with or without retained values', () => {
  const pausedNoVals = makeBoard({
    status: EXT_ENV_STATUS.PAUSED,
    statusText: 'PAUSED',
    valid: false,
    pollIntervalSec: 0,
  });
  assert.deepEqual(getExtEnvDisplayInfo(pausedNoVals), {
    supported: true,
    hasValues: false,
    dimValues: true,
    badge: 'PAUSED',
    tone: 'off',
  });

  const pausedWithVals = makeBoard({
    status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID | EXT_ENV_STATUS.PAUSED,
    statusText: 'PRESENT,VALID,PAUSED',
    valid: true,
    pollIntervalSec: 0,
    temperatureC: 20.1,
    humidityPct: 40.0,
    pressureHpa: 1013.2,
  });
  assert.deepEqual(getExtEnvDisplayInfo(pausedWithVals), {
    supported: true,
    hasValues: true,
    dimValues: true,
    badge: 'PAUSED',
    tone: 'off',
  });
});

test('getExtEnvDisplayInfo shows INIT when PRESENT is asserted before first valid sample', () => {
  const initOnly = makeBoard({
    status: EXT_ENV_STATUS.PRESENT,
    statusText: 'PRESENT',
    valid: false,
  });
  assert.deepEqual(getExtEnvDisplayInfo(initOnly), {
    supported: true,
    hasValues: false,
    dimValues: true,
    badge: 'INIT',
    tone: 'off',
  });
});

test('getExtEnvDisplayInfo dims cached readings and badges OFFLINE when board disconnects', () => {
  const offlineWithCached = makeBoard({
    state: 'offline',
    status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID,
    statusText: 'PRESENT,VALID',
    valid: true,
    temperatureC: 18.0,
    humidityPct: 13.6,
    pressureHpa: 1012.6,
  });
  assert.deepEqual(getExtEnvDisplayInfo(offlineWithCached), {
    supported: true,
    hasValues: true,
    dimValues: true,
    badge: 'OFFLINE',
    tone: 'off',
  });
  assert.equal(isExtEnvLiveFresh(offlineWithCached), false);
});

test('getExtEnvDisplayInfo does not falsely badge PAUSED when pollIntervalSec is 0 without PAUSED bit', () => {
  const uninitPollHealthy = makeBoard({
    status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID,
    statusText: 'PRESENT,VALID',
    valid: true,
    pollIntervalSec: 0,
    temperatureC: 23.1,
    humidityPct: 44.5,
    pressureHpa: 1013.2,
  });
  assert.deepEqual(getExtEnvDisplayInfo(uninitPollHealthy), {
    supported: true,
    hasValues: true,
    dimValues: false,
    badge: null,
    tone: 'ok',
  });

  const uninitPollAbsent = makeBoard({
    status: 0,
    statusText: 'ABSENT',
    valid: false,
    pollIntervalSec: 0,
  });
  assert.equal(getExtEnvDisplayInfo(uninitPollAbsent).badge, 'ABSENT');
});

test('isExtEnvLiveFresh rejects STALE, PAUSED, FAULT, and offline snapshots so live plots null-gap', () => {
  assert.equal(
    isExtEnvLiveFresh(
      makeBoard({
        status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID,
        valid: true,
        temperatureC: 19.5,
      }),
    ),
    true,
  );
  assert.equal(
    isExtEnvLiveFresh(
      makeBoard({
        status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID | EXT_ENV_STATUS.STALE,
        valid: true,
        temperatureC: 19.5,
      }),
    ),
    false,
  );
  assert.equal(
    isExtEnvLiveFresh(
      makeBoard({
        status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.VALID | EXT_ENV_STATUS.PAUSED,
        valid: true,
        pollIntervalSec: 0,
        temperatureC: 19.5,
      }),
    ),
    false,
  );
  assert.equal(
    isExtEnvLiveFresh(
      makeBoard({
        status: EXT_ENV_STATUS.PRESENT | EXT_ENV_STATUS.FAULT | EXT_ENV_STATUS.PAUSED,
        valid: false,
      }),
    ),
    false,
  );
});

test('isBoardTempValid and isBoardRhValid reject raw invalid sentinels (-3276.8 C, 6553.5 %RH)', () => {
  assert.equal(isBoardTempValid(21.5), true);
  assert.equal(isBoardTempValid(-3276.8), false);
  assert.equal(isBoardTempValid(Number.NaN), false);
  assert.equal(isBoardRhValid(37.4), true);
  assert.equal(isBoardRhValid(6553.5), false);
  assert.equal(isBoardRhValid(-0.1), false);
});

test('computePlotHorizontalInsets aligns single-Y and dual-Y panes vertically on the datetime axis', () => {
  const singleWithEnv = computePlotHorizontalInsets({
    leftAxisSize: 62,
    rightAxisSize: 48,
    baseRightPad: 12,
    hasRightAxis: false,
    reserveRightAxis: true,
  });
  const dualEnv = computePlotHorizontalInsets({
    leftAxisSize: 62,
    rightAxisSize: 48,
    baseRightPad: 12,
    hasRightAxis: true,
    reserveRightAxis: true,
  });
  assert.equal(singleWithEnv.totalLeftInset, dualEnv.totalLeftInset);
  assert.equal(singleWithEnv.totalRightInset, dualEnv.totalRightInset);
  assert.equal(singleWithEnv.totalLeftInset, 62);
  assert.equal(singleWithEnv.totalRightInset, 60);

  const singleCompact = computePlotHorizontalInsets({
    leftAxisSize: 62,
    rightAxisSize: 48,
    baseRightPad: 16,
    hasRightAxis: false,
    reserveRightAxis: false,
  });
  assert.equal(singleCompact.totalRightInset, 16);

  const cmpSingle = computePlotHorizontalInsets({
    leftAxisSize: 62,
    rightAxisSize: 62,
    baseRightPad: 12,
    hasRightAxis: false,
    reserveRightAxis: true,
  });
  const cmpDual = computePlotHorizontalInsets({
    leftAxisSize: 62,
    rightAxisSize: 62,
    baseRightPad: 12,
    hasRightAxis: true,
    reserveRightAxis: true,
  });
  assert.equal(cmpSingle.totalLeftInset, cmpDual.totalLeftInset);
  assert.equal(cmpSingle.totalRightInset, cmpDual.totalRightInset);
  assert.equal(cmpSingle.totalRightInset, 74);
});

test('computeWaterVaporPressureHpa follows WMO/Sensirion Magnus formula and rejects invalid sentinels', () => {
  // 0 °C at 100 %RH => saturation vapor pressure 6.112 hPa
  const atZeroSat = computeWaterVaporPressureHpa(0, 100);
  assert.notEqual(atZeroSat, null);
  assert.ok(Math.abs(atZeroSat! - 6.112) < 1e-6);

  // 25.0 °C at 50.0 %RH => e_sat ≈ 31.6006 hPa (WMO Magnus) => e ≈ 15.8003 hPa
  const at25Half = computeWaterVaporPressureHpa(25.0, 50.0);
  assert.notEqual(at25Half, null);
  assert.ok(Math.abs(at25Half! - 15.8003) < 0.005);

  // 0 %RH => 0 hPa
  assert.equal(computeWaterVaporPressureHpa(25.0, 0), 0);

  // Self-heating invariance: ambient 22 °C / 55 %RH vs warmed PCB 34 °C / 27.32 %RH share the same e
  const ambientVp = computeWaterVaporPressureHpa(22.0, 55.0)!;
  const warmedBoardVp = computeWaterVaporPressureHpa(34.0, 27.32)!;
  assert.ok(Math.abs(ambientVp - warmedBoardVp) < 0.02);

  // Reject firmware invalid sentinels and nulls
  assert.equal(computeWaterVaporPressureHpa(-3276.8, 45.0), null);
  assert.equal(computeWaterVaporPressureHpa(22.0, 6553.5), null);
  assert.equal(computeWaterVaporPressureHpa(null, 45.0), null);
  assert.equal(computeWaterVaporPressureHpa(22.0, null), null);
});

test('Protocol v4.0 and v3.x voltage/current precision helpers match firmware exponents', () => {
  assert.equal(voltageDecimals(-3), 3);
  assert.equal(voltageStepString(-3), '0.001');
  assert.equal(voltageDecimals(-1), 1);
  assert.equal(voltageStepString(-1), '0.1');

  // jw_hvb v4 (-12 => 1 pA/LSB -> 3 decimals in nA)
  assert.deepEqual(pickCurrentUnit(-12, 1.234e-9), { unit: 'nA', scale: 1e9, decimals: 3 });
  assert.equal(formatCurrentValue(1.234e-9, -12), '1.234 nA');
  assert.deepEqual(formatSignedCurrentParts(-5e-12, -12), { value: '-0.005', unit: 'nA' });
  assert.deepEqual(currentInputUnitSpec(-12), { label: 'nA', scaleFromA: 1e9, decimals: 3, step: '0.001' });

  // jw_hvb v3 (-10 => 0.1 nA/LSB -> 1 decimal in nA)
  assert.deepEqual(pickCurrentUnit(-10, 5.2e-9), { unit: 'nA', scale: 1e9, decimals: 1 });
  assert.deepEqual(currentInputUnitSpec(-10), { label: 'nA', scaleFromA: 1e9, decimals: 1, step: '0.1' });

  // jw_lvb v4 (-6 => 1 uA/LSB -> 0 dec in uA, 3 dec in mA, 6 dec in A)
  assert.deepEqual(pickCurrentUnit(-6, 42e-6), { unit: 'µA', scale: 1e6, decimals: 0 });
  assert.deepEqual(pickCurrentUnit(-6, 12.345e-3), { unit: 'mA', scale: 1e3, decimals: 3 });
  assert.deepEqual(pickCurrentUnit(-6, 1.234567), { unit: 'A', scale: 1, decimals: 6 });
  assert.deepEqual(currentInputUnitSpec(-6), { label: 'mA', scaleFromA: 1e3, decimals: 3, step: '0.001' });

  // jw_lvb v3 (-3 => 1 mA/LSB)
  assert.deepEqual(pickCurrentUnit(-3, 0.25), { unit: 'mA', scale: 1e3, decimals: 1 });
  assert.deepEqual(currentInputUnitSpec(-3), { label: 'mA', scaleFromA: 1e3, decimals: 0, step: '1' });
});
