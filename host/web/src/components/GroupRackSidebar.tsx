// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  activeScope,
  channelRefKey,
  clearPinnedChannels,
  cycleChannelSparklineMetric,
  getChannelSparklineMetric,
  MAX_PINNED_CHANNELS,
  pinnedChannels,
  rackCollapsed,
  selectBoardAndChannel,
  selectedBoardId,
  selectedChannel,
  setAllSparklineMetric,
  setUiMode,
  snapshot,
  sparklineChannelMetrics,
  sparklineDefaultMetric,
  sparklines,
  togglePinChannel,
  togglePinChannelGroup,
  type SparklineMetric,
} from '../store';
import {
  channelStateLabel,
  formatSignedCurrentParts,
  formatSignedVoltage,
  getChannelDisplayState,
  type ChannelDisplayState,
} from '../format';
import {
  IconBolt,
  IconChevronDown,
  IconChevronRight,
  IconEye,
  IconEyeOff,
  IconLayers,
  IconOffCircle,
  IconRamp,
  IconRampDown,
  IconSidebar,
  IconWarning,
} from '../icons';
import type { BoardSnapshot, ChannelSnapshot } from '../types';

type RackTab = 'groups' | 'buses';

function shortPortLabel(port: string): string {
  if (!port) return 'bus';
  const base = port.replace(/^\/dev\//, '');
  if (base.startsWith('tty')) return base.slice(3);
  return base;
}

function makeOfflineStub(chIndex: number, alias: string): ChannelSnapshot {
  return {
    ch: chIndex,
    name: alias || `CH${chIndex}`,
    online: false,
    capabilityFlags: 0,
    isOn: false,
    voltageV: 0,
    voltageRaw: 0,
    currentA: 0,
    currentRaw: 0,
    targetVoltageV: 0,
    targetVoltageRaw: 0,
    opTargetVoltageV: 0,
    opTargetVoltageRaw: 0,
    status: 0,
    activeFault: 0,
    faultHistory: 0,
    lastProtOutputAction: 0,
    retryCount: 0,
    cooldownSec: 0,
    lastFaultTimestamp: 0,
    rawAdcVoltage: 0,
    rawAdcCurrent: 0,
    config: {
      configuredTargetVRaw: 0,
      outputEnabledCfg: 0,
      rampUpStepRaw: 0,
      rampUpInterval: 1,
      rampDownStepRaw: 0,
      rampDownInterval: 1,
      recoveryPolicy: 'ManualLatch',
      autoRetryDelay: 0,
      autoRetryMaxCount: 0,
      autoRetryWindow: 0,
      currentSafeBandPct: 10,
      iProtMode: 'Disabled',
      iProtOutputAction: 'None',
      iLimitThresholdRaw: 0,
      iLimitThresholdA: 0,
      derateStepRaw: 0,
    },
    calibration: {
      outCalK: 1,
      outCalKExp: 0,
      outCalB: 0,
      measVCalK: 1,
      measVCalKExp: 0,
      measVCalB: 0,
      measICalK: 1,
      measICalKExp: 0,
      measICalB: 0,
    },
  };
}

function RackStateIcon({ state, rampingDown }: { state: ChannelDisplayState; rampingDown?: boolean }) {
  switch (state) {
    case 'hv_on':
      return <IconBolt size={10} />;
    case 'ramping':
      return rampingDown ? <IconRampDown size={10} /> : <IconRamp size={10} />;
    case 'fault':
    case 'stale':
      return <IconWarning size={10} />;
    case 'off':
    case 'offline':
      return <IconOffCircle size={9} />;
  }
}

function rackStatePillText(
  state: ChannelDisplayState,
  isHvBoard: boolean,
  rampingDown?: boolean,
): string {
  if (state === 'hv_on') return isHvBoard ? 'HV ON' : 'ON';
  if (state === 'ramping') return rampingDown ? 'RAMP ↘' : 'RAMP ↗';
  return channelStateLabel(state);
}

function buildSparkPoints(samples: number[] | undefined, w: number, h: number): string | null {
  if (!samples || samples.length < 2) return null;
  let min = Infinity;
  let max = -Infinity;
  for (let i = 0; i < samples.length; i++) {
    const v = samples[i];
    if (Number.isFinite(v)) {
      if (v < min) min = v;
      if (v > max) max = v;
    }
  }
  if (!Number.isFinite(min) || !Number.isFinite(max) || max - min < 1e-15) {
    return null;
  }
  const span = max - min;
  const padY = 2;
  const plotH = h - padY * 2;
  const plotW = w - 2;
  const n = samples.length;
  const pts: string[] = [];
  for (let i = 0; i < n; i++) {
    const v = Number.isFinite(samples[i]) ? samples[i] : min;
    const x = 1 + (i / (n - 1)) * plotW;
    const y = padY + (1 - (v - min) / span) * plotH;
    pts.push(`${x.toFixed(1)},${y.toFixed(1)}`);
  }
  return pts.join(' ');
}

function MiniSparkline({
  samplesI,
  samplesV,
  mode,
  active,
  fault,
  onToggleMode,
}: {
  samplesI: number[] | undefined;
  samplesV: number[] | undefined;
  mode: SparklineMetric;
  active: boolean;
  fault: boolean;
  onToggleMode: () => void;
}) {
  const w = 68;
  const h = 20;
  const showV = mode === 'v' || mode === 'both';
  const showI = mode === 'i' || mode === 'both';
  const ptsV = showV ? buildSparkPoints(samplesV, w, h) : null;
  const ptsI = showI ? buildSparkPoints(samplesI, w, h) : null;

  const nextLabel = mode === 'i' ? 'Voltage (V)' : mode === 'v' ? 'Both (V+I)' : 'Current (I)';
  const curLabel = mode === 'i' ? 'Current (I)' : mode === 'v' ? 'Voltage (V)' : 'Voltage + Current (V+I)';
  const tagText = mode === 'i' ? 'I' : mode === 'v' ? 'V' : 'V·I';

  const vClass = fault
    ? 'rack-sparkline-line is-fault'
    : active
      ? 'rack-sparkline-line is-live-v'
      : 'rack-sparkline-line is-v';
  const iClass = fault
    ? 'rack-sparkline-line is-fault'
    : active
      ? 'rack-sparkline-line is-live'
      : 'rack-sparkline-line';

  return (
    <button
      type="button"
      class={`rack-sparkline-btn rack-sparkline-btn--${mode}`}
      title={`Sparkline: ${curLabel} — click to switch to ${nextLabel}`}
      aria-label={`Sparkline tracing ${curLabel}. Click to switch to ${nextLabel}.`}
      onClick={(e) => {
        e.stopPropagation();
        onToggleMode();
      }}
    >
      <svg
        class="rack-sparkline"
        width={w}
        height={h}
        viewBox={`0 0 ${w} ${h}`}
        aria-hidden="true"
      >
        {!ptsV && !ptsI && (
          <line
            x1="1"
            y1={h / 2}
            x2={w - 1}
            y2={h / 2}
            class={
              active
                ? mode === 'v'
                  ? 'rack-sparkline-flat is-live-v'
                  : 'rack-sparkline-flat is-live'
                : 'rack-sparkline-flat'
            }
          />
        )}
        {ptsV && <polyline points={ptsV} fill="none" class={vClass} />}
        {ptsI && <polyline points={ptsI} fill="none" class={iClass} />}
      </svg>
      <span class={`rack-sparkline-tag rack-sparkline-tag--${mode}`}>{tagText}</span>
    </button>
  );
}

function RackChannelRow({
  board,
  ch,
  aliasOverride,
  showOriginTag,
  isFocused,
  isPinned,
  sparkData,
  sparkMode,
  onToggleSparkMode,
  onFocus,
}: {
  board: BoardSnapshot;
  ch: ChannelSnapshot;
  aliasOverride?: string;
  showOriginTag: boolean;
  isFocused: boolean;
  isPinned: boolean;
  sparkData?: { i: number[]; v: number[] };
  sparkMode: SparklineMetric;
  onToggleSparkMode: () => void;
  onFocus: () => void;
}) {
  const isHvBoard = board.system.currentUnitExp <= -7;
  const dispState = getChannelDisplayState(board, ch);
  const rampingDown =
    dispState === 'ramping' &&
    (ch.opTargetVoltageV < ch.voltageV - 0.1 ||
      (ch.targetVoltageV < ch.voltageV - 0.1 && ch.opTargetVoltageV <= ch.voltageV + 0.1));
  const pillText = rackStatePillText(dispState, isHvBoard, rampingDown);
  const isStaleOrOffline = dispState === 'stale' || dispState === 'offline';

  const rawBoardAlias = (board.channelAliases?.[ch.ch] || ch.name || '').trim();
  const cleanBoardAlias =
    rawBoardAlias !== '' && rawBoardAlias.toUpperCase() !== `CH${ch.ch}` ? rawBoardAlias : '';
  const cleanOverride = (aliasOverride ?? '').trim();
  const primaryName = cleanOverride || cleanBoardAlias || `CH${ch.ch}`;

  const curParts = formatSignedCurrentParts(ch.currentA, board.system.currentUnitExp);

  return (
    <div
      class={`rack-ch-row rack-ch-row--${dispState}${isFocused ? ' is-focused' : ''}${isPinned ? ' is-pinned' : ''}`}
      role="button"
      tabIndex={0}
      aria-current={isFocused ? 'true' : undefined}
      onClick={onFocus}
      onKeyDown={(e) => {
        if (e.key === 'Enter' || e.key === ' ') {
          e.preventDefault();
          onFocus();
        }
      }}
    >
      <div class="rack-ch-line1">
        <div class="rack-ch-name-wrap">
          <span class="rack-ch-name" title={primaryName}>
            {primaryName}
          </span>
          {showOriginTag && (
            <span class="rack-ch-origin telemetry-num">
              {board.boardId}:CH{ch.ch}
            </span>
          )}
        </div>

        <div class="rack-ch-line1-right">
          <span class={`state-pill state-pill--rack state-pill--${dispState}`}>
            <RackStateIcon state={dispState} rampingDown={rampingDown} />
            <span>{pillText}</span>
          </span>

          <button
            type="button"
            class={`rack-pin-btn${isPinned ? ' is-pinned' : ''}`}
            aria-pressed={isPinned}
            aria-label={
              isPinned
                ? `Unpin ${primaryName} from Compare oscilloscope`
                : `Pin ${primaryName} to Compare oscilloscope`
            }
            title={
              isPinned
                ? 'Pinned to Compare oscilloscope — click to unpin'
                : 'Pin channel to Compare oscilloscope'
            }
            onClick={(e) => {
              e.stopPropagation();
              togglePinChannel(board.boardId, ch.ch);
            }}
          >
            {isPinned ? <IconEye size={12} /> : <IconEyeOff size={12} />}
          </button>
        </div>
      </div>

      <div class={`rack-ch-line2${isStaleOrOffline ? ' is-dimmed' : ''}`}>
        <div class="rack-ch-vals telemetry-num">
          <span class={`rack-val-v${ch.isOn ? ' is-live' : ''}`}>
            {formatSignedVoltage(ch.voltageV, 1)}&nbsp;V
          </span>
          <span class={`rack-val-i${ch.isOn ? ' is-live' : ''}`}>
            {curParts.value}&nbsp;{curParts.unit}
          </span>
        </div>

        <MiniSparkline
          samplesI={sparkData?.i}
          samplesV={sparkData?.v}
          mode={sparkMode}
          active={ch.isOn && !isStaleOrOffline}
          fault={dispState === 'fault'}
          onToggleMode={onToggleSparkMode}
        />
      </div>
    </div>
  );
}

export function GroupRackSidebar() {
  const snap = snapshot.value;
  const boards = snap?.boards ?? [];
  const groups = snap?.groups ?? [];
  const collapsed = rackCollapsed.value;
  const selBoardId = selectedBoardId.value;
  const selCh = selectedChannel.value;
  const pinnedList = pinnedChannels.value;
  const sparkMap = sparklines.value;
  const sparkDef = sparklineDefaultMetric.value;
  const sparkOverrides = sparklineChannelMetrics.value;
  const hasCustomSparkOverrides = Object.keys(sparkOverrides).length > 0;

  const [tab, setTab] = useState<RackTab>(() => (groups.length > 0 ? 'groups' : 'buses'));
  const [userPickedTab, setUserPickedTab] = useState<boolean>(false);
  const [collapsedSections, setCollapsedSections] = useState<Record<string, boolean>>({});

  // Default to 'groups' once topology loads if groups exist and user hasn't manually switched
  useEffect(() => {
    if (!userPickedTab && groups.length > 0 && tab !== 'groups') {
      setTab('groups');
    }
  }, [groups.length, userPickedTab, tab]);

  const pinnedSet = new Set(pinnedList.map((p) => channelRefKey(p.boardId, p.ch)));

  const toggleSection = (key: string) => {
    setCollapsedSections((prev) => ({ ...prev, [key]: !prev[key] }));
  };

  // Compute unassigned board channels (not present in any TopologyGroup)
  const groupedChannelKeys = new Set<string>();
  for (const g of groups) {
    for (const m of g.channels) {
      groupedChannelKeys.add(channelRefKey(m.boardId, m.ch));
    }
  }
  const unassignedChannels: Array<{ board: BoardSnapshot; ch: ChannelSnapshot }> = [];
  for (const b of boards) {
    for (const c of b.channels) {
      if (!groupedChannelKeys.has(channelRefKey(b.boardId, c.ch))) {
        unassignedChannels.push({ board: b, ch: c });
      }
    }
  }

  if (collapsed) {
    return (
      <aside class="group-rack is-collapsed" aria-label="Channel rack (collapsed)">
        <button
          type="button"
          class="rack-icon-btn"
          title="Expand Groups & Boards rack"
          aria-label="Expand Groups and Boards rack"
          onClick={() => {
            rackCollapsed.value = false;
          }}
        >
          <IconSidebar size={14} />
        </button>

        <div class="rack-collapsed-dots" aria-label="Board status">
          {boards.map((b) => (
            <button
              key={b.boardId}
              type="button"
              class={`rack-collapsed-dot rack-collapsed-dot--${b.state}`}
              title={`${b.boardId} (${b.port} · ${b.state.toUpperCase()})`}
              onClick={() => {
                rackCollapsed.value = false;
                activeScope.value = { kind: 'board', boardId: b.boardId };
                selectBoardAndChannel(b.boardId, b.channels[0]?.ch ?? 0);
              }}
            />
          ))}
        </div>
      </aside>
    );
  }

  return (
    <aside class="group-rack" aria-label="Groups and Boards channel rack">
      <div class="rack-header">
        <div class="seg-group rack-seg-group" role="group" aria-label="Rack grouping mode">
          <button
            type="button"
            class={`seg-btn rack-seg-btn${tab === 'groups' ? ' is-active' : ''}`}
            aria-pressed={tab === 'groups'}
            onClick={() => {
              setUserPickedTab(true);
              setTab('groups');
            }}
          >
            Groups
          </button>
          <button
            type="button"
            class={`seg-btn rack-seg-btn${tab === 'buses' ? ' is-active' : ''}`}
            aria-pressed={tab === 'buses'}
            onClick={() => {
              setUserPickedTab(true);
              setTab('buses');
            }}
          >
            Buses
          </button>
        </div>

        <div class="rack-header-actions">
          <div class="rack-spark-seg" role="group" aria-label="All sparklines metric">
            {(['i', 'v', 'both'] as SparklineMetric[]).map((m) => {
              const isActive = !hasCustomSparkOverrides && sparkDef === m;
              const label = m === 'i' ? 'I' : m === 'v' ? 'V' : 'V+I';
              const titleText =
                m === 'i'
                  ? 'Set all sparklines to Current (I) — click any row sparkline to override individually'
                  : m === 'v'
                    ? 'Set all sparklines to Voltage (V) — click any row sparkline to override individually'
                    : 'Set all sparklines to Voltage + Current (V+I) — click any row sparkline to override individually';
              return (
                <button
                  key={m}
                  type="button"
                  class={`rack-spark-seg-btn${isActive ? ` is-active is-${m}` : ''}`}
                  aria-pressed={isActive}
                  title={titleText}
                  onClick={() => setAllSparklineMetric(m)}
                >
                  {label}
                </button>
              );
            })}
          </div>

          <button
            type="button"
            class="rack-icon-btn"
            title="Collapse sidebar"
            aria-label="Collapse channel rack sidebar"
            onClick={() => {
              rackCollapsed.value = true;
            }}
          >
            <IconSidebar size={13} />
          </button>
        </div>
      </div>

      <div class="rack-body">
        {boards.length === 0 ? (
          <div class="rack-empty">
            <p>No boards configured yet.</p>
            <button
              type="button"
              class="btn-apply is-primary"
              onClick={() => setUiMode('connections')}
            >
              Configure Ports & Boards
            </button>
          </div>
        ) : tab === 'groups' ? (
          <>
            {groups.map((g) => {
              const secKey = `grp:${g.groupId}`;
              const isOpen = !collapsedSections[secKey];
              const groupRefs = g.channels.map((m) => ({ boardId: m.boardId, ch: m.ch }));
              const allGroupPinned =
                groupRefs.length > 0 &&
                groupRefs.every((r) => pinnedSet.has(channelRefKey(r.boardId, r.ch)));
              return (
                <section key={secKey} class="rack-section">
                  <div class="rack-section-head">
                    <button
                      type="button"
                      class="rack-section-toggle"
                      aria-expanded={isOpen}
                      onClick={() => toggleSection(secKey)}
                    >
                      {isOpen ? <IconChevronDown size={12} /> : <IconChevronRight size={12} />}
                      <IconLayers size={12} class="rack-section-icon" />
                      <span class="rack-section-title">{g.groupId}</span>
                      <span class="rack-section-meta telemetry-num">· {g.channels.length} ch</span>
                    </button>

                    {groupRefs.length > 0 && (
                      <button
                        type="button"
                        class={`rack-compare-group-btn${allGroupPinned ? ' is-all-pinned' : ''}`}
                        aria-pressed={allGroupPinned}
                        title={
                          allGroupPinned
                            ? `Unpin all channels in "${g.groupId}"`
                            : `Pin all channels in "${g.groupId}"`
                        }
                        aria-label={
                          allGroupPinned
                            ? `Unpin all channels in ${g.groupId}`
                            : `Pin all channels in ${g.groupId}`
                        }
                        onClick={(e) => {
                          e.stopPropagation();
                          togglePinChannelGroup(groupRefs);
                        }}
                      >
                        <IconEye size={11} />
                        <span>{allGroupPinned ? 'Unpin' : 'Pin All'}</span>
                      </button>
                    )}
                  </div>

                  {isOpen && (
                    <div class="rack-section-rows">
                      {g.channels.length === 0 ? (
                        <div class="rack-section-empty">No channels assigned</div>
                      ) : (
                        g.channels.map((m) => {
                          const mb = boards.find((b) => b.boardId === m.boardId);
                          if (!mb) return null;
                          const mc =
                            mb.channels.find((c) => c.ch === m.ch) ??
                            makeOfflineStub(m.ch, m.alias);
                          const key = channelRefKey(mb.boardId, mc.ch);
                          return (
                            <RackChannelRow
                              key={`${secKey}:${key}`}
                              board={mb}
                              ch={mc}
                              aliasOverride={m.alias}
                              showOriginTag
                              isFocused={mb.boardId === selBoardId && mc.ch === selCh}
                              isPinned={pinnedSet.has(key)}
                              sparkData={sparkMap[key]}
                              sparkMode={getChannelSparklineMetric(mb.boardId, mc.ch)}
                              onToggleSparkMode={() => cycleChannelSparklineMetric(mb.boardId, mc.ch)}
                              onFocus={() => {
                                activeScope.value = { kind: 'group', groupId: g.groupId };
                                selectBoardAndChannel(mb.boardId, mc.ch);
                              }}
                            />
                          );
                        })
                      )}
                    </div>
                  )}
                </section>
              );
            })}

            {(unassignedChannels.length > 0 || groups.length === 0) && (
              <section class="rack-section">
                <div class="rack-section-head">
                  <button
                    type="button"
                    class="rack-section-toggle"
                    aria-expanded={!collapsedSections['grp:__unassigned']}
                    onClick={() => toggleSection('grp:__unassigned')}
                  >
                    {!collapsedSections['grp:__unassigned'] ? (
                      <IconChevronDown size={12} />
                    ) : (
                      <IconChevronRight size={12} />
                    )}
                    <span class="rack-section-title">Unassigned</span>
                    <span class="rack-section-meta telemetry-num">
                      · {unassignedChannels.length} ch
                    </span>
                  </button>
                </div>

                {!collapsedSections['grp:__unassigned'] && (
                  <div class="rack-section-rows">
                    {unassignedChannels.length === 0 ? (
                      <div class="rack-section-empty">All channels assigned to groups</div>
                    ) : (
                      unassignedChannels.map(({ board: b, ch: c }) => {
                        const key = channelRefKey(b.boardId, c.ch);
                        return (
                          <RackChannelRow
                            key={`unassigned:${key}`}
                            board={b}
                            ch={c}
                            showOriginTag
                            isFocused={b.boardId === selBoardId && c.ch === selCh}
                            isPinned={pinnedSet.has(key)}
                            sparkData={sparkMap[key]}
                            sparkMode={getChannelSparklineMetric(b.boardId, c.ch)}
                            onToggleSparkMode={() => cycleChannelSparklineMetric(b.boardId, c.ch)}
                            onFocus={() => {
                              activeScope.value = { kind: 'board', boardId: b.boardId };
                              selectBoardAndChannel(b.boardId, c.ch);
                            }}
                          />
                        );
                      })
                    )}
                  </div>
                )}
              </section>
            )}
          </>
        ) : (
          boards.map((b) => {
            const secKey = `bus:${b.boardId}`;
            const isOpen = !collapsedSections[secKey];
            const hwRev = b.system.hwRevisionLabel
              ? ` rev ${b.system.hwRevisionLabel.replace(/^rev\s*/i, '')}`
              : '';
            const variantMeta = b.system.variantName ? `${b.system.variantName}${hwRev}` : '';
            const boardRefs = b.channels.map((c) => ({ boardId: b.boardId, ch: c.ch }));
            const allBoardPinned =
              boardRefs.length > 0 &&
              boardRefs.every((r) => pinnedSet.has(channelRefKey(r.boardId, r.ch)));

            return (
              <section key={secKey} class="rack-section">
                <div class="rack-section-head">
                  <button
                    type="button"
                    class="rack-section-toggle"
                    aria-expanded={isOpen}
                    onClick={() => toggleSection(secKey)}
                    title={`${b.boardId} · ${b.port} · Slave #${b.slaveId}${variantMeta ? ` · ${variantMeta}` : ''}`}
                  >
                    {isOpen ? <IconChevronDown size={12} /> : <IconChevronRight size={12} />}
                    <span class={`rack-status-dot rack-status-dot--${b.state}`} aria-hidden="true" />
                    <span class="rack-section-title">{b.boardId}</span>
                    <span class="rack-section-meta telemetry-num">
                      · {shortPortLabel(b.port)}#{b.slaveId}
                    </span>
                  </button>

                  {boardRefs.length > 0 && (
                    <button
                      type="button"
                      class={`rack-compare-group-btn${allBoardPinned ? ' is-all-pinned' : ''}`}
                      aria-pressed={allBoardPinned}
                      title={
                        allBoardPinned
                          ? `Unpin all channels on "${b.boardId}"`
                          : `Pin all channels on "${b.boardId}"`
                      }
                      aria-label={
                        allBoardPinned
                          ? `Unpin all channels on ${b.boardId}`
                          : `Pin all channels on ${b.boardId}`
                      }
                      onClick={(e) => {
                        e.stopPropagation();
                        togglePinChannelGroup(boardRefs);
                      }}
                    >
                      <IconEye size={11} />
                      <span>{allBoardPinned ? 'Unpin' : 'Pin All'}</span>
                    </button>
                  )}
                </div>

                {isOpen && (
                  <div class="rack-section-rows">
                    {variantMeta && (
                      <div class="rack-board-submeta telemetry-num">
                        <span>{b.port}</span>
                        <span>{variantMeta}</span>
                      </div>
                    )}
                    {b.channels.length === 0 ? (
                      <div class="rack-section-empty telemetry-num">
                        {b.state.toUpperCase()} — awaiting handshake
                      </div>
                    ) : (
                      b.channels.map((c) => {
                        const key = channelRefKey(b.boardId, c.ch);
                        return (
                          <RackChannelRow
                            key={`bus:${key}`}
                            board={b}
                            ch={c}
                            showOriginTag={false}
                            isFocused={b.boardId === selBoardId && c.ch === selCh}
                            isPinned={pinnedSet.has(key)}
                            sparkData={sparkMap[key]}
                            sparkMode={getChannelSparklineMetric(b.boardId, c.ch)}
                            onToggleSparkMode={() => cycleChannelSparklineMetric(b.boardId, c.ch)}
                            onFocus={() => {
                              activeScope.value = { kind: 'board', boardId: b.boardId };
                              selectBoardAndChannel(b.boardId, c.ch);
                            }}
                          />
                        );
                      })
                    )}
                  </div>
                )}
              </section>
            );
          })
        )}
      </div>

      {pinnedList.length > 0 && (
        <div class="rack-pinned-bar">
          <span class="rack-pinned-badge telemetry-num">
            <IconEye size={11} />
            <span>
              Pinned {pinnedList.length}/{MAX_PINNED_CHANNELS}
            </span>
          </span>
          <button
            type="button"
            class="rack-clear-pins-btn"
            title="Unpin all channels from Compare view"
            onClick={clearPinnedChannels}
          >
            Clear
          </button>
        </div>
      )}

      <div class="rack-footer">
        {boards.map((b) => (
          <button
            key={`foot:${b.boardId}`}
            type="button"
            class={`rack-port-chip rack-port-chip--${b.state} telemetry-num`}
            title={`${b.boardId} on ${b.port} (Slave #${b.slaveId}, ${b.state.toUpperCase()}) — click to open Topology`}
            onClick={() => setUiMode('connections')}
          >
            <span class="rack-port-dot" aria-hidden="true" />
            <span>
              {shortPortLabel(b.port)} {b.boardId}
            </span>
          </button>
        ))}
      </div>
    </aside>
  );
}
