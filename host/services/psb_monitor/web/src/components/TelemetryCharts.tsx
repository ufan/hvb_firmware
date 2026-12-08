// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef } from 'preact/hooks';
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

  // Estimate median interval to detect offline outages cleanly
  let gapThreshMs = 15_000;
  if (points.length >= 3) {
    const diffs: number[] = [];
    const step = Math.max(1, Math.floor(points.length / 40));
    for (let i = step; i < points.length; i += step) {
      const dt = points[i].tsMs - points[i - step].tsMs;
      if (dt > 0) diffs.push(dt / step);
    }
    if (diffs.length > 0) {
      diffs.sort((a, b) => a - b);
      const med = diffs[Math.floor(diffs.length / 2)];
      gapThreshMs = Math.max(15_000, med * 4);
    }
  }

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

function buildEnvSeries(env: EnvPoint[]): uPlot.AlignedData {
  const ts: number[] = [];
  const bTemp: (number | null)[] = [];
  const bRh: (number | null)[] = [];
  const ePress: (number | null)[] = [];
  for (const e of env) {
    ts.push(e.tsMs / 1000);
    bTemp.push(e.boardTempC);
    bRh.push(e.boardRhPct);
    ePress.push(e.extPressHpa);
  }
  return [ts, bTemp, bRh, ePress];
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

  const vWrapRef = useRef<HTMLDivElement>(null);
  const iWrapRef = useRef<HTMLDivElement>(null);
  const envWrapRef = useRef<HTMLDivElement>(null);
  const ovWrapRef = useRef<HTMLDivElement>(null);
  const tooltipRef = useRef<HTMLDivElement>(null);

  const vPlotRef = useRef<uPlot | null>(null);
  const iPlotRef = useRef<uPlot | null>(null);
  const envPlotRef = useRef<uPlot | null>(null);
  const ovPlotRef = useRef<uPlot | null>(null);

  const builtRef = useRef<BuiltSeries | null>(null);
  const prevSeriesRef = useRef<typeof sData>(null);
  const epsRef = useRef<SearchEpisode[]>(eps);
  epsRef.current = eps;

  const unitExp = sData?.currentUnitExp ?? board?.system.currentUnitExp ?? -10;
  const isHvBoard = unitExp <= -7;
  const built = buildAlignedSeries(sData?.points ?? [], unitExp);
  builtRef.current = built;

  // Create / recreate uPlot instances when theme, channel, or env visibility changes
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
      const list = epsRef.current;
      ctx.save();
      ctx.beginPath();
      ctx.rect(left, top, width, height);
      ctx.clip();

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
      }

      if (showSpikeBadge && builtRef.current?.iPeakTsSec != null) {
        const peakVal = builtRef.current.iPeakScaled;
        const spec = builtRef.current.iSpec;
        const avg = Math.abs(builtRef.current.lastIAvgScaled ?? 0);
        if (Math.abs(peakVal) > Math.max(5, avg * 4)) {
          const xPx = u.valToPos(builtRef.current.iPeakTsSec, 'x', true);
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

    const vOpts: uPlot.Options = {
      width: Math.max(300, vEl.clientWidth),
      height: Math.max(130, vEl.clientHeight),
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
      width: Math.max(300, iEl.clientWidth),
      height: Math.max(130, iEl.clientHeight),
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

    let epPlot: uPlot | null = null;
    if (envVisible && envWrapRef.current) {
      const eEl = envWrapRef.current;
      eEl.innerHTML = '';
      const eOpts: uPlot.Options = {
        width: Math.max(300, eEl.clientWidth),
        height: Math.max(96, eEl.clientHeight),
        legend: { show: false },
        padding: [6, 16, 2, 0],
        cursor: {
          sync: { key: syncKey.key },
          drag: { x: true, y: false, setScale: false },
        },
        scales: {
          x: { time: true, min: fromMs / 1000, max: toMs / 1000 },
          y: { auto: true },
          hpa: { auto: true },
        },
        axes: [
          {
            stroke: cAxis,
            font: monoFont,
            grid: { stroke: cGrid, width: 1, dash: [2, 3] },
            values: fmtAxisTime,
            size: 20,
          },
          {
            stroke: cAxis,
            font: monoFont,
            grid: { stroke: cGrid, width: 1 },
            ticks: { show: false },
            size: 56,
            values: (_u, vals) => vals.map((v) => v.toFixed(1)),
          },
          {
            side: 1,
            scale: 'hpa',
            stroke: cHpa,
            font: monoFont,
            grid: { show: false },
            ticks: { show: false },
            size: 52,
            values: (_u, vals) => vals.map((v) => v.toFixed(0)),
          },
        ],
        series: [
          {},
          { label: 'Board °C', stroke: cTemp, width: 1.5, points: { show: false } },
          { label: 'Board %RH', stroke: cRh, width: 1.5, points: { show: false } },
          { label: 'Ext hPa', scale: 'hpa', stroke: cHpa, width: 1.25, dash: [4, 3], points: { show: false } },
        ],
        hooks: { setSelect: [handleSelectZoom] },
      };
      epPlot = new uPlot(eOpts, buildEnvSeries(sData?.env ?? []), eEl);
      envPlotRef.current = epPlot;
    }

    const ro = new ResizeObserver(() => {
      if (vEl && vPlotRef.current) {
        const w = Math.max(240, vEl.clientWidth);
        const h = Math.max(110, vEl.clientHeight);
        if (vPlotRef.current.width !== w || vPlotRef.current.height !== h) {
          vPlotRef.current.setSize({ width: w, height: h });
        }
      }
      if (iEl && iPlotRef.current) {
        const w = Math.max(240, iEl.clientWidth);
        const h = Math.max(110, iEl.clientHeight);
        if (iPlotRef.current.width !== w || iPlotRef.current.height !== h) {
          iPlotRef.current.setSize({ width: w, height: h });
        }
      }
      if (envWrapRef.current && envPlotRef.current) {
        const w = Math.max(240, envWrapRef.current.clientWidth);
        const h = Math.max(88, envWrapRef.current.clientHeight);
        if (envPlotRef.current.width !== w || envPlotRef.current.height !== h) {
          envPlotRef.current.setSize({ width: w, height: h });
        }
      }
    });
    ro.observe(vEl);
    ro.observe(iEl);
    if (envWrapRef.current) ro.observe(envWrapRef.current);

    return () => {
      ro.disconnect();
      vp.destroy();
      ip.destroy();
      epPlot?.destroy();
      vPlotRef.current = null;
      iPlotRef.current = null;
      envPlotRef.current = null;
    };
  }, [currentTheme, ch, board?.boardId, envVisible]);

  // Update uPlot data without remounting (live SSE append & history refresh)
  useEffect(() => {
    const vp = vPlotRef.current;
    const ip = iPlotRef.current;
    if (!vp || !ip) return;

    const isFreshHistory = prevSeriesRef.current !== sData;
    prevSeriesRef.current = sData;

    vp.setData(built.vData, isFreshHistory);
    ip.setData(built.iData, isFreshHistory);

    const minSec = fromMs / 1000;
    const maxSec = toMs / 1000;
    if (maxSec > minSec) {
      vp.setScale('x', { min: minSec, max: maxSec });
      ip.setScale('x', { min: minSec, max: maxSec });
    }
    if (envPlotRef.current) {
      envPlotRef.current.setData(buildEnvSeries(sData?.env ?? []), isFreshHistory);
      if (maxSec > minSec) {
        envPlotRef.current.setScale('x', { min: minSec, max: maxSec });
      }
    }
  }, [sData, tickVer, fromMs, toMs, eps]);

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

    const pts = (ovData?.points && ovData.points.length > 0 ? ovData.points : sData?.points) ?? [];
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
        height: 36,
        legend: { show: false },
        cursor: { show: false },
        padding: [4, 6, 4, 6],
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
          ovPlotRef.current.setSize({ width: w, height: 36 });
        }
      }
    });
    ro.observe(ovEl);

    return () => {
      ro.disconnect();
      ovPlot.destroy();
      ovPlotRef.current = null;
    };
  }, [ovData, sData, currentTheme]);

  // Minimap brush bounds calculation
  const ovPts = (ovData?.points && ovData.points.length > 0 ? ovData.points : sData?.points) ?? [];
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

  const peakText =
    built.iPeakTsSec !== null
      ? `${built.iPeakScaled.toFixed(built.iSpec.decimals)}\u00A0${built.iSpec.unit} @ ${formatTimeHms(
          built.iPeakTsSec * 1000,
        )}`
      : '—';

  return (
    <main
      id="telemetry-main"
      class="chart-stage"
      aria-label="Live and historical telemetry charts"
    >
      <div class="tooltip-anchor">
        <div ref={tooltipRef} class="chart-tooltip telemetry-num" style={{ display: 'none' }} />
      </div>

      {/* Voltage Panel */}
      <section class="chart-panel chart-panel--v" aria-label={`Channel ${ch} voltage chart`}>
        <div class="chart-panel-head">
          <div class="chart-panel-title">
            <h2 class="plot-heading">
              CH{ch} Voltage (V) — Synchronized Time-Series
            </h2>
          </div>

          <div class="chart-panel-legend">
            {!isLive && (
              <button
                type="button"
                class="btn-resume-live"
                onClick={resumeLive}
              >
                <IconRefresh size={12} />
                <span>Resume Live</span>
              </button>
            )}
            <button
              type="button"
              class={`btn-env-toggle${envVisible ? ' is-active' : ''}`}
              aria-pressed={envVisible}
              title="Toggle synchronized environment chart (Board SHT31 & Ext BME280)"
              onClick={() => {
                showEnvChart.value = !envVisible;
              }}
            >
              <IconThermo size={12} />
              <span>Env</span>
            </button>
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

      {/* Current Panel */}
      <section class="chart-panel chart-panel--i" aria-label={`Channel ${ch} current chart`}>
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
              Peak <strong class="legend-peak-val">{peakText}</strong>
            </span>
          </div>
        </div>
        <div ref={iWrapRef} class="uplot-host" />
      </section>

      {/* Collapsible Environment Panel */}
      {envVisible && (
        <section class="chart-panel chart-panel--env" aria-label="Environment telemetry chart">
          <div class="chart-panel-head">
            <div class="chart-panel-title">
              <h2 class="plot-heading">
                Environment — Board SHT31 (°C / %RH) &amp; Ext BME280 (hPa)
              </h2>
            </div>
            <div class="chart-panel-legend">
              <span class="legend-item"><span class="legend-swatch legend-swatch--temp" />°C</span>
              <span class="legend-item"><span class="legend-swatch legend-swatch--rh" />%RH</span>
              <span class="legend-item"><span class="legend-swatch legend-swatch--hpa" />hPa</span>
            </div>
          </div>
          <div ref={envWrapRef} class="uplot-host uplot-host--env" />
        </section>
      )}

      {/* Compact Horizontal 7d Brush Minimap Bar */}
      <section class="minimap-bar" aria-label="7-day burn-in overview timeline scrubber">
        <div
          class="minimap-label"
          title={`${sData?.tier === 'rollup_1m' ? 'SQLite 1m rollup' : 'Raw 1 Hz'} · ${formatCount(
            built.totalRawSamples,
          )} samples in active window`}
        >
          <span class="minimap-title">7d Brush</span>
          <span class="minimap-tier telemetry-num">
            {sData?.tier === 'rollup_1m' ? '1m' : '1\u00A0Hz'}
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
