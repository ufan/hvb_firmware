// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  dispatchChannelOutput,
  dispatchTargetVoltage,
  safetyRequest,
  selectBoardAndChannel,
  selectedChannel,
} from '../store';
import {
  channelStateLabel,
  formatCurrentValue,
  formatSignedCurrentParts,
  formatSignedVoltage,
  getChannelDisplayState,
  type ChannelDisplayState,
} from '../format';
import {
  IconBolt,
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
      return <IconOffCircle size={11} />;
  }
}

function stripStatePillText(state: ChannelDisplayState, isHvBoard: boolean): string {
  if (state === 'hv_on') {
    return isHvBoard ? 'HV ARMED' : 'OUTPUT ON';
  }
  return channelStateLabel(state);
}

function ChannelStripCell({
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

  const isHvBoard = board.system.currentUnitExp <= -7;
  const dispState = getChannelDisplayState(board, ch);
  const pillLabel = stripStatePillText(dispState, isHvBoard);
  const isStaleOrOffline = dispState === 'stale' || dispState === 'offline';
  const curParts = formatSignedCurrentParts(ch.currentA, board.system.currentUnitExp);
  const ocpText =
    ch.config.iLimitThresholdRaw > 0
      ? formatCurrentValue(ch.config.iLimitThresholdA, board.system.currentUnitExp)
      : 'OCP Off';

  const cleanAlias =
    ch.name && ch.name.trim() !== '' && ch.name.trim().toUpperCase() !== `CH${ch.ch}`
      ? ch.name.trim()
      : '';

  const parsedDraft = Number.parseFloat(draftV);
  const hasPendingEdit =
    Number.isFinite(parsedDraft) && Math.abs(parsedDraft - ch.targetVoltageV) >= 0.05;

  const handleSetTarget = () => {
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
        chName: cleanAlias || `CH${ch.ch}`,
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

  const handleToggleOutput = () => {
    if (ch.isOn) {
      void dispatchChannelOutput(board.boardId, ch.ch, 'disable');
    } else {
      const parsed = Number.parseFloat(draftV);
      const targetV = Number.isFinite(parsed) ? parsed : ch.targetVoltageV;
      safetyRequest.value = {
        action: 'enable',
        boardId: board.boardId,
        boardLabel: board.boardId,
        ch: ch.ch,
        chName: cleanAlias || `CH${ch.ch}`,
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
      class={`strip-ch-cell strip-ch-cell--${dispState}${isSelected ? ' is-selected' : ''}`}
      aria-label={`Channel ${ch.ch}${cleanAlias ? ` ${cleanAlias}` : ''}`}
      onClick={onSelect}
    >
      <div class="ch-row-top">
        <div class="ch-head-left">
          <button
            type="button"
            class="ch-pick-btn"
            aria-pressed={isSelected}
            onClick={(e) => {
              e.stopPropagation();
              onSelect();
            }}
            title={`Show CH${ch.ch} on synchronized telemetry charts`}
          >
            <span class="ch-id">
              CH{ch.ch}
              {cleanAlias ? ` · ${cleanAlias}` : ''}
            </span>
            <span class={`ch-plot-pill${isSelected ? ' is-active' : ''}`}>
              {isSelected ? 'Plotting' : 'View Plot'}
            </span>
          </button>
          <span
            class="ch-meta-inline telemetry-num"
            title="Operational ramp target and over-current protection threshold"
          >
            Set {ch.opTargetVoltageV.toFixed(1)}&nbsp;V · {ocpText}
          </span>
        </div>

        <span class={`state-pill state-pill--${dispState}`}>
          <StateIcon state={dispState} />
          <span>{pillLabel}</span>
        </span>
      </div>

      <div class="ch-row-main">
        <div class={`ch-readouts-inline${isStaleOrOffline ? ' is-dimmed' : ''}`}>
          <span class={`big-readout telemetry-num${ch.isOn ? ' is-v-live' : ' is-idle'}`}>
            <span>{formatSignedVoltage(ch.voltageV, 1)}</span>
            <span class="readout-unit">V</span>
          </span>
          <span class={`mid-readout telemetry-num${ch.isOn ? ' is-i-live' : ' is-idle'}`}>
            <span>{curParts.value}</span>
            <span class="readout-unit">{curParts.unit}</span>
          </span>
        </div>

        <div class="ch-controls-inline" onClick={(e) => e.stopPropagation()}>
          <div class="v-input-wrap">
            <input
              id={`target-v-${board.boardId}-${ch.ch}`}
              name={`target_v_${board.boardId}_${ch.ch}`}
              type="number"
              inputMode="decimal"
              step="0.1"
              autocomplete="off"
              class="v-input telemetry-num"
              aria-label={`CH${ch.ch} target voltage in Volts`}
              value={draftV}
              disabled={disabledControls}
              onFocus={() => setEditing(true)}
              onBlur={() => setEditing(false)}
              onInput={(e) => setDraftV((e.currentTarget as HTMLInputElement).value)}
              onKeyDown={(e) => {
                if (e.key === 'Enter') {
                  handleSetTarget();
                }
              }}
            />
            <span class="v-input-unit" aria-hidden="true">V</span>
          </div>

          <button
            type="button"
            class={`btn-apply${ch.isOn || hasPendingEdit ? ' is-primary' : ''}`}
            disabled={disabledControls}
            onClick={handleSetTarget}
          >
            Apply
          </button>

          <button
            type="button"
            class={ch.isOn ? 'btn-ramp-off' : 'btn-enable-hv'}
            disabled={disabledControls}
            onClick={handleToggleOutput}
          >
            {ch.isOn ? 'Ramp Off' : isHvBoard ? 'Enable HV' : 'Enable'}
          </button>
        </div>
      </div>
    </section>
  );
}

export function ChannelRail() {
  const board = activeBoard.value;
  const selCh = selectedChannel.value;

  const channels = board?.channels ?? [];
  const isMultiChannel = channels.length > 2;

  const hasBoardEnv = board
    ? (board.system.sysCapFlags & 0x01) !== 0 ||
      board.system.boardTempRaw !== 0 ||
      board.system.boardHumidityRaw !== 0
    : false;
  const extValid = Boolean(board?.extEnv.valid);

  const sensorBadgeText = !board
    ? 'Waiting…'
    : extValid
      ? 'SHT31 + BME280'
      : hasBoardEnv
        ? 'SHT31 only'
        : 'No sensors';

  return (
    <section class="control-strip" aria-label="Channel controls and environment sensors">
      <div
        class={`strip-channels${isMultiChannel ? ' is-scrollable' : ''}`}
        style={
          !isMultiChannel && channels.length > 0
            ? { gridTemplateColumns: `repeat(${channels.length}, minmax(0, 1fr))` }
            : undefined
        }
      >
        {board && channels.length > 0 ? (
          channels.map((ch) => (
            <ChannelStripCell
              key={`${board.boardId}:${ch.ch}`}
              board={board}
              ch={ch}
              isSelected={ch.ch === selCh}
              onSelect={() => selectBoardAndChannel(board.boardId, ch.ch)}
            />
          ))
        ) : (
          <div class="strip-empty-state">
            Waiting for board channel telemetry snapshot…
          </div>
        )}
      </div>

      <aside class="strip-env-cell" aria-label="Environment sensors summary">
        <div class="env-strip-head">
          <h2 class="env-strip-title">Environment Sensors</h2>
          <span class="env-sensor-badge telemetry-num">{sensorBadgeText}</span>
        </div>

        <div class="env-strip-cols">
          <div class="env-stat-col">
            <span class="env-stat-label">On-Board SHT31</span>
            <strong class="env-stat-val telemetry-num">
              {board && hasBoardEnv
                ? `${board.system.boardTempC.toFixed(1)}\u00A0°C · ${board.system.boardHumidityPct.toFixed(1)}%`
                : 'N/A'}
            </strong>
          </div>

          {board && extValid ? (
            <>
              <div class="env-stat-col">
                <span class="env-stat-label">Ext BME280</span>
                <strong class="env-stat-val telemetry-num">
                  {board.extEnv.temperatureC !== null
                    ? `${board.extEnv.temperatureC.toFixed(1)}\u00A0°C`
                    : '—'}
                  {board.extEnv.humidityPct !== null
                    ? ` · ${board.extEnv.humidityPct.toFixed(1)}%`
                    : ''}
                </strong>
              </div>
              <div class="env-stat-col">
                <span class="env-stat-label">Ext Pressure</span>
                <strong class="env-stat-val telemetry-num">
                  {board.extEnv.pressureHpa !== null
                    ? `${board.extEnv.pressureHpa.toFixed(1)}\u00A0hPa`
                    : '—'}
                </strong>
              </div>
            </>
          ) : (
            <div class="env-stat-col">
              <span class="env-stat-label">External BME280</span>
              <strong class="env-stat-val env-stat-val--muted">
                {board?.extEnv.supported ? 'Not connected' : 'N/A'}
              </strong>
            </div>
          )}
        </div>
      </aside>
    </section>
  );
}
