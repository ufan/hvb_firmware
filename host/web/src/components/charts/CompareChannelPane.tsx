// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef, useState } from 'preact/hooks';
import uPlot from 'uplot';
import 'uplot/dist/uPlot.min.css';
import {
  selectBoardAndChannel,
  setPlotDeckMode,
  togglePinChannel,
  windowFromMs,
  windowToMs,
} from '../../store';
import {
  formatSignedCurrentParts,
  formatSignedVoltage,
  getChannelDisplayState,
  voltageDecimals,
  type CurrentUnitSpec,
} from '../../format';
import { IconClose } from '../../icons';
import type { BoardSnapshot, ChannelRef, SeriesResponse } from '../../types';
import { buildCompareDualSeries, fmtAxisTime } from './chart_series';
import {
  MONO_PLOT_FONT,
  handleUplotSelectZoom,
  makeCrosshairLabelPlugin,
  makeUplotWheelZoomPlugin,
  resolveCssColors,
} from './uplot_helpers';

export function CompareChannelPane({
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
    const monoFont = MONO_PLOT_FONT;

    const crosshairPlugin = makeCrosshairLabelPlugin([
      { seriesIdx: 3, scaleKey: 'v', color: cVMeas, format: (v) => `${v.toFixed(vDecRef.current)} V` },
      {
        seriesIdx: 6,
        scaleKey: 'i',
        color: cIMeas,
        format: (v) => `${v.toFixed(iSpecRef.current.decimals)} ${iSpecRef.current.unit}`,
      },
    ]);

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
      plugins: [makeUplotWheelZoomPlugin(), crosshairPlugin],
      hooks: { setSelect: [handleUplotSelectZoom] },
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
