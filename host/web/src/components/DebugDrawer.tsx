// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  activeChannel,
  bottomPanel,
  canNormalWrite,
  debugTab,
  dispatchBoardPost,
  events,
  exportChannelCsv,
  exportSqliteArchive,
  health,
  influxConfig,
  normalWriteBlockReason,
  openMetricsView,
  pruneStorageNow,
  refreshInfluxConfig,
  selectBoardScope,
  seriesData,
  snapshot,
  sseConnected,
  updateInfluxConfig,
  updateStorageRetention,
  windowFromMs,
  windowToMs,
  type DebugDrawerTab,
} from '../store';
import { isDesktopShell } from '../transport';
import {
  decodeChStatus,
  decodeFaultCause,
  formatBytes,
  formatCount,
  formatDateTimeShort,
  formatDurationMs,
  formatFwVersion,
  formatHex16,
} from '../format';
import { IconClose, IconDownload, IconExternal } from '../icons';

export function DebugDrawer() {
  if (bottomPanel.value !== 'debug') return null;

  const board = activeBoard.value;
  const ch = activeChannel.value;
  const h = health.value;
  const snap = snapshot.value;
  const evs = events.value;
  const sData = seriesData.value;
  const connected = sseConnected.value;
  const boards = snap?.boards ?? [];

  const tab = debugTab.value;
  const setTab = (next: DebugDrawerTab) => {
    debugTab.value = next;
  };
  const [rawDaysDraft, setRawDaysDraft] = useState<string>(
    String(h?.retention?.rawRetentionDays ?? 7),
  );
  const [rollupDaysDraft, setRollupDaysDraft] = useState<string>(
    String(h?.retention?.rollupRetentionDays ?? 90),
  );
  const [retentionDirty, setRetentionDirty] = useState<boolean>(false);
  const [retentionBusy, setRetentionBusy] = useState<boolean>(false);
  const [pruneBusy, setPruneBusy] = useState<boolean>(false);

  const iCfg = influxConfig.value;
  const [influxEnabledDraft, setInfluxEnabledDraft] = useState<boolean>(iCfg?.enabled ?? false);
  const [influxUrlDraft, setInfluxUrlDraft] = useState<string>(iCfg?.url ?? '');
  const [influxOrgDraft, setInfluxOrgDraft] = useState<string>(iCfg?.org ?? 'jianwei');
  const [influxBucketDraft, setInfluxBucketDraft] = useState<string>(iCfg?.bucket ?? 'psb_test');
  const [influxTokenDraft, setInfluxTokenDraft] = useState<string>('');
  const [influxClearToken, setInfluxClearToken] = useState<boolean>(false);
  const [influxBatchDraft, setInfluxBatchDraft] = useState<string>(String(iCfg?.batchSize ?? 500));
  const [influxIntervalDraft, setInfluxIntervalDraft] = useState<string>(
    String(iCfg?.intervalMs ?? 2000),
  );
  const [influxTimeoutDraft, setInfluxTimeoutDraft] = useState<string>(
    String(iCfg?.requestTimeoutSec ?? 5),
  );
  const [influxDirty, setInfluxDirty] = useState<boolean>(false);
  const [influxBusy, setInfluxBusy] = useState<boolean>(false);

  useEffect(() => {
    if (tab === 'databases') {
      void refreshInfluxConfig();
    }
  }, [tab]);

  useEffect(() => {
    if (!influxDirty && iCfg) {
      setInfluxEnabledDraft(iCfg.enabled);
      setInfluxUrlDraft(iCfg.url);
      setInfluxOrgDraft(iCfg.org || 'jianwei');
      setInfluxBucketDraft(iCfg.bucket || 'psb_test');
      setInfluxTokenDraft('');
      setInfluxClearToken(false);
      setInfluxBatchDraft(String(iCfg.batchSize || 500));
      setInfluxIntervalDraft(String(iCfg.intervalMs || 2000));
      setInfluxTimeoutDraft(String(iCfg.requestTimeoutSec || 5));
    }
  }, [
    iCfg?.enabled,
    iCfg?.url,
    iCfg?.org,
    iCfg?.bucket,
    iCfg?.hasToken,
    iCfg?.batchSize,
    iCfg?.intervalMs,
    iCfg?.requestTimeoutSec,
    influxDirty,
  ]);

  const handleSaveInflux = async () => {
    const batchVal = Math.max(1, Math.min(10000, Math.round(Number.parseInt(influxBatchDraft, 10) || 500)));
    const intervalVal = Math.max(50, Math.min(300000, Math.round(Number.parseInt(influxIntervalDraft, 10) || 2000)));
    const timeoutVal = Math.max(1, Math.min(60, Number.parseFloat(influxTimeoutDraft) || 5));
    setInfluxBusy(true);
    try {
      const ok = await updateInfluxConfig({
        enabled: influxEnabledDraft,
        url: influxUrlDraft.trim(),
        org: influxOrgDraft.trim(),
        bucket: influxBucketDraft.trim(),
        token: influxTokenDraft,
        clearToken: influxClearToken,
        batchSize: batchVal,
        intervalMs: intervalVal,
        requestTimeoutSec: timeoutVal,
        persist: true,
      });
      if (ok) {
        setInfluxTokenDraft('');
        setInfluxClearToken(false);
        setInfluxBatchDraft(String(batchVal));
        setInfluxIntervalDraft(String(intervalVal));
        setInfluxTimeoutDraft(String(timeoutVal));
        setInfluxDirty(false);
      }
    } finally {
      setInfluxBusy(false);
    }
  };

  useEffect(() => {
    if (!retentionDirty && h?.retention) {
      setRawDaysDraft(String(h.retention.rawRetentionDays));
      setRollupDaysDraft(String(h.retention.rollupRetentionDays));
    }
  }, [h?.retention?.rawRetentionDays, h?.retention?.rollupRetentionDays, retentionDirty]);

  const handleSaveRetention = async () => {
    const rawVal = Math.max(0, Math.round(Number.parseInt(rawDaysDraft, 10) || 0));
    const rollupVal = Math.max(0, Math.round(Number.parseInt(rollupDaysDraft, 10) || 0));
    setRetentionBusy(true);
    try {
      const ok = await updateStorageRetention(rawVal, rollupVal);
      if (ok) {
        setRawDaysDraft(String(rawVal));
        setRollupDaysDraft(String(rollupVal));
        setRetentionDirty(false);
      }
    } finally {
      setRetentionBusy(false);
    }
  };

  const handlePruneNow = async () => {
    setPruneBusy(true);
    try {
      await pruneStorageNow();
    } finally {
      setPruneBusy(false);
    }
  };

  const influx = snap?.influx ?? h?.influx;
  const writeEnabled = canNormalWrite.value;
  const writeBlockReason = normalWriteBlockReason.value;
  const desktopMode = isDesktopShell();

  return (
    <section class="debug-drawer" aria-label="Debug diagnostics for connections, boards, and databases">
      <div class="debug-drawer-head">
        <div class="debug-tabs" role="tablist" aria-label="Debug sections">
          <button
            type="button"
            role="tab"
            class={`debug-tab${tab === 'connections' ? ' is-active' : ''}`}
            aria-selected={tab === 'connections'}
            onClick={() => setTab('connections')}
          >
            Connections &amp; Boards ({boards.length})
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${tab === 'databases' ? ' is-active' : ''}`}
            aria-selected={tab === 'databases'}
            onClick={() => setTab('databases')}
          >
            Databases &amp; Sync
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${tab === 'registers' ? ' is-active' : ''}`}
            aria-selected={tab === 'registers'}
            onClick={() => setTab('registers')}
          >
            Registers &amp; ADC{ch ? ` (CH${ch.ch})` : ''}
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${tab === 'events' ? ' is-active' : ''}`}
            aria-selected={tab === 'events'}
            onClick={() => setTab('events')}
          >
            Events ({evs.length})
          </button>
        </div>

        <div class="debug-drawer-actions">
          <button
            type="button"
            class="btn-export"
            disabled={!board}
            aria-label="Download active channel CSV"
            onClick={() => {
              if (board) {
                void exportChannelCsv(
                  board.boardId,
                  ch?.ch ?? 0,
                  windowFromMs.value,
                  windowToMs.value,
                );
              }
            }}
          >
            <IconDownload size={13} />
            <span>CSV</span>
          </button>
          <button
            type="button"
            class="btn-export"
            aria-label="Download SQLite snapshot"
            onClick={() => void exportSqliteArchive()}
          >
            <IconDownload size={13} />
            <span>SQLite</span>
          </button>
          <button
            type="button"
            class="btn-export"
            aria-label="Open OpenMetrics endpoint"
            onClick={() => void openMetricsView()}
          >
            <IconExternal size={13} />
            <span>/metrics</span>
          </button>
          <button
            type="button"
            class="icon-btn icon-btn--sm"
            aria-label="Close Debug drawer"
            onClick={() => {
              bottomPanel.value = 'none';
            }}
          >
            <IconClose size={14} />
          </button>
        </div>
      </div>

      <div class="debug-drawer-body">
        {tab === 'connections' && (
          <div class="debug-grid-3">
            <div class="debug-pane">
              <div class="debug-pane-title">Service &amp; Live Stream</div>
              <dl class="debug-dl">
                <div>
                  <dt>{desktopMode ? 'Desktop Live Push' : 'SSE Live Stream'}</dt>
                  <dd class="telemetry-num">
                    {connected ? 'CONNECTED (1 Hz)' : 'RECONNECTING (poll fallback)'}
                  </dd>
                </div>
                <div>
                  <dt>Service Uptime</dt>
                  <dd class="telemetry-num">{h ? formatDurationMs(h.uptimeMs) : '—'}</dd>
                </div>
                <div>
                  <dt>Boards Online</dt>
                  <dd class="telemetry-num">
                    {h ? `${h.boardsOnline} / ${h.boardsTotal}` : `${boards.filter((b) => b.state === 'online').length} / ${boards.length}`}
                  </dd>
                </div>
                <div>
                  <dt>Instance ID</dt>
                  <dd class="telemetry-num">{snap?.serviceInstanceId || '—'}</dd>
                </div>
                <div>
                  <dt>Topology / Event Seq</dt>
                  <dd class="telemetry-num">
                    rev {snap?.topologyRevision ?? 0} · #{snap?.eventSequence ?? 0}
                  </dd>
                </div>
              </dl>
              {boards.length > 0 && (
                <div class="debug-board-list">
                  {boards.map((b) => (
                    <button
                      key={b.boardId}
                      type="button"
                      class={`debug-board-chip${board?.boardId === b.boardId ? ' is-selected' : ''}`}
                      onClick={() => selectBoardScope(b.boardId, 0)}
                    >
                      <span class={`debug-dot debug-dot--${b.state}`} aria-hidden="true" />
                      <span class="telemetry-num">{b.boardId}</span>
                      <span class="debug-board-meta telemetry-num">
                        {b.port || '—'} · ID {b.slaveId}
                      </span>
                    </button>
                  ))}
                </div>
              )}
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">
                Active Board Transport{board ? ` (${board.boardId})` : ''}
              </div>
              {board ? (
                <>
                  <dl class="debug-dl">
                    <div>
                      <dt>State / OpMode</dt>
                      <dd class="telemetry-num">{board.state.toUpperCase()} · {board.system.activeOpMode}</dd>
                    </div>
                    <div>
                      <dt>Variant / HW Rev</dt>
                      <dd class="telemetry-num">
                        {board.system.variantName} ({board.system.hwRevisionLabel || 'rev ?'})
                      </dd>
                    </div>
                    <div>
                      <dt>Protocol / FW</dt>
                      <dd class="telemetry-num">
                        v{board.system.protoMajor}.{board.system.protoMinor} · {formatFwVersion(board.system.fwVersion)}
                      </dd>
                    </div>
                    <div>
                      <dt>Port / Baud / Slave</dt>
                      <dd class="telemetry-num">
                        {board.port || '—'} · {board.baudRate} · ID {board.slaveId}
                      </dd>
                    </div>
                    <div>
                      <dt>MCU Uptime</dt>
                      <dd class="telemetry-num">{formatDurationMs(board.system.uptimeSec * 1000)}</dd>
                    </div>
                    <div>
                      <dt>Last Bus Error</dt>
                      <dd class="telemetry-num">{board.lastError || 'none'}</dd>
                    </div>
                  </dl>
                  <div class="debug-btn-row">
                    <button
                      type="button"
                      class="btn-mini"
                      disabled={!writeEnabled}
                      title={!writeEnabled ? writeBlockReason : undefined}
                      onClick={() => void dispatchBoardPost(board.boardId, 'connect', 'Connect')}
                    >
                      Connect
                    </button>
                    <button
                      type="button"
                      class="btn-mini"
                      disabled={!writeEnabled}
                      title={!writeEnabled ? writeBlockReason : undefined}
                      onClick={() => void dispatchBoardPost(board.boardId, 'reconnect', 'Reconnect')}
                    >
                      Reconnect
                    </button>
                    <button
                      type="button"
                      class="btn-mini"
                      disabled={!writeEnabled}
                      title={!writeEnabled ? writeBlockReason : undefined}
                      onClick={() => void dispatchBoardPost(board.boardId, 'disconnect', 'Disconnect')}
                    >
                      Disconnect
                    </button>
                  </div>
                </>
              ) : (
                <div class="search-empty">No board connected.</div>
              )}
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">Board Flags &amp; Sensors</div>
              {board ? (
                <dl class="debug-dl">
                  <div>
                    <dt>SYS_STATUS / FAULT</dt>
                    <dd class="telemetry-num">
                      {formatHex16(board.system.sysStatus)} / {formatHex16(board.system.faultCause)}
                    </dd>
                  </div>
                  <div>
                    <dt>SYS_CAP / CH_MASK</dt>
                    <dd class="telemetry-num">
                      {formatHex16(board.system.sysCapFlags)} / {formatHex16(board.system.activeChMask)} ({board.system.supportedChannels} ch)
                    </dd>
                  </div>
                  <div>
                    <dt>Current Scale</dt>
                    <dd class="telemetry-num">10^{board.system.currentUnitExp} A/LSB</dd>
                  </div>
                  <div>
                    <dt>On-Board SHT31</dt>
                    <dd class="telemetry-num">
                      {board.system.boardTempC.toFixed(1)}°C (raw {board.system.boardTempRaw}) · {board.system.boardHumidityPct.toFixed(1)}% (raw {board.system.boardHumidityRaw})
                    </dd>
                  </div>
                  <div>
                    <dt>Ext BME280 Status</dt>
                    <dd class="telemetry-num">
                      {board.extEnv.supported ? `${board.extEnv.statusText} (${formatHex16(board.extEnv.status)})` : 'NOT SUPPORTED'}
                    </dd>
                  </div>
                  <div>
                    <dt>Ext BME280 Values</dt>
                    <dd class="telemetry-num">
                      T={board.extEnv.temperatureC?.toFixed(1) ?? '—'}°C · RH={board.extEnv.humidityPct?.toFixed(1) ?? '—'}% · P={board.extEnv.pressureHpa?.toFixed(1) ?? '—'} hPa (poll {board.extEnv.pollIntervalSec}s)
                    </dd>
                  </div>
                </dl>
              ) : (
                <div class="search-empty">No board selected.</div>
              )}
            </div>
          </div>
        )}

        {tab === 'databases' && (
          <div class="debug-grid-4">
            <div class="debug-pane">
              <div class="debug-pane-title">Local SQLite WAL Store</div>
              <dl class="debug-dl">
                <div><dt>Health Status</dt><dd class="telemetry-num">{h?.ok ? (h.status || 'OK').toUpperCase() : 'UNKNOWN'}</dd></div>
                <div><dt>Total Samples</dt><dd class="telemetry-num">{formatCount(h?.sampleCount ?? 0)}</dd></div>
                <div><dt>Database Size</dt><dd class="telemetry-num">{formatBytes(h?.dbSizeBytes ?? 0)}</dd></div>
                <div><dt>Active Query Tier</dt><dd class="telemetry-num">{sData?.tier ?? '—'} ({sData?.points.length ?? 0} pts / {sData?.env.length ?? 0} env)</dd></div>
                <div>
                  <dt>Active Window</dt>
                  <dd class="telemetry-num">
                    {formatDateTimeShort(windowFromMs.value)} → {formatDateTimeShort(windowToMs.value)}
                  </dd>
                </div>
              </dl>
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">Local SQLite Retention</div>
              <div class="retention-form">
                <label class="retention-field">
                  <span>1 Hz raw samples (days, 0 = unlimited)</span>
                  <input
                    type="number"
                    min="0"
                    step="1"
                    class="retention-input telemetry-num"
                    value={rawDaysDraft}
                    disabled={retentionBusy}
                    onInput={(e) => {
                      setRawDaysDraft((e.currentTarget as HTMLInputElement).value);
                      setRetentionDirty(true);
                    }}
                  />
                </label>
                <label class="retention-field">
                  <span>1-min rollups &amp; events (days, 0 = unlimited)</span>
                  <input
                    type="number"
                    min="0"
                    step="1"
                    class="retention-input telemetry-num"
                    value={rollupDaysDraft}
                    disabled={retentionBusy}
                    onInput={(e) => {
                      setRollupDaysDraft((e.currentTarget as HTMLInputElement).value);
                      setRetentionDirty(true);
                    }}
                  />
                </label>
                <div class="retention-meta telemetry-num">
                  <span>
                    Last prune:{' '}
                    {h?.retention?.lastPruneMs
                      ? `${formatDateTimeShort(h.retention.lastPruneMs)} (${formatCount(h.retention.lastDeletedRows)} rows)`
                      : 'never'}
                  </span>
                </div>
                <div class="debug-btn-row">
                  <button
                    type="button"
                    class={`btn-apply${retentionDirty ? ' is-primary' : ''}`}
                    disabled={retentionBusy || !writeEnabled}
                    title={!writeEnabled ? writeBlockReason : undefined}
                    onClick={() => void handleSaveRetention()}
                  >
                    {retentionBusy ? 'Saving…' : 'Save Policy'}
                  </button>
                  <button
                    type="button"
                    class="btn-mini"
                    disabled={pruneBusy || !writeEnabled}
                    title={!writeEnabled ? writeBlockReason : undefined}
                    onClick={() => void handlePruneNow()}
                  >
                    {pruneBusy ? 'Pruning…' : 'Prune & Compact Now'}
                  </button>
                </div>
              </div>
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">Remote InfluxDB v2 Push Sink</div>
              <dl class="debug-dl">
                <div>
                  <dt>Sink State</dt>
                  <dd class="telemetry-num">
                    {influx?.enabled ? (influx.connected ? 'CONNECTED' : 'DISCONNECTED') : 'DISABLED'}
                  </dd>
                </div>
                <div><dt>Pushed Rows</dt><dd class="telemetry-num">{formatCount(influx?.pushedRows ?? 0)}</dd></div>
                <div><dt>Pending Lag Rows</dt><dd class="telemetry-num">{formatCount(influx?.lagRows ?? 0)}</dd></div>
                <div><dt>Last Push</dt><dd class="telemetry-num">{influx?.lastPushMs ? formatDateTimeShort(influx.lastPushMs) : '—'}</dd></div>
                <div><dt>Last Sink Error</dt><dd class="telemetry-num">{influx?.lastError || 'none'}</dd></div>
              </dl>

              {iCfg?.editable && (
                <div class="influx-form">
                  <label class="influx-toggle">
                    <input
                      type="checkbox"
                      checked={influxEnabledDraft}
                      disabled={influxBusy || !writeEnabled}
                      onChange={(e) => {
                        setInfluxEnabledDraft((e.currentTarget as HTMLInputElement).checked);
                        setInfluxDirty(true);
                      }}
                    />
                    <span>Enable InfluxDB v2 telemetry push</span>
                  </label>

                  <label class="influx-field">
                    <span>URL</span>
                    <input
                      type="url"
                      class="influx-input telemetry-num"
                      placeholder="http://127.0.0.1:8086"
                      value={influxUrlDraft}
                      disabled={influxBusy || !writeEnabled}
                      onInput={(e) => {
                        setInfluxUrlDraft((e.currentTarget as HTMLInputElement).value);
                        setInfluxDirty(true);
                      }}
                    />
                  </label>

                  <div class="influx-row-2">
                    <label class="influx-field">
                      <span>Org</span>
                      <input
                        type="text"
                        class="influx-input"
                        placeholder="jianwei"
                        value={influxOrgDraft}
                        disabled={influxBusy || !writeEnabled}
                        onInput={(e) => {
                          setInfluxOrgDraft((e.currentTarget as HTMLInputElement).value);
                          setInfluxDirty(true);
                        }}
                      />
                    </label>
                    <label class="influx-field">
                      <span>Bucket</span>
                      <input
                        type="text"
                        class="influx-input"
                        placeholder="psb_test"
                        value={influxBucketDraft}
                        disabled={influxBusy || !writeEnabled}
                        onInput={(e) => {
                          setInfluxBucketDraft((e.currentTarget as HTMLInputElement).value);
                          setInfluxDirty(true);
                        }}
                      />
                    </label>
                  </div>

                  <div class="influx-token-row">
                    <label class="influx-field influx-field--grow">
                      <span>Token</span>
                      <input
                        type="password"
                        class="influx-input"
                        autocomplete="off"
                        placeholder={
                          iCfg.hasToken && !influxClearToken
                            ? 'Saved (leave blank to keep)'
                            : 'InfluxDB API token'
                        }
                        value={influxTokenDraft}
                        disabled={influxBusy || !writeEnabled}
                        onInput={(e) => {
                          setInfluxTokenDraft((e.currentTarget as HTMLInputElement).value);
                          setInfluxClearToken(false);
                          setInfluxDirty(true);
                        }}
                      />
                    </label>
                    {iCfg.hasToken && !influxClearToken && (
                      <button
                        type="button"
                        class="btn-mini"
                        disabled={influxBusy || !writeEnabled}
                        title="Clear saved InfluxDB token on next save"
                        onClick={() => {
                          setInfluxTokenDraft('');
                          setInfluxClearToken(true);
                          setInfluxDirty(true);
                        }}
                      >
                        Clear
                      </button>
                    )}
                  </div>

                  <div class="influx-row-3">
                    <label class="influx-field">
                      <span>Batch</span>
                      <input
                        type="number"
                        min={1}
                        max={10000}
                        step={50}
                        class="influx-input influx-input--num telemetry-num"
                        value={influxBatchDraft}
                        disabled={influxBusy || !writeEnabled}
                        onInput={(e) => {
                          setInfluxBatchDraft((e.currentTarget as HTMLInputElement).value);
                          setInfluxDirty(true);
                        }}
                      />
                    </label>
                    <label class="influx-field">
                      <span>Interval ms</span>
                      <input
                        type="number"
                        min={50}
                        max={300000}
                        step={250}
                        class="influx-input influx-input--num telemetry-num"
                        value={influxIntervalDraft}
                        disabled={influxBusy || !writeEnabled}
                        onInput={(e) => {
                          setInfluxIntervalDraft((e.currentTarget as HTMLInputElement).value);
                          setInfluxDirty(true);
                        }}
                      />
                    </label>
                    <label class="influx-field">
                      <span>Timeout s</span>
                      <input
                        type="number"
                        min={1}
                        max={60}
                        step={1}
                        class="influx-input influx-input--num telemetry-num"
                        value={influxTimeoutDraft}
                        disabled={influxBusy || !writeEnabled}
                        onInput={(e) => {
                          setInfluxTimeoutDraft((e.currentTarget as HTMLInputElement).value);
                          setInfluxDirty(true);
                        }}
                      />
                    </label>
                  </div>

                  {iCfg.configPath && (
                    <div class="retention-meta telemetry-num" title={iCfg.configPath}>
                      Config: {iCfg.configPath}
                    </div>
                  )}

                  <div class="debug-btn-row">
                    <button
                      type="button"
                      class={`btn-apply${influxDirty ? ' is-primary' : ''}`}
                      disabled={influxBusy || !writeEnabled}
                      title={!writeEnabled ? writeBlockReason : undefined}
                      onClick={() => void handleSaveInflux()}
                    >
                      {influxBusy ? 'Saving…' : 'Save & Apply'}
                    </button>
                  </div>
                </div>
              )}
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">Export &amp; Observability Endpoints</div>
              <dl class="debug-dl">
                <div><dt>Window CSV</dt><dd class="telemetry-num">/api/export/csv (active board &amp; CH)</dd></div>
                <div><dt>SQLite Snapshot</dt><dd class="telemetry-num">/api/export/sqlite (consistent backup)</dd></div>
                <div><dt>OpenMetrics</dt><dd class="telemetry-num">/metrics (Prometheus scrape)</dd></div>
                <div><dt>Health JSON</dt><dd class="telemetry-num">/api/health (5s poll)</dd></div>
              </dl>
            </div>
          </div>
        )}

        {tab === 'registers' && ch && board && (
          <div class="debug-grid-3">
            <div class="debug-pane">
              <div class="debug-pane-title">Raw LSBs &amp; ADC (CH{ch.ch})</div>
              <dl class="debug-dl">
                <div><dt>voltageRaw</dt><dd class="telemetry-num">{ch.voltageRaw}</dd></div>
                <div><dt>currentRaw</dt><dd class="telemetry-num">{ch.currentRaw}</dd></div>
                <div><dt>targetVoltageRaw</dt><dd class="telemetry-num">{ch.targetVoltageRaw}</dd></div>
                <div><dt>opTargetVoltageRaw</dt><dd class="telemetry-num">{ch.opTargetVoltageRaw}</dd></div>
                <div><dt>rawAdcVoltage</dt><dd class="telemetry-num">{ch.rawAdcVoltage}</dd></div>
                <div><dt>rawAdcCurrent</dt><dd class="telemetry-num">{ch.rawAdcCurrent}</dd></div>
                <div><dt>CH_CAP_FLAGS</dt><dd class="telemetry-num">{formatHex16(ch.capabilityFlags)}</dd></div>
              </dl>
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">Calibration Coefficients (k, k_exp, b)</div>
              <dl class="debug-dl">
                <div>
                  <dt>DAC Output</dt>
                  <dd class="telemetry-num">
                    k={ch.calibration.outCalK} · exp={ch.calibration.outCalKExp} · b={ch.calibration.outCalB}
                  </dd>
                </div>
                <div>
                  <dt>Voltage ADC</dt>
                  <dd class="telemetry-num">
                    k={ch.calibration.measVCalK} · exp={ch.calibration.measVCalKExp} · b={ch.calibration.measVCalB}
                  </dd>
                </div>
                <div>
                  <dt>Current ADC</dt>
                  <dd class="telemetry-num">
                    k={ch.calibration.measICalK} · exp={ch.calibration.measICalKExp} · b={ch.calibration.measICalB}
                  </dd>
                </div>
                <div>
                  <dt>Ramp Up / Down</dt>
                  <dd class="telemetry-num">
                    {ch.config.rampUpStepRaw}/{ch.config.rampUpInterval}s · {ch.config.rampDownStepRaw}/{ch.config.rampDownInterval}s
                  </dd>
                </div>
                <div>
                  <dt>Recovery / OCP</dt>
                  <dd class="telemetry-num">
                    {ch.config.recoveryPolicy} · {ch.config.iProtMode} ({ch.config.iProtOutputAction})
                  </dd>
                </div>
              </dl>
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">Bitmasks &amp; Fault Counters</div>
              <dl class="debug-dl">
                <div>
                  <dt>CH_STATUS</dt>
                  <dd class="telemetry-num">
                    {formatHex16(ch.status)} ({decodeChStatus(ch.status).join(', ')})
                  </dd>
                </div>
                <div>
                  <dt>ACTIVE_FAULT</dt>
                  <dd class="telemetry-num">
                    {formatHex16(ch.activeFault)} ({decodeFaultCause(ch.activeFault).join(', ')})
                  </dd>
                </div>
                <div>
                  <dt>FAULT_HISTORY</dt>
                  <dd class="telemetry-num">
                    {formatHex16(ch.faultHistory)} ({decodeFaultCause(ch.faultHistory).join(', ')})
                  </dd>
                </div>
                <div>
                  <dt>Retries / Cooldown</dt>
                  <dd class="telemetry-num">
                    {ch.retryCount} / {ch.cooldownSec}s
                  </dd>
                </div>
                <div>
                  <dt>Last Fault TS</dt>
                  <dd class="telemetry-num">{ch.lastFaultTimestamp ? `${ch.lastFaultTimestamp}s` : '—'}</dd>
                </div>
              </dl>
            </div>
          </div>
        )}

        {tab === 'events' && (
          <div class="debug-events-wrap">
            {evs.length === 0 ? (
              <div class="search-empty">No service or audit events recorded yet.</div>
            ) : (
              <table class="debug-events-table">
                <thead>
                  <tr>
                    <th>Timestamp</th>
                    <th>Seq</th>
                    <th>Source</th>
                    <th>Message</th>
                  </tr>
                </thead>
                <tbody>
                  {evs.slice(0, 60).map((ev) => (
                    <tr key={`${ev.sequence}-${ev.tsMs}`}>
                      <td class="telemetry-num">{formatDateTimeShort(ev.tsMs)}</td>
                      <td class="telemetry-num">#{ev.sequence}</td>
                      <td>{ev.source || 'monitor'}</td>
                      <td>{ev.text}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            )}
          </div>
        )}
      </div>
    </section>
  );
}
