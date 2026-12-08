// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  activeBoard,
  anomalies,
  bottomPanel,
  events,
  histogramData,
  jumpToRange,
  searchOpen,
  selectedChannel,
} from '../store';
import { IconClose } from '../icons';
import {
  formatCurrentValue,
  formatDurationMs,
  formatTimeHms,
  pickCurrentUnit,
  type CurrentUnitSpec,
} from '../format';
import type { AxisHistogram, SearchEpisode } from '../types';

function WideHistogramSvg({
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
  const width = 560;
  const height = 114;
  const padTop = 8;
  const padBot = 3;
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

  const minLabel = `${(hist.min * scale).toFixed(decimals)}\u00A0${unit}`;
  const meanLabel = `${(hist.mean * scale).toFixed(decimals)}\u00A0${unit}`;
  const maxLabel = `${(hist.max * scale).toFixed(decimals)}\u00A0${unit}`;

  return (
    <div class="hist-viz">
      <svg
        viewBox={`0 0 ${width} ${height}`}
        preserveAspectRatio="none"
        class="hist-svg"
        role="img"
        aria-label={`Distribution histogram, mean ${meanLabel}`}
      >
        <line
          x1="0"
          y1={height - padBot}
          x2={width}
          y2={height - padBot}
          stroke="var(--border-subtle)"
          stroke-width="1"
        />
        {bins.map((b, i) => {
          const h = b.count > 0 ? Math.max(2.2, (b.count / maxCount) * plotH) : 0;
          const x = i * barW + 0.9;
          const y = height - padBot - h;
          const w = Math.max(2, barW - 1.8);
          return (
            <rect
              key={i}
              x={x.toFixed(1)}
              y={y.toFixed(1)}
              width={w.toFixed(1)}
              height={h.toFixed(1)}
              fill={barColor}
              fill-opacity="0.88"
              rx="1"
            >
              <title>
                {(b.lo * scale).toFixed(decimals)} – {(b.hi * scale).toFixed(decimals)} {unit}: {b.count}
              </title>
            </rect>
          );
        })}
        <line
          x1={meanX.toFixed(1)}
          y1={padTop}
          x2={meanX.toFixed(1)}
          y2={height - padBot}
          stroke="var(--ink-primary)"
          stroke-opacity="0.78"
          stroke-width="1.2"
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

function episodeLineSummary(ep: SearchEpisode, unitExp: number): string {
  const chPrefix = ep.ch >= 0 ? `CH${ep.ch} ` : ep.boardId ? `${ep.boardId} ` : '';
  if (ep.kind === 'spike') {
    return `${chPrefix}Spike ${formatCurrentValue(ep.peakIA, unitExp)}`;
  }
  if (ep.kind === 'fault') {
    return `${chPrefix}${ep.summary || 'Fault Trip'}`;
  }
  if (ep.kind === 'tracking') {
    return `${chPrefix}${ep.summary || `Tracking ΔV ${ep.maxVErrV.toFixed(1)} V`}`;
  }
  return `${chPrefix}${ep.summary || `Event (${formatDurationMs(ep.durationMs)})`}`;
}

export function HistogramRail() {
  const board = activeBoard.value;
  const ch = selectedChannel.value;
  const hist = histogramData.value;
  const eps = anomalies.value;
  const evs = events.value;

  const unitExp = hist?.currentUnitExp ?? board?.system.currentUnitExp ?? -10;
  const iMaxAbs = hist?.current ? Math.max(Math.abs(hist.current.min), Math.abs(hist.current.max)) : 0;
  const iSpec: CurrentUnitSpec = pickCurrentUnit(unitExp, iMaxAbs);

  const vHist = hist?.voltage;
  const iHist = hist?.current;
  const vPkPk = vHist && vHist.sampleCount > 0 ? vHist.max - vHist.min : 0;
  const spikeCount = eps.filter((e) => e.kind === 'spike').length;

  const epEventKeys = new Set(
    eps.filter((e) => e.kind === 'event').map((e) => `${e.startMs}:${e.summary}`),
  );
  const recentEvents = evs
    .filter((ev) => !epEventKeys.has(`${ev.tsMs}:${ev.text}`))
    .slice(0, 6);

  return (
    <section class="bottom-analysis-row" aria-label="Active window distributions and anomaly locator">
      {/* Pane 1: Wide Voltage Distribution */}
      <section class="dist-pane" aria-label="Voltage distribution in active window">
        <div class="dist-hd">
          <h2 class="dist-title">CH{ch} Voltage Distribution</h2>
          <div class="inline-stats telemetry-num">
            <span>
              μ{' '}
              <strong>
                {vHist && vHist.sampleCount > 0 ? `${vHist.mean.toFixed(2)}\u00A0V` : '—'}
              </strong>
            </span>
            <span>
              σ{' '}
              <strong>
                {vHist && vHist.sampleCount > 0 ? `${vHist.stddev.toFixed(2)}\u00A0V` : '—'}
              </strong>
            </span>
            <span>
              P99{' '}
              <strong>
                {vHist && vHist.sampleCount > 0 ? `${vHist.p99.toFixed(2)}\u00A0V` : '—'}
              </strong>
            </span>
            <span>
              Pk-Pk{' '}
              <strong>
                {vHist && vHist.sampleCount > 0 ? `${vPkPk.toFixed(2)}\u00A0V` : '—'}
              </strong>
            </span>
          </div>
        </div>

        <WideHistogramSvg
          hist={vHist}
          barColor="var(--trace-v-meas)"
          scale={1}
          decimals={2}
          unit="V"
        />
      </section>

      {/* Pane 2: Wide Current Distribution */}
      <section class="dist-pane" aria-label="Current distribution in active window">
        <div class="dist-hd">
          <h2 class="dist-title">CH{ch} Current Distribution</h2>
          <div class="inline-stats telemetry-num">
            <span>
              μ{' '}
              <strong>
                {iHist && iHist.sampleCount > 0 ? formatCurrentValue(iHist.mean, unitExp, iSpec) : '—'}
              </strong>
            </span>
            <span>
              σ{' '}
              <strong>
                {iHist && iHist.sampleCount > 0 ? formatCurrentValue(iHist.stddev, unitExp, iSpec) : '—'}
              </strong>
            </span>
            <span>
              Max{' '}
              <strong class="stat-v--warn">
                {iHist && iHist.sampleCount > 0 ? formatCurrentValue(iHist.max, unitExp, iSpec) : '—'}
              </strong>
            </span>
            <span>
              Spikes{' '}
              <strong class={spikeCount > 0 ? 'stat-v--warn' : ''}>{spikeCount}</strong>
            </span>
          </div>
        </div>

        <WideHistogramSvg
          hist={iHist}
          barColor="var(--trace-i-meas)"
          scale={iSpec.scale}
          decimals={iSpec.decimals}
          unit={iSpec.unit}
        />
      </section>

      {/* Pane 3: Compact Anomaly & Event Locator */}
      <section class="dist-pane dist-pane--locator" aria-label="Anomaly and event locator">
        <div class="dist-hd">
          <h2 class="dist-title">Anomaly &amp; Event Locator</h2>
          <div class="dist-hd-actions">
            <button
              type="button"
              class="btn-locate-link"
              onClick={() => {
                searchOpen.value = true;
              }}
            >
              Locate →
            </button>
            <button
              type="button"
              class="icon-btn icon-btn--xs"
              aria-label="Hide distributions panel"
              title="Hide distributions panel"
              onClick={() => {
                bottomPanel.value = 'none';
              }}
            >
              <IconClose size={12} />
            </button>
          </div>
        </div>

        <div class="evt-mini-list">
          {eps.length === 0 && recentEvents.length === 0 && (
            <div class="anomaly-empty">No anomalies or events in active window.</div>
          )}

          {eps.slice(0, 12).map((ep, idx) => (
            <button
              key={`ep-${ep.startMs}-${idx}`}
              type="button"
              class={`evt-line evt-line--${ep.kind}`}
              title={ep.summary || `${ep.kind} (${formatDurationMs(ep.durationMs)})`}
              onClick={() => {
                jumpToRange(ep.boardId || board?.boardId || '', ep.ch >= 0 ? ep.ch : ch, ep.startMs, ep.endMs);
              }}
            >
              <span class="evt-line-label">{episodeLineSummary(ep, unitExp)}</span>
              <span class="evt-line-time telemetry-num">{formatTimeHms(ep.startMs)}</span>
            </button>
          ))}

          {recentEvents.map((ev) => (
            <button
              key={`ev-${ev.sequence}-${ev.tsMs}`}
              type="button"
              class="evt-line evt-line--event"
              title={`${ev.source || 'monitor'}: ${ev.text}`}
              onClick={() => {
                if (board) {
                  jumpToRange(board.boardId, ch, ev.tsMs - 30_000, ev.tsMs + 30_000);
                }
              }}
            >
              <span class="evt-line-label">{ev.text}</span>
              <span class="evt-line-time telemetry-num">{formatTimeHms(ev.tsMs)}</span>
            </button>
          ))}
        </div>
      </section>
    </section>
  );
}
