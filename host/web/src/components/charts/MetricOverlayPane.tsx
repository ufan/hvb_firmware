// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef, useState } from 'preact/hooks';
import uPlot from 'uplot';
import 'uplot/dist/uPlot.min.css';
import { windowFromMs, windowToMs } from '../../store';
import { computePlotHorizontalInsets } from '../../format';
import { alignOverlayTraces, fmtAxisTime, type OverlayTraceDef } from './chart_series';
import {
  MONO_PLOT_FONT,
  handleUplotSelectZoom,
  makeUplotWheelZoomPlugin,
  resolveCssColors,
} from './uplot_helpers';

export function MetricOverlayPane({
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
    const monoFont = MONO_PLOT_FONT;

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
      plugins: [makeUplotWheelZoomPlugin()],
      hooks: {
        setSelect: [handleUplotSelectZoom],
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
