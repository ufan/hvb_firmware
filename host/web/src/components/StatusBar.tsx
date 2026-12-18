// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  activeBoard,
  activeScope,
  anomalies,
  bottomPanel,
  debugTab,
  health,
  openDatabaseSettings,
  selectedChannel,
  showEnvChart,
  snapshot,
  theme,
  toggleAnomaliesPanel,
  toggleDebugPanel,
  toggleHistogramsPanel,
  toggleTheme,
} from '../store';
import {
  computeWaterVaporPressureHpa,
  formatBytes,
  formatCount,
  getBoardEnvCapabilities,
  getExtEnvDisplayInfo,
  isBoardRhValid,
  isBoardTempValid,
  type ExtEnvBadgeLabel,
  type ExtEnvDisplayTone,
} from '../format';
import { IconDatabase, IconMoon, IconOffCircle, IconSun, IconThermo, IconWarning } from '../icons';

export function EnvStatusPill({
  badge,
  tone,
}: {
  badge: ExtEnvBadgeLabel;
  tone: ExtEnvDisplayTone;
}) {
  return (
    <span class={`status-env-pill status-env-pill--${tone}`}>
      {tone === 'fault' ? (
        <IconWarning size={9} />
      ) : tone === 'stale' ? (
        <span class="status-env-pill-dot status-env-pill-dot--stale" aria-hidden="true" />
      ) : (
        <IconOffCircle size={8} />
      )}
      <span>{badge}</span>
    </span>
  );
}

export function StatusBar() {
  const snap = snapshot.value;
  const board = activeBoard.value;
  const h = health.value;
  const panel = bottomPanel.value;
  const selCh = selectedChannel.value;
  const eps = anomalies.value;
  const envOpen = showEnvChart.value;
  const currentTheme = theme.value;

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

  const { hasBoardEnv, hasAnyEnv } = getBoardEnvCapabilities(board);
  const extInfo = getExtEnvDisplayInfo(board);
  const boardOffline = Boolean(board && board.state !== 'online');
  const showEnvBoardOrigin =
    Boolean(board) && ((snap?.boards.length ?? 0) > 1 || activeScope.value.kind === 'group');
  const boardVp = board
    ? computeWaterVaporPressureHpa(board.system.boardTempC, board.system.boardHumidityPct)
    : null;
  const extVp =
    board && extInfo.hasValues
      ? computeWaterVaporPressureHpa(board.extEnv.temperatureC, board.extEnv.humidityPct)
      : null;
  const vpSummaryParts: string[] = [];
  if (hasBoardEnv && boardVp !== null) vpSummaryParts.push(`SHT31 VP ${boardVp.toFixed(2)} hPa`);
  if (extInfo.supported && extVp !== null) vpSummaryParts.push(`BME280 VP ${extVp.toFixed(2)} hPa`);
  const vpPrefix = vpSummaryParts.length > 0 ? `${vpSummaryParts.join(' · ')} · ` : '';
  const envTitle = boardOffline
    ? `Board ${board?.boardId ?? ''} is ${board?.state ?? 'offline'} (showing last cached readings) · ${vpPrefix}Click to show or hide synchronized Environment sensor plots`
    : extInfo.supported && extInfo.badge
      ? `External BME280: ${board?.extEnv.statusText || extInfo.badge} (poll ${board?.extEnv.pollIntervalSec ?? 0}s) · ${vpPrefix}Click to show or hide synchronized Environment sensor plots`
      : `${vpPrefix}Click to show or hide synchronized Environment sensor plots`;

  return (
    <footer class="status-bar" role="contentinfo" aria-label="Environment sensors, database status, and analysis drawers">
      <div class="status-bar-left">
        <button
          type="button"
          class={`status-db-item status-db-btn telemetry-num${panel === 'debug' && debugTab.value === 'databases' ? ' is-active' : ''}`}
          aria-pressed={panel === 'debug' && debugTab.value === 'databases'}
          title={`Local SQLite WAL database · ${formatCount(h?.sampleCount ?? 0)} channel samples · Click to configure Retention & Pruning`}
          onClick={openDatabaseSettings}
        >
          <IconDatabase size={12} />
          <span>
            SQLite · {formatBytes(h?.dbSizeBytes ?? 0)} · {formatCount(h?.sampleCount ?? 0)}
            {h?.retention
              ? ` · ${h.retention.rawRetentionDays > 0 ? `${h.retention.rawRetentionDays}d` : '∞'}/${h.retention.rollupRetentionDays > 0 ? `${h.retention.rollupRetentionDays}d` : '∞'}`
              : ''}
          </span>
        </button>

        <span class="status-sep" aria-hidden="true" />

        <button
          type="button"
          class={`persist-influx persist-influx-btn persist-influx--${influxTone}${panel === 'debug' && debugTab.value === 'databases' ? ' is-active' : ''}`}
          aria-pressed={panel === 'debug' && debugTab.value === 'databases'}
          title={`${influx?.lastError ? `InfluxDB error: ${influx.lastError}` : influxLabel} · Click to view or configure Telemetry Push`}
          onClick={openDatabaseSettings}
        >
          <span class="persist-dot" aria-hidden="true" />
          <span>{influxLabel}</span>
        </button>

        {board && hasAnyEnv && (
          <>
            <span class="status-sep" aria-hidden="true" />
            <button
              type="button"
              class={`status-env-btn telemetry-num${envOpen ? ' is-active' : ''}`}
              aria-pressed={envOpen}
              title={envTitle}
              onClick={() => {
                showEnvChart.value = !envOpen;
              }}
            >
              <IconThermo size={12} />
              {showEnvBoardOrigin && board && (
                <span>{board.boardId} · </span>
              )}
              {hasBoardEnv && (
                <span class="status-env-segment">
                  <span class={boardOffline ? 'status-env-dim' : undefined}>
                    SHT31{' '}
                    <strong>
                      {isBoardTempValid(board.system.boardTempC)
                        ? `${board.system.boardTempC.toFixed(1)}°C`
                        : '—'}
                    </strong>{' '}
                    ·{' '}
                    <strong>
                      {isBoardRhValid(board.system.boardHumidityPct)
                        ? `${board.system.boardHumidityPct.toFixed(1)}%`
                        : '—'}
                    </strong>
                  </span>
                  {boardOffline && !extInfo.supported && (
                    <EnvStatusPill badge="OFFLINE" tone="off" />
                  )}
                </span>
              )}
              {hasBoardEnv && extInfo.supported && (
                <span aria-hidden="true">|</span>
              )}
              {extInfo.supported && (
                <span class="status-env-segment">
                  <span>BME280</span>
                  {extInfo.hasValues && (
                    <span class={extInfo.dimValues ? 'status-env-dim' : undefined}>
                      <strong>
                        {board.extEnv.temperatureC !== null ? `${board.extEnv.temperatureC.toFixed(1)}°C` : '—'}
                      </strong>
                      {board.extEnv.humidityPct !== null ? ` · ${board.extEnv.humidityPct.toFixed(1)}%` : ''}
                      {board.extEnv.pressureHpa !== null ? ` · ${board.extEnv.pressureHpa.toFixed(1)} hPa` : ''}
                    </span>
                  )}
                  {extInfo.badge && (
                    <EnvStatusPill badge={extInfo.badge} tone={extInfo.tone} />
                  )}
                </span>
              )}
            </button>
          </>
        )}
      </div>

      <div class="status-bar-right">
        <button
          type="button"
          class={`status-toggle-btn${panel === 'histograms' ? ' is-active' : ''}`}
          aria-pressed={panel === 'histograms'}
          onClick={toggleHistogramsPanel}
          title="Toggle active-window Voltage & Current histograms"
        >
          Distributions
        </button>

        <button
          type="button"
          class={`status-toggle-btn${panel === 'anomalies' ? ' is-active' : ''}${anomalyCount > 0 ? ' has-alert' : ''}`}
          aria-pressed={panel === 'anomalies'}
          onClick={toggleAnomaliesPanel}
          title="Toggle Anomalies drawer to jump directly to detected spikes, faults, and tracking errors"
        >
          Anomalies ({anomalyCount})
        </button>

        <button
          type="button"
          class={`status-toggle-btn${panel === 'debug' ? ' is-active' : ''}`}
          aria-pressed={panel === 'debug'}
          onClick={toggleDebugPanel}
          title="Toggle Debug drawer: connections, boards, registers, databases, and export"
        >
          Debug
        </button>

        <span class="status-sep" aria-hidden="true" />

        <button
          type="button"
          class="status-theme-btn"
          aria-label={currentTheme === 'dark' ? 'Switch to Daylight Light theme' : 'Switch to Oscilloscope Dark theme'}
          title={currentTheme === 'dark' ? 'Switch to Light theme' : 'Switch to Dark theme'}
          onClick={toggleTheme}
        >
          {currentTheme === 'dark' ? <IconSun size={13} /> : <IconMoon size={13} />}
        </button>
      </div>
    </footer>
  );
}
