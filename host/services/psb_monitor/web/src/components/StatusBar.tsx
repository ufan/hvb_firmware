// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  anomalies,
  bottomPanel,
  health,
  searchOpen,
  selectedChannel,
  setUiMode,
  snapshot,
  toggleHistogramsPanel,
} from '../store';
import { formatBytes, formatCount } from '../format';
import { IconDatabase } from '../icons';

export function StatusBar() {
  const snap = snapshot.value;
  const h = health.value;
  const panel = bottomPanel.value;
  const selCh = selectedChannel.value;
  const eps = anomalies.value;

  const influx = snap?.influx ?? h?.influx;
  const influxTone = !influx || !influx.enabled ? 'muted' : influx.connected ? 'ok' : 'fault';
  const influxLabel = !influx || !influx.enabled
    ? 'InfluxDB Disabled'
    : influx.connected
      ? influx.lagRows > 0
        ? `InfluxDB Syncing (lag ${formatCount(influx.lagRows)})`
        : `InfluxDB Synced (${formatCount(influx.pushedRows)} pushed)`
      : 'InfluxDB Offline';

  const anomalyCount = eps.filter(
    (e) => (e.kind === 'spike' || e.kind === 'fault' || e.kind === 'tracking') && (e.ch < 0 || e.ch === selCh),
  ).length;

  return (
    <footer class="status-bar" role="contentinfo" aria-label="Database status and analysis drawers">
      <div class="status-bar-left">
        <span
          class="status-db-item telemetry-num"
          title={`Local SQLite WAL database · ${formatCount(h?.sampleCount ?? 0)} channel samples`}
        >
          <IconDatabase size={12} />
          <span>
            SQLite WAL · {formatBytes(h?.dbSizeBytes ?? 0)} · {formatCount(h?.sampleCount ?? 0)} samples
          </span>
        </span>

        <span class="status-sep" aria-hidden="true" />

        <span
          class={`persist-influx persist-influx--${influxTone}`}
          title={influx?.lastError ? `InfluxDB error: ${influx.lastError}` : influxLabel}
        >
          <span class="persist-dot" aria-hidden="true" />
          <span>{influxLabel}</span>
        </span>
      </div>

      <div class="status-bar-right">
        <button
          type="button"
          class={`status-toggle-btn${panel === 'histograms' ? ' is-active' : ''}`}
          aria-pressed={panel === 'histograms'}
          onClick={toggleHistogramsPanel}
          title="Toggle active-window Voltage & Current histograms and anomaly locator"
        >
          Distributions
        </button>

        <button
          type="button"
          class={`status-toggle-btn${anomalyCount > 0 ? ' has-alert' : ''}`}
          onClick={() => {
            searchOpen.value = true;
          }}
          title="Search & locate spikes, faults, and events (Ctrl+K)"
        >
          Anomalies ({anomalyCount})
        </button>

        <button
          type="button"
          class={`status-toggle-btn${panel === 'debug' ? ' is-active' : ''}`}
          aria-pressed={panel === 'debug'}
          onClick={() => setUiMode(panel === 'debug' ? 'normal' : 'debug')}
          title="Toggle raw registers, calibration, bus diagnostics, and CSV/SQLite export"
        >
          Debug &amp; Export
        </button>
      </div>
    </footer>
  );
}
