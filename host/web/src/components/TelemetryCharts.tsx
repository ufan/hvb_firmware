// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { Fragment, type JSX } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import uPlot from 'uplot';
import 'uplot/dist/uPlot.min.css';
import {
  activeBoard,
  activeGroup,
  activeScope,
  anomalies,
  channelRefKey,
  compareLayout,
  compareMetrics,
  jumpToRange,
  liveFollow,
  livePointCounter,
  overviewAnomalies,
  overviewData,
  pinnedChannels,
  pinnedSeriesMap,
  plotDeckMode,
  resumeLive,
  selectBoardAndChannel,
  selectedBoardId,
  selectedChannel,
  seriesData,
  setCompareLayout,
  setCustomWindow,
  setPlotDeckMode,
  showEnvChart,
  snapshot,
  theme,
  timePreset,
  toggleCompareMetric,
  togglePinChannel,
  windowFromMs,
  windowToMs,
  PRESET_DURATION_MS,
} from '../store';
import {
  computePlotHorizontalInsets,
  computeWaterVaporPressureHpa,
  formatCount,
  formatCurrentValue,
  formatDateTimeShort,
  formatSignedCurrentParts,
  formatSignedVoltage,
  formatTimeHms,
  getBoardEnvCapabilities,
  getChannelDisplayState,
  getExtEnvDisplayInfo,
  isBoardRhValid,
  isBoardTempValid,
  isExtEnvLiveFresh,
  pickCurrentUnit,
  voltageDecimals,
  type CurrentUnitSpec,
} from '../format';
import { EnvStatusPill } from './StatusBar';
import { IconClose, IconRefresh } from '../icons';
import type { BoardSnapshot, ChannelRef, EnvPoint, SearchEpisode, SeriesPoint, SeriesResponse } from '../types';

type PlotPaneId = 'v' | 'i' | 'boardEnv' | 'extEnv' | 'extPress';
type SingleCurveKey =
  | 'vMeas'
  | 'vTarget'
  | 'iAvg'
  | 'iPeak'
  | 'boardTemp'
  | 'boardRh'
  | 'extTemp'
  | 'extRh';
type TimelineTraceMode = 'i' | 'v' | 'both';
type TimelineAggMode = 'peak' | 'avg' | 'minmax';
type EnvMoistureMode = 'rh' | 'vp';
type YRangeKey =
  | 'v'
  | 'i'
  | 'boardTemp'
  | 'boardRh'
  | 'boardVp'
  | 'extTemp'
  | 'extRh'
  | 'extVp'
  | 'extPress';

interface YAxisRange {
  min: number | null;
  max: number | null;
}

type YAxisRanges = Partial<Record<YRangeKey, YAxisRange>>;

function loadYRanges(): YAxisRanges {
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

function isFixedRange(r: YAxisRange | undefined): r is { min: number; max: number } {
  return Boolean(r && r.min !== null && r.max !== null && Number.isFinite(r.min) && Number.isFinite(r.max) && r.max > r.min);
}

function loadTimelineTrace(): TimelineTraceMode {
  try {
    const v = localStorage.getItem('psb-monitor-timeline-trace');
    if (v === 'i' || v === 'v' || v === 'both') return v;
  } catch {
    // ignore storage errors
  }
  return 'i';
}

function loadTimelineAgg(): TimelineAggMode {
  try {
    const v = localStorage.getItem('psb-monitor-timeline-agg');
    if (v === 'peak' || v === 'avg' || v === 'minmax') return v;
  } catch {
    // ignore storage errors
  }
  return 'peak';
}

function loadTimelineSkipRamps(): boolean {
  try {
    const v = localStorage.getItem('psb-monitor-timeline-skip-ramps');
    if (v === '0') return false;
  } catch {
    // ignore storage errors
  }
  return true;
}

function loadEnvMoistureMode(): EnvMoistureMode {
  try {
    const v = localStorage.getItem('psb-monitor-env-moisture-mode');
    if (v === 'rh' || v === 'vp') return v;
  } catch {
    // ignore storage errors
  }
  return 'rh';
}

const CH_STATUS_RAMPING_BIT = 0x0004;

function isOverviewRampBucket(pts: SeriesPoint[], idx: number): boolean {
  const p = pts[idx];
  if ((p.statusOr & CH_STATUS_RAMPING_BIT) !== 0) return true;
  if (Math.abs(p.vMax - p.vMin) >= 1.5) return true;
  if (idx > 0 && Math.abs(p.vAvg - pts[idx - 1].vAvg) >= 1.5) return true;
  return false;
}

const OVERVIEW_TRACK_H = 56;

const DEFAULT_WEIGHTS: Record<PlotPaneId, number> = {
  v: 1.25,
  i: 1.25,
  boardEnv: 0.95,
  extEnv: 0.9,
  extPress: 0.85,
};

const MIN_WEIGHT = 0.35;

function resolveCssColors(vars: Record<string, string>): Record<string, string> {
  const probe = document.createElement('div');
  probe.style.position = 'fixed';
  probe.style.visibility = 'hidden';
  probe.style.pointerEvents = 'none';
  document.body.appendChild(probe);
  const out: Record<string, string> = {};
  for (const [key, fallback] of Object.entries(vars)) {
    probe.style.color = '';
    probe.style.color = `var(${key})`;
    const computed = getComputedStyle(probe).color;
    out[key] = computed && computed !== '' ? computed : fallback;
  }
  probe.remove();
  return out;
}

interface BuiltSeries {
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

function estimateGapThreshMs(tsList: number[]): number {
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

function buildAlignedSeries(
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

function buildBoardEnvSeries(env: EnvPoint[], moistureMode: EnvMoistureMode): uPlot.AlignedData {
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

function buildExtEnvSeries(env: EnvPoint[], moistureMode: EnvMoistureMode): uPlot.AlignedData {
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

function buildExtPressSeries(env: EnvPoint[]): uPlot.AlignedData {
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

function fmtHm(tsMs: number): string {
  if (!Number.isFinite(tsMs) || tsMs <= 0) return '--:--';
  const d = new Date(tsMs);
  const hh = String(d.getHours()).padStart(2, '0');
  const mm = String(d.getMinutes()).padStart(2, '0');
  return `${hh}:${mm}`;
}

function fmtAxisTime(_u: uPlot, splits: number[]): string[] {
  return splits.map((s) => fmtHm(s * 1000));
}

function buildCompareDualSeries(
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

function CompareChannelPane({
  chanRef,
  board,
  alias,
  series,
  isFocused,
  currentTheme,
  fromMs,
  toMs,
  tickVer,
}: {
  chanRef: ChannelRef;
  board: BoardSnapshot | undefined;
  alias: string;
  series: SeriesResponse | undefined;
  isFocused: boolean;
  currentTheme: string;
  fromMs: number;
  toMs: number;
  tickVer: number;
}) {
  const wrapRef = useRef<HTMLDivElement>(null);
  const plotRef = useRef<uPlot | null>(null);
  const prevSerRef = useRef<SeriesResponse | undefined>(undefined);
  const iSpecRef = useRef<CurrentUnitSpec>({ unit: 'nA', scale: 1e9, decimals: 3 });
  const vDecRef = useRef<number>(3);
  const [showV, setShowV] = useState(true);
  const [showI, setShowI] = useState(true);
  const showVRef = useRef(showV);
  const showIRef = useRef(showI);
  showVRef.current = showV;
  showIRef.current = showI;

  const chSnap = board?.channels.find((c) => c.ch === chanRef.ch);
  const unitExp = series?.currentUnitExp ?? board?.system.currentUnitExp ?? -12;
  vDecRef.current = voltageDecimals(series?.voltageUnitExp ?? board?.system.voltageUnitExp ?? -3);
  const builtDual = buildCompareDualSeries(series?.points ?? [], unitExp);
  iSpecRef.current = builtDual.iSpec;

  useEffect(() => {
    const el = wrapRef.current;
    if (!el) return;

    const syncKey = uPlot.sync('psb-telemetry');
    const colors = resolveCssColors({
      '--trace-v-meas': '#38bdf8',
      '--trace-v-band': 'rgba(56, 189, 248, 0.16)',
      '--trace-i-meas': '#c084fc',
      '--trace-i-band': 'rgba(192, 132, 252, 0.20)',
      '--trace-i-peak-line': 'rgba(192, 132, 252, 0.52)',
      '--chart-grid': '#223047',
      '--chart-axis': '#94a3b8',
      '--bg-panel': '#0e1625',
    });
    const cVMeas = colors['--trace-v-meas'];
    const cVBand = colors['--trace-v-band'];
    const cIMeas = colors['--trace-i-meas'];
    const cIBand = colors['--trace-i-band'];
    const cIPeakLine = colors['--trace-i-peak-line'];
    const cGrid = colors['--chart-grid'];
    const cAxis = colors['--chart-axis'];
    const cPanel = colors['--bg-panel'];
    const monoFont = '11px ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace';

    const handleSelectZoom = (u: uPlot) => {
      if (u.select.width < 8) return;
      const minSec = u.posToVal(u.select.left, 'x');
      const maxSec = u.posToVal(u.select.left + u.select.width, 'x');
      u.setSelect({ left: 0, top: 0, width: 0, height: 0 }, false);
      if (Number.isFinite(minSec) && Number.isFinite(maxSec) && maxSec - minSec >= 2) {
        setCustomWindow(minSec * 1000, maxSec * 1000, true);
      }
    };

    const wheelPlugin: uPlot.Plugin = {
      hooks: {
        ready: [
          (u: uPlot) => {
            const over = u.over;
            const onWheel = (e: WheelEvent) => {
              e.preventDefault();
              const rect = over.getBoundingClientRect();
              const xFrac = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
              const xMin = u.scales.x.min ?? windowFromMs.value / 1000;
              const xMax = u.scales.x.max ?? windowToMs.value / 1000;
              const span = xMax - xMin;
              if (span <= 0) return;
              const factor = e.deltaY < 0 ? 0.72 : 1.38;
              const newSpan = Math.max(5, Math.min(30 * 86400, span * factor));
              const cursorVal = xMin + span * xFrac;
              const nextMin = cursorVal - newSpan * xFrac;
              setCustomWindow(nextMin * 1000, (nextMin + newSpan) * 1000, true);
            };
            const onDblClick = () => {
              const p = timePreset.value === 'custom' ? '6h' : timePreset.value;
              const now = Date.now();
              setCustomWindow(now - PRESET_DURATION_MS[p], now, false);
              resumeLive();
            };
            over.addEventListener('wheel', onWheel, { passive: false });
            over.addEventListener('dblclick', onDblClick);
          },
        ],
      },
    };

    let pills: HTMLDivElement[] = [];
    const pillSpecs = [
      { seriesIdx: 3, scaleKey: 'v', color: cVMeas, format: (v: number) => `${v.toFixed(vDecRef.current)} V` },
      {
        seriesIdx: 6,
        scaleKey: 'i',
        color: cIMeas,
        format: (v: number) => `${v.toFixed(iSpecRef.current.decimals)} ${iSpecRef.current.unit}`,
      },
    ];
    const crosshairPlugin: uPlot.Plugin = {
      hooks: {
        ready: [
          (u: uPlot) => {
            pills = pillSpecs.map((sp) => {
              const pEl = document.createElement('div');
              pEl.className = 'crosshair-pill telemetry-num';
              pEl.style.borderColor = sp.color;
              pEl.style.color = sp.color;
              pEl.style.display = 'none';
              u.over.appendChild(pEl);
              return pEl;
            });
          },
        ],
        setCursor: [
          (u: uPlot) => {
            const idx = u.cursor.idx;
            const plotW = u.over.clientWidth;
            const plotH = u.over.clientHeight;
            if (idx == null || plotW <= 0 || plotH <= 0) {
              for (const pEl of pills) pEl.style.display = 'none';
              return;
            }
            const xVal = u.data[0]?.[idx];
            if (xVal == null) {
              for (const pEl of pills) pEl.style.display = 'none';
              return;
            }
            const xPx = u.valToPos(xVal, 'x');
            if (!Number.isFinite(xPx) || xPx < 0 || xPx > plotW) {
              for (const pEl of pills) pEl.style.display = 'none';
              return;
            }
            const placedYs: number[] = [];
            pillSpecs.forEach((sp, k) => {
              const pEl = pills[k];
              if (!pEl) return;
              if (u.series[sp.seriesIdx]?.show === false) {
                pEl.style.display = 'none';
                return;
              }
              const rawVal = u.data[sp.seriesIdx]?.[idx];
              if (rawVal == null || !Number.isFinite(rawVal)) {
                pEl.style.display = 'none';
                return;
              }
              let yPx = u.valToPos(rawVal, sp.scaleKey);
              if (!Number.isFinite(yPx)) {
                pEl.style.display = 'none';
                return;
              }
              yPx = Math.max(12, Math.min(plotH - 12, yPx));
              for (const prevY of placedYs) {
                if (Math.abs(yPx - prevY) < 22) {
                  yPx = prevY + 22 <= plotH - 12 ? prevY + 22 : Math.max(12, prevY - 22);
                }
              }
              placedYs.push(yPx);
              pEl.textContent = sp.format(rawVal);
              pEl.style.display = 'block';
              const flipLeft = xPx > plotW - 118;
              pEl.classList.toggle('is-left', flipLeft);
              pEl.style.left = `${flipLeft ? xPx - 10 : xPx + 10}px`;
              pEl.style.top = `${yPx}px`;
            });
          },
        ],
      },
    };

    const opts: uPlot.Options = {
      width: Math.max(280, el.clientWidth),
      height: Math.max(108, el.clientHeight),
      legend: { show: false },
      padding: [8, 12, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
        points: { size: 6, stroke: cPanel, width: 1.5 },
      },
      scales: {
        x: { time: true, min: windowFromMs.value / 1000, max: windowToMs.value / 1000 },
        v: { auto: true },
        i: { auto: true },
      },
      axes: [
        {
          stroke: cAxis,
          font: monoFont,
          grid: { stroke: cGrid, width: 1, dash: [2, 3] },
          ticks: { stroke: cGrid, width: 1, size: 3 },
          values: fmtAxisTime,
          size: 22,
        },
        {
          scale: 'v',
          stroke: cVMeas,
          font: monoFont,
          grid: { stroke: cGrid, width: 1 },
          ticks: { show: false },
          size: 56,
          values: (_u, vals) => {
            const span = vals.length >= 2 ? Math.abs(vals[vals.length - 1] - vals[0]) : 10;
            const dec = span < 0.5 ? 3 : span < 5 ? 2 : 1;
            return vals.map((v) => v.toFixed(dec));
          },
        },
        {
          side: 1,
          scale: 'i',
          stroke: cIMeas,
          font: monoFont,
          grid: { show: false },
          ticks: { show: false },
          size: 56,
          values: (_u, vals) => vals.map((v) => v.toFixed(iSpecRef.current.decimals)),
        },
      ],
      bands: [
        { series: [1, 2], fill: cVBand },
        { series: [4, 5], fill: cIBand },
      ],
      series: [
        {},
        { label: 'V max', scale: 'v', show: showVRef.current, stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'V min', scale: 'v', show: showVRef.current, stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'V avg', scale: 'v', show: showVRef.current, stroke: cVMeas, width: 1.75, points: { show: false } },
        { label: 'I max', scale: 'i', show: showIRef.current, stroke: cIPeakLine, width: 1.0, points: { show: false } },
        { label: 'I min', scale: 'i', show: showIRef.current, stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'I avg', scale: 'i', show: showIRef.current, stroke: cIMeas, width: 1.75, points: { show: false } },
      ],
      plugins: [wheelPlugin, crosshairPlugin],
      hooks: { setSelect: [handleSelectZoom] },
    };

    el.innerHTML = '';
    const plot = new uPlot(opts, builtDual.data, el);
    plotRef.current = plot;

    const ro = new ResizeObserver(() => {
      if (!wrapRef.current || !plotRef.current) return;
      const w = Math.max(240, wrapRef.current.clientWidth);
      const h = Math.max(100, wrapRef.current.clientHeight);
      if (plotRef.current.width !== w || plotRef.current.height !== h) {
        plotRef.current.setSize({ width: w, height: h });
      }
    });
    ro.observe(el);

    return () => {
      ro.disconnect();
      plot.destroy();
      plotRef.current = null;
    };
  }, [currentTheme, chanRef.boardId, chanRef.ch]);

  useEffect(() => {
    const plot = plotRef.current;
    if (!plot) return;
    const isFresh = prevSerRef.current !== series;
    prevSerRef.current = series;
    plot.setData(builtDual.data, isFresh);
    const minSec = fromMs / 1000;
    const maxSec = toMs / 1000;
    if (maxSec > minSec) {
      plot.setScale('x', { min: minSec, max: maxSec });
    }
  }, [series, tickVer, fromMs, toMs]);

  useEffect(() => {
    const plot = plotRef.current;
    if (!plot) return;
    plot.batch(() => {
      plot.setSeries(1, { show: showV });
      plot.setSeries(2, { show: showV });
      plot.setSeries(3, { show: showV });
      plot.setSeries(4, { show: showI });
      plot.setSeries(5, { show: showI });
      plot.setSeries(6, { show: showI });
    });
  }, [showV, showI]);

  const curParts = chSnap ? formatSignedCurrentParts(chSnap.currentA, unitExp) : null;
  const dispState = board && chSnap ? getChannelDisplayState(board, chSnap) : 'offline';
  const titleText = alias
    ? `${alias} (${chanRef.boardId}:CH${chanRef.ch})`
    : `${chanRef.boardId}:CH${chanRef.ch}`;

  return (
    <section
      class={`chart-panel compare-pane${isFocused ? ' is-focused' : ''}`}
      aria-label={`Synchronized dual-trace chart for ${titleText}`}
    >
      <div class="chart-panel-head">
        <div class="chart-panel-title compare-pane-title">
          <h2 class="plot-heading">{titleText}</h2>
          {chSnap && (
            <span class="compare-live-vals telemetry-num">
              <span class="legend-v-val">{formatSignedVoltage(chSnap.voltageV, 2)}&nbsp;V</span>
              <span class="compare-val-sep">·</span>
              <span class="legend-i-val">
                {curParts?.value}&nbsp;{curParts?.unit}
              </span>
            </span>
          )}
          {(dispState === 'fault' || dispState === 'offline' || dispState === 'stale') && (
            <span class={`state-pill state-pill--xs state-pill--${dispState}`}>
              {dispState.toUpperCase()}
            </span>
          )}
        </div>

        <div class="chart-panel-legend">
          <button
            type="button"
            class={`legend-item legend-toggle${showV ? '' : ' is-hidden'}`}
            aria-pressed={showV}
            title={showV ? 'Hide voltage curve' : 'Show voltage curve'}
            onClick={() => setShowV((prev) => !prev)}
          >
            <span class="legend-swatch legend-swatch--v" />
            V
          </button>
          <button
            type="button"
            class={`legend-item legend-toggle${showI ? '' : ' is-hidden'}`}
            aria-pressed={showI}
            title={showI ? 'Hide current curve' : 'Show current curve'}
            onClick={() => setShowI((prev) => !prev)}
          >
            <span class="legend-swatch legend-swatch--i" />
            I ({builtDual.iSpec.unit})
          </button>
          <button
            type="button"
            class={`btn-mini compare-focus-btn${isFocused ? ' is-active' : ''}`}
            title={`Open ${titleText} in 1-CH Detail view`}
            onClick={() => {
              selectBoardAndChannel(chanRef.boardId, chanRef.ch);
              setPlotDeckMode('single');
            }}
          >
            Detail
          </button>
          <button
            type="button"
            class="icon-btn icon-btn--xs compare-unpin-btn"
            title={`Unpin ${titleText} from Compare view`}
            aria-label={`Unpin ${titleText}`}
            onClick={() => togglePinChannel(chanRef.boardId, chanRef.ch)}
          >
            <IconClose size={11} />
          </button>
        </div>
      </div>
      <div ref={wrapRef} class="uplot-host" />
    </section>
  );
}

const OVERLAY_PALETTE = [
  '#38bdf8',
  '#f59e0b',
  '#34d399',
  '#a78bfa',
  '#fb7185',
  '#60a5fa',
  '#a3e635',
  '#fb923c',
];

interface OverlayTraceDef {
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

function alignOverlayTraces(traces: OverlayTraceDef[]): uPlot.AlignedData {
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

function MetricOverlayPane({
  title,
  traces,
  leftAxisLabel,
  leftAxisDecimals,
  rightAxisLabel,
  rightAxisDecimals,
  reserveRightAxis = false,
  currentTheme,
  fromMs,
  toMs,
  tickVer,
}: {
  title: string;
  traces: OverlayTraceDef[];
  leftAxisLabel: string;
  leftAxisDecimals: number;
  rightAxisLabel?: string;
  rightAxisDecimals?: number;
  reserveRightAxis?: boolean;
  currentTheme: string;
  fromMs: number;
  toMs: number;
  tickVer: number;
}) {
  const wrapRef = useRef<HTMLDivElement>(null);
  const plotRef = useRef<uPlot | null>(null);
  const chipValRefs = useRef<Array<HTMLSpanElement | null>>([]);
  const tracesRef = useRef<OverlayTraceDef[]>(traces);
  tracesRef.current = traces;
  const [hiddenKeys, setHiddenKeys] = useState<Record<string, boolean>>({});
  const hiddenKeysRef = useRef(hiddenKeys);
  hiddenKeysRef.current = hiddenKeys;

  const aligned = alignOverlayTraces(traces);
  const hasRightAxis = Boolean(rightAxisLabel && traces.some((t) => t.scaleKey === 'y2'));
  const structKey = traces.map((t) => `${t.key}:${t.scaleKey}:${t.color}`).join('|');

  useEffect(() => {
    const el = wrapRef.current;
    if (!el) return;

    const syncKey = uPlot.sync('psb-compare');
    const colors = resolveCssColors({
      '--chart-grid': '#223047',
      '--chart-axis': '#94a3b8',
      '--bg-panel': '#0e1625',
    });
    const cGrid = colors['--chart-grid'];
    const cAxis = colors['--chart-axis'];
    const cPanel = colors['--bg-panel'];
    const monoFont = '11px ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace';

    const handleSelectZoom = (u: uPlot) => {
      if (u.select.width < 8) return;
      const minSec = u.posToVal(u.select.left, 'x');
      const maxSec = u.posToVal(u.select.left + u.select.width, 'x');
      u.setSelect({ left: 0, top: 0, width: 0, height: 0 }, false);
      if (Number.isFinite(minSec) && Number.isFinite(maxSec) && maxSec - minSec >= 2) {
        setCustomWindow(minSec * 1000, maxSec * 1000, true);
      }
    };

    const wheelPlugin: uPlot.Plugin = {
      hooks: {
        ready: [
          (u: uPlot) => {
            const over = u.over;
            const onWheel = (e: WheelEvent) => {
              e.preventDefault();
              const rect = over.getBoundingClientRect();
              const xFrac = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
              const xMin = u.scales.x.min ?? windowFromMs.value / 1000;
              const xMax = u.scales.x.max ?? windowToMs.value / 1000;
              const span = xMax - xMin;
              if (span <= 0) return;
              const factor = e.deltaY < 0 ? 0.72 : 1.38;
              const newSpan = Math.max(5, Math.min(30 * 86400, span * factor));
              const cursorVal = xMin + span * xFrac;
              const nextMin = cursorVal - newSpan * xFrac;
              setCustomWindow(nextMin * 1000, (nextMin + newSpan) * 1000, true);
            };
            const onDblClick = () => {
              const p = timePreset.value === 'custom' ? '6h' : timePreset.value;
              const now = Date.now();
              setCustomWindow(now - PRESET_DURATION_MS[p], now, false);
              resumeLive();
            };
            over.addEventListener('wheel', onWheel, { passive: false });
            over.addEventListener('dblclick', onDblClick);
          },
        ],
      },
    };

    const updateHeaderChips = (u: uPlot) => {
      const idx = u.cursor.idx;
      const curTraces = tracesRef.current;
      curTraces.forEach((tr, k) => {
        const span = chipValRefs.current[k];
        if (!span) return;
        const val = idx != null ? u.data[k + 1]?.[idx] : tr.latestVal;
        if (val != null && Number.isFinite(val)) {
          span.textContent = `${val.toFixed(tr.decimals)} ${tr.unit}`;
        } else {
          span.textContent = '—';
        }
      });
    };

    const scales: Record<string, uPlot.Scale> = {
      x: { time: true, min: windowFromMs.value / 1000, max: windowToMs.value / 1000 },
      y: { auto: true },
    };
    const cmpLayout = computePlotHorizontalInsets({
      leftAxisSize: 62,
      rightAxisSize: 62,
      baseRightPad: 12,
      hasRightAxis,
      reserveRightAxis,
    });
    const axes: uPlot.Axis[] = [
      {
        stroke: cAxis,
        font: monoFont,
        grid: { stroke: cGrid, width: 1, dash: [2, 3] },
        ticks: { stroke: cGrid, width: 1, size: 3 },
        values: fmtAxisTime,
        size: 22,
      },
      {
        scale: 'y',
        stroke: cAxis,
        font: monoFont,
        grid: { stroke: cGrid, width: 1 },
        ticks: { show: false },
        size: cmpLayout.leftAxisSize,
        values: (_u, vals) => vals.map((v) => v.toFixed(leftAxisDecimals)),
      },
    ];
    if (hasRightAxis) {
      scales.y2 = { auto: true };
      axes.push({
        side: 1,
        scale: 'y2',
        stroke: cAxis,
        font: monoFont,
        grid: { show: false },
        ticks: { show: false },
        size: cmpLayout.rightAxisSize,
        values: (_u, vals) => vals.map((v) => v.toFixed(rightAxisDecimals ?? 1)),
      });
    }

    const series: uPlot.Series[] = [{}];
    for (const tr of traces) {
      series.push({
        label: tr.label,
        scale: tr.scaleKey,
        show: !hiddenKeysRef.current[tr.key],
        stroke: tr.color,
        width: 1.75,
        dash: tr.dash,
        spanGaps: false,
        points: { show: false },
      });
    }

    const opts: uPlot.Options = {
      width: Math.max(280, el.clientWidth),
      height: Math.max(120, el.clientHeight),
      legend: { show: false },
      padding: [8, cmpLayout.rightPadding, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
        points: { size: 6, stroke: cPanel, width: 1.5 },
      },
      scales,
      axes,
      series,
      plugins: [wheelPlugin],
      hooks: {
        setSelect: [handleSelectZoom],
        setCursor: [updateHeaderChips],
      },
    };

    el.innerHTML = '';
    const plot = new uPlot(opts, aligned, el);
    const initMinSec = windowFromMs.value / 1000;
    const initMaxSec = windowToMs.value / 1000;
    if (initMaxSec > initMinSec) {
      plot.setScale('x', { min: initMinSec, max: initMaxSec });
    }
    plotRef.current = plot;

    const ro = new ResizeObserver(() => {
      if (!wrapRef.current || !plotRef.current) return;
      const w = Math.max(240, wrapRef.current.clientWidth);
      const h = Math.max(110, wrapRef.current.clientHeight);
      if (plotRef.current.width !== w || plotRef.current.height !== h) {
        plotRef.current.setSize({ width: w, height: h });
      }
    });
    ro.observe(el);

    return () => {
      ro.disconnect();
      plot.destroy();
      plotRef.current = null;
    };
  }, [currentTheme, structKey, hasRightAxis, reserveRightAxis, leftAxisDecimals, rightAxisDecimals]);

  useEffect(() => {
    const plot = plotRef.current;
    if (!plot) return;
    plot.setData(aligned, true);
    const minSec = fromMs / 1000;
    const maxSec = toMs / 1000;
    if (maxSec > minSec) {
      plot.setScale('x', { min: minSec, max: maxSec });
    }
    if (plot.cursor.idx == null) {
      traces.forEach((tr, k) => {
        const span = chipValRefs.current[k];
        if (!span) return;
        span.textContent =
          tr.latestVal != null && Number.isFinite(tr.latestVal)
            ? `${tr.latestVal.toFixed(tr.decimals)} ${tr.unit}`
            : '—';
      });
    }
  }, [traces, tickVer, fromMs, toMs]);

  useEffect(() => {
    const plot = plotRef.current;
    if (!plot) return;
    plot.batch(() => {
      tracesRef.current.forEach((tr, k) => {
        plot.setSeries(k + 1, { show: !hiddenKeys[tr.key] });
      });
    });
  }, [hiddenKeys, structKey]);

  const canToggleTraces = traces.length > 1;

  return (
    <section class="chart-panel compare-pane metric-overlay-pane" aria-label={`${title} comparison overlay`}>
      <div class="chart-panel-head metric-overlay-head">
        <div class="chart-panel-title">
          <h2 class="plot-heading">
            {title}
            <span class="metric-axis-units telemetry-num">
              {hasRightAxis
                ? ` · L: ${leftAxisLabel} | R: ${rightAxisLabel}`
                : ` (${leftAxisLabel})`}
            </span>
          </h2>
        </div>

        <div class="metric-chip-legend">
          {traces.map((tr, k) => {
            const isHidden = Boolean(hiddenKeys[tr.key]);
            const content = (
              <>
                <span
                  class={`metric-chip-dot${tr.dash ? ' is-dashed' : ''}`}
                  style={{ backgroundColor: tr.color, borderColor: tr.color }}
                  aria-hidden="true"
                />
                <span class="metric-chip-name">{tr.label}</span>
                <span
                  ref={(node) => {
                    chipValRefs.current[k] = node;
                  }}
                  class="metric-chip-val"
                  style={{ color: tr.color }}
                >
                  {tr.latestVal != null && Number.isFinite(tr.latestVal)
                    ? `${tr.latestVal.toFixed(tr.decimals)} ${tr.unit}`
                    : '—'}
                </span>
              </>
            );
            return canToggleTraces ? (
              <button
                key={tr.key}
                type="button"
                class={`metric-readout-chip metric-readout-chip--toggle telemetry-num${isHidden ? ' is-hidden' : ''}`}
                aria-pressed={!isHidden}
                title={isHidden ? `Show ${tr.label}` : `Hide ${tr.label}`}
                onClick={() =>
                  setHiddenKeys((prev) => ({
                    ...prev,
                    [tr.key]: !prev[tr.key],
                  }))
                }
              >
                {content}
              </button>
            ) : (
              <span key={tr.key} class="metric-readout-chip telemetry-num">
                {content}
              </span>
            );
          })}
        </div>
      </div>
      <div ref={wrapRef} class="uplot-host" />
    </section>
  );
}

export function TelemetryCharts() {
  const snap = snapshot.value;
  const scope = activeScope.value;
  const group = activeGroup.value;
  const board = activeBoard.value;
  const ch = selectedChannel.value;
  const sData = seriesData.value;
  const ovData = overviewData.value;
  const eps = anomalies.value;
  const ovEps = overviewAnomalies.value;
  const isLive = liveFollow.value;
  const envVisible = showEnvChart.value;
  const currentTheme = theme.value;
  const fromMs = windowFromMs.value;
  const toMs = windowToMs.value;
  const tickVer = livePointCounter.value;
  const deckMode = plotDeckMode.value;
  const cmpLayout = compareLayout.value;
  const cmpMetrics = compareMetrics.value;
  const pinnedList = pinnedChannels.value;
  const pSeriesMap = pinnedSeriesMap.value;
  const selBoardId = selectedBoardId.value;

  const [weights, setWeights] = useState<Record<PlotPaneId, number>>(DEFAULT_WEIGHTS);
  const [timelineTrace, setTimelineTrace] = useState<TimelineTraceMode>(loadTimelineTrace);
  const [timelineAgg, setTimelineAgg] = useState<TimelineAggMode>(loadTimelineAgg);
  const [skipRamps, setSkipRamps] = useState<boolean>(loadTimelineSkipRamps);
  const [isPanningTimeline, setIsPanningTimeline] = useState<boolean>(false);
  const [yRanges, setYRanges] = useState<YAxisRanges>(loadYRanges);
  const [editingYPane, setEditingYPane] = useState<PlotPaneId | null>(null);
  const [yDraftMin, setYDraftMin] = useState<string>('');
  const [yDraftMax, setYDraftMax] = useState<string>('');
  const [yDraftMin2, setYDraftMin2] = useState<string>('');
  const [yDraftMax2, setYDraftMax2] = useState<string>('');
  const [envMoistureMode, setEnvMoistureMode] = useState<EnvMoistureMode>(loadEnvMoistureMode);
  const [hiddenCurves, setHiddenCurves] = useState<Partial<Record<SingleCurveKey, boolean>>>({});

  const updateEnvMoistureMode = (next: EnvMoistureMode) => {
    setEnvMoistureMode(next);
    if (editingYPane === 'boardEnv' || editingYPane === 'extEnv') {
      setEditingYPane(null);
    }
    try {
      localStorage.setItem('psb-monitor-env-moisture-mode', next);
    } catch {
      // ignore
    }
  };

  const hiddenCurvesRef = useRef(hiddenCurves);
  hiddenCurvesRef.current = hiddenCurves;
  const toggleCurve = (key: SingleCurveKey) => {
    setHiddenCurves((prev) => ({ ...prev, [key]: !prev[key] }));
  };

  const yRangesRef = useRef<YAxisRanges>(yRanges);
  yRangesRef.current = yRanges;

  const persistYRanges = (next: YAxisRanges) => {
    setYRanges(next);
    yRangesRef.current = next;
    try {
      localStorage.setItem('psb-monitor-y-ranges', JSON.stringify(next));
    } catch {
      // ignore
    }
  };

  const openYEditor = (paneId: PlotPaneId) => {
    if (editingYPane === paneId) {
      setEditingYPane(null);
      return;
    }
    if (paneId === 'boardEnv' || paneId === 'extEnv') {
      const k1: YRangeKey = paneId === 'boardEnv' ? 'boardTemp' : 'extTemp';
      const k2: YRangeKey =
        paneId === 'boardEnv'
          ? envMoistureMode === 'vp'
            ? 'boardVp'
            : 'boardRh'
          : envMoistureMode === 'vp'
            ? 'extVp'
            : 'extRh';
      const r1 = yRanges[k1];
      const r2 = yRanges[k2];
      setYDraftMin(r1?.min != null ? String(r1.min) : '');
      setYDraftMax(r1?.max != null ? String(r1.max) : '');
      setYDraftMin2(r2?.min != null ? String(r2.min) : '');
      setYDraftMax2(r2?.max != null ? String(r2.max) : '');
    } else {
      const k: YRangeKey = paneId === 'v' ? 'v' : paneId === 'i' ? 'i' : 'extPress';
      const r = yRanges[k];
      setYDraftMin(r?.min != null ? String(r.min) : '');
      setYDraftMax(r?.max != null ? String(r.max) : '');
    }
    setEditingYPane(paneId);
  };

  const applyYEditor = (paneId: PlotPaneId) => {
    const next: YAxisRanges = { ...yRangesRef.current };
    const parsePair = (loStr: string, hiStr: string): YAxisRange => {
      const lo = Number.parseFloat(loStr);
      const hi = Number.parseFloat(hiStr);
      if (Number.isFinite(lo) && Number.isFinite(hi) && hi > lo) {
        return { min: lo, max: hi };
      }
      return { min: null, max: null };
    };
    if (paneId === 'boardEnv' || paneId === 'extEnv') {
      const k1: YRangeKey = paneId === 'boardEnv' ? 'boardTemp' : 'extTemp';
      const k2: YRangeKey =
        paneId === 'boardEnv'
          ? envMoistureMode === 'vp'
            ? 'boardVp'
            : 'boardRh'
          : envMoistureMode === 'vp'
            ? 'extVp'
            : 'extRh';
      next[k1] = parsePair(yDraftMin, yDraftMax);
      next[k2] = parsePair(yDraftMin2, yDraftMax2);
    } else {
      const k: YRangeKey = paneId === 'v' ? 'v' : paneId === 'i' ? 'i' : 'extPress';
      next[k] = parsePair(yDraftMin, yDraftMax);
    }
    persistYRanges(next);
    setEditingYPane(null);
  };

  const resetYPane = (paneId: PlotPaneId) => {
    const next: YAxisRanges = { ...yRangesRef.current };
    if (paneId === 'boardEnv') {
      delete next.boardTemp;
      if (envMoistureMode === 'vp') delete next.boardVp;
      else delete next.boardRh;
    } else if (paneId === 'extEnv') {
      delete next.extTemp;
      if (envMoistureMode === 'vp') delete next.extVp;
      else delete next.extRh;
    } else if (paneId === 'v') {
      delete next.v;
    } else if (paneId === 'i') {
      delete next.i;
    } else {
      delete next.extPress;
    }
    persistYRanges(next);
    setEditingYPane(null);
  };

  const updateTimelineTrace = (next: TimelineTraceMode) => {
    setTimelineTrace(next);
    try {
      localStorage.setItem('psb-monitor-timeline-trace', next);
    } catch {
      // ignore
    }
  };

  const updateTimelineAgg = (next: TimelineAggMode) => {
    setTimelineAgg(next);
    try {
      localStorage.setItem('psb-monitor-timeline-agg', next);
    } catch {
      // ignore
    }
  };

  const toggleSkipRamps = () => {
    const next = !skipRamps;
    setSkipRamps(next);
    try {
      localStorage.setItem('psb-monitor-timeline-skip-ramps', next ? '1' : '0');
    } catch {
      // ignore
    }
  };

  const stagePlotsRef = useRef<HTMLDivElement>(null);
  const vWrapRef = useRef<HTMLDivElement>(null);
  const iWrapRef = useRef<HTMLDivElement>(null);
  const boardEnvWrapRef = useRef<HTMLDivElement>(null);
  const extEnvWrapRef = useRef<HTMLDivElement>(null);
  const extPressWrapRef = useRef<HTMLDivElement>(null);
  const ovWrapRef = useRef<HTMLDivElement>(null);

  const vPlotRef = useRef<uPlot | null>(null);
  const iPlotRef = useRef<uPlot | null>(null);
  const boardEnvPlotRef = useRef<uPlot | null>(null);
  const extEnvPlotRef = useRef<uPlot | null>(null);
  const extPressPlotRef = useRef<uPlot | null>(null);
  const ovPlotRef = useRef<uPlot | null>(null);

  const builtRef = useRef<BuiltSeries | null>(null);
  const prevSeriesRef = useRef<typeof sData>(null);
  const chartAnomaliesRef = useRef<SearchEpisode[]>([]);

  // Only render channel points matching the currently selected board & channel
  const matchedSeries =
    sData && (!board || sData.boardId === board.boardId) && sData.ch === ch ? sData : null;
  const matchedOverview =
    ovData && (!board || ovData.boardId === board.boardId) && ovData.ch === ch ? ovData : null;

  // Environment data is board-wide (preserve across CH0 <-> CH1 switches on the same board)
  const envPoints: EnvPoint[] =
    sData && (!board || sData.boardId === board.boardId) ? sData.env : [];

  const envCaps = getBoardEnvCapabilities(board);
  const extInfo = getExtEnvDisplayInfo(board);
  const extFresh = isExtEnvLiveFresh(board);
  const hasBoardEnv =
    envCaps.hasBoardEnv ||
    envPoints.some((e) => isBoardTempValid(e.boardTempC) || isBoardRhValid(e.boardRhPct));

  const hasExtTempRh =
    Boolean(
      envCaps.hasExtEnv &&
        extFresh &&
        board &&
        (board.extEnv.temperatureC !== null || board.extEnv.humidityPct !== null),
    ) || envPoints.some((e) => e.extTempC !== null || e.extRhPct !== null);

  const hasExtPress =
    Boolean(envCaps.hasExtEnv && extFresh && board && board.extEnv.pressureHpa !== null) ||
    envPoints.some((e) => e.extPressHpa !== null);

  const showBoardEnv = envVisible && hasBoardEnv;
  const showExtEnv = envVisible && hasExtTempRh;
  const showExtPress = envVisible && hasExtPress;
  const showExtEnvEmptyNotice =
    envVisible && extInfo.supported && !showExtEnv && !showExtPress;

  const visiblePanes: PlotPaneId[] = ['v', 'i'];
  if (showBoardEnv) visiblePanes.push('boardEnv');
  if (showExtEnv) visiblePanes.push('extEnv');
  if (showExtPress) visiblePanes.push('extPress');

  // Filter strictly to real channel anomalies (spikes & faults) for chart overlays
  const chartAnomalies = eps.filter(
    (ep) => (ep.kind === 'spike' || ep.kind === 'fault') && (ep.ch < 0 || ep.ch === ch),
  );
  chartAnomaliesRef.current = chartAnomalies;
  const spikeCount = chartAnomalies.filter((e) => e.kind === 'spike').length;

  const unitExp = matchedSeries?.currentUnitExp ?? board?.system.currentUnitExp ?? -12;
  const vDec = voltageDecimals(matchedSeries?.voltageUnitExp ?? board?.system.voltageUnitExp ?? -3);
  const isHvBoard = unitExp <= -7;
  const built = buildAlignedSeries(matchedSeries?.points ?? [], unitExp);
  builtRef.current = built;

  const boardEnvData = showBoardEnv ? buildBoardEnvSeries(envPoints, envMoistureMode) : null;
  const extEnvData = showExtEnv ? buildExtEnvSeries(envPoints, envMoistureMode) : null;
  const extPressData = showExtPress ? buildExtPressSeries(envPoints) : null;

  // Create / recreate uPlot instances when theme, channel, board, deckMode, or visible env panes change
  useEffect(() => {
    if (deckMode !== 'single') return;
    const vEl = vWrapRef.current;
    const iEl = iWrapRef.current;
    if (!vEl || !iEl) return;

    const syncKey = uPlot.sync('psb-telemetry');
    const colors = resolveCssColors({
      '--trace-v-meas': '#38bdf8',
      '--trace-v-band': 'rgba(56, 189, 248, 0.16)',
      '--trace-v-target': '#788ba3',
      '--trace-i-meas': '#c084fc',
      '--trace-i-band': 'rgba(192, 132, 252, 0.20)',
      '--trace-i-peak-line': 'rgba(192, 132, 252, 0.58)',
      '--chart-grid': '#223047',
      '--chart-axis': '#94a3b8',
      '--state-hv-fg': '#fb923c',
      '--state-fault-fg': '#fb7185',
      '--trace-env-temp': '#fbbf24',
      '--trace-env-rh': '#2dd4bf',
      '--trace-env-vp': '#22d3ee',
      '--trace-env-hpa': '#818cf8',
      '--bg-panel': '#0e1625',
      '--ink-primary': '#f1f5f9',
    });
    const cVMeas = colors['--trace-v-meas'];
    const cVBand = colors['--trace-v-band'];
    const cVTarget = colors['--trace-v-target'];
    const cIMeas = colors['--trace-i-meas'];
    const cIBand = colors['--trace-i-band'];
    const cIPeakLine = colors['--trace-i-peak-line'];
    const cGrid = colors['--chart-grid'];
    const cAxis = colors['--chart-axis'];
    const cHv = colors['--state-hv-fg'];
    const cFault = colors['--state-fault-fg'];
    const cTemp = colors['--trace-env-temp'];
    const cRh = colors['--trace-env-rh'];
    const cVp = colors['--trace-env-vp'];
    const cHpa = colors['--trace-env-hpa'];
    const cPanel = colors['--bg-panel'];

    const monoFont = '11px ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace';

    const drawAnomalyLines = (u: uPlot, showSpikeBadge: boolean) => {
      const ctx = u.ctx;
      const { left, top, width, height } = u.bbox;
      const list = chartAnomaliesRef.current;
      if (list.length === 0) return;

      ctx.save();
      ctx.beginPath();
      ctx.rect(left, top, width, height);
      ctx.clip();

      let topSpike: SearchEpisode | null = null;
      for (const ep of list) {
        const x1Px = u.valToPos(ep.startMs / 1000, 'x', true);
        const x2Px = ep.endMs > ep.startMs ? u.valToPos(ep.endMs / 1000, 'x', true) : x1Px;
        if (x2Px < left || x1Px > left + width) continue;

        const strokeCol = ep.kind === 'fault' ? cFault : cHv;
        if (x2Px - x1Px >= 2 * devicePixelRatio) {
          ctx.fillStyle = ep.kind === 'fault' ? 'rgba(251, 113, 133, 0.14)' : 'rgba(251, 146, 60, 0.12)';
          ctx.fillRect(x1Px, top, x2Px - x1Px, height);
        }

        ctx.strokeStyle = strokeCol;
        ctx.lineWidth = 1.1 * devicePixelRatio;
        ctx.setLineDash([3 * devicePixelRatio, 3 * devicePixelRatio]);
        ctx.beginPath();
        ctx.moveTo(x1Px, top);
        ctx.lineTo(x1Px, top + height);
        ctx.stroke();

        if (ep.kind === 'spike') {
          if (showSpikeBadge && builtRef.current) {
            const spec = builtRef.current.iSpec;
            const yPx = u.valToPos(ep.peakIA * spec.scale, 'y', true);
            if (x1Px >= left && x1Px <= left + width && yPx >= top && yPx <= top + height) {
              ctx.setLineDash([]);
              ctx.fillStyle = cHv;
              ctx.beginPath();
              ctx.arc(x1Px, yPx, 3.2 * devicePixelRatio, 0, Math.PI * 2);
              ctx.fill();
            }
          }
          if (!topSpike || Math.abs(ep.peakIA) > Math.abs(topSpike.peakIA)) {
            topSpike = ep;
          }
        }
      }

      if (showSpikeBadge && topSpike && builtRef.current) {
        const spec = builtRef.current.iSpec;
        const peakVal = topSpike.peakIA * spec.scale;
        const xPx = u.valToPos(topSpike.startMs / 1000, 'x', true);
        const yPx = u.valToPos(peakVal, 'y', true);
        if (xPx >= left && xPx <= left + width && yPx >= top && yPx <= top + height) {
          const label = `Spike ${peakVal.toFixed(spec.decimals)} ${spec.unit}`;
          ctx.setLineDash([]);
          ctx.font = `600 ${10.5 * devicePixelRatio}px ui-monospace, Menlo, monospace`;
          const tw = ctx.measureText(label).width;
          const padX = 8 * devicePixelRatio;
          const boxW = tw + padX * 2;
          const boxH = 22 * devicePixelRatio;
          const boxX = Math.max(
            left + 4 * devicePixelRatio,
            xPx - boxW - 10 * devicePixelRatio > left
              ? xPx - boxW - 10 * devicePixelRatio
              : xPx + 10 * devicePixelRatio,
          );
          const boxY = Math.max(
            top + 4 * devicePixelRatio,
            Math.min(top + height - boxH - 4 * devicePixelRatio, yPx - boxH / 2),
          );

          ctx.fillStyle = cPanel;
          ctx.strokeStyle = cHv;
          ctx.lineWidth = 1 * devicePixelRatio;
          ctx.beginPath();
          ctx.roundRect(boxX, boxY, boxW, boxH, 4 * devicePixelRatio);
          ctx.fill();
          ctx.stroke();

          ctx.fillStyle = cHv;
          ctx.textAlign = 'left';
          ctx.textBaseline = 'middle';
          ctx.fillText(label, boxX + padX, boxY + boxH / 2);

          ctx.beginPath();
          ctx.arc(xPx, yPx, 3.3 * devicePixelRatio, 0, Math.PI * 2);
          ctx.fill();
        }
      }
      ctx.restore();
    };

    const handleSelectZoom = (u: uPlot) => {
      if (u.select.width < 8) return;
      const minSec = u.posToVal(u.select.left, 'x');
      const maxSec = u.posToVal(u.select.left + u.select.width, 'x');
      u.setSelect({ left: 0, top: 0, width: 0, height: 0 }, false);
      if (Number.isFinite(minSec) && Number.isFinite(maxSec) && maxSec - minSec >= 2) {
        setCustomWindow(minSec * 1000, maxSec * 1000, true);
      }
    };

    const makeWheelPlugin = (): uPlot.Plugin => ({
      hooks: {
        ready: [
          (u: uPlot) => {
            const over = u.over;
            const onWheel = (e: WheelEvent) => {
              e.preventDefault();
              const rect = over.getBoundingClientRect();
              const xFrac = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
              const xMin = u.scales.x.min ?? windowFromMs.value / 1000;
              const xMax = u.scales.x.max ?? windowToMs.value / 1000;
              const span = xMax - xMin;
              if (span <= 0) return;
              const factor = e.deltaY < 0 ? 0.72 : 1.38;
              const newSpan = Math.max(5, Math.min(30 * 86400, span * factor));
              const cursorVal = xMin + span * xFrac;
              const nextMin = cursorVal - newSpan * xFrac;
              const nextMax = nextMin + newSpan;
              setCustomWindow(nextMin * 1000, nextMax * 1000, true);
            };
            const onDblClick = () => {
              const p = timePreset.value === 'custom' ? '6h' : timePreset.value;
              const now = Date.now();
              setCustomWindow(now - PRESET_DURATION_MS[p], now, false);
              resumeLive();
            };
            over.addEventListener('wheel', onWheel, { passive: false });
            over.addEventListener('dblclick', onDblClick);
          },
        ],
      },
    });

    const makeYRangeFn = (key: YRangeKey): uPlot.Scale.Range => (_u, dMin, dMax) => {
      const r = yRangesRef.current[key];
      if (isFixedRange(r)) {
        return [r.min, r.max];
      }
      if (!Number.isFinite(dMin) || !Number.isFinite(dMax)) {
        return [0, 1];
      }
      if (dMin === dMax) {
        const pad = Math.max(0.5, Math.abs(dMin) * 0.05);
        return [dMin - pad, dMax + pad];
      }
      return uPlot.rangeNum(dMin, dMax, 0.1, true);
    };

    // Per-pane crosshair value pill plugin (points directly at the cursor cross-point on each pane)
    const makeCrosshairLabelPlugin = (
      specs: Array<{
        seriesIdx: number;
        scaleKey: string;
        color: string;
        format: (val: number, u: uPlot, idx: number) => string | null;
      }>,
    ): uPlot.Plugin => {
      let pills: HTMLDivElement[] = [];
      return {
        hooks: {
          ready: [
            (u: uPlot) => {
              pills = specs.map((sp) => {
                const el = document.createElement('div');
                el.className = 'crosshair-pill telemetry-num';
                el.style.borderColor = sp.color;
                el.style.color = sp.color;
                el.style.display = 'none';
                u.over.appendChild(el);
                return el;
              });
            },
          ],
          setCursor: [
            (u: uPlot) => {
              const idx = u.cursor.idx;
              const plotW = u.over.clientWidth;
              const plotH = u.over.clientHeight;
              if (idx == null || plotW <= 0 || plotH <= 0) {
                for (const el of pills) el.style.display = 'none';
                return;
              }
              const xVal = u.data[0]?.[idx];
              if (xVal == null) {
                for (const el of pills) el.style.display = 'none';
                return;
              }
              const xPx = u.valToPos(xVal, 'x');
              if (!Number.isFinite(xPx) || xPx < 0 || xPx > plotW) {
                for (const el of pills) el.style.display = 'none';
                return;
              }
              const placedYs: number[] = [];
              specs.forEach((sp, k) => {
                const el = pills[k];
                if (!el) return;
                if (u.series[sp.seriesIdx]?.show === false) {
                  el.style.display = 'none';
                  return;
                }
                const rawVal = u.data[sp.seriesIdx]?.[idx];
                if (rawVal == null || !Number.isFinite(rawVal)) {
                  el.style.display = 'none';
                  return;
                }
                const text = sp.format(rawVal, u, idx);
                if (text === null) {
                  el.style.display = 'none';
                  return;
                }
                let yPx = u.valToPos(rawVal, sp.scaleKey);
                if (!Number.isFinite(yPx)) {
                  el.style.display = 'none';
                  return;
                }
                yPx = Math.max(12, Math.min(plotH - 12, yPx));
                // Avoid vertical overlap on dual-series panes (e.g., Temp & RH)
                for (const prevY of placedYs) {
                  if (Math.abs(yPx - prevY) < 22) {
                    yPx = prevY + 22 <= plotH - 12 ? prevY + 22 : Math.max(12, prevY - 22);
                  }
                }
                placedYs.push(yPx);

                el.textContent = text;
                el.style.display = 'block';
                const flipLeft = xPx > plotW - 118;
                el.classList.toggle('is-left', flipLeft);
                el.style.left = `${flipLeft ? xPx - 10 : xPx + 10}px`;
                el.style.top = `${yPx}px`;
              });
            },
          ],
        },
      };
    };

    const hasDualEnvPane = showBoardEnv || showExtEnv;
    const singleAxisLayout = computePlotHorizontalInsets({
      leftAxisSize: 62,
      rightAxisSize: 48,
      baseRightPad: hasDualEnvPane ? 12 : 16,
      hasRightAxis: false,
      reserveRightAxis: hasDualEnvPane,
    });
    const dualEnvLayout = computePlotHorizontalInsets({
      leftAxisSize: 62,
      rightAxisSize: 48,
      baseRightPad: 12,
      hasRightAxis: true,
      reserveRightAxis: true,
    });

    const isVpMode = envMoistureMode === 'vp';
    const cMoist = isVpMode ? cVp : cRh;
    const makeTempRhOpts = (
      el: HTMLDivElement,
      tempKey: 'boardTemp' | 'extTemp',
      curveToggleKey: 'boardRh' | 'extRh',
      moistRangeKey: 'boardRh' | 'boardVp' | 'extRh' | 'extVp',
    ): uPlot.Options => ({
      width: Math.max(280, el.clientWidth),
      height: Math.max(68, el.clientHeight),
      legend: { show: false },
      padding: [8, dualEnvLayout.rightPadding, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
      },
      scales: {
        x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
        temp: { auto: true, range: makeYRangeFn(tempKey) },
        rh: { auto: true, range: makeYRangeFn(moistRangeKey) },
      },
      axes: [
        {
          stroke: cAxis,
          font: monoFont,
          grid: { stroke: cGrid, width: 1, dash: [2, 3] },
          ticks: { stroke: cGrid, width: 1, size: 3 },
          values: fmtAxisTime,
          size: 22,
        },
        {
          scale: 'temp',
          stroke: cTemp,
          font: monoFont,
          grid: { stroke: cGrid, width: 1 },
          ticks: { show: false },
          size: dualEnvLayout.leftAxisSize,
          values: (_u, vals) => vals.map((v) => `${v.toFixed(1)}°`),
        },
        {
          side: 1,
          scale: 'rh',
          stroke: cMoist,
          font: monoFont,
          grid: { show: false },
          ticks: { show: false },
          size: dualEnvLayout.rightAxisSize,
          values: (_u, vals) =>
            isVpMode ? vals.map((v) => v.toFixed(1)) : vals.map((v) => `${v.toFixed(0)}%`),
        },
      ],
      series: [
        {},
        {
          label: 'Temp °C',
          scale: 'temp',
          show: !hiddenCurvesRef.current[tempKey],
          stroke: cTemp,
          width: 1.6,
          points: { show: false },
        },
        {
          label: isVpMode ? 'Vapor Press hPa' : 'Humidity %RH',
          scale: 'rh',
          show: !hiddenCurvesRef.current[curveToggleKey],
          stroke: cMoist,
          width: 1.6,
          points: { show: false },
        },
      ],
      plugins: [
        makeWheelPlugin(),
        makeCrosshairLabelPlugin([
          { seriesIdx: 1, scaleKey: 'temp', color: cTemp, format: (v) => `${v.toFixed(1)} °C` },
          {
            seriesIdx: 2,
            scaleKey: 'rh',
            color: cMoist,
            format: (v) => (isVpMode ? `${v.toFixed(2)} hPa` : `${v.toFixed(1)}%`),
          },
        ]),
      ],
      hooks: { setSelect: [handleSelectZoom] },
    });

    const vOpts: uPlot.Options = {
      width: Math.max(280, vEl.clientWidth),
      height: Math.max(100, vEl.clientHeight),
      legend: { show: false },
      padding: [8, singleAxisLayout.rightPadding, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
        points: { size: 7, fill: cVMeas, stroke: cPanel, width: 1.5 },
      },
      scales: {
        x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
        y: { auto: true, range: makeYRangeFn('v') },
      },
      axes: [
        {
          stroke: cAxis,
          font: monoFont,
          grid: { stroke: cGrid, width: 1, dash: [2, 3] },
          ticks: { stroke: cGrid, width: 1, size: 3 },
          values: fmtAxisTime,
          size: 22,
        },
        {
          stroke: cAxis,
          font: monoFont,
          grid: { stroke: cGrid, width: 1 },
          ticks: { show: false },
          size: singleAxisLayout.leftAxisSize,
          values: (_u, vals) => {
            const span = vals.length >= 2 ? Math.abs(vals[vals.length - 1] - vals[0]) : 10;
            const dec = span < 0.5 ? 3 : span < 5 ? 2 : 1;
            return vals.map((v) => v.toFixed(dec));
          },
        },
      ],
      bands: [{ series: [1, 2], fill: cVBand }],
      series: [
        {},
        { label: 'V max', show: !hiddenCurvesRef.current.vMeas, stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'V min', show: !hiddenCurvesRef.current.vMeas, stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'V set', show: !hiddenCurvesRef.current.vTarget, stroke: cVTarget, width: 1.2, dash: [5, 4], points: { show: false } },
        { label: 'V avg', show: !hiddenCurvesRef.current.vMeas, stroke: cVMeas, width: 1.8, points: { show: false } },
      ],
      plugins: [
        makeWheelPlugin(),
        makeCrosshairLabelPlugin([
          { seriesIdx: 4, scaleKey: 'y', color: cVMeas, format: (v) => `${v.toFixed(vDec)} V` },
          { seriesIdx: 3, scaleKey: 'y', color: cVTarget, format: (v) => `Set ${v.toFixed(vDec)} V` },
        ]),
      ],
      hooks: {
        setSelect: [handleSelectZoom],
        draw: [(u) => drawAnomalyLines(u, false)],
      },
    };

    const iOpts: uPlot.Options = {
      width: Math.max(280, iEl.clientWidth),
      height: Math.max(100, iEl.clientHeight),
      legend: { show: false },
      padding: [8, singleAxisLayout.rightPadding, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
        points: { size: 7, fill: cIMeas, stroke: cPanel, width: 1.5 },
      },
      scales: {
        x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
        y: { auto: true, range: makeYRangeFn('i') },
      },
      axes: [
        {
          stroke: cAxis,
          font: monoFont,
          grid: { stroke: cGrid, width: 1, dash: [2, 3] },
          ticks: { stroke: cGrid, width: 1, size: 3 },
          values: fmtAxisTime,
          size: 22,
        },
        {
          stroke: cAxis,
          font: monoFont,
          grid: { stroke: cGrid, width: 1 },
          ticks: { show: false },
          size: singleAxisLayout.leftAxisSize,
          values: (_u, vals) => vals.map((v) => v.toFixed(builtRef.current?.iSpec.decimals ?? 2)),
        },
      ],
      bands: [{ series: [1, 2], fill: cIBand }],
      series: [
        {},
        { label: 'I max', show: !hiddenCurvesRef.current.iPeak, stroke: cIPeakLine, width: 1.1, points: { show: false } },
        { label: 'I min', show: !hiddenCurvesRef.current.iPeak, stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'I avg', show: !hiddenCurvesRef.current.iAvg, stroke: cIMeas, width: 1.8, points: { show: false } },
      ],
      plugins: [
        makeWheelPlugin(),
        makeCrosshairLabelPlugin([
          {
            seriesIdx: 3,
            scaleKey: 'y',
            color: cIMeas,
            format: (v, u, idx) => {
              const b = builtRef.current;
              const dec = b?.iSpec.decimals ?? 2;
              const unit = b?.iSpec.unit ?? 'nA';
              const pk = u.series[1]?.show !== false ? b?.iData[1]?.[idx] : null;
              if (pk != null && Math.abs(pk - v) > Math.pow(10, -dec) * 2) {
                return `${v.toFixed(dec)} (pk ${pk.toFixed(dec)}) ${unit}`;
              }
              return `${v.toFixed(dec)} ${unit}`;
            },
          },
          {
            seriesIdx: 1,
            scaleKey: 'y',
            color: cHv,
            format: (v, u) => {
              if (u.series[3]?.show !== false) return null;
              const b = builtRef.current;
              const dec = b?.iSpec.decimals ?? 2;
              const unit = b?.iSpec.unit ?? 'nA';
              return `pk ${v.toFixed(dec)} ${unit}`;
            },
          },
        ]),
      ],
      hooks: {
        setSelect: [handleSelectZoom],
        draw: [(u) => drawAnomalyLines(u, true)],
      },
    };

    vEl.innerHTML = '';
    iEl.innerHTML = '';
    const vp = new uPlot(vOpts, built.vData, vEl);
    const ip = new uPlot(iOpts, built.iData, iEl);
    vPlotRef.current = vp;
    iPlotRef.current = ip;

    let bePlot: uPlot | null = null;
    if (showBoardEnv && boardEnvWrapRef.current) {
      const el = boardEnvWrapRef.current;
      el.innerHTML = '';
      bePlot = new uPlot(
        makeTempRhOpts(el, 'boardTemp', 'boardRh', isVpMode ? 'boardVp' : 'boardRh'),
        boardEnvData ?? [[], [], []],
        el,
      );
      boardEnvPlotRef.current = bePlot;
    }

    let eePlot: uPlot | null = null;
    if (showExtEnv && extEnvWrapRef.current) {
      const el = extEnvWrapRef.current;
      el.innerHTML = '';
      eePlot = new uPlot(
        makeTempRhOpts(el, 'extTemp', 'extRh', isVpMode ? 'extVp' : 'extRh'),
        extEnvData ?? [[], [], []],
        el,
      );
      extEnvPlotRef.current = eePlot;
    }

    let epPlot: uPlot | null = null;
    if (showExtPress && extPressWrapRef.current) {
      const el = extPressWrapRef.current;
      el.innerHTML = '';
      const pOpts: uPlot.Options = {
        width: Math.max(280, el.clientWidth),
        height: Math.max(68, el.clientHeight),
        legend: { show: false },
        padding: [8, singleAxisLayout.rightPadding, 2, 0],
        cursor: {
          sync: { key: syncKey.key },
          drag: { x: true, y: false, setScale: false },
        },
        scales: {
          x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
          y: { auto: true, range: makeYRangeFn('extPress') },
        },
        axes: [
          {
            stroke: cAxis,
            font: monoFont,
            grid: { stroke: cGrid, width: 1, dash: [2, 3] },
            ticks: { stroke: cGrid, width: 1, size: 3 },
            values: fmtAxisTime,
            size: 22,
          },
          {
            stroke: cHpa,
            font: monoFont,
            grid: { stroke: cGrid, width: 1 },
            ticks: { show: false },
            size: singleAxisLayout.leftAxisSize,
            values: (_u, vals) => {
            const span = vals.length >= 2 ? Math.abs(vals[vals.length - 1] - vals[0]) : 10;
            const dec = span < 0.5 ? 3 : span < 5 ? 2 : 1;
            return vals.map((v) => v.toFixed(dec));
          },
          },
        ],
        series: [
          {},
          { label: 'Ext Pressure (hPa)', stroke: cHpa, width: 1.75, points: { show: false } },
        ],
        plugins: [
          makeWheelPlugin(),
          makeCrosshairLabelPlugin([
            { seriesIdx: 1, scaleKey: 'y', color: cHpa, format: (v) => `${v.toFixed(1)} hPa` },
          ]),
        ],
        hooks: { setSelect: [handleSelectZoom] },
      };
      epPlot = new uPlot(pOpts, extPressData ?? [[], []], el);
      extPressPlotRef.current = epPlot;
    }

    const initMinSec = windowFromMs.value / 1000;
    const initMaxSec = windowToMs.value / 1000;
    if (initMaxSec > initMinSec) {
      vp.setScale('x', { min: initMinSec, max: initMaxSec });
      ip.setScale('x', { min: initMinSec, max: initMaxSec });
      bePlot?.setScale('x', { min: initMinSec, max: initMaxSec });
      eePlot?.setScale('x', { min: initMinSec, max: initMaxSec });
      epPlot?.setScale('x', { min: initMinSec, max: initMaxSec });
    }

    const resizePlot = (el: HTMLDivElement | null, plot: uPlot | null, minH: number) => {
      if (!el || !plot) return;
      const w = Math.max(240, el.clientWidth);
      const h = Math.max(minH, el.clientHeight);
      if (plot.width !== w || plot.height !== h) {
        plot.setSize({ width: w, height: h });
      }
    };

    const ro = new ResizeObserver(() => {
      resizePlot(vWrapRef.current, vPlotRef.current, 92);
      resizePlot(iWrapRef.current, iPlotRef.current, 92);
      resizePlot(boardEnvWrapRef.current, boardEnvPlotRef.current, 68);
      resizePlot(extEnvWrapRef.current, extEnvPlotRef.current, 68);
      resizePlot(extPressWrapRef.current, extPressPlotRef.current, 68);
    });
    ro.observe(vEl);
    ro.observe(iEl);
    if (boardEnvWrapRef.current) ro.observe(boardEnvWrapRef.current);
    if (extEnvWrapRef.current) ro.observe(extEnvWrapRef.current);
    if (extPressWrapRef.current) ro.observe(extPressWrapRef.current);

    return () => {
      ro.disconnect();
      vp.destroy();
      ip.destroy();
      bePlot?.destroy();
      eePlot?.destroy();
      epPlot?.destroy();
      vPlotRef.current = null;
      iPlotRef.current = null;
      boardEnvPlotRef.current = null;
      extEnvPlotRef.current = null;
      extPressPlotRef.current = null;
    };
  }, [deckMode, currentTheme, ch, board?.boardId, showBoardEnv, showExtEnv, showExtPress, envMoistureMode]);

  // Update uPlot data without remounting (live SSE append & history refresh)
  useEffect(() => {
    if (deckMode !== 'single') return;
    const vp = vPlotRef.current;
    const ip = iPlotRef.current;
    if (!vp || !ip) return;

    const isFreshHistory = prevSeriesRef.current !== matchedSeries;
    prevSeriesRef.current = matchedSeries;

    vp.setData(built.vData, isFreshHistory);
    ip.setData(built.iData, isFreshHistory);

    const minSec = fromMs / 1000;
    const maxSec = toMs / 1000;
    if (maxSec > minSec) {
      vp.setScale('x', { min: minSec, max: maxSec });
      ip.setScale('x', { min: minSec, max: maxSec });
    }
    if (boardEnvPlotRef.current && boardEnvData) {
      boardEnvPlotRef.current.setData(boardEnvData, isFreshHistory);
      if (maxSec > minSec) boardEnvPlotRef.current.setScale('x', { min: minSec, max: maxSec });
    }
    if (extEnvPlotRef.current && extEnvData) {
      extEnvPlotRef.current.setData(extEnvData, isFreshHistory);
      if (maxSec > minSec) extEnvPlotRef.current.setScale('x', { min: minSec, max: maxSec });
    }
    if (extPressPlotRef.current && extPressData) {
      extPressPlotRef.current.setData(extPressData, isFreshHistory);
      if (maxSec > minSec) extPressPlotRef.current.setScale('x', { min: minSec, max: maxSec });
    }
  }, [deckMode, matchedSeries, sData, tickVer, fromMs, toMs, eps, envMoistureMode]);

  // Immediately re-evaluate Y scales when user updates Fixed/Auto Y-axis ranges
  useEffect(() => {
    const refreshY = (plot: uPlot | null) => {
      if (!plot) return;
      plot.setData(plot.data, true);
      const minSec = windowFromMs.value / 1000;
      const maxSec = windowToMs.value / 1000;
      if (maxSec > minSec) {
        plot.setScale('x', { min: minSec, max: maxSec });
      }
    };
    refreshY(vPlotRef.current);
    refreshY(iPlotRef.current);
    refreshY(boardEnvPlotRef.current);
    refreshY(extEnvPlotRef.current);
    refreshY(extPressPlotRef.current);
  }, [yRanges]);

  // Apply per-curve visibility toggles to active 1-CH Detail uPlot instances
  useEffect(() => {
    if (deckMode !== 'single') return;
    const vp = vPlotRef.current;
    if (vp) {
      const showMeas = !hiddenCurves.vMeas;
      const showTarget = !hiddenCurves.vTarget;
      vp.batch(() => {
        vp.setSeries(1, { show: showMeas });
        vp.setSeries(2, { show: showMeas });
        vp.setSeries(3, { show: showTarget });
        vp.setSeries(4, { show: showMeas });
      });
    }
    const ip = iPlotRef.current;
    if (ip) {
      const showPeak = !hiddenCurves.iPeak;
      const showAvg = !hiddenCurves.iAvg;
      ip.batch(() => {
        ip.setSeries(1, { show: showPeak });
        ip.setSeries(2, { show: showPeak });
        ip.setSeries(3, { show: showAvg });
      });
    }
    const be = boardEnvPlotRef.current;
    if (be) {
      be.batch(() => {
        be.setSeries(1, { show: !hiddenCurves.boardTemp });
        be.setSeries(2, { show: !hiddenCurves.boardRh });
      });
    }
    const ee = extEnvPlotRef.current;
    if (ee) {
      ee.batch(() => {
        ee.setSeries(1, { show: !hiddenCurves.extTemp });
        ee.setSeries(2, { show: !hiddenCurves.extRh });
      });
    }
  }, [deckMode, hiddenCurves]);

  // Overview 7-Day Timeline uPlot
  useEffect(() => {
    const ovEl = ovWrapRef.current;
    if (!ovEl) return;
    const ovColors = resolveCssColors({
      '--trace-v-meas': '#38bdf8',
      '--trace-v-band': 'rgba(56, 189, 248, 0.16)',
      '--trace-i-meas': '#f59e0b',
      '--trace-i-band': 'rgba(245, 158, 11, 0.22)',
    });
    const cVMeas = ovColors['--trace-v-meas'];
    const cVBand = ovColors['--trace-v-band'];
    const cIMeas = ovColors['--trace-i-meas'];
    const cIBand = ovColors['--trace-i-band'];

    const pts =
      (matchedOverview?.points && matchedOverview.points.length > 0
        ? matchedOverview.points
        : matchedSeries?.points) ?? [];

    const unitExp =
      matchedOverview?.currentUnitExp ??
      matchedSeries?.currentUnitExp ??
      board?.system.currentUnitExp ??
      -12;
    let maxAbsI = 0;
    for (let i = 0; i < pts.length; i++) {
      const p = pts[i];
      if (skipRamps && isOverviewRampBucket(pts, i)) continue;
      maxAbsI = Math.max(maxAbsI, Math.abs(p.iMinA), Math.abs(p.iMaxA), Math.abs(p.iAvgA));
    }
    const ovISpec = pickCurrentUnit(unitExp, maxAbsI);
    const gapThreshMs = estimateGapThreshMs(pts.map((p) => p.tsMs));

    const ts: number[] = [];
    const iMin: (number | null)[] = [];
    const iMax: (number | null)[] = [];
    const iAvg: (number | null)[] = [];
    const vMin: (number | null)[] = [];
    const vMax: (number | null)[] = [];
    const vAvg: (number | null)[] = [];

    for (let i = 0; i < pts.length; i++) {
      const p = pts[i];
      if (i > 0 && p.tsMs - pts[i - 1].tsMs > gapThreshMs) {
        ts.push((pts[i - 1].tsMs + 1000) / 1000);
        iMin.push(null);
        iMax.push(null);
        iAvg.push(null);
        vMin.push(null);
        vMax.push(null);
        vAvg.push(null);
      }
      const muteI = skipRamps && isOverviewRampBucket(pts, i);
      ts.push(p.tsMs / 1000);
      iMin.push(muteI ? null : p.iMinA * ovISpec.scale);
      iMax.push(muteI ? null : p.iMaxA * ovISpec.scale);
      iAvg.push(muteI ? null : p.iAvgA * ovISpec.scale);
      vMin.push(p.vMin);
      vMax.push(p.vMax);
      vAvg.push(p.vAvg);
    }

    const series: uPlot.Series[] = [{}];
    const data: uPlot.AlignedData = [ts];
    const bands: uPlot.Band[] = [];
    const scales: Record<string, uPlot.Scale> = { x: { time: true } };

    const addTrace = (
      scaleKey: string,
      stroke: string,
      fill: string,
      minArr: (number | null)[],
      maxArr: (number | null)[],
      avgArr: (number | null)[],
    ) => {
      scales[scaleKey] = { auto: true };
      if (timelineAgg === 'minmax') {
        const minIdx = series.length;
        series.push({ scale: scaleKey, stroke: 'transparent', width: 0, points: { show: false } });
        data.push(minArr);
        const maxIdx = series.length;
        series.push({ scale: scaleKey, stroke: 'transparent', width: 0, points: { show: false } });
        data.push(maxArr);
        bands.push({ series: [maxIdx, minIdx], fill });
        series.push({ scale: scaleKey, stroke, width: 1.35, points: { show: false } });
        data.push(avgArr);
      } else {
        const vals = timelineAgg === 'peak' ? maxArr : avgArr;
        series.push({
          scale: scaleKey,
          stroke,
          fill: timelineTrace === 'both' ? undefined : fill,
          width: 1.35,
          points: { show: false },
        });
        data.push(vals);
      }
    };

    if (timelineTrace === 'i' || timelineTrace === 'both') {
      addTrace('yI', cIMeas, cIBand, iMin, iMax, iAvg);
    }
    if (timelineTrace === 'v' || timelineTrace === 'both') {
      addTrace('yV', cVMeas, cVBand, vMin, vMax, vAvg);
    }

    ovEl.innerHTML = '';
    const ovPlot = new uPlot(
      {
        width: Math.max(240, ovEl.clientWidth),
        height: OVERVIEW_TRACK_H,
        legend: { show: false },
        cursor: { show: false },
        padding: [4, 6, 4, 6],
        scales,
        axes: [{ show: false }, { show: false }],
        bands,
        series,
      },
      data,
      ovEl,
    );
    ovPlotRef.current = ovPlot;

    const ro = new ResizeObserver(() => {
      if (ovEl && ovPlotRef.current) {
        const w = Math.max(240, ovEl.clientWidth);
        if (ovPlotRef.current.width !== w) {
          ovPlotRef.current.setSize({ width: w, height: OVERVIEW_TRACK_H });
        }
      }
    });
    ro.observe(ovEl);

    return () => {
      ro.disconnect();
      ovPlot.destroy();
      ovPlotRef.current = null;
    };
  }, [
    matchedOverview,
    matchedSeries,
    currentTheme,
    timelineTrace,
    timelineAgg,
    skipRamps,
    board?.system.currentUnitExp,
  ]);

  // Minimap brush bounds & summary stats calculation
  const ovPts =
    (matchedOverview?.points && matchedOverview.points.length > 0
      ? matchedOverview.points
      : matchedSeries?.points) ?? [];
  const ovMinMs = ovPts.length > 0 ? Math.min(ovPts[0].tsMs, fromMs) : fromMs;
  const ovMaxMs = ovPts.length > 0 ? Math.max(ovPts[ovPts.length - 1].tsMs, toMs) : toMs;
  const ovSpan = Math.max(1000, ovMaxMs - ovMinMs);
  const brushLeftPct = Math.max(0, Math.min(98, ((fromMs - ovMinMs) / ovSpan) * 100));
  const brushWidthPct = Math.max(2, Math.min(100 - brushLeftPct, ((toMs - fromMs) / ovSpan) * 100));

  const ovUnitExp =
    matchedOverview?.currentUnitExp ??
    matchedSeries?.currentUnitExp ??
    board?.system.currentUnitExp ??
    -12;
  const ovVDec = voltageDecimals(
    matchedOverview?.voltageUnitExp ??
      matchedSeries?.voltageUnitExp ??
      board?.system.voltageUnitExp ??
      -3,
  );
  let ovIMaxAbs = 0;
  let ovIMinA = Infinity;
  let ovIMaxA = -Infinity;
  let ovVMin = Infinity;
  let ovVMax = -Infinity;
  const rampTickPcts: number[] = [];
  for (let i = 0; i < ovPts.length; i++) {
    const p = ovPts[i];
    const isRamp = isOverviewRampBucket(ovPts, i);
    if (isRamp) {
      const pct = Math.max(0, Math.min(100, ((p.tsMs - ovMinMs) / ovSpan) * 100));
      if (rampTickPcts.length === 0 || pct - rampTickPcts[rampTickPcts.length - 1] >= 0.4) {
        rampTickPcts.push(pct);
      }
    }
    if (!skipRamps || !isRamp) {
      const loI = timelineAgg === 'peak' ? p.iMaxA : timelineAgg === 'avg' ? p.iAvgA : p.iMinA;
      const hiI = timelineAgg === 'avg' ? p.iAvgA : p.iMaxA;
      if (loI < ovIMinA) ovIMinA = loI;
      if (hiI > ovIMaxA) ovIMaxA = hiI;
      ovIMaxAbs = Math.max(ovIMaxAbs, Math.abs(loI), Math.abs(hiI));
    }

    const loV = timelineAgg === 'peak' ? p.vMax : timelineAgg === 'avg' ? p.vAvg : p.vMin;
    const hiV = timelineAgg === 'avg' ? p.vAvg : p.vMax;
    if (loV < ovVMin) ovVMin = loV;
    if (hiV > ovVMax) ovVMax = hiV;
  }

  // Real 7-day anomalies to plot as clickable pins along the 7-Day Timeline rail
  const ovPins = (ovEps.length > 0 ? ovEps : eps).filter(
    (e) =>
      (e.kind === 'spike' || e.kind === 'fault' || e.kind === 'tracking') &&
      (e.ch < 0 || e.ch === ch) &&
      e.startMs >= ovMinMs &&
      e.startMs <= ovMaxMs,
  );
  const ovSpikeCount = ovPins.filter((e) => e.kind === 'spike').length;
  const ovFaultCount = ovPins.filter((e) => e.kind === 'fault').length;
  const ovISpec = pickCurrentUnit(ovUnitExp, ovIMaxAbs);
  const ovRangeParts: string[] = [];
  if ((timelineTrace === 'i' || timelineTrace === 'both') && Number.isFinite(ovIMinA)) {
    ovRangeParts.push(
      `I: ${(ovIMinA * ovISpec.scale).toFixed(ovISpec.decimals)}–${(ovIMaxA * ovISpec.scale).toFixed(
        ovISpec.decimals,
      )}\u00A0${ovISpec.unit}`,
    );
  }
  if ((timelineTrace === 'v' || timelineTrace === 'both') && Number.isFinite(ovVMin)) {
    ovRangeParts.push(`V: ${ovVMin.toFixed(ovVDec)}–${ovVMax.toFixed(ovVDec)}\u00A0V`);
  }
  const ovRangeText = ovRangeParts.join('  ·  ');

  const aggDescription =
    timelineAgg === 'peak'
      ? 'Bucket peak (max) — preserves brief spikes'
      : timelineAgg === 'avg'
        ? 'Bucket mean (avg) — shows steady-state drift'
        : 'Bucket [min, max] shaded band + mean line';

  const startTimelineDrag = (mode: 'pan' | 'resize-left' | 'resize-right' | 'jump', e: PointerEvent) => {
    e.preventDefault();
    e.stopPropagation();
    const track = (e.currentTarget as HTMLElement).closest('.overview-track') as HTMLDivElement | null;
    if (!track) return;
    const rect = track.getBoundingClientRect();
    const startX = e.clientX;
    const initFrom = fromMs;
    const initTo = toMs;
    const span = Math.max(10_000, initTo - initFrom);
    const minWindowMs = 10_000;

    const clickFrac = Math.max(0, Math.min(1, (startX - rect.left) / rect.width));
    const clickMs = ovMinMs + clickFrac * ovSpan;

    if (mode === 'pan' || mode === 'jump') {
      setIsPanningTimeline(true);
    }

    if (mode === 'jump') {
      let nextFrom = clickMs - span / 2;
      nextFrom = Math.max(ovMinMs, Math.min(ovMaxMs - span, nextFrom));
      setCustomWindow(nextFrom, nextFrom + span, true);
    }

    const onMove = (ev: PointerEvent) => {
      const dx = ev.clientX - startX;
      const dtMs = (dx / rect.width) * ovSpan;
      if (mode === 'resize-left') {
        const nextFrom = Math.max(ovMinMs, Math.min(initTo - minWindowMs, initFrom + dtMs));
        setCustomWindow(nextFrom, initTo, true);
      } else if (mode === 'resize-right') {
        const nextTo = Math.min(ovMaxMs, Math.max(initFrom + minWindowMs, initTo + dtMs));
        setCustomWindow(initFrom, nextTo, true);
      } else {
        const baseFrom = mode === 'pan' ? initFrom : clickMs - span / 2;
        let nextFrom = baseFrom + dtMs;
        nextFrom = Math.max(ovMinMs, Math.min(ovMaxMs - span, nextFrom));
        setCustomWindow(nextFrom, nextFrom + span, true);
      }
    };
    const onUp = () => {
      setIsPanningTimeline(false);
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
    };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
  };

  const onBrushKeyDown = (e: KeyboardEvent) => {
    const span = Math.max(5_000, toMs - fromMs);
    if (e.key === 'ArrowLeft' || e.key === 'ArrowRight') {
      e.preventDefault();
      const step = (e.key === 'ArrowLeft' ? -0.2 : 0.2) * span;
      const nextFrom = Math.max(ovMinMs, Math.min(ovMaxMs - span, fromMs + step));
      setCustomWindow(nextFrom, nextFrom + span, true);
    } else if (e.key === 'Home') {
      e.preventDefault();
      setCustomWindow(ovMinMs, ovMinMs + span, true);
    } else if (e.key === 'End') {
      e.preventDefault();
      resumeLive();
    }
  };

  // Vertical pane drag-resizing between adjacent visible panes
  const startSplitterDrag = (topId: PlotPaneId, botId: PlotPaneId, e: PointerEvent) => {
    e.preventDefault();
    const container = stagePlotsRef.current;
    if (!container) return;
    const totalH = Math.max(240, container.clientHeight);
    const sumWeights = visiblePanes.reduce((acc, id) => acc + weights[id], 0);
    const startY = e.clientY;
    const initTop = weights[topId];
    const initBot = weights[botId];
    const pairSum = initTop + initBot;

    document.body.classList.add('is-resizing-rows');
    const onMove = (ev: PointerEvent) => {
      const dy = ev.clientY - startY;
      const dWeight = (dy / totalH) * sumWeights;
      const nextTop = Math.max(MIN_WEIGHT, Math.min(pairSum - MIN_WEIGHT, initTop + dWeight));
      const nextBot = pairSum - nextTop;
      setWeights((prev) => ({ ...prev, [topId]: nextTop, [botId]: nextBot }));
    };
    const onUp = () => {
      document.body.classList.remove('is-resizing-rows');
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
    };
    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
  };

  const nudgeSplitter = (topId: PlotPaneId, botId: PlotPaneId, delta: number) => {
    setWeights((prev) => {
      const pairSum = prev[topId] + prev[botId];
      const nextTop = Math.max(MIN_WEIGHT, Math.min(pairSum - MIN_WEIGHT, prev[topId] + delta));
      return { ...prev, [topId]: nextTop, [botId]: pairSum - nextTop };
    });
  };

  const peakText =
    built.iPeakTsSec !== null
      ? `${built.iPeakScaled.toFixed(built.iSpec.decimals)}\u00A0${built.iSpec.unit} @ ${formatTimeHms(
          built.iPeakTsSec * 1000,
        )}`
      : '—';

  const renderYControl = (paneId: PlotPaneId, unit1: string, unit2?: string) => {
    const isDual = paneId === 'boardEnv' || paneId === 'extEnv';
    const isVp = isDual && envMoistureMode === 'vp';
    const r1 =
      paneId === 'v'
        ? yRanges.v
        : paneId === 'i'
          ? yRanges.i
          : paneId === 'boardEnv'
            ? yRanges.boardTemp
            : paneId === 'extEnv'
              ? yRanges.extTemp
              : yRanges.extPress;
    const r2 =
      paneId === 'boardEnv'
        ? isVp
          ? yRanges.boardVp
          : yRanges.boardRh
        : paneId === 'extEnv'
          ? isVp
            ? yRanges.extVp
            : yRanges.extRh
          : undefined;
    const fixed1 = isFixedRange(r1);
    const fixed2 = isFixedRange(r2);
    const anyFixed = fixed1 || fixed2;
    const rightSuffix = isVp ? ' hPa' : '%';

    const pillText = !anyFixed
      ? 'Y: Auto'
      : isDual
        ? `Y: ${fixed1 ? `${r1.min}–${r1.max}°` : 'Auto'} / ${fixed2 ? `${r2.min}–${r2.max}${rightSuffix}` : 'Auto'}`
        : `Y: ${r1!.min}–${r1!.max}`;

    return (
      <div class="yaxis-ctrl">
        <button
          type="button"
          class={`yaxis-pill telemetry-num${anyFixed ? ' is-fixed' : ''}${editingYPane === paneId ? ' is-open' : ''}`}
          aria-expanded={editingYPane === paneId}
          title="Configure fixed Y-axis range or reset to Auto"
          onClick={() => openYEditor(paneId)}
        >
          {pillText}
        </button>

        {editingYPane === paneId && (
          <div class="yaxis-popover" role="dialog" aria-label="Configure Y-axis range">
            <div class="yaxis-pop-row">
              <span class="yaxis-pop-label">{isDual ? `T (${unit1})` : unit1}</span>
              <input
                type="number"
                step="any"
                placeholder="Min"
                class="yaxis-input telemetry-num"
                value={yDraftMin}
                onInput={(e) => setYDraftMin((e.currentTarget as HTMLInputElement).value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter') applyYEditor(paneId);
                  if (e.key === 'Escape') setEditingYPane(null);
                }}
              />
              <span class="yaxis-dash">–</span>
              <input
                type="number"
                step="any"
                placeholder="Max"
                class="yaxis-input telemetry-num"
                value={yDraftMax}
                onInput={(e) => setYDraftMax((e.currentTarget as HTMLInputElement).value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter') applyYEditor(paneId);
                  if (e.key === 'Escape') setEditingYPane(null);
                }}
              />
            </div>

            {isDual && (
              <div class="yaxis-pop-row">
                <span class="yaxis-pop-label">{isVp ? `VP (${unit2})` : `RH (${unit2})`}</span>
                <input
                  type="number"
                  step="any"
                  placeholder="Min"
                  class="yaxis-input telemetry-num"
                  value={yDraftMin2}
                  onInput={(e) => setYDraftMin2((e.currentTarget as HTMLInputElement).value)}
                  onKeyDown={(e) => {
                    if (e.key === 'Enter') applyYEditor(paneId);
                    if (e.key === 'Escape') setEditingYPane(null);
                  }}
                />
                <span class="yaxis-dash">–</span>
                <input
                  type="number"
                  step="any"
                  placeholder="Max"
                  class="yaxis-input telemetry-num"
                  value={yDraftMax2}
                  onInput={(e) => setYDraftMax2((e.currentTarget as HTMLInputElement).value)}
                  onKeyDown={(e) => {
                    if (e.key === 'Enter') applyYEditor(paneId);
                    if (e.key === 'Escape') setEditingYPane(null);
                  }}
                />
              </div>
            )}

            <div class="yaxis-pop-actions">
              <button type="button" class="btn-mini" onClick={() => resetYPane(paneId)}>
                Auto
              </button>
              <button type="button" class="btn-apply is-primary" onClick={() => applyYEditor(paneId)}>
                Apply
              </button>
            </div>
          </div>
        )}
      </div>
    );
  };

  const renderPane = (paneId: PlotPaneId) => {
    const flexStyle = { flex: `${weights[paneId]} 1 0px` };
    const multiBoardContext = (snap?.boards.length ?? 0) > 1 || scope.kind === 'group';
    const matchedGroupMember =
      scope.kind === 'group' && board
        ? group?.channels.find((m) => m.boardId === board.boardId && m.ch === ch)
        : undefined;
    const chLabel =
      matchedGroupMember && board
        ? `${matchedGroupMember.alias} · ${board.boardId}:CH${ch}`
        : multiBoardContext && board
          ? `${board.boardId} · CH${ch}`
          : `CH${ch}`;
    const envPrefix = multiBoardContext && board ? `${board.boardId} · ` : '';

    switch (paneId) {
      case 'v':
        return (
          <section
            class="chart-panel chart-panel--v"
            style={flexStyle}
            aria-label={`${chLabel} voltage chart`}
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">{chLabel} Voltage (V)</h2>
              </div>

              <div class="chart-panel-legend">
                {!isLive && (
                  <button type="button" class="btn-resume-live" onClick={resumeLive}>
                    <IconRefresh size={12} />
                    <span>Resume Live</span>
                  </button>
                )}
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.vMeas ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.vMeas}
                  title={hiddenCurves.vMeas ? 'Show measured voltage curve' : 'Hide measured voltage curve'}
                  onClick={() => toggleCurve('vMeas')}
                >
                  <span class="legend-swatch legend-swatch--v" />
                  Meas
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.vTarget ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.vTarget}
                  title={hiddenCurves.vTarget ? 'Show target voltage curve' : 'Hide target voltage curve'}
                  onClick={() => toggleCurve('vTarget')}
                >
                  <span class="legend-swatch legend-swatch--target" />
                  Target
                </button>
                {renderYControl('v', 'V')}
              </div>
            </div>
            <div ref={vWrapRef} class="uplot-host" />
          </section>
        );

      case 'i':
        return (
          <section
            class="chart-panel chart-panel--i"
            style={flexStyle}
            aria-label={`${chLabel} current chart`}
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  {chLabel} {isHvBoard ? 'Leakage Current' : 'Current'} ({built.iSpec.unit})
                </h2>
              </div>

              <div class="chart-panel-legend">
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.iAvg ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.iAvg}
                  title={hiddenCurves.iAvg ? 'Show average current curve' : 'Hide average current curve'}
                  onClick={() => toggleCurve('iAvg')}
                >
                  <span class="legend-swatch legend-swatch--i" />
                  Avg
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle telemetry-num${hiddenCurves.iPeak ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.iPeak}
                  title={hiddenCurves.iPeak ? 'Show peak current envelope' : 'Hide peak current envelope'}
                  onClick={() => toggleCurve('iPeak')}
                >
                  <span class="legend-swatch legend-swatch--peak" />
                  Peak <strong>{peakText}</strong>
                </button>
                {spikeCount > 0 && (
                  <span class="legend-spike-pill telemetry-num">
                    {spikeCount} {spikeCount === 1 ? 'Spike' : 'Spikes'}
                  </span>
                )}
                {renderYControl('i', built.iSpec.unit)}
              </div>
            </div>
            <div ref={iWrapRef} class="uplot-host" />
          </section>
        );

      case 'boardEnv': {
        const isVp = envMoistureMode === 'vp';
        const moistLabel = isVp ? 'VP' : 'RH';
        const moistUnit = isVp ? 'hPa' : '%';
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="On-board environment sensor chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  {envPrefix}On-Board SHT31 (°C / {isVp ? 'VP hPa' : '%RH'})
                </h2>
                {showExtEnvEmptyNotice && extInfo.badge && (
                  <span
                    class="chart-env-inline-status telemetry-num"
                    title={`External BME280 is ${board?.extEnv.statusText || extInfo.badge} with no valid samples in active time window (select a wider window such as 7d to view earlier recordings)`}
                  >
                    <span>Ext BME280</span>
                    <EnvStatusPill badge={extInfo.badge} tone={extInfo.tone} />
                  </span>
                )}
              </div>
              <div class="chart-panel-legend telemetry-num">
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.boardTemp ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.boardTemp}
                  title={hiddenCurves.boardTemp ? 'Show on-board temperature curve' : 'Hide on-board temperature curve'}
                  onClick={() => toggleCurve('boardTemp')}
                >
                  <span class="legend-swatch legend-swatch--temp" />
                  Temp
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.boardRh ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.boardRh}
                  title={
                    hiddenCurves.boardRh
                      ? `Show on-board ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                      : `Hide on-board ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                  }
                  onClick={() => toggleCurve('boardRh')}
                >
                  <span class={`legend-swatch ${isVp ? 'legend-swatch--vp' : 'legend-swatch--rh'}`} />
                  {moistLabel}
                </button>
                <div class="env-moisture-seg" role="group" aria-label="Right axis moisture unit">
                  <button
                    type="button"
                    class={`env-moisture-btn${!isVp ? ' is-active' : ''}`}
                    aria-pressed={!isVp}
                    title="Display Relative Humidity (%RH) on right Y-axis"
                    onClick={() => updateEnvMoistureMode('rh')}
                  >
                    %RH
                  </button>
                  <button
                    type="button"
                    class={`env-moisture-btn${isVp ? ' is-active' : ''}`}
                    aria-pressed={isVp}
                    title="Display Water Vapor Partial Pressure e (hPa) on right Y-axis"
                    onClick={() => updateEnvMoistureMode('vp')}
                  >
                    VP
                  </button>
                </div>
                {renderYControl('boardEnv', '°C', moistUnit)}
              </div>
            </div>
            <div ref={boardEnvWrapRef} class="uplot-host" />
          </section>
        );
      }

      case 'extEnv': {
        const isVp = envMoistureMode === 'vp';
        const moistLabel = isVp ? 'VP' : 'RH';
        const moistUnit = isVp ? 'hPa' : '%';
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="External environment sensor chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  {envPrefix}External BME280 (°C / {isVp ? 'VP hPa' : '%RH'})
                </h2>
                {extInfo.supported && extInfo.badge && (
                  <EnvStatusPill badge={extInfo.badge} tone={extInfo.tone} />
                )}
              </div>
              <div class="chart-panel-legend telemetry-num">
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.extTemp ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.extTemp}
                  title={hiddenCurves.extTemp ? 'Show external temperature curve' : 'Hide external temperature curve'}
                  onClick={() => toggleCurve('extTemp')}
                >
                  <span class="legend-swatch legend-swatch--temp" />
                  Temp
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.extRh ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.extRh}
                  title={
                    hiddenCurves.extRh
                      ? `Show external ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                      : `Hide external ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                  }
                  onClick={() => toggleCurve('extRh')}
                >
                  <span class={`legend-swatch ${isVp ? 'legend-swatch--vp' : 'legend-swatch--rh'}`} />
                  {moistLabel}
                </button>
                <div class="env-moisture-seg" role="group" aria-label="Right axis moisture unit">
                  <button
                    type="button"
                    class={`env-moisture-btn${!isVp ? ' is-active' : ''}`}
                    aria-pressed={!isVp}
                    title="Display Relative Humidity (%RH) on right Y-axis"
                    onClick={() => updateEnvMoistureMode('rh')}
                  >
                    %RH
                  </button>
                  <button
                    type="button"
                    class={`env-moisture-btn${isVp ? ' is-active' : ''}`}
                    aria-pressed={isVp}
                    title="Display Water Vapor Partial Pressure e (hPa) on right Y-axis"
                    onClick={() => updateEnvMoistureMode('vp')}
                  >
                    VP
                  </button>
                </div>
                {renderYControl('extEnv', '°C', moistUnit)}
              </div>
            </div>
            <div ref={extEnvWrapRef} class="uplot-host" />
          </section>
        );
      }

      case 'extPress':
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="External barometric pressure chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">{envPrefix}External Pressure (hPa)</h2>
              </div>
              <div class="chart-panel-legend telemetry-num">
                <span class="legend-item">
                  <span class="legend-swatch legend-swatch--hpa" />
                  hPa
                </span>
                {renderYControl('extPress', 'hPa')}
              </div>
            </div>
            <div ref={extPressWrapRef} class="uplot-host" />
          </section>
        );
    }
  };

  // Helpers for Compare mode (pinned aliases, capability-gated env metrics, and By-Metric overlay traces)
  const resolvePinnedAlias = (ref: ChannelRef): string => {
    const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
    const pch = pb?.channels.find((c) => c.ch === ref.ch);
    for (const g of snap?.groups ?? []) {
      const gm = g.channels.find((m) => m.boardId === ref.boardId && m.ch === ref.ch);
      if (gm && gm.alias.trim()) return gm.alias.trim();
    }
    const rawBoardAlias = (pb?.channelAliases?.[ref.ch] || pch?.name || '').trim();
    if (rawBoardAlias !== '' && rawBoardAlias.toUpperCase() !== `CH${ref.ch}`) {
      return rawBoardAlias;
    }
    return '';
  };

  const uniquePinnedBoards: BoardSnapshot[] = [];
  const seenPinnedBoardIds = new Set<string>();
  for (const ref of pinnedList) {
    if (seenPinnedBoardIds.has(ref.boardId)) continue;
    seenPinnedBoardIds.add(ref.boardId);
    const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
    if (pb) uniquePinnedBoards.push(pb);
  }
  const findBoardEnvPoints = (boardId: string): EnvPoint[] => {
    for (const ref of pinnedList) {
      if (ref.boardId !== boardId) continue;
      const ser = pSeriesMap[channelRefKey(ref.boardId, ref.ch)];
      if (ser && ser.env.length > 0) return ser.env;
    }
    return [];
  };

  const anyPinnedTempRh = uniquePinnedBoards.some((pb) => {
    const c = getBoardEnvCapabilities(pb);
    const envPts = findBoardEnvPoints(pb.boardId);
    return (
      c.hasBoardEnv ||
      c.hasExtEnv ||
      envPts.some((e) => e.extTempC !== null || e.extRhPct !== null)
    );
  });
  const anyPinnedPress = uniquePinnedBoards.some((pb) => {
    const c = getBoardEnvCapabilities(pb);
    const envPts = findBoardEnvPoints(pb.boardId);
    return c.hasExtEnv || envPts.some((e) => e.extPressHpa !== null);
  });

  const renderByMetricPanes = () => {
    const panes: JSX.Element[] = [];

    // Reserve right Y-axis width on all stacked compare panes whenever Current Overlay
    // mixes HV (nA/µA) and LV (mA/A) scales so datetime axes stay vertically aligned.
    const pinnedUnitExps = pinnedList.map((ref) => {
      const key = channelRefKey(ref.boardId, ref.ch);
      const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
      const ser = pSeriesMap[key];
      return ser?.currentUnitExp ?? pb?.system.currentUnitExp ?? -12;
    });
    const reserveMetricRightAxis =
      cmpMetrics.i &&
      pinnedUnitExps.some((e) => e <= -7) &&
      pinnedUnitExps.some((e) => e > -7);

    if (cmpMetrics.v) {
      const vTraces: OverlayTraceDef[] = pinnedList.map((ref, idx) => {
        const key = channelRefKey(ref.boardId, ref.ch);
        const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
        const pch = pb?.channels.find((c) => c.ch === ref.ch);
        const alias = resolvePinnedAlias(ref);
        const label = alias ? `${alias} (${ref.boardId}:CH${ref.ch})` : `${ref.boardId}:CH${ref.ch}`;
        const ser = pSeriesMap[key];
        const pts = (ser?.points ?? []).map((p) => ({ tsMs: p.tsMs, val: p.vAvg }));
        const latestVal = pch ? pch.voltageV : pts.length > 0 ? pts[pts.length - 1].val : null;
        return {
          key: `v:${key}`,
          label,
          color: OVERLAY_PALETTE[idx % OVERLAY_PALETTE.length],
          scaleKey: 'y',
          unit: 'V',
          decimals: voltageDecimals(ser?.voltageUnitExp ?? pb?.system.voltageUnitExp ?? -3),
          points: pts,
          latestVal,
        };
      });
      panes.push(
        <MetricOverlayPane
          key="metric-v"
          title="Voltage Overlay"
          traces={vTraces}
          leftAxisLabel="V"
          leftAxisDecimals={1}
          reserveRightAxis={reserveMetricRightAxis}
          currentTheme={currentTheme}
          fromMs={fromMs}
          toMs={toMs}
          tickVer={tickVer}
        />,
      );
    }

    if (cmpMetrics.i) {
      // Determine whether pinned channels mix HV (nA/µA) and LV (mA/A) current scales
      const chanMeta = pinnedList.map((ref, idx) => {
        const key = channelRefKey(ref.boardId, ref.ch);
        const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
        const pch = pb?.channels.find((c) => c.ch === ref.ch);
        const ser = pSeriesMap[key];
        const unitExp = ser?.currentUnitExp ?? pb?.system.currentUnitExp ?? -12;
        const isHv = unitExp <= -7;
        let maxAbsA = pch ? Math.abs(pch.currentA) : 0;
        for (const p of ser?.points ?? []) {
          const a = Math.abs(p.iAvgA);
          if (a > maxAbsA) maxAbsA = a;
        }
        return { ref, idx, key, pb, pch, ser, unitExp, isHv, maxAbsA };
      });

      const hasHv = chanMeta.some((m) => m.isHv);
      const hasLv = chanMeta.some((m) => !m.isHv);
      const splitDualAxis = hasHv && hasLv;

      let leftSpec: CurrentUnitSpec;
      let rightSpec: CurrentUnitSpec | undefined;

      if (splitDualAxis) {
        let maxHvA = 0;
        let maxLvA = 0;
        for (const m of chanMeta) {
          if (m.isHv) maxHvA = Math.max(maxHvA, m.maxAbsA);
          else maxLvA = Math.max(maxLvA, m.maxAbsA);
        }
        leftSpec = pickCurrentUnit(-10, maxHvA);
        rightSpec = pickCurrentUnit(-3, maxLvA);
      } else {
        let maxA = 0;
        let minExp = 0;
        for (const m of chanMeta) {
          maxA = Math.max(maxA, m.maxAbsA);
          if (m.unitExp < minExp) minExp = m.unitExp;
        }
        leftSpec = pickCurrentUnit(chanMeta.length > 0 ? minExp : -10, maxA);
      }

      const iTraces: OverlayTraceDef[] = chanMeta.map((m) => {
        const alias = resolvePinnedAlias(m.ref);
        const baseLabel = alias
          ? `${alias} (${m.ref.boardId}:CH${m.ref.ch})`
          : `${m.ref.boardId}:CH${m.ref.ch}`;
        const useRight = splitDualAxis && !m.isHv;
        const spec = useRight && rightSpec ? rightSpec : leftSpec;
        const pts = (m.ser?.points ?? []).map((p) => ({
          tsMs: p.tsMs,
          val: p.iAvgA * spec.scale,
        }));
        const latestVal = m.pch
          ? m.pch.currentA * spec.scale
          : pts.length > 0
            ? pts[pts.length - 1].val
            : null;
        return {
          key: `i:${m.key}`,
          label: splitDualAxis ? `${baseLabel} [${useRight ? 'R' : 'L'}]` : baseLabel,
          color: OVERLAY_PALETTE[m.idx % OVERLAY_PALETTE.length],
          scaleKey: useRight ? 'y2' : 'y',
          unit: spec.unit,
          decimals: spec.decimals,
          points: pts,
          latestVal,
        };
      });

      panes.push(
        <MetricOverlayPane
          key="metric-i"
          title="Current Overlay"
          traces={iTraces}
          leftAxisLabel={splitDualAxis ? `HV ${leftSpec.unit}` : leftSpec.unit}
          leftAxisDecimals={leftSpec.decimals}
          rightAxisLabel={rightSpec ? `LV ${rightSpec.unit}` : undefined}
          rightAxisDecimals={rightSpec?.decimals}
          currentTheme={currentTheme}
          fromMs={fromMs}
          toMs={toMs}
          tickVer={tickVer}
        />,
      );
    }

    if (cmpMetrics.temp && anyPinnedTempRh) {
      const tempTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const caps = getBoardEnvCapabilities(pb);
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasExtTemp = caps.hasExtEnv || envPts.some((e) => e.extTempC !== null);
        if (!caps.hasBoardEnv && !hasExtTemp) continue;
        const col = OVERLAY_PALETTE[colorIdx % OVERLAY_PALETTE.length];
        colorIdx += 1;
        if (caps.hasBoardEnv) {
          tempTraces.push({
            key: `temp-sht:${pb.boardId}`,
            label: `${pb.boardId} SHT31`,
            color: col,
            scaleKey: 'y',
            unit: '°C',
            decimals: 1,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: isBoardTempValid(e.boardTempC) ? e.boardTempC : null,
            })),
            latestVal:
              pb.state === 'online' && isBoardTempValid(pb.system.boardTempC)
                ? pb.system.boardTempC
                : null,
          });
        }
        if (hasExtTemp) {
          tempTraces.push({
            key: `temp-bme:${pb.boardId}`,
            label: `${pb.boardId} BME280`,
            color: caps.hasBoardEnv ? OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length] : col,
            dash: caps.hasBoardEnv ? [5, 3] : undefined,
            scaleKey: 'y',
            unit: '°C',
            decimals: 1,
            points: envPts.map((e) => ({ tsMs: e.tsMs, val: e.extTempC })),
            latestVal: isExtEnvLiveFresh(pb) ? pb.extEnv.temperatureC : null,
          });
        }
      }
      if (tempTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-temp"
            title="Temperature Overlay"
            traces={tempTraces}
            leftAxisLabel="°C"
            leftAxisDecimals={1}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (cmpMetrics.rh && anyPinnedTempRh) {
      const rhTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const caps = getBoardEnvCapabilities(pb);
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasExtRh = caps.hasExtEnv || envPts.some((e) => e.extRhPct !== null);
        if (!caps.hasBoardEnv && !hasExtRh) continue;
        const col = OVERLAY_PALETTE[colorIdx % OVERLAY_PALETTE.length];
        colorIdx += 1;
        if (caps.hasBoardEnv) {
          rhTraces.push({
            key: `rh-sht:${pb.boardId}`,
            label: `${pb.boardId} SHT31`,
            color: col,
            scaleKey: 'y',
            unit: '%',
            decimals: 1,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: isBoardRhValid(e.boardRhPct) ? e.boardRhPct : null,
            })),
            latestVal:
              pb.state === 'online' && isBoardRhValid(pb.system.boardHumidityPct)
                ? pb.system.boardHumidityPct
                : null,
          });
        }
        if (hasExtRh) {
          rhTraces.push({
            key: `rh-bme:${pb.boardId}`,
            label: `${pb.boardId} BME280`,
            color: caps.hasBoardEnv ? OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length] : col,
            dash: caps.hasBoardEnv ? [5, 3] : undefined,
            scaleKey: 'y',
            unit: '%',
            decimals: 1,
            points: envPts.map((e) => ({ tsMs: e.tsMs, val: e.extRhPct })),
            latestVal: isExtEnvLiveFresh(pb) ? pb.extEnv.humidityPct : null,
          });
        }
      }
      if (rhTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-rh"
            title="Humidity Overlay"
            traces={rhTraces}
            leftAxisLabel="%RH"
            leftAxisDecimals={1}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (cmpMetrics.vp && anyPinnedTempRh) {
      const vpTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const caps = getBoardEnvCapabilities(pb);
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasExtVp =
          caps.hasExtEnv ||
          envPts.some((e) => computeWaterVaporPressureHpa(e.extTempC, e.extRhPct) !== null);
        if (!caps.hasBoardEnv && !hasExtVp) continue;
        const col = OVERLAY_PALETTE[colorIdx % OVERLAY_PALETTE.length];
        colorIdx += 1;
        if (caps.hasBoardEnv) {
          vpTraces.push({
            key: `vp-sht:${pb.boardId}`,
            label: `${pb.boardId} SHT31`,
            color: col,
            scaleKey: 'y',
            unit: 'hPa',
            decimals: 2,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: computeWaterVaporPressureHpa(e.boardTempC, e.boardRhPct),
            })),
            latestVal:
              pb.state === 'online'
                ? computeWaterVaporPressureHpa(pb.system.boardTempC, pb.system.boardHumidityPct)
                : null,
          });
        }
        if (hasExtVp) {
          vpTraces.push({
            key: `vp-bme:${pb.boardId}`,
            label: `${pb.boardId} BME280`,
            color: caps.hasBoardEnv ? OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length] : col,
            dash: caps.hasBoardEnv ? [5, 3] : undefined,
            scaleKey: 'y',
            unit: 'hPa',
            decimals: 2,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: computeWaterVaporPressureHpa(e.extTempC, e.extRhPct),
            })),
            latestVal: isExtEnvLiveFresh(pb)
              ? computeWaterVaporPressureHpa(pb.extEnv.temperatureC, pb.extEnv.humidityPct)
              : null,
          });
        }
      }
      if (vpTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-vp"
            title="Water Vapor Pressure Overlay"
            traces={vpTraces}
            leftAxisLabel="hPa"
            leftAxisDecimals={2}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (cmpMetrics.press && anyPinnedPress) {
      const pressTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasPress =
          getBoardEnvCapabilities(pb).hasExtEnv || envPts.some((e) => e.extPressHpa !== null);
        if (!hasPress) continue;
        pressTraces.push({
          key: `press-bme:${pb.boardId}`,
          label: `${pb.boardId} BME280`,
          color: OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length],
          scaleKey: 'y',
          unit: 'hPa',
          decimals: 1,
          points: envPts.map((e) => ({ tsMs: e.tsMs, val: e.extPressHpa })),
          latestVal: isExtEnvLiveFresh(pb) ? pb.extEnv.pressureHpa : null,
        });
      }
      if (pressTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-press"
            title="Pressure Overlay"
            traces={pressTraces}
            leftAxisLabel="hPa"
            leftAxisDecimals={1}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (panes.length === 0) {
      return (
        <div class="compare-empty-state">
          <p>No metrics selected for overlay.</p>
          <p class="compare-empty-hint">
            Enable Voltage, Current, or available Environment chips in the toolbar above.
          </p>
        </div>
      );
    }

    return panes;
  };

  // Determine 7-day timeline channel label / selector state
  const focusedKey = board ? channelRefKey(board.boardId, ch) : '';
  const showTimelineChannelSelect = deckMode === 'compare' && pinnedList.length > 1;
  const focusedInPinned = pinnedList.some((p) => channelRefKey(p.boardId, p.ch) === focusedKey);
  const timelineSelectValue = focusedInPinned
    ? focusedKey
    : pinnedList.length > 0
      ? channelRefKey(pinnedList[0].boardId, pinnedList[0].ch)
      : focusedKey;

  return (
    <main
      id="telemetry-main"
      class="chart-stage"
      aria-label="Live and historical telemetry charts"
    >
      {/* Compact Deck Mode & Compare Layout Toolbar */}
      <div class="charts-deck-toolbar" role="toolbar" aria-label="Plot deck mode and comparison options">
        <div class="charts-deck-toolbar-left">
          <div class="seg-group deck-mode-seg" role="group" aria-label="Oscilloscope deck mode">
            <button
              type="button"
              class={`seg-btn${deckMode === 'single' ? ' is-active' : ''}`}
              aria-pressed={deckMode === 'single'}
              onClick={() => setPlotDeckMode('single')}
            >
              1-CH Detail
            </button>
            <button
              type="button"
              class={`seg-btn${deckMode === 'compare' ? ' is-active' : ''}`}
              aria-pressed={deckMode === 'compare'}
              onClick={() => setPlotDeckMode('compare')}
            >
              <span>Compare</span>
              <span class="deck-pin-count telemetry-num">({pinnedList.length})</span>
            </button>
          </div>

          {deckMode === 'compare' && (
            <>
              <div class="seg-group deck-mode-seg" role="group" aria-label="Compare layout mode">
                <button
                  type="button"
                  class={`seg-btn${cmpLayout === 'by-channel' ? ' is-active' : ''}`}
                  aria-pressed={cmpLayout === 'by-channel'}
                  onClick={() => setCompareLayout('by-channel')}
                >
                  By Channel
                </button>
                <button
                  type="button"
                  class={`seg-btn${cmpLayout === 'by-metric' ? ' is-active' : ''}`}
                  aria-pressed={cmpLayout === 'by-metric'}
                  onClick={() => setCompareLayout('by-metric')}
                >
                  By Metric
                </button>
              </div>

              {cmpLayout === 'by-metric' && (
                <div class="metric-chip-group" role="group" aria-label="Overlay metrics">
                  <button
                    type="button"
                    class={`metric-toggle-chip${cmpMetrics.v ? ' is-active' : ''}`}
                    aria-pressed={cmpMetrics.v}
                    onClick={() => toggleCompareMetric('v')}
                  >
                    Voltage (V)
                  </button>
                  <button
                    type="button"
                    class={`metric-toggle-chip${cmpMetrics.i ? ' is-active' : ''}`}
                    aria-pressed={cmpMetrics.i}
                    onClick={() => toggleCompareMetric('i')}
                  >
                    Current (I)
                  </button>
                  {anyPinnedTempRh && (
                    <>
                      <button
                        type="button"
                        class={`metric-toggle-chip${cmpMetrics.temp ? ' is-active' : ''}`}
                        aria-pressed={cmpMetrics.temp}
                        onClick={() => toggleCompareMetric('temp')}
                      >
                        Temp (°C)
                      </button>
                      <button
                        type="button"
                        class={`metric-toggle-chip${cmpMetrics.rh ? ' is-active' : ''}`}
                        aria-pressed={cmpMetrics.rh}
                        onClick={() => toggleCompareMetric('rh')}
                      >
                        Humidity (%RH)
                      </button>
                      <button
                        type="button"
                        class={`metric-toggle-chip${cmpMetrics.vp ? ' is-active' : ''}`}
                        aria-pressed={cmpMetrics.vp}
                        onClick={() => toggleCompareMetric('vp')}
                      >
                        Vapor Press (hPa)
                      </button>
                    </>
                  )}
                  {anyPinnedPress && (
                    <button
                      type="button"
                      class={`metric-toggle-chip${cmpMetrics.press ? ' is-active' : ''}`}
                      aria-pressed={cmpMetrics.press}
                      onClick={() => toggleCompareMetric('press')}
                    >
                      Pressure (hPa)
                    </button>
                  )}
                </div>
              )}
            </>
          )}
        </div>

        {!isLive && (
          <button type="button" class="btn-resume-live" onClick={resumeLive}>
            <IconRefresh size={12} />
            <span>Resume Live</span>
          </button>
        )}
      </div>

      {deckMode === 'compare' ? (
        <div class="compare-panes-stack" aria-label="Pinned correlated multi-channel oscilloscope">
          {pinnedList.length === 0 ? (
            <div class="compare-empty-state">
              <p>No channels pinned for correlated comparison.</p>
              <p class="compare-empty-hint">
                Click the eye icon on any channel in the left rack to pin up to 6 synchronized panes.
              </p>
              <button
                type="button"
                class="btn-apply is-primary"
                onClick={() => setPlotDeckMode('single')}
              >
                Return to 1-CH Detail
              </button>
            </div>
          ) : cmpLayout === 'by-metric' ? (
            renderByMetricPanes()
          ) : (
            pinnedList.map((ref) => {
              const key = channelRefKey(ref.boardId, ref.ch);
              const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
              const resolvedAlias = resolvePinnedAlias(ref);
              return (
                <CompareChannelPane
                  key={key}
                  chanRef={ref}
                  board={pb}
                  alias={resolvedAlias}
                  series={pSeriesMap[key]}
                  isFocused={ref.boardId === selBoardId && ref.ch === ch}
                  currentTheme={currentTheme}
                  fromMs={fromMs}
                  toMs={toMs}
                  tickVer={tickVer}
                />
              );
            })
          )}
        </div>
      ) : (
        <div ref={stagePlotsRef} class="chart-panes-stack">
          {visiblePanes.map((paneId, idx) => (
            <Fragment key={paneId}>
              {idx > 0 && (
                <div
                  class="plot-splitter"
                  role="separator"
                  aria-orientation="horizontal"
                  aria-label={`Resize ${visiblePanes[idx - 1]} and ${paneId} plot panes (double-click to reset)`}
                  tabIndex={0}
                  title="Drag to resize plots · Double-click to reset heights"
                  onPointerDown={(e) => startSplitterDrag(visiblePanes[idx - 1], paneId, e)}
                  onDblClick={() => setWeights(DEFAULT_WEIGHTS)}
                  onKeyDown={(e) => {
                    if (e.key === 'ArrowUp') {
                      e.preventDefault();
                      nudgeSplitter(visiblePanes[idx - 1], paneId, -0.14);
                    } else if (e.key === 'ArrowDown') {
                      e.preventDefault();
                      nudgeSplitter(visiblePanes[idx - 1], paneId, 0.14);
                    } else if (e.key === 'Home') {
                      e.preventDefault();
                      setWeights(DEFAULT_WEIGHTS);
                    }
                  }}
                >
                  <span class="plot-splitter-grip" aria-hidden="true" />
                </div>
              )}
              {renderPane(paneId)}
            </Fragment>
          ))}
          {showExtEnvEmptyNotice && !showBoardEnv && extInfo.badge && (
            <section
              class="chart-env-empty-strip telemetry-num"
              aria-label="External environment sensor status"
            >
              <span>External BME280</span>
              <EnvStatusPill badge={extInfo.badge} tone={extInfo.tone} />
              <span class="chart-env-empty-hint">
                No valid BME280 samples in active window
              </span>
            </section>
          )}
        </div>
      )}

      {/* 7-Day Timeline Navigator */}
      <section class="minimap-bar" aria-label="7-day history timeline navigator">
        <div class="minimap-header">
          <div class="minimap-header-left">
            <span class="minimap-title">7-Day Overview</span>
            {showTimelineChannelSelect ? (
              <select
                class="minimap-ch-select telemetry-num"
                aria-label="Channel traced by 7-day timeline"
                title="Select which pinned channel is traced by the 7-day overview timeline"
                value={timelineSelectValue}
                onChange={(e) => {
                  const val = (e.currentTarget as HTMLSelectElement).value;
                  const sep = val.lastIndexOf(':');
                  if (sep > 0) {
                    const bId = val.slice(0, sep);
                    const chNum = Number.parseInt(val.slice(sep + 1), 10);
                    if (bId && Number.isInteger(chNum)) {
                      selectBoardAndChannel(bId, chNum);
                    }
                  }
                }}
              >
                {pinnedList.map((ref) => {
                  const k = channelRefKey(ref.boardId, ref.ch);
                  const alias = resolvePinnedAlias(ref);
                  return (
                    <option key={k} value={k}>
                      {alias ? `${alias} (${ref.boardId}:CH${ref.ch})` : `${ref.boardId}:CH${ref.ch}`}
                    </option>
                  );
                })}
              </select>
            ) : (
              board && (
                <span class="minimap-ch-badge telemetry-num">
                  · {board.boardId}:CH{ch}
                </span>
              )
            )}
            <span
              class="minimap-tier telemetry-num"
              title={`Main plot query tier: ${
                matchedSeries?.tier === 'rollup_1m' ? '1-minute SQLite rollup' : 'Raw 1-second samples'
              } · ${formatCount(built.totalRawSamples)} samples in active window`}
            >
              {matchedSeries?.tier === 'rollup_1m' ? 'Plot: 1-min rollup' : 'Plot: 1s raw'}
            </span>
            {(ovSpikeCount > 0 || ovFaultCount > 0) && (
              <span
                class={`minimap-anom-pill telemetry-num${ovFaultCount > 0 ? ' is-fault' : ''}`}
                title="Detected steady-state spikes/faults across 7 days (click pins on timeline to zoom)"
              >
                {ovSpikeCount > 0 ? `${ovSpikeCount} spike${ovSpikeCount > 1 ? 's' : ''}` : ''}
                {ovSpikeCount > 0 && ovFaultCount > 0 ? ' · ' : ''}
                {ovFaultCount > 0 ? `${ovFaultCount} fault${ovFaultCount > 1 ? 's' : ''}` : ''}
              </span>
            )}
            <span class="minimap-hint">
              Drag box to pan · Drag edges to resize · Click pin to locate
            </span>
          </div>

          <div class="minimap-controls">
            {ovRangeText && (
              <span class="minimap-range telemetry-num" title={aggDescription}>
                {ovRangeText}
              </span>
            )}

            <button
              type="button"
              class={`minimap-toggle-btn${skipRamps ? ' is-active' : ''}`}
              aria-pressed={skipRamps}
              title="Mute capacitive charging/discharging currents during voltage ramps so steady-state micro-sparks are not squashed"
              onClick={toggleSkipRamps}
            >
              Skip Ramps
            </button>

            <div class="minimap-seg" role="group" aria-label="Timeline trace channel">
              <button
                type="button"
                class={`minimap-seg-btn${timelineTrace === 'i' ? ' is-active is-active--i' : ''}`}
                aria-pressed={timelineTrace === 'i'}
                title="Show Current (I) trace on 7-day timeline"
                onClick={() => updateTimelineTrace('i')}
              >
                I
              </button>
              <button
                type="button"
                class={`minimap-seg-btn${timelineTrace === 'v' ? ' is-active is-active--v' : ''}`}
                aria-pressed={timelineTrace === 'v'}
                title="Show Voltage (V) trace on 7-day timeline"
                onClick={() => updateTimelineTrace('v')}
              >
                V
              </button>
              <button
                type="button"
                class={`minimap-seg-btn${timelineTrace === 'both' ? ' is-active' : ''}`}
                aria-pressed={timelineTrace === 'both'}
                title="Overlay both Current (amber) and Voltage (cyan) on dual axes"
                onClick={() => updateTimelineTrace('both')}
              >
                I+V
              </button>
            </div>

            <div class="minimap-seg" role="group" aria-label="Timeline aggregation method">
              <button
                type="button"
                class={`minimap-seg-btn${timelineAgg === 'peak' ? ' is-active' : ''}`}
                aria-pressed={timelineAgg === 'peak'}
                title="Plot bucket maximum (Peak) so brief micro-sparks remain visible across 7 days"
                onClick={() => updateTimelineAgg('peak')}
              >
                Peak
              </button>
              <button
                type="button"
                class={`minimap-seg-btn${timelineAgg === 'avg' ? ' is-active' : ''}`}
                aria-pressed={timelineAgg === 'avg'}
                title="Plot bucket mean (Avg) to inspect baseline drift"
                onClick={() => updateTimelineAgg('avg')}
              >
                Avg
              </button>
              <button
                type="button"
                class={`minimap-seg-btn${timelineAgg === 'minmax' ? ' is-active' : ''}`}
                aria-pressed={timelineAgg === 'minmax'}
                title="Plot shaded [Min, Max] envelope with mean line"
                onClick={() => updateTimelineAgg('minmax')}
              >
                Min–Max
              </button>
            </div>
          </div>
        </div>

        <div
          class="overview-track"
          tabIndex={0}
          role="slider"
          aria-label="7-day history timeline window (drag selection to pan, drag edges to resize, or use Left and Right arrow keys)"
          aria-valuemin={Math.round(ovMinMs)}
          aria-valuemax={Math.round(ovMaxMs)}
          aria-valuenow={Math.round(fromMs)}
          onPointerDown={(e) => startTimelineDrag('jump', e)}
          onKeyDown={onBrushKeyDown}
        >
          <div ref={ovWrapRef} class="overview-uplot" />
          {skipRamps &&
            rampTickPcts.map((pct, idx) => (
              <span
                key={`ramp-${idx}`}
                class="overview-ramp-tick"
                style={{ left: `${pct.toFixed(2)}%` }}
                title="Voltage ramp transition (capacitive current muted)"
                aria-hidden="true"
              />
            ))}
          {ovPins.map((ep, idx) => {
            const leftPct = Math.max(0.4, Math.min(99.6, ((ep.startMs - ovMinMs) / ovSpan) * 100));
            const label =
              ep.kind === 'spike'
                ? `SPIKE ${formatCurrentValue(ep.peakIA, ovUnitExp)}`
                : ep.kind === 'fault'
                  ? 'FAULT'
                  : `TRACKING ΔV ${ep.maxVErrV.toFixed(1)} V`;
            return (
              <button
                key={`pin-${ep.kind}-${ep.startMs}-${idx}`}
                type="button"
                class={`overview-anom-pin overview-anom-pin--${ep.kind}`}
                style={{ left: `${leftPct.toFixed(2)}%` }}
                title={`${label} · ${formatDateTimeShort(ep.startMs)} — Click to zoom`}
                aria-label={`Jump to ${label} at ${formatDateTimeShort(ep.startMs)}`}
                onPointerDown={(e) => e.stopPropagation()}
                onClick={(e) => {
                  e.stopPropagation();
                  jumpToRange(ep.boardId || board?.boardId || '', ep.ch >= 0 ? ep.ch : ch, ep.startMs, ep.endMs);
                }}
              />
            );
          })}
          <span class="overview-edge-ts overview-edge-ts--left telemetry-num" aria-hidden="true">
            {formatDateTimeShort(ovMinMs)}
          </span>
          <span class="overview-edge-ts overview-edge-ts--right telemetry-num" aria-hidden="true">
            {isLive ? 'Now' : formatDateTimeShort(ovMaxMs)}
          </span>
          <div
            class={`overview-brush${isPanningTimeline ? ' is-panning' : ''}`}
            style={{
              left: `${brushLeftPct}%`,
              width: `${brushWidthPct}%`,
            }}
            title="Drag to pan active time window"
            onPointerDown={(e) => startTimelineDrag('pan', e)}
          >
            <span
              class="overview-grip overview-grip--left"
              title="Drag to resize window start"
              onPointerDown={(e) => startTimelineDrag('resize-left', e)}
            />
            <span
              class="overview-grip overview-grip--right"
              title="Drag to resize window end"
              onPointerDown={(e) => startTimelineDrag('resize-right', e)}
            />
          </div>
        </div>
      </section>
    </main>
  );
}
