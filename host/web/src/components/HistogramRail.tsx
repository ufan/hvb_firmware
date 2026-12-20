// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  anomalies,
  bottomPanel,
  histogramData,
  selectedChannel,
  seriesData,
} from '../store';
import { IconClose } from '../icons';
import {
  formatCount,
  formatCurrentValue,
  getBoardEnvCapabilities,
  isBoardRhValid,
  isBoardTempValid,
  pickCurrentUnit,
  voltageDecimals,
  type CurrentUnitSpec,
} from '../format';
import type { AxisHistogram } from '../types';

type DistTab = 'vi' | 'board_env' | 'ext_env';

function computeClientHistogram(values: number[], binCount = 36): AxisHistogram {
  const n = values.length;
  if (n === 0) {
    return { sampleCount: 0, mean: 0, stddev: 0, min: 0, max: 0, p99: 0, bins: [] };
  }

  let mean = 0;
  let m2 = 0;
  let min = values[0];
  let max = values[0];
  for (let i = 0; i < n; i++) {
    const x = values[i];
    if (x < min) min = x;
    if (x > max) max = x;
    const d1 = x - mean;
    mean += d1 / (i + 1);
    m2 += d1 * (x - mean);
  }
  const stddev = n > 1 ? Math.sqrt(m2 / (n - 1)) : 0;

  const sorted = values.slice().sort((a, b) => a - b);
  const p99Idx = Math.min(n - 1, Math.floor(0.99 * (n - 1)));
  const p99 = sorted[p99Idx];

  const span = max - min;
  const bins = Array.from({ length: binCount }, (_, idx) => {
    const lo = span > 0 ? min + (span * idx) / binCount : min - 0.5 + idx / binCount;
    const hi = span > 0 ? min + (span * (idx + 1)) / binCount : min - 0.5 + (idx + 1) / binCount;
    return { lo, hi, count: 0 };
  });

  if (span <= 1e-15) {
    bins[Math.floor(binCount / 2)].count = n;
  } else {
    for (let i = 0; i < n; i++) {
      const frac = (values[i] - min) / span;
      const idx = Math.min(binCount - 1, Math.max(0, Math.floor(frac * binCount)));
      bins[idx].count += 1;
    }
  }

  return { sampleCount: n, mean, stddev, min, max, p99, bins };
}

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
  const height = 98;
  const padTop = 6;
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
              fill-opacity="0.86"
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

function MetricDistPane({
  title,
  hist,
  barColor,
  scale,
  decimals,
  unit,
  extraStatLabel,
  extraStatValue,
  extraStatWarn,
}: {
  title: string;
  hist: AxisHistogram | undefined;
  barColor: string;
  scale: number;
  decimals: number;
  unit: string;
  extraStatLabel?: string;
  extraStatValue?: string;
  extraStatWarn?: boolean;
}) {
  const has = Boolean(hist && hist.sampleCount > 0);
  const fmt = (v: number) => `${(v * scale).toFixed(decimals)}\u00A0${unit}`;
  const pkPk = has && hist ? hist.max - hist.min : 0;

  return (
    <section class="dist-pane" aria-label={title}>
      <div class="dist-hd">
        <h2 class="dist-title">{title}</h2>
        <div class="inline-stats telemetry-num">
          <span>
            μ <strong>{has && hist ? fmt(hist.mean) : '—'}</strong>
          </span>
          <span>
            σ <strong>{has && hist ? fmt(hist.stddev) : '—'}</strong>
          </span>
          <span>
            P99 <strong>{has && hist ? fmt(hist.p99) : '—'}</strong>
          </span>
          <span>
            {extraStatLabel ?? 'Pk-Pk'}{' '}
            <strong class={extraStatWarn ? 'stat-v--warn' : ''}>
              {extraStatValue ?? (has ? fmt(pkPk) : '—')}
            </strong>
          </span>
        </div>
      </div>

      <WideHistogramSvg
        hist={hist}
        barColor={barColor}
        scale={scale}
        decimals={decimals}
        unit={unit}
      />
    </section>
  );
}

export function HistogramRail() {
  const board = activeBoard.value;
  const ch = selectedChannel.value;
  const hist = histogramData.value;
  const sData = seriesData.value;
  const eps = anomalies.value;

  const { hasBoardEnv, extEnvSupported, hasExtEnv } = getBoardEnvCapabilities(board);
  const envPoints = sData?.env ?? [];
  const hasBoardEnvTab =
    hasBoardEnv ||
    envPoints.some((e) => isBoardTempValid(e.boardTempC) || isBoardRhValid(e.boardRhPct));
  const hasExtEnvData =
    extEnvSupported ||
    hasExtEnv ||
    envPoints.some((e) => e.extTempC !== null || e.extRhPct !== null || e.extPressHpa !== null);
  const [tab, setTab] = useState<DistTab>('vi');

  useEffect(() => {
    if (tab === 'board_env' && !hasBoardEnvTab) {
      setTab('vi');
    } else if (tab === 'ext_env' && !hasExtEnvData) {
      setTab('vi');
    }
  }, [tab, hasBoardEnvTab, hasExtEnvData, board?.boardId]);

  const unitExp = hist?.currentUnitExp ?? board?.system.currentUnitExp ?? -12;
  const vDec = voltageDecimals(hist?.voltageUnitExp ?? board?.system.voltageUnitExp ?? -3);
  const iMaxAbs = hist?.current ? Math.max(Math.abs(hist.current.min), Math.abs(hist.current.max)) : 0;
  const iSpec: CurrentUnitSpec = pickCurrentUnit(unitExp, iMaxAbs);

  const vHist = hist?.voltage;
  const iHist = hist?.current;
  const spikeCount = eps.filter((e) => e.kind === 'spike' && (e.ch < 0 || e.ch === ch)).length;
  const boardTempHist =
    tab === 'board_env'
      ? computeClientHistogram(
          envPoints.map((e) => e.boardTempC).filter((v) => isBoardTempValid(v)),
        )
      : undefined;
  const boardRhHist =
    tab === 'board_env'
      ? computeClientHistogram(
          envPoints.map((e) => e.boardRhPct).filter((v) => isBoardRhValid(v)),
        )
      : undefined;

  const extTempHist =
    tab === 'ext_env'
      ? computeClientHistogram(
          envPoints
            .map((e) => e.extTempC)
            .filter((v): v is number => v !== null && Number.isFinite(v)),
        )
      : undefined;
  const extRhHist =
    tab === 'ext_env'
      ? computeClientHistogram(
          envPoints
            .map((e) => e.extRhPct)
            .filter((v): v is number => v !== null && Number.isFinite(v)),
        )
      : undefined;
  const extPressHist =
    tab === 'ext_env'
      ? computeClientHistogram(
          envPoints
            .map((e) => e.extPressHpa)
            .filter((v): v is number => v !== null && Number.isFinite(v)),
        )
      : undefined;

  const activeSampleCount =
    tab === 'vi'
      ? Math.max(vHist?.sampleCount ?? 0, iHist?.sampleCount ?? 0)
      : tab === 'board_env'
        ? Math.max(boardTempHist?.sampleCount ?? 0, boardRhHist?.sampleCount ?? 0)
        : Math.max(
            extTempHist?.sampleCount ?? 0,
            extRhHist?.sampleCount ?? 0,
            extPressHist?.sampleCount ?? 0,
          );

  return (
    <section class="dist-drawer" aria-label="Active window distributions">
      <div class="dist-drawer-head">
        <div class="dist-drawer-left">
          <span class="dist-drawer-context telemetry-num">
            {board ? `${board.boardId}:CH${ch}` : `CH${ch}`}
          </span>

          <div class="dist-tab-bar" role="tablist" aria-label="Distribution categories">
            <button
              type="button"
              role="tab"
              class={`dist-tab-btn${tab === 'vi' ? ' is-active' : ''}`}
              aria-selected={tab === 'vi'}
              onClick={() => setTab('vi')}
            >
              Voltage &amp; Current
            </button>

            {hasBoardEnvTab && (
              <button
                type="button"
                role="tab"
                class={`dist-tab-btn${tab === 'board_env' ? ' is-active' : ''}`}
                aria-selected={tab === 'board_env'}
                onClick={() => setTab('board_env')}
              >
                On-Board SHT31
              </button>
            )}

            {hasExtEnvData && (
              <button
                type="button"
                role="tab"
                class={`dist-tab-btn${tab === 'ext_env' ? ' is-active' : ''}`}
                aria-selected={tab === 'ext_env'}
                onClick={() => setTab('ext_env')}
              >
                External BME280
              </button>
            )}
          </div>
        </div>

        <div class="dist-drawer-right">
          <span class="dist-sample-meta telemetry-num">
            N = {formatCount(activeSampleCount)}
          </span>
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

      {tab === 'vi' && (
        <div class="dist-drawer-grid dist-drawer-grid--2">
          <MetricDistPane
            title={`CH${ch} Voltage`}
            hist={vHist}
            barColor="var(--trace-v-meas)"
            scale={1}
            decimals={vDec}
            unit="V"
          />
          <MetricDistPane
            title={`CH${ch} Current`}
            hist={iHist}
            barColor="var(--trace-i-meas)"
            scale={iSpec.scale}
            decimals={iSpec.decimals}
            unit={iSpec.unit}
            extraStatLabel="Max"
            extraStatValue={
              iHist && iHist.sampleCount > 0
                ? `${formatCurrentValue(iHist.max, unitExp, iSpec)}${spikeCount > 0 ? ` · ${spikeCount} spk` : ''}`
                : '—'
            }
            extraStatWarn={spikeCount > 0}
          />
        </div>
      )}

      {tab === 'board_env' && hasBoardEnvTab && (
        <div class="dist-drawer-grid dist-drawer-grid--2">
          <MetricDistPane
            title="SHT31 Temperature"
            hist={boardTempHist}
            barColor="var(--trace-env-temp)"
            scale={1}
            decimals={2}
            unit="°C"
          />
          <MetricDistPane
            title="SHT31 Humidity"
            hist={boardRhHist}
            barColor="var(--trace-env-rh)"
            scale={1}
            decimals={1}
            unit="%RH"
          />
        </div>
      )}

      {tab === 'ext_env' && hasExtEnvData && (
        <div class="dist-drawer-grid dist-drawer-grid--3">
          <MetricDistPane
            title="Temperature"
            hist={extTempHist}
            barColor="var(--trace-env-temp)"
            scale={1}
            decimals={2}
            unit="°C"
          />
          <MetricDistPane
            title="Humidity"
            hist={extRhHist}
            barColor="var(--trace-env-rh)"
            scale={1}
            decimals={1}
            unit="%RH"
          />
          <MetricDistPane
            title="Pressure"
            hist={extPressHist}
            barColor="var(--trace-env-hpa)"
            scale={1}
            decimals={1}
            unit="hPa"
          />
        </div>
      )}
    </section>
  );
}
