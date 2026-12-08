// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { Fragment } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import uPlot from 'uplot';
import 'uplot/dist/uPlot.min.css';
import {
  activeBoard,
  anomalies,
  liveFollow,
  livePointCounter,
  overviewData,
  resumeLive,
  selectedChannel,
  seriesData,
  setCustomWindow,
  showEnvChart,
  theme,
  timePreset,
  windowFromMs,
  windowToMs,
  PRESET_DURATION_MS,
} from '../store';
import {
  formatCount,
  formatTimeHms,
  pickCurrentUnit,
  type CurrentUnitSpec,
} from '../format';
import { IconRefresh, IconThermo } from '../icons';
import type { EnvPoint, SearchEpisode, SeriesPoint } from '../types';

type PlotPaneId = 'v' | 'i' | 'boardEnv' | 'extEnv' | 'extPress';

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
    ts.push(sec);
    vMax.push(p.vMax);
    vMin.push(p.vMin);
    vTarget.push(p.targetV);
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
  }

  const last = points.length > 0 ? points[points.length - 1] : null;
  return {
    vData: [ts, vMax, vMin, vTarget, vAvg],
    iData: [ts, iMax, iMin, iAvg],
    iSpec,
    iPeakScaled,
    iPeakTsSec,
    lastVAvg: last ? last.vAvg : null,
    lastVTarget: last ? last.targetV : null,
    lastIAvgScaled: last ? last.iAvgA * iSpec.scale : null,
    totalRawSamples,
  };
}

function buildBoardEnvSeries(env: EnvPoint[]): uPlot.AlignedData {
  const gapThreshMs = estimateGapThreshMs(env.map((e) => e.tsMs));
  const ts: number[] = [];
  const bTemp: (number | null)[] = [];
  const bRh: (number | null)[] = [];
  for (let i = 0; i < env.length; i++) {
    const e = env[i];
    if (i > 0 && e.tsMs - env[i - 1].tsMs > gapThreshMs) {
      ts.push((env[i - 1].tsMs + 1000) / 1000);
      bTemp.push(null);
      bRh.push(null);
    }
    ts.push(e.tsMs / 1000);
    bTemp.push(e.boardTempC > -100 && e.boardTempC < 150 ? e.boardTempC : null);
    bRh.push(e.boardRhPct >= 0 && e.boardRhPct <= 100 ? e.boardRhPct : null);
  }
  return [ts, bTemp, bRh];
}

function buildExtEnvSeries(env: EnvPoint[]): uPlot.AlignedData {
  const gapThreshMs = estimateGapThreshMs(env.map((e) => e.tsMs));
  const ts: number[] = [];
  const eTemp: (number | null)[] = [];
  const eRh: (number | null)[] = [];
  for (let i = 0; i < env.length; i++) {
    const e = env[i];
    if (i > 0 && e.tsMs - env[i - 1].tsMs > gapThreshMs) {
      ts.push((env[i - 1].tsMs + 1000) / 1000);
      eTemp.push(null);
      eRh.push(null);
    }
    ts.push(e.tsMs / 1000);
    eTemp.push(e.extTempC);
    eRh.push(e.extRhPct);
  }
  return [ts, eTemp, eRh];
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

export function TelemetryCharts() {
  const board = activeBoard.value;
  const ch = selectedChannel.value;
  const sData = seriesData.value;
  const ovData = overviewData.value;
  const eps = anomalies.value;
  const isLive = liveFollow.value;
  const envVisible = showEnvChart.value;
  const currentTheme = theme.value;
  const fromMs = windowFromMs.value;
  const toMs = windowToMs.value;
  const tickVer = livePointCounter.value;

  const [weights, setWeights] = useState<Record<PlotPaneId, number>>(DEFAULT_WEIGHTS);

  const stagePlotsRef = useRef<HTMLDivElement>(null);
  const vWrapRef = useRef<HTMLDivElement>(null);
  const iWrapRef = useRef<HTMLDivElement>(null);
  const boardEnvWrapRef = useRef<HTMLDivElement>(null);
  const extEnvWrapRef = useRef<HTMLDivElement>(null);
  const extPressWrapRef = useRef<HTMLDivElement>(null);
  const ovWrapRef = useRef<HTMLDivElement>(null);
  const tooltipRef = useRef<HTMLDivElement>(null);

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

  const hasBoardEnv =
    (board
      ? (board.system.sysCapFlags & 0x01) !== 0 ||
        board.system.boardTempRaw !== 0 ||
        board.system.boardHumidityRaw !== 0
      : false) ||
    envPoints.some((e) => e.boardTempC !== 0 || e.boardRhPct !== 0);

  const hasExtTempRh =
    Boolean(
      board?.extEnv.valid &&
        (board.extEnv.temperatureC !== null || board.extEnv.humidityPct !== null),
    ) || envPoints.some((e) => e.extTempC !== null || e.extRhPct !== null);

  const hasExtPress =
    Boolean(board?.extEnv.valid && board.extEnv.pressureHpa !== null) ||
    envPoints.some((e) => e.extPressHpa !== null);

  const showBoardEnv = envVisible && hasBoardEnv;
  const showExtEnv = envVisible && hasExtTempRh;
  const showExtPress = envVisible && hasExtPress;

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

  const unitExp = matchedSeries?.currentUnitExp ?? board?.system.currentUnitExp ?? -10;
  const isHvBoard = unitExp <= -7;
  const built = buildAlignedSeries(matchedSeries?.points ?? [], unitExp);
  builtRef.current = built;

  const boardEnvData = showBoardEnv ? buildBoardEnvSeries(envPoints) : null;
  const extEnvData = showExtEnv ? buildExtEnvSeries(envPoints) : null;
  const extPressData = showExtPress ? buildExtPressSeries(envPoints) : null;

  // Create / recreate uPlot instances when theme, channel, board, or visible env panes change
  useEffect(() => {
    const vEl = vWrapRef.current;
    const iEl = iWrapRef.current;
    if (!vEl || !iEl) return;

    const syncKey = uPlot.sync('psb-telemetry');
    const colors = resolveCssColors({
      '--trace-v-meas': '#38bdf8',
      '--trace-v-band': 'rgba(56, 189, 248, 0.16)',
      '--trace-v-target': '#64748b',
      '--trace-i-meas': '#c084fc',
      '--trace-i-band': 'rgba(192, 132, 252, 0.20)',
      '--trace-i-peak-line': 'rgba(192, 132, 252, 0.58)',
      '--chart-grid': '#1e293b',
      '--chart-axis': '#94a3b8',
      '--state-hv-fg': '#fb923c',
      '--state-fault-fg': '#fb7185',
      '--trace-env-temp': '#fbbf24',
      '--trace-env-rh': '#2dd4bf',
      '--trace-env-hpa': '#818cf8',
      '--bg-panel': '#0f1623',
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
        const xSec = ep.startMs / 1000;
        const xPx = u.valToPos(xSec, 'x', true);
        if (xPx < left || xPx > left + width) continue;
        ctx.strokeStyle = ep.kind === 'fault' ? cFault : cHv;
        ctx.lineWidth = 1.1 * devicePixelRatio;
        ctx.setLineDash([3 * devicePixelRatio, 3 * devicePixelRatio]);
        ctx.beginPath();
        ctx.moveTo(xPx, top);
        ctx.lineTo(xPx, top + height);
        ctx.stroke();

        if (ep.kind === 'spike' && (!topSpike || Math.abs(ep.peakIA) > Math.abs(topSpike.peakIA))) {
          topSpike = ep;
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

    const updateTooltip = (u: uPlot) => {
      const tip = tooltipRef.current;
      if (!tip) return;
      const idx = u.cursor.idx;
      const b = builtRef.current;
      if (idx == null || !b || !b.vData[0] || idx >= b.vData[0].length) {
        tip.style.display = 'none';
        return;
      }
      const tsSec = b.vData[0][idx];
      const vA = b.vData[4][idx];
      const vT = b.vData[3][idx];
      const iA = b.iData[3][idx];
      const iMx = b.iData[1][idx];
      if (tsSec == null || (vA == null && iA == null)) {
        tip.style.display = 'none';
        return;
      }
      tip.style.display = 'block';
      tip.innerHTML =
        `<div class="tip-time">${formatTimeHms(tsSec * 1000)} · CH${ch}</div>` +
        `<div class="tip-row"><span>V meas</span><strong style="color:${cVMeas}">${vA != null ? vA.toFixed(2) + ' V' : '—'}</strong></div>` +
        `<div class="tip-row"><span>V set</span><span>${vT != null ? vT.toFixed(2) + ' V' : '—'}</span></div>` +
        `<div class="tip-row"><span>I avg</span><strong style="color:${cIMeas}">${iA != null ? iA.toFixed(b.iSpec.decimals) + ' ' + b.iSpec.unit : '—'}</strong></div>` +
        `<div class="tip-row"><span>I peak</span><span style="color:${cHv}">${iMx != null ? iMx.toFixed(b.iSpec.decimals) + ' ' + b.iSpec.unit : '—'}</span></div>`;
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

    const makeTempRhOpts = (el: HTMLDivElement): uPlot.Options => ({
      width: Math.max(280, el.clientWidth),
      height: Math.max(96, el.clientHeight),
      legend: { show: false },
      padding: [8, 12, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
      },
      scales: {
        x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
        temp: { auto: true },
        rh: { auto: true },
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
          size: 56,
          values: (_u, vals) => vals.map((v) => `${v.toFixed(1)}°`),
        },
        {
          side: 1,
          scale: 'rh',
          stroke: cRh,
          font: monoFont,
          grid: { show: false },
          ticks: { show: false },
          size: 48,
          values: (_u, vals) => vals.map((v) => `${v.toFixed(0)}%`),
        },
      ],
      series: [
        {},
        { label: 'Temp °C', scale: 'temp', stroke: cTemp, width: 1.6, points: { show: false } },
        { label: 'Humidity %RH', scale: 'rh', stroke: cRh, width: 1.6, points: { show: false } },
      ],
      plugins: [makeWheelPlugin()],
      hooks: { setSelect: [handleSelectZoom] },
    });

    const vOpts: uPlot.Options = {
      width: Math.max(280, vEl.clientWidth),
      height: Math.max(100, vEl.clientHeight),
      legend: { show: false },
      padding: [8, 16, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
        points: { size: 7, fill: cVMeas, stroke: cPanel, width: 1.5 },
      },
      scales: {
        x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
        y: { auto: true },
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
          size: 56,
          values: (_u, vals) => vals.map((v) => v.toFixed(1)),
        },
      ],
      bands: [{ series: [1, 2], fill: cVBand }],
      series: [
        {},
        { label: 'V max', stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'V min', stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'V set', stroke: cVTarget, width: 1.2, dash: [5, 4], points: { show: false } },
        { label: 'V avg', stroke: cVMeas, width: 1.8, points: { show: false } },
      ],
      plugins: [makeWheelPlugin()],
      hooks: {
        setSelect: [handleSelectZoom],
        setCursor: [updateTooltip],
        draw: [(u) => drawAnomalyLines(u, false)],
      },
    };

    const iOpts: uPlot.Options = {
      width: Math.max(280, iEl.clientWidth),
      height: Math.max(100, iEl.clientHeight),
      legend: { show: false },
      padding: [8, 16, 2, 0],
      cursor: {
        sync: { key: syncKey.key },
        drag: { x: true, y: false, setScale: false },
        points: { size: 7, fill: cIMeas, stroke: cPanel, width: 1.5 },
      },
      scales: {
        x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
        y: { auto: true },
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
          size: 56,
          values: (_u, vals) => vals.map((v) => v.toFixed(builtRef.current?.iSpec.decimals ?? 2)),
        },
      ],
      bands: [{ series: [1, 2], fill: cIBand }],
      series: [
        {},
        { label: 'I max', stroke: cIPeakLine, width: 1.1, points: { show: false } },
        { label: 'I min', stroke: 'transparent', width: 0, points: { show: false } },
        { label: 'I avg', stroke: cIMeas, width: 1.8, points: { show: false } },
      ],
      plugins: [makeWheelPlugin()],
      hooks: {
        setSelect: [handleSelectZoom],
        setCursor: [updateTooltip],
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
      bePlot = new uPlot(makeTempRhOpts(el), boardEnvData ?? [[], [], []], el);
      boardEnvPlotRef.current = bePlot;
    }

    let eePlot: uPlot | null = null;
    if (showExtEnv && extEnvWrapRef.current) {
      const el = extEnvWrapRef.current;
      el.innerHTML = '';
      eePlot = new uPlot(makeTempRhOpts(el), extEnvData ?? [[], [], []], el);
      extEnvPlotRef.current = eePlot;
    }

    let epPlot: uPlot | null = null;
    if (showExtPress && extPressWrapRef.current) {
      const el = extPressWrapRef.current;
      el.innerHTML = '';
      const pOpts: uPlot.Options = {
        width: Math.max(280, el.clientWidth),
        height: Math.max(96, el.clientHeight),
        legend: { show: false },
        padding: [8, 16, 2, 0],
        cursor: {
          sync: { key: syncKey.key },
          drag: { x: true, y: false, setScale: false },
        },
        scales: {
          x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
          y: { auto: true },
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
            size: 62,
            values: (_u, vals) => vals.map((v) => v.toFixed(1)),
          },
        ],
        series: [
          {},
          { label: 'Ext Pressure (hPa)', stroke: cHpa, width: 1.75, points: { show: false } },
        ],
        plugins: [makeWheelPlugin()],
        hooks: { setSelect: [handleSelectZoom] },
      };
      epPlot = new uPlot(pOpts, extPressData ?? [[], []], el);
      extPressPlotRef.current = epPlot;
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
      resizePlot(boardEnvWrapRef.current, boardEnvPlotRef.current, 88);
      resizePlot(extEnvWrapRef.current, extEnvPlotRef.current, 88);
      resizePlot(extPressWrapRef.current, extPressPlotRef.current, 88);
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
  }, [currentTheme, ch, board?.boardId, showBoardEnv, showExtEnv, showExtPress]);

  // Update uPlot data without remounting (live SSE append & history refresh)
  useEffect(() => {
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
  }, [matchedSeries, sData, tickVer, fromMs, toMs, eps]);

  // Overview minimap uPlot
  useEffect(() => {
    const ovEl = ovWrapRef.current;
    if (!ovEl) return;
    const ovColors = resolveCssColors({
      '--trace-v-meas': '#38bdf8',
      '--trace-v-band': 'rgba(56, 189, 248, 0.14)',
    });
    const cVMeas = ovColors['--trace-v-meas'];
    const cVBand = ovColors['--trace-v-band'];

    const pts =
      (matchedOverview?.points && matchedOverview.points.length > 0
        ? matchedOverview.points
        : matchedSeries?.points) ?? [];
    const ts: number[] = [];
    const vals: number[] = [];
    for (const p of pts) {
      ts.push(p.tsMs / 1000);
      vals.push(p.vAvg);
    }

    ovEl.innerHTML = '';
    const ovPlot = new uPlot(
      {
        width: Math.max(240, ovEl.clientWidth),
        height: 32,
        legend: { show: false },
        cursor: { show: false },
        padding: [3, 6, 3, 6],
        scales: { x: { time: true }, y: { auto: true } },
        axes: [{ show: false }, { show: false }],
        series: [
          {},
          { stroke: cVMeas, fill: cVBand, width: 1.25, points: { show: false } },
        ],
      },
      [ts, vals],
      ovEl,
    );
    ovPlotRef.current = ovPlot;

    const ro = new ResizeObserver(() => {
      if (ovEl && ovPlotRef.current) {
        const w = Math.max(240, ovEl.clientWidth);
        if (ovPlotRef.current.width !== w) {
          ovPlotRef.current.setSize({ width: w, height: 32 });
        }
      }
    });
    ro.observe(ovEl);

    return () => {
      ro.disconnect();
      ovPlot.destroy();
      ovPlotRef.current = null;
    };
  }, [matchedOverview, matchedSeries, currentTheme]);

  // Minimap brush bounds calculation
  const ovPts =
    (matchedOverview?.points && matchedOverview.points.length > 0
      ? matchedOverview.points
      : matchedSeries?.points) ?? [];
  const ovMinMs = ovPts.length > 0 ? Math.min(ovPts[0].tsMs, fromMs) : fromMs;
  const ovMaxMs = ovPts.length > 0 ? Math.max(ovPts[ovPts.length - 1].tsMs, toMs) : toMs;
  const ovSpan = Math.max(1000, ovMaxMs - ovMinMs);
  const brushLeftPct = Math.max(0, Math.min(98, ((fromMs - ovMinMs) / ovSpan) * 100));
  const brushWidthPct = Math.max(2, Math.min(100 - brushLeftPct, ((toMs - fromMs) / ovSpan) * 100));

  const onBrushPointerDown = (e: PointerEvent) => {
    const track = e.currentTarget as HTMLDivElement;
    const rect = track.getBoundingClientRect();
    const startX = e.clientX;
    const initFrom = fromMs;
    const initTo = toMs;
    const span = initTo - initFrom;

    const clickFrac = (startX - rect.left) / rect.width;
    const clickMs = ovMinMs + clickFrac * ovSpan;
    const insideBrush = clickMs >= initFrom && clickMs <= initTo;

    const onMove = (ev: PointerEvent) => {
      const dx = ev.clientX - startX;
      const dtMs = (dx / rect.width) * ovSpan;
      let nextFrom = insideBrush ? initFrom + dtMs : clickMs - span / 2 + dtMs;
      nextFrom = Math.max(ovMinMs, Math.min(ovMaxMs - span, nextFrom));
      setCustomWindow(nextFrom, nextFrom + span, true);
    };
    const onUp = () => {
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
    };
    if (!insideBrush) {
      let nextFrom = clickMs - span / 2;
      nextFrom = Math.max(ovMinMs, Math.min(ovMaxMs - span, nextFrom));
      setCustomWindow(nextFrom, nextFrom + span, true);
    }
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

  const lastEnv = envPoints.length > 0 ? envPoints[envPoints.length - 1] : null;
  const boardTempNow = board ? board.system.boardTempC : lastEnv?.boardTempC ?? null;
  const boardRhNow = board ? board.system.boardHumidityPct : lastEnv?.boardRhPct ?? null;
  const extTempNow = board?.extEnv.valid ? board.extEnv.temperatureC : lastEnv?.extTempC ?? null;
  const extRhNow = board?.extEnv.valid ? board.extEnv.humidityPct : lastEnv?.extRhPct ?? null;
  const extPressNow = board?.extEnv.valid ? board.extEnv.pressureHpa : lastEnv?.extPressHpa ?? null;

  const renderPane = (paneId: PlotPaneId) => {
    const flexStyle = { flex: `${weights[paneId]} 1 0px` };
    switch (paneId) {
      case 'v':
        return (
          <section
            class="chart-panel chart-panel--v"
            style={flexStyle}
            aria-label={`Channel ${ch} voltage chart`}
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  CH{ch} Voltage (V) — Synchronized Time-Series
                </h2>
              </div>

              <div class="chart-panel-legend">
                {!isLive && (
                  <button type="button" class="btn-resume-live" onClick={resumeLive}>
                    <IconRefresh size={12} />
                    <span>Resume Live</span>
                  </button>
                )}
                {(hasBoardEnv || hasExtTempRh || hasExtPress) && (
                  <button
                    type="button"
                    class={`btn-env-toggle${envVisible ? ' is-active' : ''}`}
                    aria-pressed={envVisible}
                    title="Show or hide synchronized environment sensor charts"
                    onClick={() => {
                      showEnvChart.value = !envVisible;
                    }}
                  >
                    <IconThermo size={12} />
                    <span>Env</span>
                  </button>
                )}
                <span class="legend-item telemetry-num">
                  <span class="legend-swatch legend-swatch--v" />
                  Meas{' '}
                  <strong class="legend-v-val">
                    {built.lastVAvg !== null ? `${built.lastVAvg.toFixed(2)}\u00A0V` : '—'}
                  </strong>
                </span>
                <span class="legend-item telemetry-num">
                  <span class="legend-swatch legend-swatch--target" />
                  Target{' '}
                  <strong>
                    {built.lastVTarget !== null ? `${built.lastVTarget.toFixed(1)}\u00A0V` : '—'}
                  </strong>
                </span>
                <span class="legend-item telemetry-num">
                  Window{' '}
                  <strong>
                    {fmtHm(fromMs)} – {fmtHm(toMs)}
                  </strong>
                </span>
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
            aria-label={`Channel ${ch} current chart`}
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  CH{ch} {isHvBoard ? 'Leakage Current' : 'Current'} ({built.iSpec.unit}) — Min–Max Spark Envelope
                </h2>
              </div>

              <div class="chart-panel-legend">
                <span class="legend-item telemetry-num">
                  <span class="legend-swatch legend-swatch--i" />
                  Avg{' '}
                  <strong class="legend-i-val">
                    {built.lastIAvgScaled !== null
                      ? `${built.lastIAvgScaled.toFixed(built.iSpec.decimals)}\u00A0${built.iSpec.unit}`
                      : '—'}
                  </strong>
                </span>
                <span class="legend-item telemetry-num">
                  <span class="legend-swatch legend-swatch--peak" />
                  Peak <strong>{peakText}</strong>
                </span>
                {spikeCount > 0 && (
                  <span class="legend-spike-pill telemetry-num">
                    {spikeCount} {spikeCount === 1 ? 'Spike' : 'Spikes'}
                  </span>
                )}
              </div>
            </div>
            <div ref={iWrapRef} class="uplot-host" />
          </section>
        );

      case 'boardEnv':
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="On-board environment sensor chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">On-Board Environment — SHT31 (°C &amp; %RH)</h2>
              </div>
              <div class="chart-panel-legend telemetry-num">
                <span class="legend-item">
                  <span class="legend-swatch legend-swatch--temp" />
                  Temp <strong>{boardTempNow !== null ? `${boardTempNow.toFixed(1)}\u00A0°C` : '—'}</strong>
                </span>
                <span class="legend-item">
                  <span class="legend-swatch legend-swatch--rh" />
                  RH <strong>{boardRhNow !== null ? `${boardRhNow.toFixed(1)}%` : '—'}</strong>
                </span>
              </div>
            </div>
            <div ref={boardEnvWrapRef} class="uplot-host" />
          </section>
        );

      case 'extEnv':
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="External environment sensor chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">External Environment — BME280 (°C &amp; %RH)</h2>
              </div>
              <div class="chart-panel-legend telemetry-num">
                <span class="legend-item">
                  <span class="legend-swatch legend-swatch--temp" />
                  Temp <strong>{extTempNow !== null ? `${extTempNow.toFixed(1)}\u00A0°C` : '—'}</strong>
                </span>
                <span class="legend-item">
                  <span class="legend-swatch legend-swatch--rh" />
                  RH <strong>{extRhNow !== null ? `${extRhNow.toFixed(1)}%` : '—'}</strong>
                </span>
              </div>
            </div>
            <div ref={extEnvWrapRef} class="uplot-host" />
          </section>
        );

      case 'extPress':
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="External barometric pressure chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">External Barometric Pressure — BME280 (hPa)</h2>
              </div>
              <div class="chart-panel-legend telemetry-num">
                <span class="legend-item">
                  <span class="legend-swatch legend-swatch--hpa" />
                  Pressure{' '}
                  <strong>{extPressNow !== null ? `${extPressNow.toFixed(1)}\u00A0hPa` : '—'}</strong>
                </span>
              </div>
            </div>
            <div ref={extPressWrapRef} class="uplot-host" />
          </section>
        );
    }
  };

  return (
    <main
      id="telemetry-main"
      class="chart-stage"
      aria-label="Live and historical telemetry charts"
    >
      <div class="tooltip-anchor">
        <div ref={tooltipRef} class="chart-tooltip telemetry-num" style={{ display: 'none' }} />
      </div>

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
      </div>

      {/* Compact Horizontal 7d Brush Minimap Bar */}
      <section class="minimap-bar" aria-label="7-day burn-in overview timeline scrubber">
        <div
          class="minimap-label"
          title={`${matchedSeries?.tier === 'rollup_1m' ? 'SQLite 1m rollup' : 'Raw 1 Hz'} · ${formatCount(
            built.totalRawSamples,
          )} samples in active window`}
        >
          <span class="minimap-title">7d Brush</span>
          <span class="minimap-tier telemetry-num">
            {matchedSeries?.tier === 'rollup_1m' ? '1m' : '1\u00A0Hz'}
          </span>
        </div>

        <div
          class="overview-track"
          tabIndex={0}
          role="slider"
          aria-label="7-day overview timeline window scrubber (use Left and Right arrow keys to pan)"
          aria-valuemin={Math.round(ovMinMs)}
          aria-valuemax={Math.round(ovMaxMs)}
          aria-valuenow={Math.round(fromMs)}
          onPointerDown={onBrushPointerDown}
          onKeyDown={onBrushKeyDown}
        >
          <div ref={ovWrapRef} class="overview-uplot" />
          <div
            class="overview-brush"
            style={{
              left: `${brushLeftPct}%`,
              width: `${brushWidthPct}%`,
            }}
          >
            <span class="overview-grip overview-grip--left" aria-hidden="true" />
            <span class="overview-grip overview-grip--right" aria-hidden="true" />
          </div>
        </div>
      </section>
    </main>
  );
}
