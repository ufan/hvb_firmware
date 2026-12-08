// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  activeBoard,
  dispatchAllHvOff,
  liveFollow,
  resumeLive,
  searchOpen,
  selectTimePreset,
  sseConnected,
  theme,
  timePreset,
  toggleTheme,
  uiMode,
} from '../store';
import {
  IconChevronDown,
  IconMoon,
  IconPower,
  IconSearch,
  IconSun,
  IconWarning,
} from '../icons';
import type { TimePreset } from '../types';

const PRESETS: Exclude<TimePreset, 'custom'>[] = ['5m', '1h', '6h', '24h', '7d'];

export function TopBar() {
  const board = activeBoard.value;
  const connected = sseConnected.value;
  const preset = timePreset.value;
  const isLive = liveFollow.value;
  const mode = uiMode.value;
  const currentTheme = theme.value;

  const boardOnline = board?.state === 'online';
  const hwRev = board?.system.hwRevisionLabel ? ` ${board.system.hwRevisionLabel}` : '';
  const portPart = board?.port ? ` · ${board.port}` : '';
  const statusText = board
    ? `${board.boardId}${hwRev}${portPart}`
    : connected
      ? 'No board configured'
      : 'Connecting…';

  const statusTone = !connected
    ? 'stale'
    : boardOnline
      ? 'ok'
      : board?.state === 'connecting'
        ? 'ramp'
        : 'fault';

  return (
    <header class="topbar" role="banner">
      <div class="topbar-left">
        <div class="brand">
          <span class="brand-mark" aria-hidden="true">JW</span>
          <span class="brand-title">PSB Monitor</span>
        </div>

        <div
          class={`conn-pill conn-pill--${statusTone}`}
          title={board?.lastError ? `Last error: ${board.lastError}` : statusText}
        >
          <span class="conn-dot" aria-hidden="true" />
          <span class="conn-label">{statusText}</span>
          {board && !boardOnline && (
            <span class="conn-state-tag">{board.state.toUpperCase()}</span>
          )}
        </div>
      </div>

      <div class="topbar-center">
        <button
          type="button"
          class={`search-trigger${searchOpen.value ? ' is-open' : ''}`}
          aria-expanded={searchOpen.value}
          aria-controls="psb-search-popover"
          aria-label="Search anomalies, spikes, faults, and events (Ctrl+K)"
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
            <span>{isLive ? 'LIVE 1 Hz' : 'PAUSED'}</span>
          </button>
        </div>
      </div>

      <div class="topbar-right">
        <div class="seg-group" role="group" aria-label="Interface mode">
          <button
            type="button"
            class={`seg-btn${mode === 'normal' ? ' is-active' : ''}`}
            aria-pressed={mode === 'normal'}
            onClick={() => {
              uiMode.value = 'normal';
            }}
          >
            Normal
          </button>
          <button
            type="button"
            class={`seg-btn${mode === 'debug' ? ' is-active' : ''}`}
            aria-pressed={mode === 'debug'}
            onClick={() => {
              uiMode.value = 'debug';
            }}
          >
            Debug &amp; Export
          </button>
        </div>

        <button
          type="button"
          class="icon-btn"
          aria-label={currentTheme === 'dark' ? 'Switch to Daylight Light theme' : 'Switch to Oscilloscope Dark theme'}
          title={currentTheme === 'dark' ? 'Switch to Light theme' : 'Switch to Dark theme'}
          onClick={toggleTheme}
        >
          {currentTheme === 'dark' ? <IconSun size={15} /> : <IconMoon size={15} />}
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
            <IconPower size={14} />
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
