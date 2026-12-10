// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef, useState } from 'preact/hooks';
import {
  addTopologyBoard,
  addTopologyGroup,
  addTopologyGroupChannel,
  canNormalWrite,
  dispatchBoardPost,
  exportTopologyFile,
  fetchSerialPorts,
  fetchTopology,
  importTopologyToml,
  normalWriteBlockReason,
  removeTopologyBoard,
  removeTopologyGroup,
  removeTopologyGroupChannel,
  renameTopologyGroup,
  renameTopologyGroupChannel,
  scanSerialBus,
  selectBoardScope,
  selectGroupScope,
  setUiMode,
  snapshot,
  updateTopologyBoard,
} from '../store';
import {
  channelStateLabel,
  formatCurrentValue,
  formatFwVersion,
  formatSignedVoltage,
  getChannelDisplayState,
} from '../format';
import {
  IconArrowRight,
  IconBolt,
  IconDownload,
  IconLayers,
  IconOffCircle,
  IconPlug,
  IconPlus,
  IconRamp,
  IconRefresh,
  IconTrash,
  IconUpload,
  IconWarning,
} from '../icons';
import type {
  BoardSnapshot,
  DiscoveredBoard,
  SerialPortInfo,
  TopologyBus,
  TopologyGroup,
  TopologyGroupChannel,
  TopologyResponse,
} from '../types';

const DEFAULT_BAUD_RATES = [9600, 19200, 38400, 57600, 115200, 230400];
const CUSTOM_PORT_VALUE = '__custom__';

function suggestUniqueBoardId(baseRaw: string, usedIds: Set<string>): string {
  const cleaned = (baseRaw || 'board')
    .trim()
    .replace(/[^a-zA-Z0-9_-]+/g, '_')
    .replace(/^_+|_+$/g, '') || 'board';
  if (!usedIds.has(cleaned)) return cleaned;
  for (let i = 2; i < 999; i++) {
    const candidate = `${cleaned}_${i}`;
    if (!usedIds.has(candidate)) return candidate;
  }
  return `${cleaned}_${Date.now()}`;
}

function suggestGroupMemberAlias(
  group: TopologyGroup,
  boardId: string,
  ch: number,
  boardChannelAlias: string,
): string {
  const usedInGroup = new Set(group.channels.map((c) => c.alias));
  const cleanBoardAlias = boardChannelAlias.trim();
  if (
    cleanBoardAlias &&
    cleanBoardAlias.toUpperCase() !== `CH${ch}` &&
    !usedInGroup.has(cleanBoardAlias)
  ) {
    return cleanBoardAlias;
  }
  const defaultAlias = `ch${ch}`;
  if (!usedInGroup.has(defaultAlias)) {
    return defaultAlias;
  }
  const prefixed = `${boardId}_ch${ch}`;
  if (!usedInGroup.has(prefixed)) {
    return prefixed;
  }
  for (let n = 2; n < 99; n++) {
    const cand = `${boardId}_ch${ch}_${n}`;
    if (!usedInGroup.has(cand)) return cand;
  }
  return `${boardId}_${ch}`;
}

function getBoardChannelCount(b: BoardSnapshot, cfgAliases?: string[]): number {
  if (b.channels.length > 0) return b.channels.length;
  if (b.system.supportedChannels > 0) return b.system.supportedChannels;
  const aliasLen = Math.max(b.channelAliases?.length ?? 0, cfgAliases?.length ?? 0);
  return Math.max(aliasLen, 2);
}

function extractBoardAliases(b: BoardSnapshot, count: number, cfgAliases?: string[]): string[] {
  const out: string[] = [];
  const src = (b.channelAliases && b.channelAliases.length > 0 ? b.channelAliases : cfgAliases) ?? [];
  for (let i = 0; i < count; i++) {
    const fromArr = (src[i] ?? '').trim();
    if (fromArr) {
      out.push(fromArr);
      continue;
    }
    const chObj = b.channels.find((c) => c.ch === i);
    const chName = (chObj?.name ?? '').trim();
    if (chName && chName.toUpperCase() !== `CH${i}`) {
      out.push(chName);
    } else {
      out.push('');
    }
  }
  return out;
}

function BoardConnPill({ state }: { state: BoardSnapshot['state'] }) {
  if (state === 'online') {
    return (
      <span class="state-pill state-pill--ok">
        <span class="conn-dot" aria-hidden="true" />
        <span>ONLINE</span>
      </span>
    );
  }
  if (state === 'connecting') {
    return (
      <span class="state-pill state-pill--ramping">
        <IconRamp size={11} />
        <span>CONNECTING</span>
      </span>
    );
  }
  return (
    <span class="state-pill state-pill--fault">
      <IconOffCircle size={11} />
      <span>OFFLINE</span>
    </span>
  );
}

interface ConfiguredBoardCardProps {
  board: BoardSnapshot;
  cfgAliases?: string[];
  writeEnabled: boolean;
  writeBlockReason: string;
  onChanged: () => void;
}

function ConfiguredBoardCard({
  board,
  cfgAliases,
  writeEnabled,
  writeBlockReason,
  onChanged,
}: ConfiguredBoardCardProps) {
  const chCount = getBoardChannelCount(board, cfgAliases);
  const canonicalAliases = extractBoardAliases(board, chCount, cfgAliases);
  const aliasesKey = canonicalAliases.join('\u0001');

  const [renameDraft, setRenameDraft] = useState<string>(board.boardId);
  const [aliasDrafts, setAliasDrafts] = useState<string[]>(canonicalAliases);
  const [confirmRemove, setConfirmRemove] = useState<boolean>(false);
  const [busy, setBusy] = useState<string>('');

  useEffect(() => {
    setRenameDraft(board.boardId);
    setConfirmRemove(false);
  }, [board.boardId]);

  useEffect(() => {
    setAliasDrafts(canonicalAliases);
  }, [board.boardId, chCount, aliasesKey]);

  const activeHvChannels = board.channels.filter((c) => c.isOn);
  const hasEnergizedOutput = activeHvChannels.length > 0;
  const trimmedNextId = renameDraft.trim();
  const canRename =
    writeEnabled && trimmedNextId !== '' && trimmedNextId !== board.boardId && busy === '';
  const aliasesDirty =
    aliasDrafts.length !== canonicalAliases.length ||
    aliasDrafts.some((val, idx) => val.trim() !== (canonicalAliases[idx] ?? '').trim());

  const handleRename = async () => {
    if (!canRename) return;
    setBusy('rename');
    try {
      const ok = await updateTopologyBoard(board.boardId, { nextBoardId: trimmedNextId });
      if (ok) onChanged();
    } finally {
      setBusy('');
    }
  };

  const handleSaveAliases = async () => {
    if (busy !== '') return;
    setBusy('aliases');
    try {
      const cleaned = aliasDrafts.map((a) => a.trim());
      const ok = await updateTopologyBoard(board.boardId, { channelAliases: cleaned });
      if (ok) onChanged();
    } finally {
      setBusy('');
    }
  };

  const handleRemoveConfirmed = async () => {
    if (busy !== '') return;
    setBusy('remove');
    try {
      const ok = await removeTopologyBoard(board.boardId);
      if (ok) {
        setConfirmRemove(false);
        onChanged();
      }
    } finally {
      setBusy('');
    }
  };

  const variantLabel =
    board.system.variantName && board.system.variantName !== 'Unknown'
      ? board.system.variantName
      : '';
  const revLabel = board.system.hwRevisionLabel || '';
  const fwLabel = board.system.fwVersion ? `FW ${formatFwVersion(board.system.fwVersion)}` : '';

  return (
    <article class="conn-board-card" aria-label={`Configured board ${board.boardId}`}>
      <div class="conn-board-top">
        <div class="conn-board-identity">
          <BoardConnPill state={board.state} />
          <span class="conn-board-name telemetry-num">
            {board.boardId}
          </span>
          <span class="conn-chip telemetry-num">Slave #{board.slaveId}</span>
          {variantLabel && (
            <span class="conn-meta-text telemetry-num">
              {variantLabel}
              {revLabel ? ` ${revLabel}` : ''} · {chCount}&nbsp;ch
              {fwLabel ? ` · ${fwLabel}` : ''}
            </span>
          )}
          {hasEnergizedOutput && (
            <span class="state-pill state-pill--hv_on" title="Board currently has energized output channels">
              <IconBolt size={11} />
              <span>
                ACTIVE ({activeHvChannels.map((c) => `CH${c.ch}`).join(', ')})
              </span>
            </span>
          )}
        </div>

        <div class="conn-board-actions">
          <button
            type="button"
            class="btn-expert-apply conn-btn-compact"
            title={`Open ${board.boardId} in Operation view`}
            onClick={() => {
              selectBoardScope(board.boardId, 0);
              setUiMode('operation');
            }}
          >
            <span>Open</span>
            <IconArrowRight size={12} />
          </button>

          {board.state === 'offline' ? (
            <button
              type="button"
              class="btn-mini"
              disabled={!writeEnabled || busy !== ''}
              title={!writeEnabled ? writeBlockReason : undefined}
              onClick={() => void dispatchBoardPost(board.boardId, 'connect', 'Connect')}
            >
              Connect
            </button>
          ) : (
            <>
              <button
                type="button"
                class="btn-mini"
                disabled={!writeEnabled || busy !== ''}
                title={!writeEnabled ? writeBlockReason : undefined}
                onClick={() => void dispatchBoardPost(board.boardId, 'reconnect', 'Reconnect')}
              >
                Reconnect
              </button>
              <button
                type="button"
                class="btn-mini"
                disabled={!writeEnabled || busy !== ''}
                title={!writeEnabled ? writeBlockReason : undefined}
                onClick={() => void dispatchBoardPost(board.boardId, 'disconnect', 'Disconnect')}
              >
                Disconnect
              </button>
            </>
          )}

          <button
            type="button"
            class={`btn-mini conn-btn-danger${confirmRemove ? ' is-armed' : ''}`}
            disabled={!writeEnabled || busy !== ''}
            aria-label={`Remove board ${board.boardId}`}
            title={!writeEnabled ? writeBlockReason : `Remove ${board.boardId} from topology`}
            onClick={() => setConfirmRemove((v) => !v)}
          >
            <IconTrash size={12} />
            <span>Remove</span>
          </button>
        </div>
      </div>

      {board.lastError && board.state !== 'online' && (
        <div class="conn-error-line telemetry-num" role="status">
          Last bus error: {board.lastError}
        </div>
      )}

      {confirmRemove && (
        <div
          class={`conn-confirm-bar${hasEnergizedOutput ? ' conn-confirm-bar--hv' : ''}`}
          role="alert"
        >
          <div class="conn-confirm-msg">
            <IconWarning size={14} />
            {hasEnergizedOutput ? (
              <span>
                <strong>Output active on {activeHvChannels.map((c) => `CH${c.ch}`).join(', ')}!</strong>{' '}
                Removing <strong>{board.boardId}</strong> drops host monitoring without ramping down hardware.
                Ramp off first unless disconnecting an already-powered-down supply.
              </span>
            ) : (
              <span>
                Remove <strong>{board.boardId}</strong> (Slave #{board.slaveId}) from{' '}
                <code>topology.toml</code> and prune any group memberships?
              </span>
            )}
          </div>
          <div class="conn-confirm-btns">
            <button
              type="button"
              class="btn-mini"
              disabled={busy !== ''}
              onClick={() => setConfirmRemove(false)}
            >
              Cancel
            </button>
            <button
              type="button"
              class="btn-mini conn-btn-danger is-armed"
              disabled={busy !== ''}
              onClick={() => void handleRemoveConfirmed()}
            >
              {busy === 'remove' ? 'Removing…' : 'Confirm Remove'}
            </button>
          </div>
        </div>
      )}

      <div class="conn-board-forms">
        <div class="conn-inline-edit">
          <label class="conn-field-label" for={`rename-board-${board.boardId}`}>
            Board Nickname
          </label>
          <div class="conn-input-action">
            <input
              id={`rename-board-${board.boardId}`}
              name={`rename_board_${board.boardId}`}
              type="text"
              autocomplete="off"
              spellcheck={false}
              class="expert-input conn-input-sm telemetry-num"
              value={renameDraft}
              onInput={(e) => setRenameDraft((e.currentTarget as HTMLInputElement).value)}
              onKeyDown={(e) => {
                if (e.key === 'Enter' && canRename) {
                  void handleRename();
                }
              }}
            />
            <button
              type="button"
              class={`btn-mini${canRename ? ' conn-btn-accent' : ''}`}
              disabled={!canRename}
              onClick={() => void handleRename()}
            >
              {busy === 'rename' ? 'Renaming…' : 'Rename'}
            </button>
          </div>
          <span class="conn-field-hint">7-day SQLite history &amp; groups migrate automatically.</span>
        </div>

        <div class="conn-aliases-edit">
          <div class="conn-aliases-head">
            <span class="conn-field-label">Channel Aliases</span>
            <button
              type="button"
              class={`btn-mini${aliasesDirty ? ' conn-btn-accent' : ''}`}
              disabled={!writeEnabled || !aliasesDirty || busy !== ''}
              title={!writeEnabled ? writeBlockReason : undefined}
              onClick={() => void handleSaveAliases()}
            >
              {busy === 'aliases' ? 'Saving…' : 'Save Aliases'}
            </button>
          </div>
          <div class="conn-aliases-grid">
            {aliasDrafts.map((val, idx) => (
              <label key={idx} class="conn-alias-cell">
                <span class="conn-alias-tag telemetry-num">CH{idx}</span>
                <input
                  type="text"
                  name={`alias_${board.boardId}_ch${idx}`}
                  autocomplete="off"
                  spellcheck={false}
                  placeholder={`CH${idx} alias…`}
                  class="expert-input conn-input-sm"
                  value={val}
                  onInput={(e) => {
                    const nextVal = (e.currentTarget as HTMLInputElement).value;
                    setAliasDrafts((prev) => {
                      const copy = prev.slice();
                      copy[idx] = nextVal;
                      return copy;
                    });
                  }}
                  onKeyDown={(e) => {
                    if (e.key === 'Enter' && aliasesDirty) {
                      void handleSaveAliases();
                    }
                  }}
                />
              </label>
            ))}
          </div>
        </div>
      </div>
    </article>
  );
}

interface AvailableChannelOption {
  key: string;
  boardId: string;
  ch: number;
  boardAlias: string;
}

interface GroupMemberRowProps {
  groupId: string;
  member: TopologyGroupChannel;
  boards: BoardSnapshot[];
  writeEnabled: boolean;
  writeBlockReason: string;
  onChanged: () => void;
}

function GroupMemberRow({
  groupId,
  member,
  boards,
  writeEnabled,
  writeBlockReason,
  onChanged,
}: GroupMemberRowProps) {
  const [aliasDraft, setAliasDraft] = useState<string>(member.alias);
  const [busy, setBusy] = useState<boolean>(false);

  useEffect(() => {
    setAliasDraft(member.alias);
  }, [member.alias]);

  const backingBoard = boards.find((b) => b.boardId === member.boardId) ?? null;
  const backingCh = backingBoard?.channels.find((c) => c.ch === member.ch) ?? null;
  const dispState = backingCh ? getChannelDisplayState(backingBoard, backingCh) : 'offline';

  const trimmed = aliasDraft.trim();
  const canSaveAlias = writeEnabled && trimmed !== '' && trimmed !== member.alias && !busy;

  const handleRenameAlias = async () => {
    if (!canSaveAlias) return;
    setBusy(true);
    try {
      const ok = await renameTopologyGroupChannel(groupId, member.alias, trimmed);
      if (ok) onChanged();
    } finally {
      setBusy(false);
    }
  };

  const handleRemoveMember = async () => {
    if (busy) return;
    setBusy(true);
    try {
      const ok = await removeTopologyGroupChannel(groupId, member.alias);
      if (ok) onChanged();
    } finally {
      setBusy(false);
    }
  };

  return (
    <div class="conn-member-row">
      <div class="conn-member-alias-wrap">
        <label class="sr-only" for={`grp-alias-${groupId}-${member.boardId}-${member.ch}`}>
          Alias for {member.boardId} CH{member.ch}
        </label>
        <input
          id={`grp-alias-${groupId}-${member.boardId}-${member.ch}`}
          name={`grp_alias_${groupId}_${member.boardId}_${member.ch}`}
          type="text"
          autocomplete="off"
          spellcheck={false}
          class="expert-input conn-input-sm"
          value={aliasDraft}
          onInput={(e) => setAliasDraft((e.currentTarget as HTMLInputElement).value)}
          onKeyDown={(e) => {
            if (e.key === 'Enter' && canSaveAlias) {
              void handleRenameAlias();
            }
          }}
        />
        {canSaveAlias && (
          <button
            type="button"
            class="btn-mini conn-btn-accent"
            disabled={busy}
            onClick={() => void handleRenameAlias()}
          >
            Save
          </button>
        )}
      </div>

      <span class="conn-origin-badge telemetry-num">
        {member.boardId}:CH{member.ch}
      </span>

      <div class="conn-member-preview telemetry-num">
        <span class={`state-pill state-pill--xs state-pill--${dispState}`}>
          {channelStateLabel(dispState)}
        </span>
        {backingBoard && backingCh && backingBoard.state === 'online' && (
          <span class="conn-member-telemetry">
            {formatSignedVoltage(backingCh.voltageV)}&nbsp;V ·{' '}
            {formatCurrentValue(backingCh.currentA, backingBoard.system.currentUnitExp)}
          </span>
        )}
      </div>

      <button
        type="button"
        class="btn-mini conn-btn-danger"
        disabled={!writeEnabled || busy}
        title={!writeEnabled ? writeBlockReason : undefined}
        aria-label={`Remove ${member.alias} (${member.boardId}:CH${member.ch}) from group ${groupId}`}
        onClick={() => void handleRemoveMember()}
      >
        Remove
      </button>
    </div>
  );
}

interface ConfiguredGroupCardProps {
  group: TopologyGroup;
  boards: BoardSnapshot[];
  availableChannels: AvailableChannelOption[];
  writeEnabled: boolean;
  writeBlockReason: string;
  onChanged: () => void;
}

function ConfiguredGroupCard({
  group,
  boards,
  availableChannels,
  writeEnabled,
  writeBlockReason,
  onChanged,
}: ConfiguredGroupCardProps) {
  const [nameDraft, setNameDraft] = useState<string>(group.groupId);
  const [selectedTargetKey, setSelectedTargetKey] = useState<string>(
    availableChannels[0]?.key ?? '',
  );
  const [newAliasDraft, setNewAliasDraft] = useState<string>('');
  const [confirmDelete, setConfirmDelete] = useState<boolean>(false);
  const [busy, setBusy] = useState<string>('');

  useEffect(() => {
    setNameDraft(group.groupId);
    setConfirmDelete(false);
  }, [group.groupId]);

  useEffect(() => {
    if (availableChannels.length === 0) {
      setSelectedTargetKey('');
      return;
    }
    if (!availableChannels.some((opt) => opt.key === selectedTargetKey)) {
      setSelectedTargetKey(availableChannels[0].key);
    }
  }, [availableChannels, selectedTargetKey]);

  const selectedOpt =
    availableChannels.find((opt) => opt.key === selectedTargetKey) ?? availableChannels[0] ?? null;

  const suggestedAlias = selectedOpt
    ? suggestGroupMemberAlias(group, selectedOpt.boardId, selectedOpt.ch, selectedOpt.boardAlias)
    : 'ch0';

  const trimmedName = nameDraft.trim();
  const nameDirty = trimmedName !== '' && trimmedName !== group.groupId;
  const canRename = writeEnabled && nameDirty && busy === '';

  const handleRenameGroup = async () => {
    if (!canRename) return;
    setBusy('rename');
    try {
      const ok = await renameTopologyGroup(group.groupId, trimmedName);
      if (ok) onChanged();
    } finally {
      setBusy('');
    }
  };

  const handleDeleteGroup = async () => {
    if (busy !== '') return;
    setBusy('delete');
    try {
      const ok = await removeTopologyGroup(group.groupId);
      if (ok) {
        setConfirmDelete(false);
        onChanged();
      }
    } finally {
      setBusy('');
    }
  };

  const handleAddMember = async () => {
    if (!selectedOpt || busy !== '') return;
    const effectiveAlias = newAliasDraft.trim() || suggestedAlias;
    setBusy('add-ch');
    try {
      const ok = await addTopologyGroupChannel(
        group.groupId,
        selectedOpt.boardId,
        selectedOpt.ch,
        effectiveAlias,
      );
      if (ok) {
        setNewAliasDraft('');
        onChanged();
      }
    } finally {
      setBusy('');
    }
  };

  return (
    <article class="conn-group-card" aria-label={`Channel group ${group.groupId}`}>
      <div class="conn-group-head">
        <div class="conn-group-name-edit">
          <IconLayers size={14} class="conn-group-icon" />
          <label class="sr-only" for={`rename-grp-${group.groupId}`}>
            Group name
          </label>
          <input
            id={`rename-grp-${group.groupId}`}
            name={`rename_group_${group.groupId}`}
            type="text"
            autocomplete="off"
            spellcheck={false}
            class="expert-input conn-input-sm conn-group-name-input telemetry-num"
            value={nameDraft}
            onInput={(e) => setNameDraft((e.currentTarget as HTMLInputElement).value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter' && canRename) {
                void handleRenameGroup();
              }
            }}
          />
          {nameDirty && (
            <button
              type="button"
              class="btn-mini conn-btn-accent"
              disabled={!canRename}
              onClick={() => void handleRenameGroup()}
            >
              {busy === 'rename' ? 'Renaming…' : 'Rename'}
            </button>
          )}
          <span class="conn-chip telemetry-num">{group.channels.length}&nbsp;ch</span>
        </div>

        <div class="conn-group-actions">
          <button
            type="button"
            class="btn-expert-apply conn-btn-compact"
            title={`Monitor all channels of ${group.groupId} together in Operation view`}
            onClick={() => {
              selectGroupScope(group.groupId);
              setUiMode('operation');
            }}
          >
            <span>Monitor Group</span>
            <IconArrowRight size={12} />
          </button>

          <button
            type="button"
            class={`btn-mini conn-btn-danger${confirmDelete ? ' is-armed' : ''}`}
            disabled={!writeEnabled || busy !== ''}
            title={!writeEnabled ? writeBlockReason : undefined}
            aria-label={`Delete group ${group.groupId}`}
            onClick={() => setConfirmDelete((v) => !v)}
          >
            <IconTrash size={12} />
            <span>Delete</span>
          </button>
        </div>
      </div>

      {confirmDelete && (
        <div class="conn-confirm-bar" role="alert">
          <div class="conn-confirm-msg">
            <span>
              Delete logical group <strong>{group.groupId}</strong>? (Backing boards and channels
              are untouched.)
            </span>
          </div>
          <div class="conn-confirm-btns">
            <button
              type="button"
              class="btn-mini"
              disabled={busy !== ''}
              onClick={() => setConfirmDelete(false)}
            >
              Cancel
            </button>
            <button
              type="button"
              class="btn-mini conn-btn-danger is-armed"
              disabled={busy !== ''}
              onClick={() => void handleDeleteGroup()}
            >
              {busy === 'delete' ? 'Deleting…' : 'Confirm Delete'}
            </button>
          </div>
        </div>
      )}

      <div class="conn-member-list">
        {group.channels.length === 0 ? (
          <div class="conn-empty-inline">
            No member channels yet — assign channels from any RS-485 board below.
          </div>
        ) : (
          group.channels.map((m) => (
            <GroupMemberRow
              key={`${m.boardId}:${m.ch}`}
              groupId={group.groupId}
              member={m}
              boards={boards}
              writeEnabled={writeEnabled}
              writeBlockReason={writeBlockReason}
              onChanged={onChanged}
            />
          ))
        )}
      </div>

      <div class="conn-add-member-bar">
        <label class="sr-only" for={`add-member-sel-${group.groupId}`}>
          Select board channel to add to {group.groupId}
        </label>
        <select
          id={`add-member-sel-${group.groupId}`}
          name={`add_member_ch_${group.groupId}`}
          class="expert-select conn-input-sm conn-add-member-select telemetry-num"
          disabled={availableChannels.length === 0 || busy !== ''}
          value={selectedOpt?.key ?? ''}
          onChange={(e) => setSelectedTargetKey((e.currentTarget as HTMLSelectElement).value)}
        >
          {availableChannels.length === 0 ? (
            <option value="">
              {boards.length === 0
                ? 'Add a board first…'
                : 'All configured board channels are assigned'}
            </option>
          ) : (
            availableChannels.map((opt) => (
              <option key={opt.key} value={opt.key}>
                {opt.boardId} : CH{opt.ch}
                {opt.boardAlias ? ` (${opt.boardAlias})` : ''}
              </option>
            ))
          )}
        </select>

        <label class="sr-only" for={`add-member-alias-${group.groupId}`}>
          Custom member alias in {group.groupId}
        </label>
        <input
          id={`add-member-alias-${group.groupId}`}
          name={`add_member_alias_${group.groupId}`}
          type="text"
          autocomplete="off"
          spellcheck={false}
          placeholder={selectedOpt ? `Alias (${suggestedAlias})…` : 'Alias…'}
          disabled={availableChannels.length === 0 || busy !== ''}
          class="expert-input conn-input-sm conn-add-member-alias"
          value={newAliasDraft}
          onInput={(e) => setNewAliasDraft((e.currentTarget as HTMLInputElement).value)}
          onKeyDown={(e) => {
            if (e.key === 'Enter' && selectedOpt) {
              void handleAddMember();
            }
          }}
        />

        <button
          type="button"
          class="btn-expert-secondary conn-btn-compact"
          disabled={!writeEnabled || !selectedOpt || busy !== ''}
          title={!writeEnabled ? writeBlockReason : undefined}
          onClick={() => void handleAddMember()}
        >
          <IconPlus size={12} />
          <span>{busy === 'add-ch' ? 'Adding…' : 'Add'}</span>
        </button>
      </div>
    </article>
  );
}

interface LastScanResult {
  port: string;
  baudRate: number;
  startId: number;
  endId: number;
  discovered: DiscoveredBoard[];
}

export function ConnectionsPortal() {
  const snap = snapshot.value;
  const boards = snap?.boards ?? [];
  const groups = snap?.groups ?? [];
  const writeEnabled = canNormalWrite.value;
  const writeBlockReason = normalWriteBlockReason.value;

  const [ports, setPorts] = useState<SerialPortInfo[]>([]);
  const [baudRates, setBaudRates] = useState<number[]>(DEFAULT_BAUD_RATES);
  const [topoInfo, setTopoInfo] = useState<TopologyResponse | null>(null);
  const [portsLoading, setPortsLoading] = useState<boolean>(false);

  // Scanner controls
  const [portChoice, setPortChoice] = useState<string>('');
  const [customPort, setCustomPort] = useState<string>('/dev/ttyUSB0');
  const [scanBaud, setScanBaud] = useState<number>(115200);
  const [startSlave, setStartSlave] = useState<string>('1');
  const [endSlave, setEndSlave] = useState<string>('16');
  const [scanning, setScanning] = useState<boolean>(false);
  const [lastScan, setLastScan] = useState<LastScanResult | null>(null);
  const [responderNicknames, setResponderNicknames] = useState<Record<number, string>>({});
  const [addingSlave, setAddingSlave] = useState<number | null>(null);

  // Manual staging form
  const [manualOpen, setManualOpen] = useState<boolean>(false);
  const [manualBusName, setManualBusName] = useState<string>('');
  const [manualPort, setManualPort] = useState<string>('/dev/ttyUSB0');
  const [manualBaud, setManualBaud] = useState<number>(115200);
  const [manualSlave, setManualSlave] = useState<string>('1');
  const [manualBoardId, setManualBoardId] = useState<string>('jw_hvb');
  const [manualBusy, setManualBusy] = useState<boolean>(false);

  // Create group form
  const [newGroupId, setNewGroupId] = useState<string>('');
  const [groupBusy, setGroupBusy] = useState<boolean>(false);

  const fileInputRef = useRef<HTMLInputElement>(null);

  const reloadTopologyMeta = async () => {
    const t = await fetchTopology();
    if (t) setTopoInfo(t);
  };

  const reloadSerialPorts = async () => {
    setPortsLoading(true);
    try {
      const res = await fetchSerialPorts();
      if (res) {
        setPorts(res.ports ?? []);
        if (res.baudRates && res.baudRates.length > 0) {
          setBaudRates(res.baudRates);
        }
        setPortChoice((prev) => {
          if (prev === CUSTOM_PORT_VALUE) return prev;
          if (prev && res.ports.some((p) => p.port === prev)) return prev;
          if (res.ports.length > 0) {
            const first = res.ports[0];
            if (first.inUse && first.baudRate > 0) {
              setScanBaud(first.baudRate);
            }
            setManualPort(first.port);
            return first.port;
          }
          return CUSTOM_PORT_VALUE;
        });
      }
    } finally {
      setPortsLoading(false);
    }
  };

  useEffect(() => {
    void reloadSerialPorts();
    void reloadTopologyMeta();
  }, []);

  const effectiveScanPort =
    portChoice === CUSTOM_PORT_VALUE ? customPort.trim() : portChoice.trim();

  const usedBoardIds = new Set<string>(boards.map((b) => b.boardId));
  if (topoInfo) {
    for (const bus of topoInfo.buses) {
      for (const bd of bus.boards ?? []) {
        usedBoardIds.add(bd.boardId);
      }
    }
  }

  const findConfiguredByPortSlave = (port: string, slaveId: number): BoardSnapshot | null => {
    return boards.find((b) => b.port === port && b.slaveId === slaveId) ?? null;
  };

  const handleRunScan = async () => {
    if (!effectiveScanPort || scanning) return;
    const sId = Math.max(1, Math.min(247, Number.parseInt(startSlave, 10) || 1));
    const eId = Math.max(sId, Math.min(247, Number.parseInt(endSlave, 10) || 16));
    setStartSlave(String(sId));
    setEndSlave(String(eId));
    setScanning(true);
    try {
      const discovered = await scanSerialBus(effectiveScanPort, scanBaud, sId, eId);
      if (discovered !== null) {
        const draftNames: Record<number, string> = {};
        const taken = new Set(usedBoardIds);
        for (const d of discovered) {
          const existing = findConfiguredByPortSlave(effectiveScanPort, d.slaveId);
          if (!existing) {
            const suggested = suggestUniqueBoardId(d.variantName || 'psb_board', taken);
            taken.add(suggested);
            draftNames[d.slaveId] = suggested;
          }
        }
        setResponderNicknames(draftNames);
        setLastScan({
          port: effectiveScanPort,
          baudRate: scanBaud,
          startId: sId,
          endId: eId,
          discovered,
        });
      }
    } finally {
      setScanning(false);
    }
  };

  const handleAddDiscovered = async (d: DiscoveredBoard) => {
    if (!lastScan || addingSlave !== null) return;
    const rawNick = (responderNicknames[d.slaveId] ?? '').trim();
    const boardId = rawNick || suggestUniqueBoardId(d.variantName || 'psb_board', usedBoardIds);
    setAddingSlave(d.slaveId);
    try {
      const ok = await addTopologyBoard({
        port: lastScan.port,
        baudRate: lastScan.baudRate,
        slaveId: d.slaveId,
        boardId,
      });
      if (ok) {
        await Promise.all([reloadTopologyMeta(), reloadSerialPorts()]);
      }
    } finally {
      setAddingSlave(null);
    }
  };

  const handleAddAllDiscovered = async () => {
    if (!lastScan || addingSlave !== null) return;
    const pending = lastScan.discovered.filter(
      (d) => !findConfiguredByPortSlave(lastScan.port, d.slaveId),
    );
    if (pending.length === 0) return;
    const taken = new Set(usedBoardIds);
    setAddingSlave(-1);
    try {
      for (const d of pending) {
        const rawNick = (responderNicknames[d.slaveId] ?? '').trim();
        const boardId =
          rawNick && !taken.has(rawNick)
            ? rawNick
            : suggestUniqueBoardId(d.variantName || 'psb_board', taken);
        taken.add(boardId);
        await addTopologyBoard({
          port: lastScan.port,
          baudRate: lastScan.baudRate,
          slaveId: d.slaveId,
          boardId,
        });
      }
      await Promise.all([reloadTopologyMeta(), reloadSerialPorts()]);
    } finally {
      setAddingSlave(null);
    }
  };

  const handleManualAdd = async () => {
    const port = manualPort.trim();
    const boardId = manualBoardId.trim();
    const slaveId = Number.parseInt(manualSlave, 10);
    if (!port || !boardId || !Number.isFinite(slaveId) || slaveId < 1 || slaveId > 247) return;
    setManualBusy(true);
    try {
      const ok = await addTopologyBoard({
        busName: manualBusName.trim() || undefined,
        port,
        baudRate: manualBaud,
        slaveId,
        boardId,
      });
      if (ok) {
        const nextSuggested = suggestUniqueBoardId(
          'jw_hvb',
          new Set([...usedBoardIds, boardId]),
        );
        setManualBoardId(nextSuggested);
        await Promise.all([reloadTopologyMeta(), reloadSerialPorts()]);
      }
    } finally {
      setManualBusy(false);
    }
  };

  const handleCreateGroup = async () => {
    const gid = newGroupId.trim();
    if (!gid || groupBusy) return;
    setGroupBusy(true);
    try {
      const ok = await addTopologyGroup(gid);
      if (ok) {
        setNewGroupId('');
        await reloadTopologyMeta();
      }
    } finally {
      setGroupBusy(false);
    }
  };

  const handleImportFile = async (file: File) => {
    const text = await file.text();
    const ok = await importTopologyToml(text);
    if (ok) {
      await Promise.all([reloadTopologyMeta(), reloadSerialPorts()]);
    }
  };

  // Build grouped bus -> boards projection combining live snapshot and topology metadata
  const cfgAliasMap = new Map<string, string[]>();
  if (topoInfo) {
    for (const bus of topoInfo.buses) {
      for (const bd of bus.boards ?? []) {
        cfgAliasMap.set(bd.boardId, bd.channelAliases ?? []);
      }
    }
  }

  interface BusSection {
    name: string;
    port: string;
    baudRate: number;
    boards: BoardSnapshot[];
  }

  const busSections: BusSection[] = [];
  const placedBoards = new Set<string>();
  const sourceBuses: TopologyBus[] =
    snap?.buses && snap.buses.length > 0 ? snap.buses : topoInfo?.buses ?? [];

  for (const bus of sourceBuses) {
    const matchedBoards = boards.filter(
      (b) =>
        (bus.boardIds && bus.boardIds.includes(b.boardId)) ||
        (b.port === bus.port && (!b.busName || b.busName === bus.name)),
    );
    for (const b of matchedBoards) placedBoards.add(b.boardId);
    busSections.push({
      name: bus.name || 'bus',
      port: bus.port,
      baudRate: bus.baudRate,
      boards: matchedBoards,
    });
  }

  for (const b of boards) {
    if (placedBoards.has(b.boardId)) continue;
    let sec = busSections.find((s) => s.port === b.port);
    if (!sec) {
      sec = {
        name: b.busName || `bus${busSections.length + 1}`,
        port: b.port,
        baudRate: b.baudRate,
        boards: [],
      };
      busSections.push(sec);
    }
    sec.boards.push(b);
  }

  // Compute unassigned (boardId, ch) options across all configured boards (1-group-per-channel rule)
  const assignedChannelKeys = new Set<string>();
  for (const g of groups) {
    for (const c of g.channels) {
      assignedChannelKeys.add(`${c.boardId}:${c.ch}`);
    }
  }

  const availableGroupChannels: AvailableChannelOption[] = [];
  for (const b of boards) {
    const cfgAl = cfgAliasMap.get(b.boardId);
    const count = getBoardChannelCount(b, cfgAl);
    const aliases = extractBoardAliases(b, count, cfgAl);
    const indices =
      b.channels.length > 0
        ? b.channels.map((c) => c.ch)
        : Array.from({ length: count }, (_, idx) => idx);
    for (const chIdx of indices) {
      const key = `${b.boardId}:${chIdx}`;
      if (!assignedChannelKeys.has(key)) {
        availableGroupChannels.push({
          key,
          boardId: b.boardId,
          ch: chIdx,
          boardAlias: aliases[chIdx] ?? '',
        });
      }
    }
  }

  const activeTopologyPath = snap?.topologyPath || topoInfo?.topologyPath || 'topology.toml';
  const unconfiguredInLastScan = lastScan
    ? lastScan.discovered.filter((d) => !findConfiguredByPortSlave(lastScan.port, d.slaveId))
    : [];

  return (
    <main class="connections-portal" aria-label="RS-485 serial connections and channel group topology">
      <div class="expert-head">
        <div class="expert-head-left">
          <h2 class="expert-title">Connections &amp; Topology</h2>
          <span
            class="conn-topo-badge telemetry-num"
            title="Active persistent topology TOML file (compatible with psb_demo_tui & psb-svc)"
          >
            {activeTopologyPath}
          </span>
        </div>

        <div class="expert-head-actions">
          <input
            ref={fileInputRef}
            type="file"
            name="import_topology_toml"
            accept=".toml,text/plain"
            class="sr-only"
            aria-label="Import topology.toml file"
            onChange={(e) => {
              const input = e.currentTarget as HTMLInputElement;
              const file = input.files?.[0];
              if (file) {
                void handleImportFile(file);
              }
              input.value = '';
            }}
          />
          <button
            type="button"
            class="btn-expert-secondary conn-btn-icon"
            disabled={!writeEnabled}
            onClick={() => fileInputRef.current?.click()}
            title={
              !writeEnabled
                ? writeBlockReason
                : 'Replace topology from a local topology.toml file'
            }
          >
            <IconUpload size={13} />
            <span>Import topology.toml</span>
          </button>

          <button
            type="button"
            class="btn-expert-secondary conn-btn-icon conn-link-btn"
            title="Download current topology.toml for backup or psb_demo_tui / psb-svc use"
            onClick={() => void exportTopologyFile()}
          >
            <IconDownload size={13} />
            <span>Download topology.toml</span>
          </button>

          <button
            type="button"
            class="btn-expert-primary"
            onClick={() => setUiMode('operation')}
          >
            Back to Operation
          </button>
        </div>
      </div>

      <div class="conn-two-col">
        {/* Left Column: RS-485 Serial Buses & Boards */}
        <section class="conn-col" aria-label="RS-485 serial buses and boards">
          {/* Card 1: Port Discovery & Bus Scanner */}
          <div class="expert-card conn-scanner-card">
            <div class="expert-card-head">
              <div class="conn-card-title-row">
                <IconPlug size={14} />
                <h3 class="expert-card-title">RS-485 Port Discovery &amp; Bus Scanner</h3>
              </div>
              <button
                type="button"
                class="btn-mini conn-btn-icon"
                disabled={portsLoading}
                onClick={() => void reloadSerialPorts()}
                title="Re-enumerate OS serial devices (/dev/ttyACM*, /dev/ttyUSB*)"
              >
                <IconRefresh size={12} />
                <span>{portsLoading ? 'Scanning OS…' : 'Rescan Ports'}</span>
              </button>
            </div>

            <div class="conn-scan-controls">
              <label class="expert-field conn-field-port">
                <span>Serial Port</span>
                <select
                  name="scan_serial_port"
                  class="expert-select telemetry-num"
                  value={portChoice}
                  onChange={(e) => {
                    const val = (e.currentTarget as HTMLSelectElement).value;
                    setPortChoice(val);
                    if (val !== CUSTOM_PORT_VALUE) {
                      setManualPort(val);
                      const info = ports.find((p) => p.port === val);
                      if (info?.inUse && info.baudRate > 0) {
                        setScanBaud(info.baudRate);
                      }
                    }
                  }}
                >
                  {ports.map((p) => (
                    <option key={p.port} value={p.port}>
                      {p.inUse
                        ? `${p.port} (${p.busName || 'active'} @ ${p.baudRate})`
                        : p.port}
                    </option>
                  ))}
                  <option value={CUSTOM_PORT_VALUE}>Custom / Offline Port Path…</option>
                </select>
              </label>

              {portChoice === CUSTOM_PORT_VALUE && (
                <label class="expert-field conn-field-custom-port">
                  <span>Port Path</span>
                  <input
                    type="text"
                    name="scan_custom_port"
                    autocomplete="off"
                    spellcheck={false}
                    placeholder="/dev/ttyUSB0…"
                    class="expert-input telemetry-num"
                    value={customPort}
                    onInput={(e) => {
                      const v = (e.currentTarget as HTMLInputElement).value;
                      setCustomPort(v);
                      setManualPort(v);
                    }}
                  />
                </label>
              )}

              <label class="expert-field conn-field-baud">
                <span>Baud Rate</span>
                <select
                  name="scan_baud_rate"
                  class="expert-select telemetry-num"
                  value={String(scanBaud)}
                  onChange={(e) =>
                    setScanBaud(Number.parseInt((e.currentTarget as HTMLSelectElement).value, 10))
                  }
                >
                  {baudRates.map((b) => (
                    <option key={b} value={String(b)}>
                      {b}
                    </option>
                  ))}
                </select>
              </label>

              <label class="expert-field conn-field-slave">
                <span>Start ID</span>
                <input
                  type="number"
                  name="scan_start_slave"
                  min="1"
                  max="247"
                  autocomplete="off"
                  class="expert-input telemetry-num"
                  value={startSlave}
                  onInput={(e) => setStartSlave((e.currentTarget as HTMLInputElement).value)}
                />
              </label>

              <label class="expert-field conn-field-slave">
                <span>End ID</span>
                <input
                  type="number"
                  name="scan_end_slave"
                  min="1"
                  max="247"
                  autocomplete="off"
                  class="expert-input telemetry-num"
                  value={endSlave}
                  onInput={(e) => setEndSlave((e.currentTarget as HTMLInputElement).value)}
                />
              </label>

              <div class="conn-scan-submit">
                <button
                  type="button"
                  class="btn-expert-primary conn-scan-btn"
                  disabled={!writeEnabled || scanning || !effectiveScanPort}
                  title={!writeEnabled ? writeBlockReason : undefined}
                  onClick={() => void handleRunScan()}
                >
                  {scanning ? 'Scanning Bus…' : 'Scan Bus'}
                </button>
              </div>
            </div>

            {lastScan && (
              <div class="conn-scan-results" aria-live="polite">
                <div class="conn-scan-results-head">
                  <span class="conn-scan-summary telemetry-num">
                    {lastScan.port} @ {lastScan.baudRate} (IDs {lastScan.startId}–{lastScan.endId}):{' '}
                    <strong>{lastScan.discovered.length}</strong> responder
                    {lastScan.discovered.length === 1 ? '' : 's'}
                  </span>
                  <div class="conn-scan-results-actions">
                    {unconfiguredInLastScan.length > 1 && (
                      <button
                        type="button"
                        class="btn-expert-apply conn-btn-compact"
                        disabled={!writeEnabled || addingSlave !== null}
                        title={!writeEnabled ? writeBlockReason : undefined}
                        onClick={() => void handleAddAllDiscovered()}
                      >
                        <IconPlus size={12} />
                        <span>Add All New ({unconfiguredInLastScan.length})</span>
                      </button>
                    )}
                    <button
                      type="button"
                      class="btn-mini"
                      onClick={() => setLastScan(null)}
                    >
                      Dismiss
                    </button>
                  </div>
                </div>

                {lastScan.discovered.length === 0 ? (
                  <div class="conn-empty-inline">
                    No Modbus responders answered in Slave IDs {lastScan.startId}–{lastScan.endId}.
                    Verify RS-485 A/B wiring, board power, baud rate, or slave DIP/NVS address.
                  </div>
                ) : (
                  <div class="conn-responder-list">
                    {lastScan.discovered.map((d) => {
                      const existing = findConfiguredByPortSlave(lastScan.port, d.slaveId);
                      return (
                        <div key={d.slaveId} class="conn-responder-row">
                          <div class="conn-responder-meta telemetry-num">
                            <span class="conn-chip">Slave #{d.slaveId}</span>
                            <strong>
                              {d.variantName || `Variant ${d.variantId}`}
                              {d.hwRevisionLabel ? ` ${d.hwRevisionLabel}` : ''}
                            </strong>
                            <span>
                              {d.supportedChannels}&nbsp;ch · FW {formatFwVersion(d.fwVersion)}
                            </span>
                          </div>

                          {existing ? (
                            <div class="conn-responder-existing">
                              <span class="state-pill state-pill--xs state-pill--ok telemetry-num">
                                Configured as {existing.boardId}
                              </span>
                              <button
                                type="button"
                                class="btn-mini"
                                onClick={() => {
                                  selectBoardScope(existing.boardId, 0);
                                  setUiMode('operation');
                                }}
                              >
                                Open
                              </button>
                            </div>
                          ) : (
                            <div class="conn-responder-add">
                              <label class="sr-only" for={`resp-nick-${d.slaveId}`}>
                                Nickname for discovered Slave #{d.slaveId}
                              </label>
                              <input
                                id={`resp-nick-${d.slaveId}`}
                                name={`responder_nick_${d.slaveId}`}
                                type="text"
                                autocomplete="off"
                                spellcheck={false}
                                placeholder="Board nickname…"
                                class="expert-input conn-input-sm telemetry-num"
                                value={responderNicknames[d.slaveId] ?? ''}
                                onInput={(e) => {
                                  const val = (e.currentTarget as HTMLInputElement).value;
                                  setResponderNicknames((prev) => ({ ...prev, [d.slaveId]: val }));
                                }}
                                onKeyDown={(e) => {
                                  if (e.key === 'Enter') {
                                    void handleAddDiscovered(d);
                                  }
                                }}
                              />
                              <button
                                type="button"
                                class="btn-expert-apply conn-btn-compact"
                                disabled={!writeEnabled || addingSlave !== null}
                                title={!writeEnabled ? writeBlockReason : undefined}
                                onClick={() => void handleAddDiscovered(d)}
                              >
                                <IconPlus size={12} />
                                <span>
                                  {addingSlave === d.slaveId ? 'Adding…' : 'Add Board'}
                                </span>
                              </button>
                            </div>
                          )}
                        </div>
                      );
                    })}
                  </div>
                )}
              </div>
            )}

            <div class="conn-manual-section">
              <button
                type="button"
                class="conn-manual-toggle"
                aria-expanded={manualOpen}
                onClick={() => setManualOpen((v) => !v)}
              >
                <IconPlus size={12} />
                <span>
                  {manualOpen
                    ? 'Hide Manual / Offline Board Entry'
                    : 'Add Board Manually (Offline Staging or Known Address)'}
                </span>
              </button>

              {manualOpen && (
                <div class="conn-manual-grid">
                  <label class="expert-field">
                    <span>Bus Name (optional)</span>
                    <input
                      type="text"
                      name="manual_bus_name"
                      autocomplete="off"
                      spellcheck={false}
                      placeholder="bus1 (auto)…"
                      class="expert-input conn-input-sm telemetry-num"
                      value={manualBusName}
                      onInput={(e) =>
                        setManualBusName((e.currentTarget as HTMLInputElement).value)
                      }
                    />
                  </label>

                  <label class="expert-field">
                    <span>Serial Port</span>
                    <input
                      type="text"
                      name="manual_serial_port"
                      autocomplete="off"
                      spellcheck={false}
                      placeholder="/dev/ttyUSB0…"
                      class="expert-input conn-input-sm telemetry-num"
                      value={manualPort}
                      onInput={(e) => setManualPort((e.currentTarget as HTMLInputElement).value)}
                    />
                  </label>

                  <label class="expert-field">
                    <span>Baud Rate</span>
                    <select
                      name="manual_baud_rate"
                      class="expert-select conn-input-sm telemetry-num"
                      value={String(manualBaud)}
                      onChange={(e) =>
                        setManualBaud(
                          Number.parseInt((e.currentTarget as HTMLSelectElement).value, 10),
                        )
                      }
                    >
                      {baudRates.map((b) => (
                        <option key={b} value={String(b)}>
                          {b}
                        </option>
                      ))}
                    </select>
                  </label>

                  <label class="expert-field">
                    <span>Slave ID</span>
                    <input
                      type="number"
                      name="manual_slave_id"
                      min="1"
                      max="247"
                      autocomplete="off"
                      class="expert-input conn-input-sm telemetry-num"
                      value={manualSlave}
                      onInput={(e) => setManualSlave((e.currentTarget as HTMLInputElement).value)}
                    />
                  </label>

                  <label class="expert-field">
                    <span>Board Nickname</span>
                    <input
                      type="text"
                      name="manual_board_id"
                      autocomplete="off"
                      spellcheck={false}
                      placeholder="hvb_top…"
                      class="expert-input conn-input-sm telemetry-num"
                      value={manualBoardId}
                      onInput={(e) =>
                        setManualBoardId((e.currentTarget as HTMLInputElement).value)
                      }
                      onKeyDown={(e) => {
                        if (e.key === 'Enter') void handleManualAdd();
                      }}
                    />
                  </label>

                  <div class="conn-manual-submit">
                    <button
                      type="button"
                      class="btn-expert-apply conn-btn-compact"
                      disabled={
                        !writeEnabled || manualBusy || !manualPort.trim() || !manualBoardId.trim()
                      }
                      title={!writeEnabled ? writeBlockReason : undefined}
                      onClick={() => void handleManualAdd()}
                    >
                      <IconPlus size={12} />
                      <span>{manualBusy ? 'Adding…' : 'Add Board'}</span>
                    </button>
                  </div>
                </div>
              )}
            </div>
          </div>

          {/* Section 2: Configured Buses & Boards */}
          <div class="conn-buses-list">
            <div class="conn-section-bar">
              <h3 class="conn-section-heading">
                Configured RS-485 Buses &amp; Boards ({boards.length})
              </h3>
            </div>

            {busSections.length === 0 ? (
              <div class="conn-empty-card">
                <strong>No RS-485 boards configured yet.</strong>
                <p>
                  Select an OS serial port above and click <strong>Scan Bus</strong> to auto-discover
                  attached <code>jw_hvb</code> / <code>jw_lvb</code> supplies, stage a board manually,
                  or import an existing <code>topology.toml</code>.
                </p>
              </div>
            ) : (
              busSections.map((bus) => {
                const onlineOnBus = bus.boards.filter((b) => b.state === 'online').length;
                return (
                  <section
                    key={`${bus.name}:${bus.port}`}
                    class="conn-bus-group"
                    aria-label={`RS-485 bus ${bus.name} on ${bus.port}`}
                  >
                    <div class="conn-bus-header telemetry-num">
                      <div class="conn-bus-header-left">
                        <span class="conn-bus-badge">{bus.name}</span>
                        <span class="conn-bus-port">
                          {bus.port} @ {bus.baudRate}&nbsp;bps
                        </span>
                      </div>
                      <span class="conn-bus-count">
                        {onlineOnBus}/{bus.boards.length} online
                      </span>
                    </div>

                    <div class="conn-bus-boards">
                      {bus.boards.length === 0 ? (
                        <div class="conn-empty-inline">
                          Bus has 0 boards assigned. Scan {bus.port} above to add slaves.
                        </div>
                      ) : (
                        bus.boards.map((bd) => (
                          <ConfiguredBoardCard
                            key={bd.boardId}
                            board={bd}
                            cfgAliases={cfgAliasMap.get(bd.boardId)}
                            writeEnabled={writeEnabled}
                            writeBlockReason={writeBlockReason}
                            onChanged={() => {
                              void reloadTopologyMeta();
                              void reloadSerialPorts();
                            }}
                          />
                        ))
                      )}
                    </div>
                  </section>
                );
              })
            )}
          </div>
        </section>

        {/* Right Column: Operator Channel Groups */}
        <section class="conn-col" aria-label="Logical operator channel groups">
          <div class="expert-card">
            <div class="expert-card-head">
              <div class="conn-card-title-row">
                <IconLayers size={14} />
                <h3 class="expert-card-title">Operator Channel Groups</h3>
              </div>
              <span class="conn-chip telemetry-num">{groups.length} configured</span>
            </div>

            <p class="expert-card-desc">
              Combine channels across multiple RS-485 boards and ports (for example HV detector bias
              and LV front-end rails) into a single Operation folder-tab strip. Each physical channel
              belongs to at most one group.
            </p>

            <div class="conn-create-group-row">
              <label class="sr-only" for="new-topology-group-id">
                New channel group name
              </label>
              <input
                id="new-topology-group-id"
                name="new_group_id"
                type="text"
                autocomplete="off"
                spellcheck={false}
                placeholder="New group name (e.g. detector-bias, muon-layer-1)…"
                class="expert-input telemetry-num"
                value={newGroupId}
                onInput={(e) => setNewGroupId((e.currentTarget as HTMLInputElement).value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter' && newGroupId.trim()) {
                    void handleCreateGroup();
                  }
                }}
              />
              <button
                type="button"
                class="btn-expert-primary conn-btn-icon"
                disabled={!writeEnabled || !newGroupId.trim() || groupBusy}
                title={!writeEnabled ? writeBlockReason : undefined}
                onClick={() => void handleCreateGroup()}
              >
                <IconPlus size={13} />
                <span>{groupBusy ? 'Creating…' : 'Create Group'}</span>
              </button>
            </div>
          </div>

          <div class="conn-groups-list">
            {groups.length === 0 ? (
              <div class="conn-empty-card">
                <strong>No channel groups defined.</strong>
                <p>
                  Create a logical group above to monitor and control channels spanning different
                  boards side by side in Operation mode.
                </p>
              </div>
            ) : (
              groups.map((g) => (
                <ConfiguredGroupCard
                  key={g.groupId}
                  group={g}
                  boards={boards}
                  availableChannels={availableGroupChannels}
                  writeEnabled={writeEnabled}
                  writeBlockReason={writeBlockReason}
                  onChanged={() => void reloadTopologyMeta()}
                />
              ))
            )}
          </div>
        </section>
      </div>
    </main>
  );
}
