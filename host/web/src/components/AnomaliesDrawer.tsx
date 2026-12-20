// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useState } from 'preact/hooks';
import {
  activeBoard,
  anomalies,
  bottomPanel,
  jumpToRange,
  selectedChannel,
  setUiMode,
} from '../store';
import {
  formatCurrentValue,
  formatDateTimeShort,
  formatDurationMs,
  formatSignedVoltage,
  voltageDecimals,
} from '../format';
import { IconClose } from '../icons';
import type { SearchEpisode } from '../types';

type AnomalyFilter = 'all' | 'spike' | 'fault' | 'tracking';

function isRealAnomaly(ep: SearchEpisode): boolean {
  return ep.kind === 'spike' || ep.kind === 'fault' || ep.kind === 'tracking';
}

function kindLabel(kind: string): string {
  if (kind === 'spike') return 'SPIKE';
  if (kind === 'fault') return 'FAULT';
  if (kind === 'tracking') return 'TRACKING';
  return kind.toUpperCase();
}

function metricSummary(ep: SearchEpisode, unitExp: number, vDec: number): string {
  if (ep.kind === 'spike') {
    return `Peak ${formatCurrentValue(ep.peakIA, unitExp)}`;
  }
  if (ep.kind === 'tracking') {
    return `ΔV ${ep.maxVErrV.toFixed(vDec)} V`;
  }
  if (ep.kind === 'fault') {
    return `${formatSignedVoltage(ep.peakV, vDec)} V · ${formatCurrentValue(ep.peakIA, unitExp)}`;
  }
  return '—';
}

export function AnomaliesDrawer() {
  if (bottomPanel.value !== 'anomalies') return null;

  const board = activeBoard.value;
  const selCh = selectedChannel.value;
  const unitExp = board?.system.currentUnitExp ?? -12;
  const vDec = voltageDecimals(board?.system.voltageUnitExp ?? -3);

  const [filter, setFilter] = useState<AnomalyFilter>('all');

  const realAnomalies = anomalies.value
    .filter((ep) => isRealAnomaly(ep) && (ep.ch < 0 || ep.ch === selCh))
    .slice()
    .sort((a, b) => b.startMs - a.startMs);

  const spikeCount = realAnomalies.filter((e) => e.kind === 'spike').length;
  const faultCount = realAnomalies.filter((e) => e.kind === 'fault').length;
  const trackingCount = realAnomalies.filter((e) => e.kind === 'tracking').length;

  const visible =
    filter === 'all' ? realAnomalies : realAnomalies.filter((e) => e.kind === filter);

  const handleJump = (ep: SearchEpisode) => {
    const targetBoard = ep.boardId || board?.boardId || '';
    const targetCh = ep.ch >= 0 ? ep.ch : selCh;
    setUiMode('operation');
    jumpToRange(targetBoard, targetCh, ep.startMs, ep.endMs);
  };

  return (
    <section class="debug-drawer anomalies-drawer" aria-label="Detected anomalies quick navigation">
      <div class="debug-drawer-head">
        <div class="debug-tabs" role="tablist" aria-label="Anomaly category filter">
          <button
            type="button"
            role="tab"
            class={`debug-tab${filter === 'all' ? ' is-active' : ''}`}
            aria-selected={filter === 'all'}
            onClick={() => setFilter('all')}
          >
            All Anomalies ({realAnomalies.length})
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${filter === 'spike' ? ' is-active' : ''}`}
            aria-selected={filter === 'spike'}
            onClick={() => setFilter('spike')}
          >
            Spikes ({spikeCount})
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${filter === 'fault' ? ' is-active' : ''}`}
            aria-selected={filter === 'fault'}
            onClick={() => setFilter('fault')}
          >
            Faults ({faultCount})
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${filter === 'tracking' ? ' is-active' : ''}`}
            aria-selected={filter === 'tracking'}
            onClick={() => setFilter('tracking')}
          >
            Tracking ({trackingCount})
          </button>
        </div>

        <div class="debug-drawer-actions">
          <span class="anom-head-hint telemetry-num">
            {board ? `${board.boardId} · CH${selCh}` : 'Active window'} · Click any row to navigate
          </span>
          <button
            type="button"
            class="icon-btn icon-btn--sm"
            aria-label="Close Anomalies drawer"
            onClick={() => {
              bottomPanel.value = 'none';
            }}
          >
            <IconClose size={14} />
          </button>
        </div>
      </div>

      <div class="debug-drawer-body">
        {visible.length === 0 ? (
          <div class="search-empty">
            No {filter === 'all' ? 'spikes, faults, or tracking anomalies' : `${filter} anomalies`} detected in the
            active window.
          </div>
        ) : (
          <div class="anom-list" role="list">
            {visible.map((ep, idx) => (
              <button
                key={`${ep.kind}-${ep.startMs}-${ep.ch}-${idx}`}
                type="button"
                role="listitem"
                class={`anom-row anom-row--${ep.kind}`}
                onClick={() => handleJump(ep)}
                title={`Jump to ${kindLabel(ep.kind)} at ${formatDateTimeShort(ep.startMs)}`}
              >
                <span class={`anom-kind-badge anom-kind-badge--${ep.kind}`}>
                  {kindLabel(ep.kind)}
                </span>
                <span class="anom-ch telemetry-num">
                  {ep.ch >= 0 ? `CH${ep.ch}` : 'BOARD'}
                </span>
                <span class="anom-time telemetry-num">
                  {formatDateTimeShort(ep.startMs)}
                </span>
                <span class="anom-dur telemetry-num">
                  {formatDurationMs(ep.durationMs)}
                </span>
                <span class="anom-metric telemetry-num">
                  {metricSummary(ep, unitExp, vDec)}
                </span>
                <span class="anom-summary">
                  {ep.summary || `${kindLabel(ep.kind)} episode (${ep.sampleCount} samples)`}
                </span>
                <span class="anom-jump">Jump →</span>
              </button>
            ))}
          </div>
        )}
      </div>
    </section>
  );
}
