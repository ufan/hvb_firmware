// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeBoard,
  activeGroup,
  activeScope,
  authBusy,
  authError,
  authStatus,
  canEmergencyWrite,
  canNormalWrite,
  dispatchAllHvOff,
  dispatchAllHvOn,
  forceReleaseWriteControl,
  forceTakeoverWriteControl,
  isAuthRequired,
  leaseState,
  liveFollow,
  normalWriteBlockReason,
  releaseWriteControl,
  resumeLive,
  safetyRequest,
  searchOpen,
  selectTimePreset,
  setUiMode,
  signOutOperator,
  snapshot,
  sseConnected,
  tabHoldsLease,
  takeWriteControl,
  timePreset,
  uiMode,
  unlockWithApiKey,
} from '../store';
import { formatCurrentValue } from '../format';
import {
  IconArrowRight,
  IconBolt,
  IconChevronDown,
  IconKey,
  IconLock,
  IconPlug,
  IconPower,
  IconSearch,
  IconShieldCheck,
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
  const authReq = isAuthRequired.value;
  const auth = authStatus.value;
  const lease = leaseState.value;
  const holdsLease = tabHoldsLease.value;
  const writeEnabled = canNormalWrite.value;
  const emergencyWriteEnabled = canEmergencyWrite.value;
  const writeBlockReason = normalWriteBlockReason.value;
  const isBusyAuth = authBusy.value;

  const [apiKeyDraft, setApiKeyDraft] = useState<string>('');
  const [nowSecTick, setNowSecTick] = useState<number>(() => Date.now());

  useEffect(() => {
    if (!authReq || !lease?.held) return;
    const timer = window.setInterval(() => setNowSecTick(Date.now()), 1000);
    return () => window.clearInterval(timer);
  }, [authReq, lease?.held]);

  const opName = auth?.operator?.displayName || auth?.operator?.id || 'Operator';
  const opId = auth?.operator?.id || '';
  const sharedReadOnly = Boolean(
    authReq &&
      auth?.authenticated &&
      auth.operator?.credentialType === 'shared' &&
      !auth.allowSharedWriteLease,
  );
  const heldByOther = Boolean(lease?.held && (!opId || lease.ownerId !== opId));
  const leaseOwnerName = lease?.ownerDisplayName || lease?.ownerId || 'another operator';
  const leaseRemainSec =
    lease?.held && lease.expiresAtUnixMs > 0
      ? Math.max(0, Math.round((lease.expiresAtUnixMs - nowSecTick) / 1000))
      : lease?.held && lease.ttlMs > 0
        ? Math.round(lease.ttlMs / 1000)
        : 0;

  let authPillTone: 'locked' | 'control' | 'held' | 'readonly' = 'readonly';
  let authPillLabel = 'Read-Only';
  if (authReq) {
    if (!auth?.authenticated) {
      authPillTone = 'locked';
      authPillLabel = 'Sign In';
    } else if (!auth.canWrite || sharedReadOnly) {
      authPillTone = 'readonly';
      authPillLabel = `${opName} · Read-Only`;
    } else if (holdsLease) {
      authPillTone = 'control';
      authPillLabel = `${opName} · In Control`;
    } else if (heldByOther) {
      authPillTone = 'held';
      authPillLabel = `Read-Only · ${leaseOwnerName}`;
    } else {
      authPillTone = 'readonly';
      authPillLabel = `${opName} · Read-Only`;
    }
  }

  const handleUnlockSubmit = async (e: Event) => {
    e.preventDefault();
    const ok = await unlockWithApiKey(apiKeyDraft);
    if (ok) {
      setApiKeyDraft('');
    }
  };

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
        {authReq && (
          <div class="auth-control-wrap">
            <button
              type="button"
              class={`auth-pill auth-pill--${authPillTone}`}
              popoverTarget="psb-auth-popover"
              aria-haspopup="dialog"
              title="Operator authentication and write-control lease"
            >
              {authPillTone === 'control' ? (
                <IconShieldCheck size={12} />
              ) : (
                <IconLock size={12} />
              )}
              <span class="auth-pill-label">{authPillLabel}</span>
            </button>

            <div id="psb-auth-popover" popover="auto" class="auth-popover">
              <div class="auth-pop-head">
                <div class="auth-pop-title-row">
                  <IconKey size={13} />
                  <span class="auth-pop-title">
                    {auth?.authenticated ? opName : 'Operator Sign In'}
                  </span>
                </div>
                {auth?.authenticated && auth.operator && (
                  <span class="auth-pop-role telemetry-num">
                    {auth.operator.roles.join(', ') || 'viewer'} · {auth.operator.credentialType}
                  </span>
                )}
              </div>

              {auth?.authenticated && (
                <div class="auth-lease-box">
                  <div class="auth-lease-status">
                    <span class={`auth-lease-dot auth-lease-dot--${authPillTone}`} aria-hidden="true" />
                    <span class="auth-lease-text">
                      {holdsLease
                        ? `Write control active (${leaseRemainSec}s TTL)`
                        : lease?.held
                          ? `Lease held by ${leaseOwnerName} (${leaseRemainSec}s TTL)`
                          : 'No active write lease (Read-Only)'}
                    </span>
                  </div>
                  {lease?.held && lease.participantCount > 1 && (
                    <div class="auth-lease-meta telemetry-num">
                      {lease.participantCount} active tabs sharing operator lease
                    </div>
                  )}

                  {auth.canWrite && (
                    <div class="auth-lease-actions">
                      <button
                        type="button"
                        class={`btn-mini auth-lease-btn${!holdsLease ? ' is-active' : ''}`}
                        aria-pressed={!holdsLease}
                        disabled={isBusyAuth}
                        onClick={() => {
                          if (holdsLease) {
                            void releaseWriteControl();
                          }
                        }}
                      >
                        Read-Only
                      </button>

                      <button
                        type="button"
                        class={`btn-mini auth-lease-btn${holdsLease ? ' is-control-active' : ''}`}
                        aria-pressed={holdsLease}
                        disabled={isBusyAuth || holdsLease || heldByOther || sharedReadOnly}
                        title={
                          sharedReadOnly
                            ? 'Shared credentials cannot acquire write leases'
                            : heldByOther
                              ? `Held by ${leaseOwnerName}`
                              : 'Acquire write-control lease for this tab'
                        }
                        onClick={() => void takeWriteControl()}
                      >
                        Take Control
                      </button>

                      <button
                        type="button"
                        class="btn-mini auth-lease-btn"
                        disabled={isBusyAuth || !holdsLease}
                        title="Release write lease so another operator can take control"
                        onClick={() => void releaseWriteControl()}
                      >
                        Release
                      </button>
                    </div>
                  )}

                  {auth.canForceLease && (
                    <div class="auth-admin-actions">
                      <button
                        type="button"
                        class="btn-mini auth-force-btn"
                        disabled={isBusyAuth || holdsLease}
                        title="Admin override: forcibly take write lease from current holder"
                        onClick={() => void forceTakeoverWriteControl()}
                      >
                        Force Takeover
                      </button>
                      {lease?.held && !holdsLease && (
                        <button
                          type="button"
                          class="btn-mini"
                          disabled={isBusyAuth}
                          title="Admin override: clear current write lease to Read-Only"
                          onClick={() => void forceReleaseWriteControl()}
                        >
                          Force Release
                        </button>
                      )}
                    </div>
                  )}
                </div>
              )}

              <form class="auth-key-form" onSubmit={(e) => void handleUnlockSubmit(e)}>
                <label class="auth-pop-label" for="psb-auth-api-key">
                  {auth?.authenticated ? 'Switch API Key' : 'API Key'}
                </label>
                <div class="auth-key-row">
                  <input
                    id="psb-auth-api-key"
                    name="psb_api_key"
                    type="password"
                    autocomplete="current-password"
                    spellcheck={false}
                    placeholder="Enter operator API key…"
                    class="expert-input auth-key-input"
                    disabled={isBusyAuth}
                    value={apiKeyDraft}
                    onInput={(e) => setApiKeyDraft((e.currentTarget as HTMLInputElement).value)}
                  />
                  <button
                    type="submit"
                    class="auth-unlock-btn"
                    disabled={isBusyAuth}
                  >
                    {isBusyAuth ? 'Unlocking…' : 'Unlock'}
                  </button>
                </div>
                {authError.value && (
                  <div class="auth-pop-error" role="alert">
                    {authError.value}
                  </div>
                )}
              </form>

              {auth?.authenticated && (
                <div class="auth-pop-foot">
                  <button
                    type="button"
                    class="btn-mini"
                    disabled={isBusyAuth}
                    onClick={() => {
                      const el = document.getElementById('psb-auth-popover') as HTMLElement & {
                        hidePopover?: () => void;
                      };
                      el?.hidePopover?.();
                      void signOutOperator();
                    }}
                  >
                    Sign Out
                  </button>
                </div>
              )}
            </div>
          </div>
        )}

        <button
          type="button"
          class="btn-hv-allon"
          disabled={scopedHvTargets.length === 0 || !writeEnabled}
          title={
            !writeEnabled
              ? writeBlockReason
              : `Enable all idle/off channels in ${scopeLabel} (requires confirmation)`
          }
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
            disabled={!emergencyWriteEnabled}
            title={
              !emergencyWriteEnabled
                ? writeBlockReason
                : 'Gracefully ramp down all active HV channels (1-click, no modal)'
            }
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
            disabled={!emergencyWriteEnabled}
            popoverTarget="hv-emergency-kill-popover"
            aria-label="Open Emergency Immediate Kill menu"
            title={
              !emergencyWriteEnabled
                ? writeBlockReason
                : 'Emergency immediate cutoff menu'
            }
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
              disabled={!emergencyWriteEnabled}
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
