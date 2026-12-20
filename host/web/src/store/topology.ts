// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { fetchJson } from '../transport';
import type {
  CommandResponse,
  DiscoveredBoard,
  SerialPortsResponse,
  SerialScanResponse,
  SeriesResponse,
  TopologyResponse,
} from '../types';
import {
  SPARK_CHANNELS_KEY,
  activeScope,
  channelRefKey,
  pinnedChannels,
  pinnedSeriesMap,
  savePinned,
  selectedBoardId,
  showToast,
  sparklineBacking,
  sparklineChannelMetrics,
  sparklines,
  type SparklineMetric,
} from './state';
import { handleMutationError, syncAutoLeaseIfNeeded } from './auth';
import { refreshHistory } from './history';
import { refreshSnapshotNow } from './live';

// Serial discovery & Topology CRUD API helpers
export async function fetchSerialPorts(): Promise<SerialPortsResponse | null> {
  try {
    return await fetchJson<SerialPortsResponse>('/api/serial/ports');
  } catch (err) {
    showToast(`Failed to enumerate serial ports: ${(err as Error).message}`, 'err', 4500);
    return null;
  }
}

export async function scanSerialBus(
  port: string,
  baudRate: number,
  startSlaveId: number,
  endSlaveId: number,
): Promise<DiscoveredBoard[] | null> {
  try {
    const res = await fetchJson<SerialScanResponse>('/api/serial/scan', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ port, baudRate, startSlaveId, endSlaveId }),
    });
    await syncAutoLeaseIfNeeded();
    const list = res.discovered ?? [];
    if (list.length > 0) {
      showToast(
        `Discovered ${list.length} Modbus responder${list.length > 1 ? 's' : ''} on ${port}`,
        'ok',
      );
    } else {
      showToast(
        `Scan finished on ${port} (IDs ${startSlaveId}–${endSlaveId}): 0 responders`,
        'warn',
      );
    }
    return list;
  } catch (err) {
    handleMutationError('Bus scan failed', err);
    return null;
  }
}

export async function fetchTopology(): Promise<TopologyResponse | null> {
  try {
    return await fetchJson<TopologyResponse>('/api/topology');
  } catch (err) {
    showToast(`Failed to load topology: ${(err as Error).message}`, 'err', 4500);
    return null;
  }
}

export async function importTopologyToml(tomlText: string): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>('/api/topology', {
      method: 'PUT',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ toml: tomlText }),
    });
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast('Imported topology.toml configuration', 'ok');
    return true;
  } catch (err) {
    handleMutationError('TOML import failed', err);
    return false;
  }
}

export async function addTopologyBoard(params: {
  busName?: string;
  port: string;
  baudRate: number;
  slaveId: number;
  boardId: string;
  channelAliases?: string[];
}): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>('/api/topology/boards', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(params),
    });
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast(`Added board "${params.boardId}" (${params.port} · Slave #${params.slaveId})`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Add board failed', err);
    return false;
  }
}

export async function updateTopologyBoard(
  boardId: string,
  patch: { nextBoardId?: string; channelAliases?: string[] },
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(`/api/topology/boards/${encodeURIComponent(boardId)}`, {
      method: 'PATCH',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(patch),
    });
    const nextId = patch.nextBoardId?.trim();
    if (nextId && nextId !== boardId) {
      if (activeScope.value.kind === 'board' && activeScope.value.boardId === boardId) {
        activeScope.value = { kind: 'board', boardId: nextId };
      }
      if (selectedBoardId.value === boardId) {
        selectedBoardId.value = nextId;
        void refreshHistory(true);
      }
      // Preserve pinnedChannels, pinnedSeriesMap, and sparklines across board renames
      if (pinnedChannels.value.some((p) => p.boardId === boardId)) {
        const renamed = pinnedChannels.value.map((p) =>
          p.boardId === boardId ? { boardId: nextId, ch: p.ch } : p,
        );
        pinnedChannels.value = renamed;
        savePinned(renamed);
        const nextSeriesMap: Record<string, SeriesResponse> = {};
        for (const [k, v] of Object.entries(pinnedSeriesMap.value)) {
          if (v.boardId === boardId) {
            nextSeriesMap[channelRefKey(nextId, v.ch)] = { ...v, boardId: nextId };
          } else {
            nextSeriesMap[k] = v;
          }
        }
        pinnedSeriesMap.value = nextSeriesMap;
      }
      let renamedSpark = false;
      for (const k of Object.keys(sparklineBacking)) {
        if (k.startsWith(`${boardId}:`)) {
          const chSuffix = k.slice(boardId.length + 1);
          sparklineBacking[`${nextId}:${chSuffix}`] = sparklineBacking[k];
          delete sparklineBacking[k];
          renamedSpark = true;
        }
      }
      if (renamedSpark) {
        sparklines.value = { ...sparklineBacking };
      }
      const prevModes = sparklineChannelMetrics.value;
      let renamedModes = false;
      const nextModes: Record<string, SparklineMetric> = {};
      for (const [k, v] of Object.entries(prevModes)) {
        if (k.startsWith(`${boardId}:`)) {
          nextModes[`${nextId}:${k.slice(boardId.length + 1)}`] = v;
          renamedModes = true;
        } else {
          nextModes[k] = v;
        }
      }
      if (renamedModes) {
        sparklineChannelMetrics.value = nextModes;
        try {
          localStorage.setItem(SPARK_CHANNELS_KEY, JSON.stringify(nextModes));
        } catch {
          // ignore storage errors
        }
      }
      await refreshSnapshotNow();
      showToast(`Renamed "${boardId}" → "${nextId}" (SQLite history preserved)`, 'ok');
    } else {
      await refreshSnapshotNow();
      showToast(`Updated channel aliases on "${boardId}"`, 'ok');
    }
    await syncAutoLeaseIfNeeded();
    return true;
  } catch (err) {
    handleMutationError('Update board failed', err);
    return false;
  }
}

export async function removeTopologyBoard(boardId: string): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(`/api/topology/boards/${encodeURIComponent(boardId)}`, {
      method: 'DELETE',
    });
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast(`Removed board "${boardId}" from topology`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Remove board failed', err);
    return false;
  }
}

export async function addTopologyGroup(groupId: string): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>('/api/topology/groups', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ groupId }),
    });
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast(`Created channel group "${groupId}"`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Create group failed', err);
    return false;
  }
}

export async function renameTopologyGroup(
  groupId: string,
  nextGroupId: string,
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(`/api/topology/groups/${encodeURIComponent(groupId)}`, {
      method: 'PATCH',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ nextGroupId }),
    });
    await syncAutoLeaseIfNeeded();
    if (activeScope.value.kind === 'group' && activeScope.value.groupId === groupId) {
      activeScope.value = { kind: 'group', groupId: nextGroupId };
    }
    await refreshSnapshotNow();
    showToast(`Renamed group "${groupId}" → "${nextGroupId}"`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Rename group failed', err);
    return false;
  }
}

export async function removeTopologyGroup(groupId: string): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(`/api/topology/groups/${encodeURIComponent(groupId)}`, {
      method: 'DELETE',
    });
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast(`Deleted group "${groupId}"`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Delete group failed', err);
    return false;
  }
}

export async function addTopologyGroupChannel(
  groupId: string,
  boardId: string,
  ch: number,
  alias: string,
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(
      `/api/topology/groups/${encodeURIComponent(groupId)}/channels`,
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ boardId, ch, alias }),
      },
    );
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast(`Added ${boardId}:CH${ch} to group "${groupId}"`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Add group channel failed', err);
    return false;
  }
}

export async function renameTopologyGroupChannel(
  groupId: string,
  alias: string,
  nextAlias: string,
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(
      `/api/topology/groups/${encodeURIComponent(groupId)}/channels/${encodeURIComponent(alias)}`,
      {
        method: 'PATCH',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ nextAlias }),
      },
    );
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast(`Renamed channel alias "${alias}" → "${nextAlias}" in "${groupId}"`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Rename channel alias failed', err);
    return false;
  }
}

export async function removeTopologyGroupChannel(
  groupId: string,
  alias: string,
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(
      `/api/topology/groups/${encodeURIComponent(groupId)}/channels/${encodeURIComponent(alias)}`,
      { method: 'DELETE' },
    );
    await syncAutoLeaseIfNeeded();
    await refreshSnapshotNow();
    showToast(`Removed "${alias}" from group "${groupId}"`, 'ok');
    return true;
  } catch (err) {
    handleMutationError('Remove group channel failed', err);
    return false;
  }
}

