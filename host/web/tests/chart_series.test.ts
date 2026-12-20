// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import assert from 'node:assert/strict';
import test from 'node:test';
import {
  alignOverlayTraces,
  buildAlignedSeries,
  buildBoardEnvSeries,
  estimateGapThreshMs,
  isOverviewRampBucket,
  type OverlayTraceDef,
} from '../src/components/charts/chart_series.ts';
import type { EnvPoint, SeriesPoint } from '../src/types.ts';

function pt(overrides: Partial<SeriesPoint> & { tsMs: number }): SeriesPoint {
  return {
    sampleCount: 1,
    vMin: 800,
    vMax: 800,
    vAvg: 800,
    targetV: 800,
    iMinA: 8e-7,
    iMaxA: 8e-7,
    iAvgA: 8e-7,
    statusOr: 0x0002,
    faultOr: 0,
    ...overrides,
  };
}

test('estimateGapThreshMs respects 15 s floor and scales with sample cadence', () => {
  assert.equal(estimateGapThreshMs([1000, 2000, 3000, 4000]), 15_000);
  const tenSec = [0, 10_000, 20_000, 30_000, 40_000];
  assert.equal(estimateGapThreshMs(tenSec), 40_000);
});

test('buildAlignedSeries inserts outage gaps, nulls target when OFF, and ignores ramping peaks', () => {
  const points: SeriesPoint[] = [
    pt({ tsMs: 1000, vAvg: 800, iAvgA: 8e-7, iMaxA: 8.5e-7, statusOr: 0x0002 }),
    pt({ tsMs: 2000, vAvg: 800, iAvgA: 8e-7, iMaxA: 9.0e-7, statusOr: 0x0002 }),
    // Capacitive ramping spike (must not override steady-state peak)
    pt({ tsMs: 3000, vAvg: 400, iAvgA: 1e-5, iMaxA: 5e-5, statusOr: 0x0006 }),
    // Outage gap (> 15 s) with output disabled
    pt({ tsMs: 30_000, vAvg: 0, targetV: 800, iAvgA: 0, iMaxA: 0, statusOr: 0x0000 }),
  ];

  const built = buildAlignedSeries(points, -12);
  assert.equal(built.iSpec.unit, 'µA');
  assert.equal(built.totalRawSamples, 4);
  // 4 original points + 1 inserted null separator across 27 s gap
  assert.equal(built.vData[0].length, 5);
  assert.equal(built.vData[4][3], null);
  // Output OFF nulls targetV
  assert.equal(built.vData[3][4], null);
  // Steady-state peak selected (9.0e-7 A = 0.9 µA) instead of ramping 5e-5 A
  assert.equal(built.iPeakTsSec, 2);
  assert.ok(Math.abs(built.iPeakScaled - 9.0e-7 * built.iSpec.scale) < 1e-9);
});

test('buildAlignedSeries preserves Protocol v4 -6 current unit scaling for jw_lvb', () => {
  const points: SeriesPoint[] = [
    pt({ tsMs: 1000, iMinA: 0.001, iAvgA: 0.002, iMaxA: 0.003 }),
  ];
  const built = buildAlignedSeries(points, -6);
  assert.equal(built.iSpec.unit, 'mA');
  assert.equal(built.iSpec.decimals, 3);
  assert.ok(Math.abs((built.lastIAvgScaled ?? 0) - 2.0) < 1e-9);
});

test('buildBoardEnvSeries switches between %RH and Magnus VP (hPa) and masks sentinels', () => {
  const env: EnvPoint[] = [
    {
      tsMs: 1000,
      boardTempC: 25.0,
      boardRhPct: 50.0,
      extTempC: null,
      extRhPct: null,
      extPressHpa: null,
      extStatus: 0,
    },
    {
      tsMs: 2000,
      boardTempC: -3276.8,
      boardRhPct: 6553.5,
      extTempC: null,
      extRhPct: null,
      extPressHpa: null,
      extStatus: 0,
    },
  ];
  const rhData = buildBoardEnvSeries(env, 'rh');
  assert.equal(rhData[1][0], 25.0);
  assert.equal(rhData[2][0], 50.0);
  assert.equal(rhData[1][1], null);
  assert.equal(rhData[2][1], null);

  const vpData = buildBoardEnvSeries(env, 'vp');
  assert.ok(typeof vpData[2][0] === 'number' && vpData[2][0] > 15.5 && vpData[2][0] < 16.2);
  assert.equal(vpData[2][1], null);
});

test('isOverviewRampBucket detects status bit, intra-bucket swing, and step change', () => {
  const pts: SeriesPoint[] = [
    pt({ tsMs: 1000, vMin: 800, vMax: 800.2, vAvg: 800, statusOr: 0x0002 }),
    pt({ tsMs: 2000, vMin: 800, vMax: 800.2, vAvg: 800, statusOr: 0x0006 }),
    pt({ tsMs: 3000, vMin: 799, vMax: 801.0, vAvg: 800, statusOr: 0x0002 }),
    pt({ tsMs: 4000, vMin: 805, vMax: 805.1, vAvg: 805, statusOr: 0x0002 }),
  ];
  assert.equal(isOverviewRampBucket(pts, 0), false);
  assert.equal(isOverviewRampBucket(pts, 1), true);
  assert.equal(isOverviewRampBucket(pts, 2), true);
  assert.equal(isOverviewRampBucket(pts, 3), true);
});

test('alignOverlayTraces snaps adjacent +/-1 s board polls and inserts null outage gaps', () => {
  const traces: OverlayTraceDef[] = [
    {
      key: 'a',
      label: 'A',
      color: '#111',
      scaleKey: 'y',
      unit: 'V',
      decimals: 2,
      points: [
        { tsMs: 10_000, val: 100 },
        { tsMs: 12_000, val: 102 },
        { tsMs: 40_000, val: 105 },
      ],
      latestVal: 105,
    },
    {
      key: 'b',
      label: 'B',
      color: '#222',
      scaleKey: 'y',
      unit: 'V',
      decimals: 2,
      points: [
        { tsMs: 11_000, val: 200 },
        { tsMs: 13_000, val: 202 },
        { tsMs: 40_000, val: 205 },
      ],
      latestVal: 205,
    },
  ];
  const aligned = alignOverlayTraces(traces);
  // x seconds: 10, 11, 12, 13, (14 gap), 40
  assert.deepEqual(aligned[0], [10, 11, 12, 13, 14, 40]);
  // Trace A snaps at t=11 from t=10 and t=13 from t=12
  assert.equal(aligned[1][0], 100);
  assert.equal(aligned[1][1], 100);
  assert.equal(aligned[1][2], 102);
  assert.equal(aligned[1][3], 102);
  assert.equal(aligned[1][4], null);
  assert.equal(aligned[1][5], 105);
  // Trace B snaps at t=10 from t=11 and t=12 from t=11 (first +/-1 match)
  assert.equal(aligned[2][0], 200);
  assert.equal(aligned[2][1], 200);
  assert.equal(aligned[2][2], 200);
  assert.equal(aligned[2][3], 202);
  assert.equal(aligned[2][4], null);
  assert.equal(aligned[2][5], 205);
});
