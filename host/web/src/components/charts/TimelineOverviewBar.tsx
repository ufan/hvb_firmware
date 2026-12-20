// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef, useState } from 'preact/hooks';
import uPlot from 'uplot';
import 'uplot/dist/uPlot.min.css';
import {
  channelRefKey,
  jumpToRange,
  resumeLive,
  selectBoardAndChannel,
  setCustomWindow,
} from '../../store';
import {
  formatCount,
  formatCurrentValue,
  formatDateTimeShort,
  pickCurrentUnit,
  voltageDecimals,
} from '../../format';
import type {
  BoardSnapshot,
  ChannelRef,
  PlotDeckMode,
  SearchEpisode,
  SeriesResponse,
  SnapshotResponse,
} from '../../types';
import { resolvePinnedAlias } from './CompareDeckView';
import {
  OVERVIEW_TRACK_H,
  estimateGapThreshMs,
  isOverviewRampBucket,
  loadTimelineAgg,
  loadTimelineSkipRamps,
  loadTimelineTrace,
  type TimelineAggMode,
  type TimelineTraceMode,
} from './chart_series';
import { resolveCssColors } from './uplot_helpers';

export function TimelineOverviewBar({
  snap,
  board,
  ch,
  deckMode,
  pinnedList,
  matchedSeries,
  matchedOverview,
  totalRawSamples,
  eps,
  ovEps,
  isLive,
  currentTheme,
  fromMs,
  toMs,
}: {
  snap: SnapshotResponse | null;
  board: BoardSnapshot | null;
  ch: number;
  deckMode: PlotDeckMode;
  pinnedList: ChannelRef[];
  matchedSeries: SeriesResponse | null;
  matchedOverview: SeriesResponse | null;
  totalRawSamples: number;
  eps: SearchEpisode[];
  ovEps: SearchEpisode[];
  isLive: boolean;
  currentTheme: string;
  fromMs: number;
  toMs: number;
}) {
  const ovWrapRef = useRef<HTMLDivElement>(null);
  const ovPlotRef = useRef<uPlot | null>(null);
  const [timelineTrace, setTimelineTrace] = useState<TimelineTraceMode>(loadTimelineTrace);
  const [timelineAgg, setTimelineAgg] = useState<TimelineAggMode>(loadTimelineAgg);
  const [skipRamps, setSkipRamps] = useState<boolean>(loadTimelineSkipRamps);
  const [isPanningTimeline, setIsPanningTimeline] = useState<boolean>(false);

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
                  const alias = resolvePinnedAlias(snap, ref);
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
              } · ${formatCount(totalRawSamples)} samples in active window`}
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
  );
}
