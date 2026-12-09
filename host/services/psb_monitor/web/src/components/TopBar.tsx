// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  activeBoard,
  activeGroup,
  activeScope,
  dispatchAllHvOff,
  dispatchAllHvOn,
  liveFollow,
  resumeLive,
  safetyRequest,
  searchOpen,
  selectTimePreset,
  setUiMode,
  snapshot,
  sseConnected,
  timePreset,
  uiMode,
} from '../store';
import { formatCurrentValue } from '../format';
import {
  IconArrowRight,
  IconBolt,
  IconChevronDown,
  IconPlug,
  IconPower,
  IconSearch,
  IconWarning,
} from '../icons';
import type { BoardSnapshot, ChannelSnapshot, TimePreset } from '../types';

const PRESETS: Exclude<TimePreset, 'custom'>[] = ['5m', '1h', '6h', '24h', '7d'];

interface ScopedHvTarget {
  boardId: string;
  ch: number;
  alias?: string;
  currentV: number;
  targetV: number;
  limitText: string;
}

function buildTargetEntry(b: BoardSnapshot, c: ChannelSnapshot, aliasOverride?: string): ScopedHvTarget {
  const lim =
    c.config.iProtMode !== 'Disabled'
      ? `I-Limit ${formatCurrentValue(c.config.iLimitThresholdA, b.system.currentUnitExp)}`
      : 'I-Limit Off';
  const rawAlias = (aliasOverride ?? c.name ?? '').trim();
  const cleanAlias =
    rawAlias !== '' && rawAlias.toUpperCase() !== `CH${c.ch}` ? rawAlias : undefined;
  return {
    boardId: b.boardId,
    ch: c.ch,
    alias: cleanAlias,
    currentV: c.voltageV,
    targetV: c.targetVoltageV,
    limitText: lim,
  };
}

export function TopBar() {
  const snap = snapshot.value;
  const boards = snap?.boards ?? [];
  const board = activeBoard.value;
  const group = activeGroup.value;
  const scope = activeScope.value;
  const connected = sseConnected.value;
  const preset = timePreset.value;
  const isLive = liveFollow.value;
  const mode = uiMode.value;

  const onlineBoardsCount = boards.filter((b) => b.state === 'online').length;
  const connectingBoardsCount = boards.filter((b) => b.state === 'connecting').length;

  const boardOnline = board?.state === 'online';
  const hwRev = board?.system.hwRevisionLabel
    ? ` rev ${board.system.hwRevisionLabel.replace(/^rev\s*/i, '')}`
    : '';
  const portPart = board?.port ? ` · ${board.port}` : '';
  const singleBoardText = board ? `${board.boardId}${hwRev}${portPart}` : '';

  const singleStatusTone = !connected && snap === null
    ? 'stale'
    : boardOnline
      ? 'ok'
      : board?.state === 'connecting'
        ? 'ramp'
        : 'fault';

  const multiStatusTone = !connected && snap === null
    ? 'stale'
    : onlineBoardsCount === boards.length && boards.length > 0
      ? 'ok'
      : onlineBoardsCount > 0 || connectingBoardsCount > 0
        ? 'ramp'
        : 'fault';

  // Collect idle/off channels strictly within the active Scope (Board or Group)
  const scopedHvTargets: ScopedHvTarget[] = [];
  let scopeLabel = '';
  if (scope.kind === 'group') {
    scopeLabel = `group "${scope.groupId}"`;
    for (const ref of group?.channels ?? []) {
      const mb = boards.find((x) => x.boardId === ref.boardId);
      if (!mb || mb.state !== 'online') continue;
      const mc = mb.channels.find((c) => c.ch === ref.ch);
      if (!mc || mc.isOn) continue;
      scopedHvTargets.push(buildTargetEntry(mb, mc, ref.alias));
    }
  } else {
    const sb = boards.find((x) => x.boardId === scope.boardId) ?? board;
    scopeLabel = sb ? `board "${sb.boardId}"` : 'active board';
    if (sb && sb.state === 'online') {
      for (const c of sb.channels) {
        if (!c.isOn) {
          scopedHvTargets.push(buildTargetEntry(sb, c));
        }
      }
    }
  }

  const showMultiSummary = boards.length > 1;

  return (
    <header class="topbar" role="banner">
      <div class="topbar-left">
        <div class="brand">
          <span class="brand-mark" aria-hidden="true">JW</span>
          <h1 class="brand-title">PSB Monitor</h1>
        </div>

        <div class="seg-group" role="group" aria-label="Interface mode">
          <button
            type="button"
            class={`seg-btn${mode === 'operation' ? ' is-active' : ''}`}
            aria-pressed={mode === 'operation'}
            onClick={() => {
              setUiMode('operation');
            }}
          >
            Operation
          </button>
          <button
            type="button"
            class={`seg-btn${mode === 'expert' ? ' is-active' : ''}`}
            aria-pressed={mode === 'expert'}
            onClick={() => {
              setUiMode('expert');
            }}
          >
            Expert
          </button>
          <button
            type="button"
            class={`seg-btn${mode === 'connections' ? ' is-active' : ''}`}
            aria-pressed={mode === 'connections'}
            title="Manage RS-485 serial ports, boards, and logical channel groups"
            onClick={() => {
              setUiMode('connections');
            }}
          >
            Topology
          </button>
        </div>

        {boards.length === 0 ? (
          snap === null && !connected ? (
            <div class="conn-pill conn-pill--stale">
              <span class="conn-dot" aria-hidden="true" />
              <span class="conn-label">Connecting…</span>
            </div>
          ) : (
            <button
              type="button"
              class="conn-pill conn-pill--setup"
              title="Open Topology to scan RS-485 ports and add boards"
              onClick={() => setUiMode('connections')}
            >
              <IconPlug size={12} />
              <span class="conn-label">No boards configured — Setup</span>
              <IconArrowRight size={11} />
            </button>
          )
        ) : !showMultiSummary && board ? (
          <button
            type="button"
            class={`conn-pill conn-pill--btn conn-pill--${singleStatusTone}`}
            title={
              board.lastError
                ? `Last error: ${board.lastError} (click to open Topology)`
                : `${singleBoardText} — click to configure RS-485 topology`
            }
            onClick={() => setUiMode('connections')}
          >
            <span class="conn-dot" aria-hidden="true" />
            <span class="conn-label">{singleBoardText}</span>
            {!boardOnline && <span class="conn-state-tag">{board.state.toUpperCase()}</span>}
          </button>
        ) : (
          <button
            type="button"
            class={`conn-pill conn-pill--btn conn-pill--summary conn-pill--${multiStatusTone} telemetry-num`}
            title="Click to manage RS-485 serial ports, boards, and logical channel groups"
            onClick={() => setUiMode('connections')}
          >
            <span class="conn-dot" aria-hidden="true" />
            <span>
              {onlineBoardsCount}/{boards.length} Boards Online
            </span>
          </button>
        )}
      </div>

      <div class="topbar-center">
        <button
          type="button"
          class={`search-trigger${searchOpen.value ? ' is-open' : ''}`}
          aria-expanded={searchOpen.value}
          aria-controls="psb-search-popover"
          aria-label="Search anomalies, spikes, faults, and timestamps (Ctrl+K)"
          onClick={() => {
            searchOpen.value = !searchOpen.value;
          }}
        >
          <IconSearch size={13} class="search-trigger-icon" />
          <span class="search-trigger-text">Search spikes, faults, timestamps…</span>
          <kbd class="kbd-chip">Ctrl+K</kbd>
        </button>

        <div class="seg-group" role="group" aria-label="Time window presets">
          {PRESETS.map((p) => (
            <button
              key={p}
              type="button"
              class={`seg-btn${preset === p ? ' is-active' : ''}`}
              aria-pressed={preset === p}
              onClick={() => selectTimePreset(p)}
            >
              {p}
            </button>
          ))}
          <button
            type="button"
            class={`seg-btn seg-btn--live${isLive ? ' is-live' : ''}`}
            aria-pressed={isLive}
            title={isLive ? 'Following live 1 Hz stream' : 'Paused — click to resume live follow'}
            onClick={() => {
              if (!isLive) {
                resumeLive();
              } else {
                liveFollow.value = false;
              }
            }}
          >
            <span class="live-dot" aria-hidden="true" />
            <span>{isLive ? 'LIVE 1\u00A0Hz' : 'PAUSED'}</span>
          </button>
        </div>
      </div>

      <div class="topbar-right">
        <button
          type="button"
          class="btn-hv-allon"
          disabled={scopedHvTargets.length === 0}
          title={`Enable all idle/off channels in ${scopeLabel} (requires confirmation)`}
          onClick={() => {
            if (scopedHvTargets.length === 0) return;
            const targets = scopedHvTargets.slice();
            safetyRequest.value = {
              action: 'enable_all',
              boardId: targets[0].boardId,
              boardLabel: targets[0].boardId,
              ch: targets[0].ch,
              chName: targets[0].alias || `CH${targets[0].ch}`,
              currentV: targets[0].currentV,
              targetV: targets[0].targetV,
              ocpLimitText: targets[0].limitText,
              ocpMode: '',
              scopeLabel,
              targets,
              onConfirm: async () => {
                await dispatchAllHvOn(targets.map((t) => ({ boardId: t.boardId, ch: t.ch })));
              },
            };
          }}
        >
          <IconBolt size={13} />
          <span>GLOBAL HV ALL-ON</span>
        </button>

        <div class="hv-alloff-group">
          <button
            type="button"
            class="btn-hv-alloff"
            title="Gracefully ramp down all active HV channels (1-click, no modal)"
            onClick={() => {
              void dispatchAllHvOff(false);
            }}
          >
            <IconPower size={13} />
            <span>GLOBAL HV ALL-OFF</span>
          </button>
          <button
            type="button"
            class="btn-hv-kill-trigger"
            popoverTarget="hv-emergency-kill-popover"
            aria-label="Open Emergency Immediate Kill menu"
            title="Emergency immediate cutoff menu"
          >
            <IconChevronDown size={13} />
          </button>

          <div id="hv-emergency-kill-popover" popover="auto" class="kill-popover">
            <div class="kill-popover-title">
              <IconWarning size={14} />
              <span>Emergency Immediate Cutoff</span>
            </div>
            <p class="kill-popover-desc">
              Bypasses graceful ramp-down and immediately cuts drive output on every channel across all connected boards.
            </p>
            <button
              type="button"
              class="btn-emergency-kill"
              onClick={() => {
                const el = document.getElementById('hv-emergency-kill-popover') as HTMLElement & {
                  hidePopover?: () => void;
                };
                el?.hidePopover?.();
                void dispatchAllHvOff(true);
              }}
            >
              <IconPower size={14} />
              <span>EMERGENCY KILL (IMMEDIATE)</span>
            </button>
          </div>
        </div>
      </div>
    </header>
  );
}
