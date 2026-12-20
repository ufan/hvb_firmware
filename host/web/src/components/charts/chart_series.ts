// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import type uPlot from 'uplot';
import {
  computeWaterVaporPressureHpa,
  isBoardRhValid,
  isBoardTempValid,
  pickCurrentUnit,
  type CurrentUnitSpec,
} from '../../format.ts';
import type { EnvPoint, SeriesPoint } from '../../types.ts';

export type PlotPaneId = 'v' | 'i' | 'boardEnv' | 'extEnv' | 'extPress';
export type SingleCurveKey =
  | 'vMeas'
  | 'vTarget'
  | 'iAvg'
  | 'iPeak'
  | 'boardTemp'
  | 'boardRh'
  | 'extTemp'
  | 'extRh';
export type TimelineTraceMode = 'i' | 'v' | 'both';
export type TimelineAggMode = 'peak' | 'avg' | 'minmax';
export type EnvMoistureMode = 'rh' | 'vp';
export type YRangeKey =
  | 'v'
  | 'i'
  | 'boardTemp'
  | 'boardRh'
  | 'boardVp'
  | 'extTemp'
  | 'extRh'
  | 'extVp'
  | 'extPress';

export interface YAxisRange {
  min: number | null;
  max: number | null;
}

export type YAxisRanges = Partial<Record<YRangeKey, YAxisRange>>;

export function loadYRanges(): YAxisRanges {
  try {
    const raw = localStorage.getItem('psb-monitor-y-ranges');
    if (raw) {
      const parsed = JSON.parse(raw) as YAxisRanges;
      if (parsed && typeof parsed === 'object') return parsed;
    }
  } catch {
    // ignore storage errors
  }
  return {};
}

export function isFixedRange(r: YAxisRange | undefined): r is { min: number; max: number } {
  return Boolean(r && r.min !== null && r.max !== null && Number.isFinite(r.min) && Number.isFinite(r.max) && r.max > r.min);
}

export function loadTimelineTrace(): TimelineTraceMode {
  try {
    const v = localStorage.getItem('psb-monitor-timeline-trace');
    if (v === 'i' || v === 'v' || v === 'both') return v;
  } catch {
    // ignore storage errors
  }
  return 'i';
}

export function loadTimelineAgg(): TimelineAggMode {
  try {
    const v = localStorage.getItem('psb-monitor-timeline-agg');
    if (v === 'peak' || v === 'avg' || v === 'minmax') return v;
  } catch {
    // ignore storage errors
  }
  return 'peak';
}

export function loadTimelineSkipRamps(): boolean {
  try {
    const v = localStorage.getItem('psb-monitor-timeline-skip-ramps');
    if (v === '0') return false;
  } catch {
    // ignore storage errors
  }
  return true;
}

export function loadEnvMoistureMode(): EnvMoistureMode {
  try {
    const v = localStorage.getItem('psb-monitor-env-moisture-mode');
    if (v === 'rh' || v === 'vp') return v;
  } catch {
    // ignore storage errors
  }
  return 'rh';
}

export const CH_STATUS_RAMPING_BIT = 0x0004;

export function isOverviewRampBucket(pts: SeriesPoint[], idx: number): boolean {
  const p = pts[idx];
  if ((p.statusOr & CH_STATUS_RAMPING_BIT) !== 0) return true;
  if (Math.abs(p.vMax - p.vMin) >= 1.5) return true;
  if (idx > 0 && Math.abs(p.vAvg - pts[idx - 1].vAvg) >= 1.5) return true;
  return false;
}

export const OVERVIEW_TRACK_H = 56;

export const DEFAULT_WEIGHTS: Record<PlotPaneId, number> = {
  v: 1.25,
  i: 1.25,
  boardEnv: 0.95,
  extEnv: 0.9,
  extPress: 0.85,
};

export const MIN_WEIGHT = 0.35;


export interface BuiltSeries {
  vData: uPlot.AlignedData;
  iData: uPlot.AlignedData;
  iSpec: CurrentUnitSpec;
  iPeakScaled: number;
  iPeakTsSec: number | null;
  lastVAvg: number | null;
  lastVTarget: number | null;
  lastIAvgScaled: number | null;
  totalRawSamples: number;
}

export function estimateGapThreshMs(tsList: number[]): number {
  let gapThreshMs = 15_000;
  if (tsList.length >= 3) {
    const diffs: number[] = [];
    const step = Math.max(1, Math.floor(tsList.length / 40));
    for (let i = step; i < tsList.length; i += step) {
      const dt = tsList[i] - tsList[i - step];
      if (dt > 0) diffs.push(dt / step);
    }
    if (diffs.length > 0) {
      diffs.sort((a, b) => a - b);
      const med = diffs[Math.floor(diffs.length / 2)];
      gapThreshMs = Math.max(15_000, med * 4);
    }
  }
  return gapThreshMs;
}

export function buildAlignedSeries(
  points: SeriesPoint[],
  currentUnitExp: number,
): BuiltSeries {
  let maxAbsI = 0;
  let totalRawSamples = 0;
  for (const p of points) {
    const a = Math.max(Math.abs(p.iMinA), Math.abs(p.iMaxA), Math.abs(p.iAvgA));
    if (a > maxAbsI) maxAbsI = a;
    totalRawSamples += p.sampleCount || 1;
  }
  const iSpec = pickCurrentUnit(currentUnitExp, maxAbsI);
  const gapThreshMs = estimateGapThreshMs(points.map((p) => p.tsMs));

  const ts: number[] = [];
  const vMax: (number | null)[] = [];
  const vMin: (number | null)[] = [];
  const vTarget: (number | null)[] = [];
  const vAvg: (number | null)[] = [];

  const iMax: (number | null)[] = [];
  const iMin: (number | null)[] = [];
  const iAvg: (number | null)[] = [];

  let iPeakScaled = 0;
  let iPeakTsSec: number | null = null;
  let steadyPeakScaled = 0;
  let steadyPeakTsSec: number | null = null;

  for (let i = 0; i < points.length; i++) {
    const p = points[i];
    if (i > 0) {
      const prev = points[i - 1];
      if (p.tsMs - prev.tsMs > gapThreshMs) {
        ts.push((prev.tsMs + 1000) / 1000);
        vMax.push(null);
        vMin.push(null);
        vTarget.push(null);
        vAvg.push(null);
        iMax.push(null);
        iMin.push(null);
        iAvg.push(null);
      }
    }
    const sec = p.tsMs / 1000;
    const isOutOn = (p.statusOr & 0x0002) !== 0;
    ts.push(sec);
    vMax.push(p.vMax);
    vMin.push(p.vMin);
    vTarget.push(isOutOn ? p.targetV : null);
    vAvg.push(p.vAvg);

    const imx = p.iMaxA * iSpec.scale;
    const imn = p.iMinA * iSpec.scale;
    const iav = p.iAvgA * iSpec.scale;
    iMax.push(imx);
    iMin.push(imn);
    iAvg.push(iav);

    if (iPeakTsSec === null || Math.abs(imx) > Math.abs(iPeakScaled)) {
      iPeakScaled = imx;
      iPeakTsSec = sec;
    }
    if ((p.statusOr & CH_STATUS_RAMPING_BIT) === 0) {
      if (steadyPeakTsSec === null || Math.abs(imx) > Math.abs(steadyPeakScaled)) {
        steadyPeakScaled = imx;
        steadyPeakTsSec = sec;
      }
    }
  }

  const finalPeakScaled = steadyPeakTsSec !== null ? steadyPeakScaled : iPeakScaled;
  const finalPeakTsSec = steadyPeakTsSec !== null ? steadyPeakTsSec : iPeakTsSec;

  const last = points.length > 0 ? points[points.length - 1] : null;
  return {
    vData: [ts, vMax, vMin, vTarget, vAvg],
    iData: [ts, iMax, iMin, iAvg],
    iSpec,
    iPeakScaled: finalPeakScaled,
    iPeakTsSec: finalPeakTsSec,
    lastVAvg: last ? last.vAvg : null,
    lastVTarget: last ? last.targetV : null,
    lastIAvgScaled: last ? last.iAvgA * iSpec.scale : null,
    totalRawSamples,
  };
}

export function buildBoardEnvSeries(env: EnvPoint[], moistureMode: EnvMoistureMode): uPlot.AlignedData {
  const gapThreshMs = estimateGapThreshMs(env.map((e) => e.tsMs));
  const ts: number[] = [];
  const bTemp: (number | null)[] = [];
  const bMoist: (number | null)[] = [];
  for (let i = 0; i < env.length; i++) {
    const e = env[i];
    if (i > 0 && e.tsMs - env[i - 1].tsMs > gapThreshMs) {
      ts.push((env[i - 1].tsMs + 1000) / 1000);
      bTemp.push(null);
      bMoist.push(null);
    }
    ts.push(e.tsMs / 1000);
    bTemp.push(isBoardTempValid(e.boardTempC) ? e.boardTempC : null);
    bMoist.push(
      moistureMode === 'vp'
        ? computeWaterVaporPressureHpa(e.boardTempC, e.boardRhPct)
        : isBoardRhValid(e.boardRhPct)
          ? e.boardRhPct
          : null,
    );
  }
  return [ts, bTemp, bMoist];
}

export function buildExtEnvSeries(env: EnvPoint[], moistureMode: EnvMoistureMode): uPlot.AlignedData {
  const gapThreshMs = estimateGapThreshMs(env.map((e) => e.tsMs));
  const ts: number[] = [];
  const eTemp: (number | null)[] = [];
  const eMoist: (number | null)[] = [];
  for (let i = 0; i < env.length; i++) {
    const e = env[i];
    if (i > 0 && e.tsMs - env[i - 1].tsMs > gapThreshMs) {
      ts.push((env[i - 1].tsMs + 1000) / 1000);
      eTemp.push(null);
      eMoist.push(null);
    }
    ts.push(e.tsMs / 1000);
    eTemp.push(e.extTempC);
    eMoist.push(
      moistureMode === 'vp'
        ? computeWaterVaporPressureHpa(e.extTempC, e.extRhPct)
        : e.extRhPct,
    );
  }
  return [ts, eTemp, eMoist];
}

export function buildExtPressSeries(env: EnvPoint[]): uPlot.AlignedData {
  const gapThreshMs = estimateGapThreshMs(env.map((e) => e.tsMs));
  const ts: number[] = [];
  const ePress: (number | null)[] = [];
  for (let i = 0; i < env.length; i++) {
    const e = env[i];
    if (i > 0 && e.tsMs - env[i - 1].tsMs > gapThreshMs) {
      ts.push((env[i - 1].tsMs + 1000) / 1000);
      ePress.push(null);
    }
    ts.push(e.tsMs / 1000);
    ePress.push(e.extPressHpa);
  }
  return [ts, ePress];
}

export function fmtHm(tsMs: number): string {
  if (!Number.isFinite(tsMs) || tsMs <= 0) return '--:--';
  const d = new Date(tsMs);
  const hh = String(d.getHours()).padStart(2, '0');
  const mm = String(d.getMinutes()).padStart(2, '0');
  return `${hh}:${mm}`;
}

export function fmtAxisTime(_u: uPlot, splits: number[]): string[] {
  return splits.map((s) => fmtHm(s * 1000));
}

export function buildCompareDualSeries(
  points: SeriesPoint[],
  currentUnitExp: number,
): { data: uPlot.AlignedData; iSpec: CurrentUnitSpec } {
  let maxAbsI = 0;
  for (const p of points) {
    const a = Math.max(Math.abs(p.iMinA), Math.abs(p.iMaxA), Math.abs(p.iAvgA));
    if (a > maxAbsI) maxAbsI = a;
  }
  const iSpec = pickCurrentUnit(currentUnitExp, maxAbsI);
  const gapThreshMs = estimateGapThreshMs(points.map((p) => p.tsMs));

  const ts: number[] = [];
  const vMax: (number | null)[] = [];
  const vMin: (number | null)[] = [];
  const vAvg: (number | null)[] = [];
  const iMax: (number | null)[] = [];
  const iMin: (number | null)[] = [];
  const iAvg: (number | null)[] = [];

  for (let i = 0; i < points.length; i++) {
    const p = points[i];
    if (i > 0 && p.tsMs - points[i - 1].tsMs > gapThreshMs) {
      ts.push((points[i - 1].tsMs + 1000) / 1000);
      vMax.push(null);
      vMin.push(null);
      vAvg.push(null);
      iMax.push(null);
      iMin.push(null);
      iAvg.push(null);
    }
    ts.push(p.tsMs / 1000);
    vMax.push(p.vMax);
    vMin.push(p.vMin);
    vAvg.push(p.vAvg);
    iMax.push(p.iMaxA * iSpec.scale);
    iMin.push(p.iMinA * iSpec.scale);
    iAvg.push(p.iAvgA * iSpec.scale);
  }

  return { data: [ts, vMax, vMin, vAvg, iMax, iMin, iAvg], iSpec };
}


export const OVERLAY_PALETTE = [
  '#38bdf8',
  '#f59e0b',
  '#34d399',
  '#a78bfa',
  '#fb7185',
  '#60a5fa',
  '#a3e635',
  '#fb923c',
];

export interface OverlayTraceDef {
  key: string;
  label: string;
  color: string;
  dash?: number[];
  scaleKey: 'y' | 'y2';
  unit: string;
  decimals: number;
  points: Array<{ tsMs: number; val: number | null }>;
  latestVal: number | null;
}

export function alignOverlayTraces(traces: OverlayTraceDef[]): uPlot.AlignedData {
  if (traces.length === 0) return [[]];

  // Collect timestamps snapped to integer seconds so 1 Hz boards share one X grid
  const secSet = new Set<number>();
  const traceMaps: Array<Map<number, number | null>> = [];

  for (const tr of traces) {
    const m = new Map<number, number | null>();
    for (const pt of tr.points) {
      if (!Number.isFinite(pt.tsMs)) continue;
      const sec = Math.round(pt.tsMs / 1000);
      secSet.add(sec);
      m.set(sec, pt.val !== null && Number.isFinite(pt.val) ? pt.val : null);
    }
    traceMaps.push(m);
  }

  const sortedSecs = Array.from(secSet).sort((a, b) => a - b);
  if (sortedSecs.length === 0) {
    const empty: (number | null)[][] = [[]];
    for (let i = 0; i < traces.length; i++) empty.push([]);
    return empty as uPlot.AlignedData;
  }

  const gapThreshSec = estimateGapThreshMs(sortedSecs.map((s) => s * 1000)) / 1000;
  const xOut: number[] = [];
  const yOuts: (number | null)[][] = traces.map(() => []);

  for (let i = 0; i < sortedSecs.length; i++) {
    const s = sortedSecs[i];
    if (i > 0 && s - sortedSecs[i - 1] > gapThreshSec) {
      xOut.push(sortedSecs[i - 1] + 1);
      for (let t = 0; t < traces.length; t++) {
        yOuts[t].push(null);
      }
    }
    xOut.push(s);
    for (let t = 0; t < traces.length; t++) {
      const m = traceMaps[t];
      let v = m.get(s);
      if (v === undefined) {
        // Snap within +/-1s if another board polled 1 second adjacent
        v = m.get(s - 1) ?? m.get(s + 1) ?? null;
      }
      yOuts[t].push(v ?? null);
    }
  }

  return [xOut, ...yOuts] as uPlot.AlignedData;
}

