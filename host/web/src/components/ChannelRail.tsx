// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  activeChannel,
  activeGroup,
  activeScope,
  canNormalWrite,
  channelRefKey,
  controlsCollapsed,
  dispatchChannelConfigPost,
  dispatchChannelOutput,
  dispatchTargetVoltage,
  isAuthRequired,
  normalWriteBlockReason,
  pinnedChannels,
  plotDeckMode,
  safetyRequest,
  selectBoardAndChannel,
  selectedBoardId,
  selectedChannel,
  setControlsCollapsed,
  setPlotDeckMode,
  setUiMode,
  snapshot,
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
  IconArrowRight,
  IconBolt,
  IconChevronLeft,
  IconChevronRight,
  IconOffCircle,
  IconRamp,
  IconRampDown,
  IconWarning,
} from '../icons';
import type { BoardSnapshot, ChannelSnapshot, SnapshotResponse } from '../types';

function StateIcon({ state, rampingDown }: { state: ChannelDisplayState; rampingDown?: boolean }) {
  switch (state) {
    case 'hv_on':
      return <IconBolt size={11} />;
    case 'ramping':
      return rampingDown ? <IconRampDown size={11} /> : <IconRamp size={11} />;
    case 'fault':
    case 'stale':
      return <IconWarning size={11} />;
    case 'off':
    case 'offline':
      return <IconOffCircle size={10} />;
  }
}

function stripStatePillText(
  state: ChannelDisplayState,
  isHvBoard: boolean,
  rampingDown?: boolean,
): string {
  if (state === 'hv_on') {
    return isHvBoard ? 'HV ARMED' : 'OUTPUT ON';
  }
  if (state === 'ramping') {
    return rampingDown ? 'RAMP DOWN' : 'RAMP UP';
  }
  return channelStateLabel(state);
}

function compactStatePillText(
  state: ChannelDisplayState,
  isHvBoard: boolean,
  rampingDown?: boolean,
): string {
  if (state === 'hv_on') return isHvBoard ? 'HV ON' : 'ON';
  if (state === 'ramping') return rampingDown ? 'RAMP ↘' : 'RAMP ↗';
  return channelStateLabel(state);
}

function ocpUnit(exp: number): { label: string; scaleFromA: number } {
  if (exp <= -9) return { label: 'nA', scaleFromA: 1e9 };
  if (exp <= -6) return { label: 'µA', scaleFromA: 1e6 };
  if (exp <= -3) return { label: 'mA', scaleFromA: 1e3 };
  return { label: 'A', scaleFromA: 1 };
}

function resolveChannelAlias(
  snap: SnapshotResponse | null,
  board: BoardSnapshot,
  ch: ChannelSnapshot,
  groupAliasOverride?: string,
): string {
  const override = (groupAliasOverride ?? '').trim();
  if (override) return override;
  for (const g of snap?.groups ?? []) {
    const gm = g.channels.find((m) => m.boardId === board.boardId && m.ch === ch.ch);
    if (gm && gm.alias.trim()) return gm.alias.trim();
  }
  const rawBoardAlias = (board.channelAliases?.[ch.ch] || ch.name || '').trim();
  if (rawBoardAlias !== '' && rawBoardAlias.toUpperCase() !== `CH${ch.ch}`) {
    return rawBoardAlias;
  }
  return '';
}

function SingleChannelControlCard({
  board,
  ch,
  groupAlias,
}: {
  board: BoardSnapshot;
  ch: ChannelSnapshot;
  groupAlias?: string;
}) {
  const vDecimals = (board.system.voltageUnitExp ?? -3) <= -3 ? 3 : 1;
  const vChangeThresh = (board.system.voltageUnitExp ?? -3) <= -3 ? 0.0005 : 0.05;
  const [draftV, setDraftV] = useState<string>(ch.targetVoltageV.toFixed(vDecimals));
  const [editing, setEditing] = useState<boolean>(false);

  const [ocpOpen, setOcpOpen] = useState<boolean>(false);
  const [ocpMode, setOcpMode] = useState<string>(ch.config.iProtMode || 'Disabled');
  const [ocpAction, setOcpAction] = useState<string>(ch.config.iProtOutputAction || 'None');
  const [ocpLimitPhys, setOcpLimitPhys] = useState<string>('0.0');
  const [ocpBusy, setOcpBusy] = useState<boolean>(false);

  const unit = ocpUnit(board.system.currentUnitExp);
  const lsbA = Math.pow(10, board.system.currentUnitExp);

  useEffect(() => {
    setEditing(false);
    setOcpOpen(false);
    setDraftV(ch.targetVoltageV.toFixed(vDecimals));
  }, [board.boardId, ch.ch, vDecimals]);

  useEffect(() => {
    if (!editing) {
      setDraftV(ch.targetVoltageV.toFixed(vDecimals));
    }
  }, [ch.targetVoltageV, editing, vDecimals]);

  useEffect(() => {
    if (!ocpOpen) {
      setOcpMode(ch.config.iProtMode || 'Disabled');
      setOcpAction(ch.config.iProtOutputAction || 'None');
      const phys = ch.config.iLimitThresholdA * unit.scaleFromA;
      setOcpLimitPhys(Number.isFinite(phys) ? phys.toFixed(1) : '0.0');
    }
  }, [
    ocpOpen,
    ch.config.iProtMode,
    ch.config.iProtOutputAction,
    ch.config.iLimitThresholdA,
    unit.scaleFromA,
  ]);

  const isHvBoard = board.system.currentUnitExp <= -7;
  const dispState = getChannelDisplayState(board, ch);
  const rampingDown =
    dispState === 'ramping' &&
    (ch.opTargetVoltageV < ch.voltageV - 0.1 ||
      (ch.targetVoltageV < ch.voltageV - 0.1 && ch.opTargetVoltageV <= ch.voltageV + 0.1));
  const pillLabel = stripStatePillText(dispState, isHvBoard, rampingDown);
  const isStaleOrOffline = dispState === 'stale' || dispState === 'offline';
  const curParts = formatSignedCurrentParts(ch.currentA, board.system.currentUnitExp);

  const ocpEnabled = ch.config.iProtMode !== 'Disabled';
  const ocpLimitStr = formatCurrentValue(ch.config.iLimitThresholdA, board.system.currentUnitExp);
  const ocpChipText = ocpEnabled
    ? `I-Limit ${ocpLimitStr}${ch.config.iProtMode === 'FlagOnly' ? ' (Alert)' : ''}`
    : 'I-Limit Off';

  const resolvedAlias = resolveChannelAlias(snapshot.value, board, ch, groupAlias);
  const safetyChannelName = resolvedAlias
    ? `${resolvedAlias} (${board.boardId}:CH${ch.ch})`
    : `${board.boardId}:CH${ch.ch}`;

  const isActivelyRamping =
    (ch.status & 0x0004) !== 0 ||
    (ch.isOn && Math.abs(ch.opTargetVoltageV - ch.targetVoltageV) >= 0.2);

  const parsedDraft = Number.parseFloat(draftV);
  const hasPendingEdit =
    Number.isFinite(parsedDraft) && Math.abs(parsedDraft - ch.targetVoltageV) >= vChangeThresh;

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
        chName: safetyChannelName,
        currentV: ch.voltageV,
        targetV: parsed,
        ocpLimitText: ocpChipText,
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
        chName: safetyChannelName,
        currentV: ch.voltageV,
        targetV,
        ocpLimitText: ocpChipText,
        ocpMode: ch.config.iProtMode,
        onConfirm: async () => {
          if (Math.abs(targetV - ch.targetVoltageV) >= vChangeThresh) {
            await dispatchTargetVoltage(board.boardId, ch.ch, targetV);
          }
          await dispatchChannelOutput(board.boardId, ch.ch, 'enable');
        },
      };
    }
  };

  const handleApplyOcp = async () => {
    const phys = Number.parseFloat(ocpLimitPhys);
    if (!Number.isFinite(phys)) return;
    const raw = Math.max(-2147483648, Math.min(2147483647, Math.round(phys / unit.scaleFromA / lsbA)));
    setOcpBusy(true);
    try {
      const ok = await dispatchChannelConfigPost(
        board.boardId,
        ch.ch,
        'protection',
        'Current protection',
        {
          iProtMode: ocpMode,
          iProtOutputAction: ocpAction,
          iLimitThresholdRaw: raw,
          currentSafeBandPct: ch.config.currentSafeBandPct,
          derateStepRaw: ch.config.derateStepRaw,
        },
      );
      if (ok) {
        setOcpOpen(false);
      }
    } finally {
      setOcpBusy(false);
    }
  };

  const writeEnabled = canNormalWrite.value;
  const disabledControls = board.state !== 'online' || !writeEnabled;
  const canOutputEnable = ch.capabilityFlags === 0 || (ch.capabilityFlags & 0x0001) !== 0;
  const canKillNow = !disabledControls && (ch.isOn || (ch.status & 0x0001) !== 0);

  return (
    <div class="ctrl-card ctrl-card--single">
      <div class="ctrl-card-head">
        <div class="ctrl-card-ident">
          <div class="ctrl-card-title" title={safetyChannelName}>
            {resolvedAlias || `${board.boardId}:CH${ch.ch}`}
          </div>
          <div class="ctrl-card-origin telemetry-num">
            {board.boardId}:CH{ch.ch}
          </div>
        </div>
        <span class={`state-pill state-pill--${dispState}`}>
          <StateIcon state={dispState} rampingDown={rampingDown} />
          <span>{pillLabel}</span>
        </span>
      </div>

      <div class={`ctrl-readouts-stack${isStaleOrOffline ? ' is-dimmed' : ''}`}>
        <div class="ctrl-readout-row">
          <span class="ctrl-readout-label">V meas</span>
          <span class={`ctrl-readout-val ctrl-readout-val--v telemetry-num${ch.isOn ? ' is-v-live' : ''}`}>
            {formatSignedVoltage(ch.voltageV, 2)}
            <span class="ctrl-readout-unit">V</span>
          </span>
        </div>
        <div class="ctrl-readout-row">
          <span class="ctrl-readout-label">I meas</span>
          <span class={`ctrl-readout-val ctrl-readout-val--i telemetry-num${ch.isOn ? ' is-i-live' : ''}`}>
            {curParts.value}
            <span class="ctrl-readout-unit">{curParts.unit}</span>
          </span>
        </div>
        {isActivelyRamping && (
          <div class="ctrl-readout-row">
            <span class="ctrl-readout-label">Ramp Target</span>
            <span class="ch-ramp-chip telemetry-num">→ {ch.opTargetVoltageV.toFixed(1)}&nbsp;V</span>
          </div>
        )}
      </div>

      <div class="ctrl-section">
        <label class="ctrl-field-label" for={`target-v-${board.boardId}-${ch.ch}`}>
          Target Voltage (V<sub>set</sub>)
        </label>
        <div class="ctrl-set-row">
          <div class="v-input-wrap ctrl-v-input-wrap">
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
                if (e.key === 'Enter') handleSetTarget();
              }}
            />
            <span class="v-input-unit" aria-hidden="true">
              V
            </span>
          </div>
          <button
            type="button"
            class={`btn-apply${hasPendingEdit ? ' is-primary' : ''}`}
            disabled={disabledControls}
            onClick={handleSetTarget}
          >
            Set
          </button>
        </div>
      </div>

      <div class="ctrl-section">
        <button
          type="button"
          class={`ocp-chip ctrl-ocp-chip telemetry-num${ocpEnabled ? ' is-armed' : ''}${ocpOpen ? ' is-open' : ''}`}
          aria-expanded={ocpOpen}
          disabled={disabledControls}
          title="Configure Current Limit threshold and over-current trip action"
          onClick={() => setOcpOpen((v) => !v)}
        >
          {ocpChipText}
        </button>

        {ocpOpen && (
          <div class="ctrl-ocp-inline" role="dialog" aria-label={`CH${ch.ch} over-current protection`}>
            <label class="ocp-pop-field">
              <span>Mode</span>
              <select
                class="ocp-pop-select"
                value={ocpMode}
                onChange={(e) => setOcpMode((e.currentTarget as HTMLSelectElement).value)}
              >
                <option value="Disabled">Disabled</option>
                <option value="FlagOnly">Flag Only</option>
                <option value="ApplyAction">Apply Action</option>
              </select>
            </label>
            <label class="ocp-pop-field">
              <span>Trip Action</span>
              <select
                class="ocp-pop-select"
                value={ocpAction}
                disabled={ocpMode !== 'ApplyAction'}
                onChange={(e) => setOcpAction((e.currentTarget as HTMLSelectElement).value)}
              >
                <option value="None">None</option>
                <option value="DisableGraceful">Graceful Off</option>
                <option value="DisableImmediate">Immediate Kill</option>
                <option value="ForceZero">Force Zero</option>
              </select>
            </label>
            <label class="ocp-pop-field">
              <span>Limit ({unit.label})</span>
              <input
                type="number"
                step="0.1"
                class="ocp-pop-input telemetry-num"
                value={ocpLimitPhys}
                onInput={(e) => setOcpLimitPhys((e.currentTarget as HTMLInputElement).value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter') void handleApplyOcp();
                }}
              />
            </label>
            <div class="ctrl-ocp-actions">
              <button
                type="button"
                class="btn-apply is-primary"
                disabled={disabledControls || ocpBusy}
                onClick={() => void handleApplyOcp()}
              >
                Save
              </button>
              <button type="button" class="btn-mini" onClick={() => setOcpOpen(false)}>
                Cancel
              </button>
            </div>
          </div>
        )}
      </div>

      {canOutputEnable && (
        <div class="ctrl-power-row">
          <button
            type="button"
            class={`${ch.isOn ? 'btn-ramp-off' : 'btn-enable-hv'} ctrl-power-main`}
            disabled={disabledControls}
            onClick={handleToggleOutput}
          >
            {ch.isOn ? 'Ramp Off' : isHvBoard ? 'Enable HV' : 'Enable'}
          </button>
          <button
            type="button"
            class={`btn-kill-ch${canKillNow ? ' is-armed' : ''}`}
            disabled={!canKillNow}
            title={`Immediately cut output on CH${ch.ch} (bypasses graceful ramp-down)`}
            onClick={() => {
              void dispatchChannelOutput(board.boardId, ch.ch, 'kill');
            }}
          >
            Kill
          </button>
        </div>
      )}
    </div>
  );
}

function CompareChannelControlCard({
  board,
  ch,
  alias,
  isFocused,
}: {
  board: BoardSnapshot;
  ch: ChannelSnapshot;
  alias: string;
  isFocused: boolean;
}) {
  const vChangeThresh = (board.system.voltageUnitExp ?? -3) <= -3 ? 0.0005 : 0.05;
  const vDecimals = (board.system.voltageUnitExp ?? -3) <= -3 ? 3 : 1;
  const [draftV, setDraftV] = useState<string>(ch.targetVoltageV.toFixed(vDecimals));
  const [editing, setEditing] = useState<boolean>(false);

  useEffect(() => {
    if (!editing) {
      setDraftV(ch.targetVoltageV.toFixed(vDecimals));
    }
  }, [ch.targetVoltageV, editing, vDecimals]);

  const isHvBoard = board.system.currentUnitExp <= -7;
  const dispState = getChannelDisplayState(board, ch);
  const rampingDown =
    dispState === 'ramping' &&
    (ch.opTargetVoltageV < ch.voltageV - 0.1 ||
      (ch.targetVoltageV < ch.voltageV - 0.1 && ch.opTargetVoltageV <= ch.voltageV + 0.1));
  const pillText = compactStatePillText(dispState, isHvBoard, rampingDown);
  const isStaleOrOffline = dispState === 'stale' || dispState === 'offline';
  const curParts = formatSignedCurrentParts(ch.currentA, board.system.currentUnitExp);

  const ocpEnabled = ch.config.iProtMode !== 'Disabled';
  const ocpLimitStr = formatCurrentValue(ch.config.iLimitThresholdA, board.system.currentUnitExp);
  const ocpChipText = ocpEnabled ? `I-Limit ${ocpLimitStr}` : 'I-Limit Off';

  const safetyChannelName = alias
    ? `${alias} (${board.boardId}:CH${ch.ch})`
    : `${board.boardId}:CH${ch.ch}`;

  const parsedDraft = Number.parseFloat(draftV);
  const hasPendingEdit =
    Number.isFinite(parsedDraft) && Math.abs(parsedDraft - ch.targetVoltageV) >= vChangeThresh;

  const writeEnabled = canNormalWrite.value;
  const disabledControls = board.state !== 'online' || !writeEnabled;
  const canOutputEnable = ch.capabilityFlags === 0 || (ch.capabilityFlags & 0x0001) !== 0;

  const handleSetTarget = () => {
    const parsed = Number.parseFloat(draftV);
    if (!Number.isFinite(parsed)) return;
    setEditing(false);
    const delta = Math.abs(parsed - ch.voltageV);
    if (ch.isOn && delta >= 50.0) {
      safetyRequest.value = {
        action: 'set_target',
        boardId: board.boardId,
        boardLabel: board.boardId,
        ch: ch.ch,
        chName: safetyChannelName,
        currentV: ch.voltageV,
        targetV: parsed,
        ocpLimitText: ocpChipText,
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
        chName: safetyChannelName,
        currentV: ch.voltageV,
        targetV,
        ocpLimitText: ocpChipText,
        ocpMode: ch.config.iProtMode,
        onConfirm: async () => {
          if (Math.abs(targetV - ch.targetVoltageV) >= vChangeThresh) {
            await dispatchTargetVoltage(board.boardId, ch.ch, targetV);
          }
          await dispatchChannelOutput(board.boardId, ch.ch, 'enable');
        },
      };
    }
  };

  return (
    <div class={`ctrl-card ctrl-card--compact${isFocused ? ' is-focused' : ''}`}>
      <div class="ctrl-compact-head">
        <div class="ctrl-compact-ident">
          <span class="ctrl-compact-name" title={safetyChannelName}>
            {alias || `${board.boardId}:CH${ch.ch}`}
          </span>
          {alias && (
            <span class="ctrl-compact-origin telemetry-num">
              {board.boardId}:CH{ch.ch}
            </span>
          )}
        </div>
        <span class={`state-pill state-pill--rack state-pill--${dispState}`}>
          <StateIcon state={dispState} rampingDown={rampingDown} />
          <span>{pillText}</span>
        </span>
      </div>

      <div class={`ctrl-compact-vals telemetry-num${isStaleOrOffline ? ' is-dimmed' : ''}`}>
        <span class={ch.isOn ? 'is-v-live' : ''}>
          {formatSignedVoltage(ch.voltageV, 2)}&nbsp;V
        </span>
        <span class="ctrl-compact-sep">·</span>
        <span class={ch.isOn ? 'is-i-live' : ''}>
          {curParts.value}&nbsp;{curParts.unit}
        </span>
      </div>

      <div class="ctrl-compact-set-row">
        <div class="v-input-wrap ctrl-v-input-wrap">
          <input
            type="number"
            inputMode="decimal"
            step="0.1"
            autocomplete="off"
            class="v-input v-input--sm telemetry-num"
            aria-label={`${safetyChannelName} target voltage in Volts`}
            value={draftV}
            disabled={disabledControls}
            onFocus={() => setEditing(true)}
            onBlur={() => setEditing(false)}
            onInput={(e) => setDraftV((e.currentTarget as HTMLInputElement).value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter') handleSetTarget();
            }}
          />
          <span class="v-input-unit" aria-hidden="true">
            V
          </span>
        </div>
        <button
          type="button"
          class={`btn-mini${hasPendingEdit ? ' is-primary' : ''}`}
          disabled={disabledControls}
          onClick={handleSetTarget}
        >
          Set
        </button>
      </div>

      <div class="ctrl-compact-actions">
        {canOutputEnable && (
          <button
            type="button"
            class={`${ch.isOn ? 'btn-ramp-off' : 'btn-enable-hv'} btn-compact-power`}
            disabled={disabledControls}
            onClick={handleToggleOutput}
          >
            {ch.isOn ? 'OFF (Ramp)' : isHvBoard ? 'Enable HV' : 'Enable'}
          </button>
        )}
        <button
          type="button"
          class="btn-mini ctrl-detail-btn"
          title={`Open ${safetyChannelName} in 1-CH Detail view`}
          onClick={() => {
            selectBoardAndChannel(board.boardId, ch.ch);
            setPlotDeckMode('single');
          }}
        >
          Detail
        </button>
      </div>
    </div>
  );
}

export function ChannelRail() {
  const snap = snapshot.value;
  const board = activeBoard.value;
  const ch = activeChannel.value;
  const scope = activeScope.value;
  const group = activeGroup.value;
  const collapsed = controlsCollapsed.value;
  const deckMode = plotDeckMode.value;
  const pinnedList = pinnedChannels.value;
  const selBoardId = selectedBoardId.value;
  const selCh = selectedChannel.value;

  // Count active ON channels across all boards (and whether any HV channel is ON)
  let onCount = 0;
  let hvOnCount = 0;
  for (const b of snap?.boards ?? []) {
    if (b.state !== 'online') continue;
    const isHv = b.system.currentUnitExp <= -7;
    for (const c of b.channels) {
      if (c.online && c.isOn) {
        onCount += 1;
        if (isHv) hvOnCount += 1;
      }
    }
  }

  if (collapsed) {
    return (
      <aside
        class="control-drawer is-collapsed"
        role="button"
        tabIndex={0}
        aria-label="Expand channel controls drawer"
        title="Expand channel controls drawer"
        onClick={() => setControlsCollapsed(false)}
        onKeyDown={(e) => {
          if (e.key === 'Enter' || e.key === ' ') {
            e.preventDefault();
            setControlsCollapsed(false);
          }
        }}
      >
        <span class="ctrl-rail-expand-icon" aria-hidden="true">
          <IconChevronLeft size={14} />
        </span>

        {onCount > 0 && (
          <span
            class={`ctrl-rail-badge telemetry-num${hvOnCount > 0 ? ' is-hv' : ' is-lv'}`}
            title={`${onCount} active channel${onCount > 1 ? 's' : ''} ON`}
          >
            {onCount}
          </span>
        )}

        <span class="ctrl-rail-label">CONTROLS</span>
      </aside>
    );
  }

  let groupAlias: string | undefined;
  if (board && ch && scope.kind === 'group' && group) {
    const m = group.channels.find((c) => c.boardId === board.boardId && c.ch === ch.ch);
    groupAlias = m?.alias;
  }

  return (
    <aside class="control-drawer" aria-label="Channel controls drawer">
      <div class="ctrl-drawer-head">
        <div class="ctrl-drawer-title-wrap">
          <span class="ctrl-drawer-title">Controls</span>
          <span class="ctrl-drawer-sub telemetry-num">
            {deckMode === 'compare' ? `${pinnedList.length} Pinned` : '1-CH'}
          </span>
        </div>
        <button
          type="button"
          class="rack-icon-btn"
          title="Collapse controls drawer"
          aria-label="Collapse controls drawer"
          onClick={() => setControlsCollapsed(true)}
        >
          <IconChevronRight size={14} />
        </button>
      </div>

      <div class="ctrl-drawer-body">
        {isAuthRequired.value && !canNormalWrite.value && (
          <div class="ctrl-readonly-note" role="status">
            {normalWriteBlockReason.value}
          </div>
        )}
        {deckMode === 'compare' ? (
          pinnedList.length === 0 ? (
            <div class="ctrl-empty-state">
              <p>No channels pinned.</p>
              <p class="ctrl-empty-hint">Pin channels from the left rack to control them here.</p>
            </div>
          ) : (
            <div class="ctrl-compare-list">
              {pinnedList.map((ref) => {
                const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
                const pch = pb?.channels.find((c) => c.ch === ref.ch);
                if (!pb || !pch) return null;
                const alias = resolveChannelAlias(snap, pb, pch);
                return (
                  <CompareChannelControlCard
                    key={channelRefKey(ref.boardId, ref.ch)}
                    board={pb}
                    ch={pch}
                    alias={alias}
                    isFocused={ref.boardId === selBoardId && ref.ch === selCh}
                  />
                );
              })}
            </div>
          )
        ) : board && ch ? (
          <SingleChannelControlCard board={board} ch={ch} groupAlias={groupAlias} />
        ) : (
          <div class="ctrl-empty-state">
            {snap !== null && (snap.boards.length === 0 || !board) ? (
              <>
                <p>No RS-485 boards configured yet.</p>
                <button
                  type="button"
                  class="btn-apply is-primary"
                  onClick={() => setUiMode('connections')}
                >
                  <span>Open Topology</span>
                  <IconArrowRight size={12} />
                </button>
              </>
            ) : board ? (
              <p class="telemetry-num">
                {board.boardId} ({board.state.toUpperCase()}) — awaiting handshake.
              </p>
            ) : (
              <p>Waiting for telemetry snapshot…</p>
            )}
          </div>
        )}
      </div>
    </aside>
  );
}

export const ControlDrawer = ChannelRail;
