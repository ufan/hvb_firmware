// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  activeChannel,
  dispatchBoardPost,
  dispatchChannelFaultCmd,
  dispatchChannelParam,
  events,
  health,
  setUiMode,
  snapshot,
  uiMode,
  windowFromMs,
  windowToMs,
} from '../store';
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

type DebugTab = 'registers' | 'board' | 'export';

export function DebugDrawer() {
  if (uiMode.value !== 'debug') return null;

  const board = activeBoard.value;
  const ch = activeChannel.value;
  const h = health.value;
  const snap = snapshot.value;
  const evs = events.value;

  const [tab, setTab] = useState<DebugTab>('registers');
  const [pollSecInput, setPollSecInput] = useState<string>(
    String(board?.extEnv.pollIntervalSec ?? 10),
  );

  useEffect(() => {
    if (board) {
      setPollSecInput(String(board.extEnv.pollIntervalSec));
    }
  }, [board?.boardId, board?.extEnv.pollIntervalSec]);

  const influx = snap?.influx ?? h?.influx;
  const csvHref = board
    ? `/api/export/csv?board=${encodeURIComponent(board.boardId)}&ch=${ch?.ch ?? 0}&from=${Math.floor(windowFromMs.value)}&to=${Math.floor(windowToMs.value)}`
    : '#';

  return (
    <section class="debug-drawer" aria-label="Debug diagnostics and data export">
      <div class="debug-drawer-head">
        <div class="debug-tabs" role="tablist" aria-label="Debug sections">
          <button
            type="button"
            role="tab"
            class={`debug-tab${tab === 'registers' ? ' is-active' : ''}`}
            aria-selected={tab === 'registers'}
            onClick={() => setTab('registers')}
          >
            Registers &amp; Calibration{ch ? ` (CH${ch.ch})` : ''}
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${tab === 'board' ? ' is-active' : ''}`}
            aria-selected={tab === 'board'}
            onClick={() => setTab('board')}
          >
            Board, Bus &amp; InfluxDB
          </button>
          <button
            type="button"
            role="tab"
            class={`debug-tab${tab === 'export' ? ' is-active' : ''}`}
            aria-selected={tab === 'export'}
            onClick={() => setTab('export')}
          >
            Events &amp; Export ({evs.length})
          </button>
        </div>

        <div class="debug-drawer-actions">
          <a
            href={csvHref}
            download
            class="btn-export"
            aria-label="Download active channel CSV"
          >
            <IconDownload size={13} />
            <span>CSV</span>
          </a>
          <a
            href="/api/export/sqlite"
            download
            class="btn-export"
            aria-label="Download SQLite snapshot"
          >
            <IconDownload size={13} />
            <span>SQLite</span>
          </a>
          <a
            href="/metrics"
            target="_blank"
            rel="noopener noreferrer"
            class="btn-export"
            aria-label="Open OpenMetrics endpoint"
          >
            <IconExternal size={13} />
            <span>/metrics</span>
          </a>
          <button
            type="button"
            class="icon-btn icon-btn--sm"
            aria-label="Close Debug & Export drawer"
            onClick={() => {
              setUiMode('normal');
            }}
          >
            <IconClose size={14} />
          </button>
        </div>
      </div>

      <div class="debug-drawer-body">
        {tab === 'registers' && ch && board && (
          <div class="debug-grid-3">
            <div class="debug-pane">
              <div class="debug-pane-title">Raw LSBs &amp; ADC</div>
              <dl class="debug-dl">
                <div><dt>voltageRaw</dt><dd class="telemetry-num">{ch.voltageRaw}</dd></div>
                <div><dt>currentRaw</dt><dd class="telemetry-num">{ch.currentRaw}</dd></div>
                <div><dt>targetVoltageRaw</dt><dd class="telemetry-num">{ch.targetVoltageRaw}</dd></div>
                <div><dt>opTargetVoltageRaw</dt><dd class="telemetry-num">{ch.opTargetVoltageRaw}</dd></div>
                <div><dt>rawAdcVoltage</dt><dd class="telemetry-num">{ch.rawAdcVoltage}</dd></div>
                <div><dt>rawAdcCurrent</dt><dd class="telemetry-num">{ch.rawAdcCurrent}</dd></div>
                <div><dt>currentUnitExp</dt><dd class="telemetry-num">10^{board.system.currentUnitExp} A/LSB</dd></div>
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
                    {ch.config.rampUpStepRaw}/{ch.config.rampUpInterval} · {ch.config.rampDownStepRaw}/{ch.config.rampDownInterval}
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
              <div class="debug-pane-title">Bitmasks &amp; Channel Commands</div>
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
              </dl>
              <div class="debug-btn-row">
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchChannelFaultCmd(board.boardId, ch.ch, 'clear-active')}
                >
                  Clear Active Fault
                </button>
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchChannelFaultCmd(board.boardId, ch.ch, 'clear-history')}
                >
                  Clear History
                </button>
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchChannelParam(board.boardId, ch.ch, 'save')}
                >
                  Save CH Params
                </button>
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchChannelParam(board.boardId, ch.ch, 'load')}
                >
                  Load CH Params
                </button>
              </div>
            </div>
          </div>
        )}

        {tab === 'board' && board && (
          <div class="debug-grid-3">
            <div class="debug-pane">
              <div class="debug-pane-title">Board Identity &amp; Transport</div>
              <dl class="debug-dl">
                <div><dt>Variant / Rev</dt><dd class="telemetry-num">{board.system.variantName} ({board.system.hwRevisionLabel || 'rev ?'})</dd></div>
                <div><dt>Protocol / FW</dt><dd class="telemetry-num">v{board.system.protoMajor}.{board.system.protoMinor} · {formatFwVersion(board.system.fwVersion)}</dd></div>
                <div><dt>Port / Baud / Slave</dt><dd class="telemetry-num">{board.port || '—'} · {board.baudRate} · ID {board.slaveId}</dd></div>
                <div><dt>Uptime / OpMode</dt><dd class="telemetry-num">{formatDurationMs(board.system.uptimeSec * 1000)} · {board.system.activeOpMode}</dd></div>
                <div><dt>SysStatus / Fault</dt><dd class="telemetry-num">{formatHex16(board.system.sysStatus)} / {formatHex16(board.system.faultCause)}</dd></div>
                <div><dt>Last Bus Error</dt><dd class="telemetry-num">{board.lastError || 'none'}</dd></div>
              </dl>
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">Board Controls &amp; Ext Env</div>
              <div class="debug-btn-row">
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchBoardPost(board.boardId, 'mode/normal', 'Normal mode')}
                >
                  Mode: Normal
                </button>
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchBoardPost(board.boardId, 'mode/automatic', 'Automatic mode')}
                >
                  Mode: Auto
                </button>
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchBoardPost(board.boardId, 'params/save', 'Save board params')}
                >
                  Save Board
                </button>
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchBoardPost(board.boardId, 'params/load', 'Load board params')}
                >
                  Load Board
                </button>
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => void dispatchBoardPost(board.boardId, 'reconnect', 'Reconnect')}
                >
                  Reconnect
                </button>
              </div>
              <div class="debug-inline-form">
                <label for="ext-poll-sec">Ext Env Poll (s):</label>
                <input
                  id="ext-poll-sec"
                  name="ext_env_poll_sec"
                  type="number"
                  inputMode="numeric"
                  autocomplete="off"
                  min="0"
                  max="3600"
                  class="thresh-input telemetry-num"
                  value={pollSecInput}
                  onInput={(e) => setPollSecInput((e.currentTarget as HTMLInputElement).value)}
                />
                <button
                  type="button"
                  class="btn-mini"
                  onClick={() => {
                    const sec = Number.parseInt(pollSecInput, 10);
                    if (Number.isFinite(sec) && sec >= 0) {
                      void dispatchBoardPost(board.boardId, 'ext-env/poll-interval', `Ext poll ${sec}s`, {
                        seconds: sec,
                      });
                    }
                  }}
                >
                  Apply
                </button>
              </div>
              <div class="debug-kv-note telemetry-num">
                ExtEnv: {board.extEnv.statusText} · T={board.extEnv.temperatureC?.toFixed(1) ?? '—'}°C · RH={board.extEnv.humidityPct?.toFixed(1) ?? '—'}% · P={board.extEnv.pressureHpa?.toFixed(1) ?? '—'} hPa
              </div>
            </div>

            <div class="debug-pane">
              <div class="debug-pane-title">SQLite WAL &amp; InfluxDB Push</div>
              <dl class="debug-dl">
                <div><dt>SQLite Samples</dt><dd class="telemetry-num">{formatCount(h?.sampleCount ?? 0)}</dd></div>
                <div><dt>SQLite File Size</dt><dd class="telemetry-num">{formatBytes(h?.dbSizeBytes ?? 0)}</dd></div>
                <div><dt>InfluxDB Status</dt><dd class="telemetry-num">{influx?.enabled ? (influx.connected ? 'CONNECTED' : 'DISCONNECTED') : 'DISABLED'}</dd></div>
                <div><dt>Pushed / Lag Rows</dt><dd class="telemetry-num">{formatCount(influx?.pushedRows ?? 0)} / {formatCount(influx?.lagRows ?? 0)}</dd></div>
                <div><dt>Last Push</dt><dd class="telemetry-num">{influx?.lastPushMs ? formatDateTimeShort(influx.lastPushMs) : '—'}</dd></div>
                <div><dt>Influx Error</dt><dd class="telemetry-num">{influx?.lastError || 'none'}</dd></div>
              </dl>
            </div>
          </div>
        )}

        {tab === 'export' && (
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
