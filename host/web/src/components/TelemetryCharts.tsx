// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { Fragment } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import uPlot from 'uplot';
import 'uplot/dist/uPlot.min.css';
import {
  activeBoard,
  activeGroup,
  activeScope,
  anomalies,
  compareLayout,
  compareMetrics,
  liveFollow,
  livePointCounter,
  overviewAnomalies,
  overviewData,
  pinnedChannels,
  pinnedSeriesMap,
  plotDeckMode,
  resumeLive,
  selectedBoardId,
  selectedChannel,
  seriesData,
  setCompareLayout,
  setPlotDeckMode,
  showEnvChart,
  snapshot,
  theme,
  toggleCompareMetric,
  windowFromMs,
  windowToMs,
} from '../store';
import {
  computePlotHorizontalInsets,
  formatTimeHms,
  getBoardEnvCapabilities,
  getExtEnvDisplayInfo,
  isBoardRhValid,
  isBoardTempValid,
  isExtEnvLiveFresh,
  voltageDecimals,
} from '../format';
import { EnvStatusPill } from './StatusBar';
import { IconRefresh } from '../icons';
import type { EnvPoint, SearchEpisode } from '../types';
import { CompareDeckView, hasPinnedEnvCapabilities } from './charts/CompareDeckView';
import { DetailPaneCard } from './charts/DetailPaneCard';
import { TimelineOverviewBar } from './charts/TimelineOverviewBar';
import { YAxisRangeControl } from './charts/YAxisRangeControl';
import {
  DEFAULT_WEIGHTS,
  MIN_WEIGHT,
  buildAlignedSeries,
  buildBoardEnvSeries,
  buildExtEnvSeries,
  buildExtPressSeries,
  fmtAxisTime,
  isFixedRange,
  loadEnvMoistureMode,
  loadYRanges,
  type BuiltSeries,
  type EnvMoistureMode,
  type PlotPaneId,
  type SingleCurveKey,
  type YAxisRange,
  type YAxisRanges,
  type YRangeKey,
} from './charts/chart_series';
import {
  MONO_PLOT_FONT,
  drawChannelAnomalyOverlay,
  handleUplotSelectZoom,
  makeCrosshairLabelPlugin,
  makeUplotWheelZoomPlugin,
  resolveCssColors,
} from './charts/uplot_helpers';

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


  const stagePlotsRef = useRef<HTMLDivElement>(null);
  const vWrapRef = useRef<HTMLDivElement>(null);
  const iWrapRef = useRef<HTMLDivElement>(null);
  const boardEnvWrapRef = useRef<HTMLDivElement>(null);
  const extEnvWrapRef = useRef<HTMLDivElement>(null);
  const extPressWrapRef = useRef<HTMLDivElement>(null);

  const vPlotRef = useRef<uPlot | null>(null);
  const iPlotRef = useRef<uPlot | null>(null);
  const boardEnvPlotRef = useRef<uPlot | null>(null);
  const extEnvPlotRef = useRef<uPlot | null>(null);
  const extPressPlotRef = useRef<uPlot | null>(null);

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


    const monoFont = MONO_PLOT_FONT;

    const drawAnomalyLines = (u: uPlot, showSpikeBadge: boolean) =>
      drawChannelAnomalyOverlay(u, chartAnomaliesRef.current, builtRef.current, { fault: cFault, hv: cHv, panel: cPanel }, showSpikeBadge);

    const handleSelectZoom = handleUplotSelectZoom;
    const makeWheelPlugin = makeUplotWheelZoomPlugin;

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


  const renderYControl = (paneId: PlotPaneId, unit1: string, unit2?: string) => (
    <YAxisRangeControl
      paneId={paneId}
      unit1={unit1}
      unit2={unit2}
      envMoistureMode={envMoistureMode}
      yRanges={yRanges}
      editingYPane={editingYPane}
      yDraftMin={yDraftMin}
      yDraftMax={yDraftMax}
      yDraftMin2={yDraftMin2}
      yDraftMax2={yDraftMax2}
      onOpenEditor={openYEditor}
      onCloseEditor={() => setEditingYPane(null)}
      onApplyEditor={applyYEditor}
      onResetPane={resetYPane}
      onDraftMinChange={setYDraftMin}
      onDraftMaxChange={setYDraftMax}
      onDraftMin2Change={setYDraftMin2}
      onDraftMax2Change={setYDraftMax2}
    />
  );

  const renderPane = (paneId: PlotPaneId) => (
    <DetailPaneCard
      paneId={paneId}
      weight={weights[paneId]}
      board={board}
      ch={ch}
      multiBoardContext={(snap?.boards.length ?? 0) > 1 || scope.kind === 'group'}
      group={scope.kind === 'group' ? group : null}
      isLive={isLive}
      isHvBoard={isHvBoard}
      iUnit={built.iSpec.unit}
      peakText={peakText}
      spikeCount={spikeCount}
      envMoistureMode={envMoistureMode}
      hiddenCurves={hiddenCurves}
      showExtEnvEmptyNotice={showExtEnvEmptyNotice}
      extInfo={extInfo}
      vWrapRef={vWrapRef}
      iWrapRef={iWrapRef}
      boardEnvWrapRef={boardEnvWrapRef}
      extEnvWrapRef={extEnvWrapRef}
      extPressWrapRef={extPressWrapRef}
      onResumeLive={resumeLive}
      onToggleCurve={toggleCurve}
      onMoistureModeChange={updateEnvMoistureMode}
      renderYControl={renderYControl}
    />
  );

  const { anyPinnedTempRh, anyPinnedPress } = hasPinnedEnvCapabilities(snap, pinnedList, pSeriesMap);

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
        <CompareDeckView
          snap={snap}
          pinnedList={pinnedList}
          pSeriesMap={pSeriesMap}
          cmpLayout={cmpLayout}
          cmpMetrics={cmpMetrics}
          selBoardId={selBoardId}
          ch={ch}
          currentTheme={currentTheme}
          fromMs={fromMs}
          toMs={toMs}
          tickVer={tickVer}
        />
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


      <TimelineOverviewBar
        snap={snap}
        board={board}
        ch={ch}
        deckMode={deckMode}
        pinnedList={pinnedList}
        matchedSeries={matchedSeries}
        matchedOverview={matchedOverview}
        totalRawSamples={built.totalRawSamples}
        eps={eps}
        ovEps={ovEps}
        isLive={isLive}
        currentTheme={currentTheme}
        fromMs={fromMs}
        toMs={toMs}
      />
    </main>
  );
}
