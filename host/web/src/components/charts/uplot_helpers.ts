// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import uPlot from 'uplot';
import {
  PRESET_DURATION_MS,
  resumeLive,
  setCustomWindow,
  timePreset,
  windowFromMs,
  windowToMs,
} from '../../store';
import type { SearchEpisode } from '../../types';
import type { BuiltSeries } from './chart_series';

export const MONO_PLOT_FONT = '11px ui-monospace, "JetBrains Mono", Menlo, Consolas, monospace';

export function resolveCssColors(vars: Record<string, string>): Record<string, string> {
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

export function handleUplotSelectZoom(u: uPlot): void {
  if (u.select.width < 8) return;
  const minSec = u.posToVal(u.select.left, 'x');
  const maxSec = u.posToVal(u.select.left + u.select.width, 'x');
  u.setSelect({ left: 0, top: 0, width: 0, height: 0 }, false);
  if (Number.isFinite(minSec) && Number.isFinite(maxSec) && maxSec - minSec >= 2) {
    setCustomWindow(minSec * 1000, maxSec * 1000, true);
  }
}

export function makeUplotWheelZoomPlugin(): uPlot.Plugin {
  return {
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
}

export interface CrosshairPillSpec {
  seriesIdx: number;
  scaleKey: string;
  color: string;
  format: (val: number, u: uPlot, idx: number) => string | null;
}

export function makeCrosshairLabelPlugin(specs: CrosshairPillSpec[]): uPlot.Plugin {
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
}

export function drawChannelAnomalyOverlay(
  u: uPlot,
  list: SearchEpisode[],
  built: BuiltSeries | null,
  colors: { fault: string; hv: string; panel: string },
  showSpikeBadge: boolean,
): void {
  const ctx = u.ctx;
  const { left, top, width, height } = u.bbox;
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

    const strokeCol = ep.kind === 'fault' ? colors.fault : colors.hv;
    if (x2Px - x1Px >= 2 * devicePixelRatio) {
      ctx.fillStyle =
        ep.kind === 'fault' ? 'rgba(251, 113, 133, 0.14)' : 'rgba(251, 146, 60, 0.12)';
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
      if (showSpikeBadge && built) {
        const spec = built.iSpec;
        const yPx = u.valToPos(ep.peakIA * spec.scale, 'y', true);
        if (x1Px >= left && x1Px <= left + width && yPx >= top && yPx <= top + height) {
          ctx.setLineDash([]);
          ctx.fillStyle = colors.hv;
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

  if (showSpikeBadge && topSpike && built) {
    const spec = built.iSpec;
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

      ctx.fillStyle = colors.panel;
      ctx.strokeStyle = colors.hv;
      ctx.lineWidth = 1 * devicePixelRatio;
      ctx.beginPath();
      ctx.roundRect(boxX, boxY, boxW, boxH, 4 * devicePixelRatio);
      ctx.fill();
      ctx.stroke();

      ctx.fillStyle = colors.hv;
      ctx.textAlign = 'left';
      ctx.textBaseline = 'middle';
      ctx.fillText(label, boxX + padX, boxY + boxH / 2);

      ctx.beginPath();
      ctx.arc(xPx, yPx, 3.3 * devicePixelRatio, 0, Math.PI * 2);
      ctx.fill();
    }
  }
  ctx.restore();
}
