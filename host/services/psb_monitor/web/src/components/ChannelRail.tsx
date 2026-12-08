// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  dispatchChannelOutput,
  dispatchTargetVoltage,
  health,
  safetyRequest,
  selectBoardAndChannel,
  selectedChannel,
  snapshot,
} from '../store';
import {
  channelStateLabel,
  formatBytes,
  formatCount,
  formatCurrentValue,
  formatSignedCurrentParts,
  formatSignedVoltage,
  getChannelDisplayState,
  type ChannelDisplayState,
} from '../format';
import {
  IconBolt,
  IconDatabase,
  IconOffCircle,
  IconRamp,
  IconWarning,
} from '../icons';
import type { BoardSnapshot, ChannelSnapshot } from '../types';

function StateIcon({ state }: { state: ChannelDisplayState }) {
  switch (state) {
    case 'hv_on':
      return <IconBolt size={12} />;
    case 'ramping':
      return <IconRamp size={12} />;
    case 'fault':
    case 'stale':
      return <IconWarning size={12} />;
    case 'off':
    case 'offline':
      return <IconOffCircle size={12} />;
  }
}

function ChannelRow({
  board,
  ch,
  isSelected,
  onSelect,
}: {
  board: BoardSnapshot;
  ch: ChannelSnapshot;
  isSelected: boolean;
  onSelect: () => void;
}) {
  const [draftV, setDraftV] = useState<string>(ch.targetVoltageV.toFixed(1));
  const [editing, setEditing] = useState<boolean>(false);

  useEffect(() => {
    if (!editing) {
      setDraftV(ch.targetVoltageV.toFixed(1));
    }
  }, [ch.targetVoltageV, editing]);

  const dispState = getChannelDisplayState(board, ch);
  const label = channelStateLabel(dispState);
  const isStaleOrOffline = dispState === 'stale' || dispState === 'offline';
  const curParts = formatSignedCurrentParts(ch.currentA, board.system.currentUnitExp);
  const ocpText =
    ch.config.iLimitThresholdRaw > 0
      ? formatCurrentValue(ch.config.iLimitThresholdA, board.system.currentUnitExp)
      : 'Off';

  const handleSetTarget = (e: Event) => {
    e.stopPropagation();
    const parsed = Number.parseFloat(draftV);
    if (!Number.isFinite(parsed)) return;
    setEditing(false);
    const delta = Math.abs(parsed - ch.voltageV);
    const needsConfirm = ch.isOn && delta >= 50.0;
    if (needsConfirm) {
      safetyRequest.value = {
        action: 'set_target',
        boardId: board.boardId,
        boardLabel: board.boardId,
        ch: ch.ch,
        chName: ch.name || `CH${ch.ch}`,
        currentV: ch.voltageV,
        targetV: parsed,
        ocpLimitText: ocpText,
        ocpMode: ch.config.iProtMode,
        onConfirm: async () => {
          await dispatchTargetVoltage(board.boardId, ch.ch, parsed);
        },
      };
    } else {
      void dispatchTargetVoltage(board.boardId, ch.ch, parsed);
    }
  };

  const handleToggleOutput = (e: Event) => {
    e.stopPropagation();
    if (ch.isOn) {
      // Graceful ramp-down is safe and immediate (no modal friction)
      void dispatchChannelOutput(board.boardId, ch.ch, 'disable');
    } else {
      const parsed = Number.parseFloat(draftV);
      const targetV = Number.isFinite(parsed) ? parsed : ch.targetVoltageV;
      safetyRequest.value = {
        action: 'enable',
        boardId: board.boardId,
        boardLabel: board.boardId,
        ch: ch.ch,
        chName: ch.name || `CH${ch.ch}`,
        currentV: ch.voltageV,
        targetV,
        ocpLimitText: ocpText,
        ocpMode: ch.config.iProtMode,
        onConfirm: async () => {
          if (Math.abs(targetV - ch.targetVoltageV) >= 0.05) {
            await dispatchTargetVoltage(board.boardId, ch.ch, targetV);
          }
          await dispatchChannelOutput(board.boardId, ch.ch, 'enable');
        },
      };
    }
  };

  const disabledControls = board.state !== 'online';

  return (
    <section
      class={`ch-block ch-block--${dispState}${isSelected ? ' is-selected' : ''}`}
      aria-label={`Channel ${ch.ch} ${ch.name || ''}`}
      onClick={onSelect}
    >
      <div class="ch-head">
        <div class="ch-title-wrap">
          <span class="ch-id">CH{ch.ch}</span>
          {ch.name && <span class="ch-alias">{ch.name}</span>}
        </div>
        <span class={`state-pill state-pill--${dispState}`}>
          <StateIcon state={dispState} />
          <span>{label}</span>
        </span>
      </div>

      <div class={`ch-readouts${isStaleOrOffline ? ' is-dimmed' : ''}`}>
        <div class="readout-col">
          <span class="readout-label">Measured Voltage</span>
          <div class={`readout-val telemetry-num${ch.isOn ? ' is-v-live' : ''}`}>
            <span>{formatSignedVoltage(ch.voltageV, 1)}</span>
            <span class="readout-unit">V</span>
          </div>
        </div>
        <div class="readout-col">
          <span class="readout-label">Measured Current</span>
          <div class={`readout-val telemetry-num${ch.isOn ? ' is-i-live' : ''}`}>
            <span>{curParts.value}</span>
            <span class="readout-unit">{curParts.unit}</span>
          </div>
        </div>
      </div>

      <div class="ch-meta-row">
        <span>
          Op Target:{' '}
          <strong class="telemetry-num">{ch.opTargetVoltageV.toFixed(1)} V</strong>
        </span>
        <span>
          OCP Limit:{' '}
          <strong class="telemetry-num">{ocpText}</strong>
        </span>
      </div>

      <div class="ch-controls" onClick={(e) => e.stopPropagation()}>
        <div class="v-input-wrap">
          <input
            type="number"
            step="0.1"
            class="v-input telemetry-num"
            aria-label={`CH${ch.ch} target voltage in Volts`}
            value={draftV}
            disabled={disabledControls}
            onFocus={() => setEditing(true)}
            onBlur={() => setEditing(false)}
            onInput={(e) => setDraftV((e.currentTarget as HTMLInputElement).value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter') {
                handleSetTarget(e);
              }
            }}
          />
          <span class="v-input-unit" aria-hidden="true">V</span>
        </div>

        <button
          type="button"
          class="btn-set"
          disabled={disabledControls}
          onClick={handleSetTarget}
        >
          Set
        </button>

        <button
          type="button"
          class={ch.isOn ? 'btn-ramp-off' : 'btn-enable-hv'}
          disabled={disabledControls}
          onClick={handleToggleOutput}
        >
          {ch.isOn ? 'Ramp Off' : 'Enable HV'}
        </button>
      </div>
    </section>
  );
}

export function ChannelRail() {
  const snap = snapshot.value;
  const board = activeBoard.value;
  const h = health.value;
  const selCh = selectedChannel.value;

  const boards = snap?.boards ?? [];
  const onlineCount = board ? board.channels.filter((c) => c.online).length : 0;
  const totalCount = board ? board.channels.length : 0;

  const influx = snap?.influx ?? h?.influx;
  const influxLabel = !influx || !influx.enabled
    ? 'InfluxDB off'
    : influx.connected
      ? `InfluxDB ok${influx.lagRows > 0 ? ` (lag ${influx.lagRows})` : ''}`
      : 'InfluxDB err';
  const influxTone = !influx || !influx.enabled ? 'muted' : influx.connected ? 'ok' : 'fault';

  return (
    <aside class="left-rail" aria-label="Channels and environment">
      <div class="rail-header">
        <div class="rail-title">
          Channels{board ? ` · ${board.boardId}` : ''}
        </div>
        <span class={`rail-status-count telemetry-num${onlineCount === totalCount && totalCount > 0 ? ' is-ok' : ''}`}>
          {onlineCount}/{totalCount} online
        </span>
      </div>

      {boards.length > 1 && (
        <div class="board-selector">
          <label class="sr-only" for="board-select">Active Board</label>
          <select
            id="board-select"
            class="board-select"
            value={board?.boardId ?? ''}
            onChange={(e) => {
              const nextId = (e.currentTarget as HTMLSelectElement).value;
              selectBoardAndChannel(nextId, 0);
            }}
          >
            {boards.map((b) => (
              <option key={b.boardId} value={b.boardId}>
                {b.boardId} ({b.state})
              </option>
            ))}
          </select>
        </div>
      )}

      <div class="channel-list">
        {board && board.channels.length > 0 ? (
          board.channels.map((ch) => (
            <ChannelRow
              key={`${board.boardId}:${ch.ch}`}
              board={board}
              ch={ch}
              isSelected={ch.ch === selCh}
              onSelect={() => selectBoardAndChannel(board.boardId, ch.ch)}
            />
          ))
        ) : (
          <div class="empty-rail-state">
            No channels reported yet. Waiting for board snapshot…
          </div>
        )}
      </div>

      <section class="env-footer" aria-label="Environment and persistence">
        <div class="env-footer-title">Environment &amp; Persistence</div>
        <div class="env-grid">
          <div class="env-cell">
            <span class="env-cell-label">Board SHT31</span>
            <span class="env-cell-val telemetry-num">
              {board
                ? `${board.system.boardTempC.toFixed(1)} °C · ${board.system.boardHumidityPct.toFixed(1)}%`
                : '—'}
            </span>
          </div>
          <div class="env-cell">
            <span class="env-cell-label">Ext BME280</span>
            <span class="env-cell-val telemetry-num">
              {board?.extEnv.valid && board.extEnv.pressureHpa !== null
                ? `${board.extEnv.pressureHpa.toFixed(1)} hPa`
                : board?.extEnv.supported
                  ? board.extEnv.statusText
                  : 'N/A'}
            </span>
          </div>
        </div>

        <div class="persist-bar">
          <span
            class="persist-sqlite"
            title={`SQLite WAL local store · ${formatCount(h?.sampleCount ?? 0)} samples`}
          >
            <IconDatabase size={12} />
            <span class="telemetry-num">
              SQLite WAL · {formatBytes(h?.dbSizeBytes ?? 0)}
            </span>
          </span>
          <span class={`persist-influx persist-influx--${influxTone}`} title={influx?.lastError || influxLabel}>
            <span>{influxLabel}</span>
            <span class="persist-dot" aria-hidden="true" />
          </span>
        </div>
      </section>
    </aside>
  );
}
