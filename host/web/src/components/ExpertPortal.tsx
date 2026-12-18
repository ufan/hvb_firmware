// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  activeChannel,
  canNormalWrite,
  dispatchBoardPost,
  dispatchChannelConfigPost,
  dispatchChannelFaultCmd,
  dispatchChannelParam,
  normalWriteBlockReason,
  selectBoardAndChannel,
  setUiMode,
} from '../store';
import {
  decodeChStatus,
  decodeFaultCause,
  formatCurrentValue,
  formatDurationMs,
  formatFwVersion,
  formatHex16,
  formatSignedVoltage,
} from '../format';

function currentInputUnit(exp: number): { label: string; scaleFromA: number } {
  if (exp <= -9) return { label: 'nA', scaleFromA: 1e9 };
  if (exp <= -6) return { label: 'µA', scaleFromA: 1e6 };
  if (exp <= -3) return { label: 'mA', scaleFromA: 1e3 };
  return { label: 'A', scaleFromA: 1 };
}

export function ExpertPortal() {
  const board = activeBoard.value;
  const ch = activeChannel.value;
  const online = board?.state === 'online';
  const writeEnabled = canNormalWrite.value;
  const writeBlockReason = normalWriteBlockReason.value;

  // Board-level editable fields
  const [startupPolicy, setStartupPolicy] = useState<string>('0');
  const [extPollSec, setExtPollSec] = useState<string>('10');

  // Channel ramp fields (displayed in V and s)
  const [rampUpStepV, setRampUpStepV] = useState<string>('0.0');
  const [rampUpIntS, setRampUpIntS] = useState<string>('1');
  const [rampDownStepV, setRampDownStepV] = useState<string>('0.0');
  const [rampDownIntS, setRampDownIntS] = useState<string>('1');

  // Channel OCP fields
  const [iProtMode, setIProtMode] = useState<string>('Disabled');
  const [iProtAction, setIProtAction] = useState<string>('None');
  const [iLimitPhys, setILimitPhys] = useState<string>('0');
  const [safeBandPct, setSafeBandPct] = useState<string>('10');
  const [derateStepV, setDerateStepV] = useState<string>('0.0');

  // Channel recovery fields
  const [recPolicy, setRecPolicy] = useState<string>('ManualLatch');
  const [retryDelayS, setRetryDelayS] = useState<string>('0');
  const [retryMax, setRetryMax] = useState<string>('0');
  const [retryWindowS, setRetryWindowS] = useState<string>('0');

  const [busyKey, setBusyKey] = useState<string>('');
  const canMutate = Boolean(online && writeEnabled && busyKey === '');

  // Sync board form fields when board or its config changes
  useEffect(() => {
    if (!board) return;
    setStartupPolicy(String(board.systemConfig.startupChannelPolicy));
    setExtPollSec(String(board.extEnv.pollIntervalSec));
  }, [
    board?.boardId,
    board?.systemConfig.startupChannelPolicy,
    board?.extEnv.pollIntervalSec,
  ]);

  const unit = currentInputUnit(board?.system.currentUnitExp ?? -12);
  const lsbA = Math.pow(10, board?.system.currentUnitExp ?? -12);
  const vExp = board?.system.voltageUnitExp ?? -3;
  const lsbV = Math.pow(10, vExp);
  const vDec = vExp <= -3 ? 3 : 1;

  // Sync channel form fields when selected board/channel or its config changes
  useEffect(() => {
    if (!ch || !board) return;
    setRampUpStepV((ch.config.rampUpStepRaw * lsbV).toFixed(vDec));
    setRampUpIntS(String(ch.config.rampUpInterval));
    setRampDownStepV((ch.config.rampDownStepRaw * lsbV).toFixed(vDec));
    setRampDownIntS(String(ch.config.rampDownInterval));

    setIProtMode(ch.config.iProtMode || 'Disabled');
    setIProtAction(ch.config.iProtOutputAction || 'None');
    const physLimit = ch.config.iLimitThresholdA * unit.scaleFromA;
    setILimitPhys(Number.isFinite(physLimit) ? physLimit.toFixed(1) : '0.0');
    setSafeBandPct(String(ch.config.currentSafeBandPct));
    setDerateStepV((ch.config.derateStepRaw * lsbV).toFixed(vDec));

    setRecPolicy(ch.config.recoveryPolicy || 'ManualLatch');
    setRetryDelayS(String(ch.config.autoRetryDelay));
    setRetryMax(String(ch.config.autoRetryMaxCount));
    setRetryWindowS(String(ch.config.autoRetryWindow));
  }, [
    board?.boardId,
    ch?.ch,
    ch?.config.rampUpStepRaw,
    ch?.config.rampUpInterval,
    ch?.config.rampDownStepRaw,
    ch?.config.rampDownInterval,
    ch?.config.iProtMode,
    ch?.config.iProtOutputAction,
    ch?.config.iLimitThresholdRaw,
    ch?.config.currentSafeBandPct,
    ch?.config.derateStepRaw,
    ch?.config.recoveryPolicy,
    ch?.config.autoRetryDelay,
    ch?.config.autoRetryMaxCount,
    ch?.config.autoRetryWindow,
  ]);

  if (!board) {
    return (
      <main class="expert-portal" aria-label="Expert board and channel configuration">
        <div class="expert-empty">
          <span>No RS-485 board configured yet.</span>
          <button
            type="button"
            class="btn-expert-primary"
            style={{ marginLeft: '12px' }}
            onClick={() => setUiMode('connections')}
          >
            Open Connections
          </button>
        </div>
      </main>
    );
  }

  const runBusy = async (key: string, fn: () => Promise<unknown>) => {
    setBusyKey(key);
    try {
      await fn();
    } finally {
      setBusyKey('');
    }
  };

  // Computed ramp slew previews
  const upStepNum = Number.parseFloat(rampUpStepV);
  const upIntNum = Number.parseInt(rampUpIntS, 10);
  const downStepNum = Number.parseFloat(rampDownStepV);
  const downIntNum = Number.parseInt(rampDownIntS, 10);
  const upRateStr =
    Number.isFinite(upStepNum) && Number.isFinite(upIntNum) && upIntNum > 0
      ? `${(upStepNum / upIntNum).toFixed(2)} V/s`
      : '—';
  const downRateStr =
    Number.isFinite(downStepNum) && Number.isFinite(downIntNum) && downIntNum > 0
      ? `${(downStepNum / downIntNum).toFixed(2)} V/s`
      : '—';

  const iLimitPhysNum = Number.parseFloat(iLimitPhys);
  const iLimitRawPreview = Number.isFinite(iLimitPhysNum)
    ? Math.round((iLimitPhysNum / unit.scaleFromA) / lsbA)
    : 0;

  return (
    <main class="expert-portal" aria-label="Expert board and channel configuration">
      <div class="expert-head">
        <div class="expert-head-left">
          <h2 class="expert-title">Expert Configuration</h2>
          <span class={`expert-board-badge expert-board-badge--${online ? 'ok' : 'fault'} telemetry-num`}>
            {board.boardId} · {board.system.variantName}
            {board.system.hwRevisionLabel ? ` ${board.system.hwRevisionLabel}` : ''} · {board.state.toUpperCase()}
          </span>
        </div>

        <div class="expert-head-actions">
          <button
            type="button"
            class="btn-expert-secondary"
            disabled={!canMutate}
            title={!writeEnabled ? writeBlockReason : undefined}
            onClick={() =>
              void runBusy('board-load', () =>
                dispatchBoardPost(board.boardId, 'params/load', 'Load board params from NVS'),
              )
            }
          >
            Load Board NVS
          </button>
          <button
            type="button"
            class="btn-expert-primary"
            disabled={!canMutate}
            title={!writeEnabled ? writeBlockReason : undefined}
            onClick={() =>
              void runBusy('board-save', () =>
                dispatchBoardPost(board.boardId, 'params/save', 'Save board params to NVS'),
              )
            }
          >
            Save Board to NVS
          </button>
          <button
            type="button"
            class="btn-expert-secondary"
            onClick={() => setUiMode('operation')}
          >
            Back to Operation
          </button>
        </div>
      </div>

      {!online ? (
        <div class="expert-banner-warn" role="alert">
          Board <strong>{board.boardId}</strong> is currently <strong>{board.state.toUpperCase()}</strong>. Parameter
          writes are disabled until the board reconnects.
        </div>
      ) : !writeEnabled ? (
        <div class="expert-banner-warn" role="status">
          {writeBlockReason}
        </div>
      ) : null}

      {/* Section 1: Board & System Parameters */}
      <section class="expert-section" aria-label="Board system parameters">
        <div class="expert-section-head">
          <h3 class="expert-section-title">Board System Parameters</h3>
          <span class="expert-meta-strip telemetry-num">
            FW {formatFwVersion(board.system.fwVersion)} · Proto v{board.system.protoMajor}.{board.system.protoMinor} ·{' '}
            {board.port || '—'} @ {board.baudRate} (Slave {board.slaveId}) · Uptime{' '}
            {formatDurationMs(board.system.uptimeSec * 1000)}
          </span>
        </div>

        <div class="expert-grid-3">
          <div class="expert-card">
            <div class="expert-card-title">Operating Mode</div>
            <p class="expert-card-desc">
              Switch firmware between host-controlled <strong>Normal</strong> mode and standalone{' '}
              <strong>Automatic</strong> startup mode.
            </p>
            <div class="expert-btn-row">
              <button
                type="button"
                class={`btn-expert-choice${board.system.activeOpMode === 'Normal' ? ' is-active' : ''}`}
                disabled={!canMutate}
                onClick={() =>
                  void runBusy('mode-normal', () =>
                    dispatchBoardPost(board.boardId, 'mode/normal', 'Normal mode'),
                  )
                }
              >
                Normal
              </button>
              <button
                type="button"
                class={`btn-expert-choice${board.system.activeOpMode === 'Automatic' ? ' is-active' : ''}`}
                disabled={!canMutate}
                onClick={() =>
                  void runBusy('mode-auto', () =>
                    dispatchBoardPost(board.boardId, 'mode/automatic', 'Automatic mode'),
                  )
                }
              >
                Automatic
              </button>
            </div>
            <div class="expert-kv-foot telemetry-num">
              Active: {board.system.activeOpMode} · Configured: {board.systemConfig.operatingMode}
            </div>
          </div>

          <div class="expert-card">
            <div class="expert-card-title">Startup Channel Policy</div>
            <p class="expert-card-desc">
              Determines how operational channel parameters are initialized on MCU boot (does not affect calibration
              coefficients).
            </p>
            <div class="expert-inline-row">
              <select
                aria-label="Startup channel policy"
                class="expert-select"
                value={startupPolicy}
                onChange={(e) => setStartupPolicy((e.currentTarget as HTMLSelectElement).value)}
              >
                <option value="0">0 — Load NVS Op-Config</option>
                <option value="1">1 — Factory Reset Op-Config</option>
              </select>
              <button
                type="button"
                class="btn-expert-apply"
                disabled={!canMutate}
                onClick={() => {
                  const pol = Number.parseInt(startupPolicy, 10);
                  if (pol === 0 || pol === 1) {
                    void runBusy('startup-pol', () =>
                      dispatchBoardPost(board.boardId, 'startup-policy', `Startup policy ${pol}`, {
                        startupChannelPolicy: pol,
                      }),
                    );
                  }
                }}
              >
                Apply
              </button>
            </div>
          </div>

          <div class="expert-card">
            <div class="expert-card-title">External Env Poll Interval (BME280)</div>
            <p class="expert-card-desc">
              Sensor sampling period in seconds (<code>0</code> pauses polling; valid range <code>0–3600 s</code>).
            </p>
            <div class="expert-inline-row">
              <input
                type="number"
                aria-label="External environment poll interval in seconds"
                class="expert-input telemetry-num"
                min="0"
                max="3600"
                disabled={!board.extEnv.supported}
                value={extPollSec}
                onInput={(e) => setExtPollSec((e.currentTarget as HTMLInputElement).value)}
              />
              <span class="expert-unit">s</span>
              <button
                type="button"
                class="btn-expert-apply"
                disabled={!canMutate || !board.extEnv.supported}
                onClick={() => {
                  const sec = Number.parseInt(extPollSec, 10);
                  if (Number.isFinite(sec) && sec >= 0 && sec <= 3600) {
                    void runBusy('ext-poll', () =>
                      dispatchBoardPost(board.boardId, 'ext-env/poll-interval', `Ext poll ${sec}s`, {
                        seconds: sec,
                      }),
                    );
                  }
                }}
              >
                Apply
              </button>
            </div>
            <div class="expert-kv-foot telemetry-num">
              Status: {board.extEnv.supported ? board.extEnv.statusText : 'Not supported on this board'}
            </div>
          </div>
        </div>
      </section>

      {/* Section 2: Channel Parameters */}
      <section class="expert-section expert-ch-folder" aria-label="Per-channel parameters">
        <div class="expert-ch-folder-head">
          <div class="expert-ch-tabs" role="tablist" aria-label="Select channel to configure">
            {board.channels.map((c) => (
              <button
                key={c.ch}
                type="button"
                role="tab"
                aria-selected={ch?.ch === c.ch}
                class={`expert-ch-tab${ch?.ch === c.ch ? ' is-active' : ''}`}
                onClick={() => selectBoardAndChannel(board.boardId, c.ch)}
              >
                <span class="expert-ch-tab-name">CH{c.ch}</span>
                <span class={`expert-ch-state${c.activeFault ? ' is-fault' : c.isOn ? ' is-on' : ''}`}>
                  {c.activeFault ? 'FAULT' : c.isOn ? 'ON' : 'OFF'}
                </span>
                <span class="telemetry-num expert-ch-val">{formatSignedVoltage(c.voltageV)} V</span>
                <span class="telemetry-num expert-ch-val">
                  {formatCurrentValue(c.currentA, board.system.currentUnitExp)}
                </span>
              </button>
            ))}
          </div>

          {ch && (
            <div class="expert-ch-persist">
              <button
                type="button"
                class="btn-expert-secondary"
                disabled={!canMutate}
                onClick={() => void runBusy('ch-load', () => dispatchChannelParam(board.boardId, ch.ch, 'load'))}
              >
                Load CH{ch.ch} NVS
              </button>
              <button
                type="button"
                class="btn-expert-primary"
                disabled={!canMutate}
                onClick={() => void runBusy('ch-save', () => dispatchChannelParam(board.boardId, ch.ch, 'save'))}
              >
                Save CH{ch.ch} to NVS
              </button>
            </div>
          )}
        </div>

        {ch && (
          <div class="expert-ch-folder-body">
          <div class="expert-grid-2">
            {/* Card 1: Ramp Profile */}
            <div class="expert-card">
              <div class="expert-card-head">
                <div class="expert-card-title">Ramp Profile (CH{ch.ch})</div>
                <span class="expert-rate-chip telemetry-num">
                  Up {upRateStr} · Down {downRateStr}
                </span>
              </div>
              <div class="expert-form-grid">
                <label class="expert-field">
                  <span>Ramp Up Step (V)</span>
                  <input
                    type="number"
                    step="0.001"
                    min="0"
                    class="expert-input telemetry-num"
                    value={rampUpStepV}
                    onInput={(e) => setRampUpStepV((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
                <label class="expert-field">
                  <span>Ramp Up Interval (s)</span>
                  <input
                    type="number"
                    step="1"
                    min="0"
                    max="65535"
                    class="expert-input telemetry-num"
                    value={rampUpIntS}
                    onInput={(e) => setRampUpIntS((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
                <label class="expert-field">
                  <span>Ramp Down Step (V)</span>
                  <input
                    type="number"
                    step="0.001"
                    min="0"
                    class="expert-input telemetry-num"
                    value={rampDownStepV}
                    onInput={(e) => setRampDownStepV((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
                <label class="expert-field">
                  <span>Ramp Down Interval (s)</span>
                  <input
                    type="number"
                    step="1"
                    min="0"
                    max="65535"
                    class="expert-input telemetry-num"
                    value={rampDownIntS}
                    onInput={(e) => setRampDownIntS((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
              </div>
              <div class="expert-card-foot">
                <span class="expert-kv-foot telemetry-num">
                  Raw: up {ch.config.rampUpStepRaw}/{ch.config.rampUpInterval}s · down {ch.config.rampDownStepRaw}/
                  {ch.config.rampDownInterval}s
                </span>
                <button
                  type="button"
                  class="btn-expert-apply"
                  disabled={!canMutate}
                  onClick={() => {
                    const upStepRaw = Math.max(0, Math.round(Number.parseFloat(rampUpStepV) / lsbV));
                    const upInt = Math.max(0, Number.parseInt(rampUpIntS, 10));
                    const downStepRaw = Math.max(0, Math.round(Number.parseFloat(rampDownStepV) / lsbV));
                    const downInt = Math.max(0, Number.parseInt(rampDownIntS, 10));
                    if (
                      Number.isFinite(upStepRaw) &&
                      Number.isFinite(upInt) &&
                      Number.isFinite(downStepRaw) &&
                      Number.isFinite(downInt)
                    ) {
                      void runBusy('ramp', () =>
                        dispatchChannelConfigPost(board.boardId, ch.ch, 'ramp', 'Ramp profile', {
                          rampUpStepRaw: upStepRaw,
                          rampUpInterval: upInt,
                          rampDownStepRaw: downStepRaw,
                          rampDownInterval: downInt,
                        }),
                      );
                    }
                  }}
                >
                  Apply Ramp
                </button>
              </div>
            </div>

            {/* Card 2: Over-Current Protection (OCP) */}
            <div class="expert-card">
              <div class="expert-card-head">
                <div class="expert-card-title">Over-Current Protection (CH{ch.ch})</div>
                <span class="expert-rate-chip telemetry-num">
                  raw {iLimitRawPreview} ({unit.label})
                </span>
              </div>
              <div class="expert-form-grid">
                <label class="expert-field">
                  <span>Protection Mode</span>
                  <select
                    class="expert-select"
                    value={iProtMode}
                    onChange={(e) => setIProtMode((e.currentTarget as HTMLSelectElement).value)}
                  >
                    <option value="Disabled">Disabled</option>
                    <option value="FlagOnly">Flag Only</option>
                    <option value="ApplyAction">Apply Output Action</option>
                  </select>
                </label>
                <label class="expert-field">
                  <span>Trip Output Action</span>
                  <select
                    class="expert-select"
                    value={iProtAction}
                    onChange={(e) => setIProtAction((e.currentTarget as HTMLSelectElement).value)}
                  >
                    <option value="None">None</option>
                    <option value="DisableGraceful">Disable Graceful</option>
                    <option value="DisableImmediate">Disable Immediate</option>
                    <option value="ForceZero">Force Output Zero</option>
                  </select>
                </label>
                <label class="expert-field">
                  <span>Current Limit ({unit.label})</span>
                  <input
                    type="number"
                    step="0.1"
                    class="expert-input telemetry-num"
                    value={iLimitPhys}
                    onInput={(e) => setILimitPhys((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
                <label class="expert-field">
                  <span>Safe Band (%)</span>
                  <input
                    type="number"
                    step="1"
                    min="0"
                    max="100"
                    class="expert-input telemetry-num"
                    value={safeBandPct}
                    onInput={(e) => setSafeBandPct((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
                <label class="expert-field">
                  <span>Derate Step (V)</span>
                  <input
                    type="number"
                    step="0.1"
                    min="0"
                    class="expert-input telemetry-num"
                    value={derateStepV}
                    onInput={(e) => setDerateStepV((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
              </div>
              <div class="expert-card-foot">
                <span class="expert-kv-foot telemetry-num">
                  Active: {ch.config.iProtMode} / {ch.config.iProtOutputAction} · Limit{' '}
                  {formatCurrentValue(ch.config.iLimitThresholdA, board.system.currentUnitExp)}
                </span>
                <button
                  type="button"
                  class="btn-expert-apply"
                  disabled={!canMutate}
                  onClick={() => {
                    const threshRaw = Math.max(-2147483648, Math.min(2147483647, iLimitRawPreview));
                    const band = Math.max(0, Math.min(100, Number.parseInt(safeBandPct, 10)));
                    const derateRaw = Math.max(0, Math.round(Number.parseFloat(derateStepV) / lsbV));
                    if (Number.isFinite(threshRaw) && Number.isFinite(band) && Number.isFinite(derateRaw)) {
                      void runBusy('ocp', () =>
                        dispatchChannelConfigPost(board.boardId, ch.ch, 'protection', 'Current protection', {
                          iProtMode,
                          iProtOutputAction: iProtAction,
                          iLimitThresholdRaw: threshRaw,
                          currentSafeBandPct: band,
                          derateStepRaw: derateRaw,
                        }),
                      );
                    }
                  }}
                >
                  Apply Protection
                </button>
              </div>
            </div>

            {/* Card 3: Fault Recovery & Fault Controls */}
            <div class="expert-card">
              <div class="expert-card-head">
                <div class="expert-card-title">Fault Recovery &amp; Clearing (CH{ch.ch})</div>
                <span class="expert-rate-chip telemetry-num">
                  Retries {ch.retryCount} · Cooldown {ch.cooldownSec}s
                </span>
              </div>
              <div class="expert-form-grid">
                <label class="expert-field">
                  <span>Recovery Policy</span>
                  <select
                    class="expert-select"
                    value={recPolicy}
                    onChange={(e) => setRecPolicy((e.currentTarget as HTMLSelectElement).value)}
                  >
                    <option value="ManualLatch">Manual Latch</option>
                    <option value="AutoRetry">Auto Retry</option>
                    <option value="AutoDerate">Auto Derate &amp; Retry</option>
                    <option value="NeverRetry">Never Retry</option>
                  </select>
                </label>
                <label class="expert-field">
                  <span>Retry Delay (s)</span>
                  <input
                    type="number"
                    min="0"
                    max="65535"
                    class="expert-input telemetry-num"
                    value={retryDelayS}
                    onInput={(e) => setRetryDelayS((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
                <label class="expert-field">
                  <span>Max Retries</span>
                  <input
                    type="number"
                    min="0"
                    max="65535"
                    class="expert-input telemetry-num"
                    value={retryMax}
                    onInput={(e) => setRetryMax((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
                <label class="expert-field">
                  <span>Retry Window (s)</span>
                  <input
                    type="number"
                    min="0"
                    max="65535"
                    class="expert-input telemetry-num"
                    value={retryWindowS}
                    onInput={(e) => setRetryWindowS((e.currentTarget as HTMLInputElement).value)}
                  />
                </label>
              </div>
              <div class="expert-card-foot">
                <div class="expert-btn-row">
                  <button
                    type="button"
                    class="btn-mini"
                    disabled={!canMutate}
                    onClick={() =>
                      void runBusy('clr-act', () => dispatchChannelFaultCmd(board.boardId, ch.ch, 'clear-active'))
                    }
                  >
                    Clear Active Fault
                  </button>
                  <button
                    type="button"
                    class="btn-mini"
                    disabled={!canMutate}
                    onClick={() =>
                      void runBusy('clr-hist', () => dispatchChannelFaultCmd(board.boardId, ch.ch, 'clear-history'))
                    }
                  >
                    Clear Fault History
                  </button>
                </div>
                <button
                  type="button"
                  class="btn-expert-apply"
                  disabled={!canMutate}
                  onClick={() => {
                    const delay = Math.max(0, Number.parseInt(retryDelayS, 10));
                    const maxCount = Math.max(0, Number.parseInt(retryMax, 10));
                    const win = Math.max(0, Number.parseInt(retryWindowS, 10));
                    if (Number.isFinite(delay) && Number.isFinite(maxCount) && Number.isFinite(win)) {
                      void runBusy('recovery', () =>
                        dispatchChannelConfigPost(board.boardId, ch.ch, 'recovery', 'Fault recovery', {
                          recoveryPolicy: recPolicy,
                          autoRetryDelay: delay,
                          autoRetryMaxCount: maxCount,
                          autoRetryWindow: win,
                        }),
                      );
                    }
                  }}
                >
                  Apply Recovery
                </button>
              </div>
            </div>

            {/* Card 4: Calibration Coefficients & Live Status Reference */}
            <div class="expert-card">
              <div class="expert-card-head">
                <div class="expert-card-title">Calibration Coefficients &amp; Status (CH{ch.ch})</div>
                <span class="expert-rate-chip">Read-Only</span>
              </div>
              <table class="expert-cal-table">
                <thead>
                  <tr>
                    <th>Path</th>
                    <th>k (mantissa)</th>
                    <th>k_exp</th>
                    <th>b (offset)</th>
                  </tr>
                </thead>
                <tbody class="telemetry-num">
                  <tr>
                    <td>DAC Output</td>
                    <td>{ch.calibration.outCalK}</td>
                    <td>{ch.calibration.outCalKExp}</td>
                    <td>{ch.calibration.outCalB}</td>
                  </tr>
                  <tr>
                    <td>Voltage ADC</td>
                    <td>{ch.calibration.measVCalK}</td>
                    <td>{ch.calibration.measVCalKExp}</td>
                    <td>{ch.calibration.measVCalB}</td>
                  </tr>
                  <tr>
                    <td>Current ADC</td>
                    <td>{ch.calibration.measICalK}</td>
                    <td>{ch.calibration.measICalKExp}</td>
                    <td>{ch.calibration.measICalB}</td>
                  </tr>
                </tbody>
              </table>
              <dl class="debug-dl expert-status-dl">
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
              </dl>
              <div class="expert-kv-foot">
                Note: Live RAM edits take effect immediately; click <strong>Save CH{ch.ch} to NVS</strong> or{' '}
                <strong>Save Board to NVS</strong> to persist across MCU reboots.
              </div>
            </div>
          </div>
          </div>
        )}
      </section>
    </main>
  );
}
