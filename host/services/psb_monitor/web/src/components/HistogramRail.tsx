// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  activeBoard,
  anomalies,
  events,
  histogramData,
  jumpToRange,
  selectedChannel,
  timePreset,
  windowFromMs,
  windowToMs,
} from '../store';
import {
  formatCurrentValue,
  formatDurationMs,
  formatTimeHms,
  pickCurrentUnit,
  type CurrentUnitSpec,
} from '../format';
import type { AxisHistogram, SearchEpisode } from '../types';

function HistogramSvg({
  hist,
  barColor,
  scale,
  decimals,
  unit,
}: {
  hist: AxisHistogram | undefined;
  barColor: string;
  scale: number;
  decimals: number;
  unit: string;
}) {
  const bins = hist?.bins ?? [];
  const width = 276;
  const height = 84;
  const padTop = 6;
  const padBot = 2;
  const plotH = height - padTop - padBot;

  if (!hist || hist.sampleCount === 0 || bins.length === 0) {
    return (
      <div class="hist-empty">
        <span>No samples in active window</span>
      </div>
    );
  }

  let maxCount = 1;
  for (const b of bins) {
    if (b.count > maxCount) maxCount = b.count;
  }

  const barW = width / bins.length;
  const span = hist.max - hist.min;
  const meanFrac = span > 0 ? Math.max(0, Math.min(1, (hist.mean - hist.min) / span)) : 0.5;
  const meanX = meanFrac * width;

  const minLabel = (hist.min * scale).toFixed(decimals);
  const meanLabel = `${(hist.mean * scale).toFixed(decimals)} ${unit}`;
  const maxLabel = (hist.max * scale).toFixed(decimals);

  return (
    <div class="hist-viz">
      <svg
        viewBox={`0 0 ${width} ${height}`}
        class="hist-svg"
        role="img"
        aria-label={`Distribution histogram, mean ${meanLabel}`}
      >
        {/* Baseline */}
        <line
          x1="0"
          y1={height - padBot}
          x2={width}
          y2={height - padBot}
          stroke="var(--border-subtle)"
          stroke-width="1"
        />
        {bins.map((b, i) => {
          const h = b.count > 0 ? Math.max(2, (b.count / maxCount) * plotH) : 0;
          const x = i * barW + 0.6;
          const y = height - padBot - h;
          const w = Math.max(1.5, barW - 1.2);
          return (
            <rect
              key={i}
              x={x.toFixed(1)}
              y={y.toFixed(1)}
              width={w.toFixed(1)}
              height={h.toFixed(1)}
              fill={barColor}
              rx="1"
            >
              <title>
                {(b.lo * scale).toFixed(decimals)} – {(b.hi * scale).toFixed(decimals)} {unit}: {b.count}
              </title>
            </rect>
          );
        })}
        {/* Dashed mean line */}
        <line
          x1={meanX.toFixed(1)}
          y1={padTop}
          x2={meanX.toFixed(1)}
          y2={height - padBot}
          stroke="var(--ink-primary)"
          stroke-opacity="0.7"
          stroke-width="1"
          stroke-dasharray="3 2"
        />
      </svg>
      <div class="hist-axis-labels telemetry-num">
        <span>{minLabel}</span>
        <span class="hist-axis-mean">{meanLabel}</span>
        <span>{maxLabel}</span>
      </div>
    </div>
  );
}

function episodeKindLabel(ep: SearchEpisode): string {
  switch (ep.kind) {
    case 'spike':
      return 'Micro-spark';
    case 'fault':
      return 'Fault';
    case 'tracking':
      return 'Tracking Deviation';
    default:
      return 'Event';
  }
}

export function HistogramRail() {
  const board = activeBoard.value;
  const ch = selectedChannel.value;
  const hist = histogramData.value;
  const eps = anomalies.value;
  const evs = events.value;
  const preset = timePreset.value;
  const spanLabel =
    preset !== 'custom'
      ? preset
      : formatDurationMs(Math.max(0, windowToMs.value - windowFromMs.value));

  const unitExp = hist?.currentUnitExp ?? board?.system.currentUnitExp ?? -10;
  const iMaxAbs = hist?.current ? Math.max(Math.abs(hist.current.min), Math.abs(hist.current.max)) : 0;
  const iSpec: CurrentUnitSpec = pickCurrentUnit(unitExp, iMaxAbs);

  const vHist = hist?.voltage;
  const iHist = hist?.current;
  const vPkPk = vHist && vHist.sampleCount > 0 ? vHist.max - vHist.min : 0;
  const spikeCount = eps.filter((e) => e.kind === 'spike').length;

  // Deduplicate service events already present in search episodes
  const epEventKeys = new Set(
    eps.filter((e) => e.kind === 'event').map((e) => `${e.startMs}:${e.summary}`),
  );
  const recentEvents = evs
    .filter((ev) => !epEventKeys.has(`${ev.tsMs}:${ev.text}`))
    .slice(0, 6);

  return (
    <aside class="right-rail" aria-label="Active window distribution and anomalies">
      <div class="rail-header">
        <div class="rail-title">Active-Window Distribution</div>
        <span class="rail-meta-tag telemetry-num">
          CH{ch} · {spanLabel}
        </span>
      </div>

      <section class="hist-section" aria-label="Voltage ripple histogram">
        <div class="hist-section-title">Voltage Ripple Histogram</div>
        <HistogramSvg
          hist={vHist}
          barColor="var(--trace-v-meas)"
          scale={1}
          decimals={2}
          unit="V"
        />
        <div class="stat-grid">
          <div class="stat-cell">
            <span class="stat-k">Mean μ</span>
            <span class="stat-v telemetry-num">
              {vHist && vHist.sampleCount > 0 ? `${vHist.mean.toFixed(2)} V` : '—'}
            </span>
          </div>
          <div class="stat-cell">
            <span class="stat-k">StdDev σ</span>
            <span class="stat-v telemetry-num">
              {vHist && vHist.sampleCount > 0 ? `${vHist.stddev.toFixed(2)} V` : '—'}
            </span>
          </div>
          <div class="stat-cell">
            <span class="stat-k">P99</span>
            <span class="stat-v telemetry-num">
              {vHist && vHist.sampleCount > 0 ? `${vHist.p99.toFixed(2)} V` : '—'}
            </span>
          </div>
          <div class="stat-cell">
            <span class="stat-k">Pk-Pk</span>
            <span class="stat-v telemetry-num">
              {vHist && vHist.sampleCount > 0 ? `${vPkPk.toFixed(2)} V` : '—'}
            </span>
          </div>
        </div>
      </section>

      <section class="hist-section" aria-label="Leakage current histogram">
        <div class="hist-section-title">Leakage Current Histogram</div>
        <HistogramSvg
          hist={iHist}
          barColor="var(--trace-i-meas)"
          scale={iSpec.scale}
          decimals={iSpec.decimals}
          unit={iSpec.unit}
        />
        <div class="stat-grid">
          <div class="stat-cell">
            <span class="stat-k">Mean μ</span>
            <span class="stat-v telemetry-num">
              {iHist && iHist.sampleCount > 0 ? formatCurrentValue(iHist.mean, unitExp, iSpec) : '—'}
            </span>
          </div>
          <div class="stat-cell">
            <span class="stat-k">StdDev σ</span>
            <span class="stat-v telemetry-num">
              {iHist && iHist.sampleCount > 0 ? formatCurrentValue(iHist.stddev, unitExp, iSpec) : '—'}
            </span>
          </div>
          <div class="stat-cell">
            <span class="stat-k">Max Peak</span>
            <span class="stat-v stat-v--warn telemetry-num">
              {iHist && iHist.sampleCount > 0 ? formatCurrentValue(iHist.max, unitExp, iSpec) : '—'}
            </span>
          </div>
          <div class="stat-cell">
            <span class="stat-k">Spikes</span>
            <span class={`stat-v telemetry-num${spikeCount > 0 ? ' stat-v--warn' : ''}`}>
              {spikeCount}
            </span>
          </div>
        </div>
      </section>

      <section class="anomaly-section" aria-label="Located anomalies and events">
        <div class="hist-section-title">Located Anomalies &amp; Events</div>
        <div class="anomaly-list">
          {eps.length === 0 && recentEvents.length === 0 && (
            <div class="anomaly-empty">No anomalies or events in active window.</div>
          )}

          {eps.slice(0, 12).map((ep, idx) => (
            <button
              key={`ep-${ep.startMs}-${idx}`}
              type="button"
              class={`anomaly-item anomaly-item--${ep.kind}`}
              onClick={() => {
                jumpToRange(ep.boardId || board?.boardId || '', ep.ch >= 0 ? ep.ch : ch, ep.startMs, ep.endMs);
              }}
            >
              <div class="anomaly-top">
                <span class="anomaly-title">
                  {episodeKindLabel(ep)}
                  {ep.ch >= 0 ? ` · CH${ep.ch}` : ep.boardId ? ` · ${ep.boardId}` : ''}
                </span>
                <span class="anomaly-time telemetry-num">{formatTimeHms(ep.startMs)}</span>
              </div>
              <div class="anomaly-sub">
                {ep.summary ||
                  `Peak ${formatCurrentValue(ep.peakIA, unitExp)} (${formatDurationMs(ep.durationMs)})`}
              </div>
            </button>
          ))}

          {recentEvents.map((ev) => (
            <button
              key={`ev-${ev.sequence}-${ev.tsMs}`}
              type="button"
              class="anomaly-item anomaly-item--event"
              onClick={() => {
                if (board) {
                  jumpToRange(board.boardId, ch, ev.tsMs - 30_000, ev.tsMs + 30_000);
                }
              }}
            >
              <div class="anomaly-top">
                <span class="anomaly-title">{ev.source || 'Service Event'}</span>
                <span class="anomaly-time telemetry-num">{formatTimeHms(ev.tsMs)}</span>
              </div>
              <div class="anomaly-sub">{ev.text}</div>
            </button>
          ))}
        </div>
      </section>
    </aside>
  );
}
