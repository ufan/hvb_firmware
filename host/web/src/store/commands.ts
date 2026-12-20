// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { confirmDesktopClose, fetchJson } from '../transport';
import { voltageDecimals } from '../format';
import type { CommandResponse, SnapshotResponse } from '../types';
import { closeBlockedRequest, showToast, snapshot } from './state';
import { handleMutationError, syncAutoLeaseIfNeeded } from './auth';
import { refreshSnapshotNow } from './live';

let exitWaitSeq = 0;

export function cancelPendingExitWait(): void {
  exitWaitSeq += 1;
}

function hasAnyActiveChannel(snap: SnapshotResponse | null): boolean {
  for (const b of snap?.boards ?? []) {
    const isOnline = b.state === 'online';
    for (const c of b.channels) {
      if ((isOnline && c.online && c.isOn) || (!isOnline && c.isOn)) {
        return true;
      }
    }
  }
  return false;
}

export async function confirmExitAfterAllOff(
  immediate: boolean,
  force = false,
): Promise<{ ok: boolean; cancelled?: boolean; error?: string }> {
  const mySeq = ++exitWaitSeq;
  if (!force) {
    const offOk = await dispatchAllHvOff(immediate);
    if (mySeq !== exitWaitSeq) {
      return { ok: true, cancelled: true };
    }
    if (!offOk) {
      return {
        ok: false,
        error: 'One or more channels reported an error during shutoff. Verify hardware state before exiting.',
      };
    }
    if (!immediate) {
      const deadlineMs = Date.now() + 180_000;
      while (Date.now() < deadlineMs) {
        if (mySeq !== exitWaitSeq) {
          return { ok: true, cancelled: true };
        }
        await refreshSnapshotNow();
        if (mySeq !== exitWaitSeq) {
          return { ok: true, cancelled: true };
        }
        if (!hasAnyActiveChannel(snapshot.value)) {
          break;
        }
        await new Promise((resolve) => setTimeout(resolve, 250));
      }
      if (mySeq !== exitWaitSeq) {
        return { ok: true, cancelled: true };
      }
      if (hasAnyActiveChannel(snapshot.value)) {
        return {
          ok: false,
          error: 'Timed out waiting for graceful ramp-down (180 s). Verify live voltages or use Immediate Kill & Exit.',
        };
      }
    }
  }
  try {
    await confirmDesktopClose({ immediate, force });
    closeBlockedRequest.value = null;
    return { ok: true };
  } catch (err) {
    return {
      ok: false,
      error: (err as Error).message || 'Desktop close signal failed',
    };
  }
}


// Command dispatchers
export async function dispatchAllHvOff(immediate: boolean): Promise<boolean> {
  try {
    const res = await fetchJson<{ ok: boolean; immediate: boolean }>('/api/hv/all-off', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ immediate }),
    });
    if (res.ok) {
      showToast(
        immediate ? 'EMERGENCY KILL dispatched to all channels' : 'GLOBAL HV ALL-OFF ramp-down dispatched',
        immediate ? 'warn' : 'ok',
      );
      return true;
    } else {
      showToast('HV ALL-OFF completed with partial errors — check channel states', 'err', 4500);
      return false;
    }
  } catch (err) {
    handleMutationError('HV ALL-OFF failed', err);
    return false;
  }
}

export async function dispatchAllHvOn(
  targets: Array<{ boardId: string; ch: number }>,
): Promise<void> {
  if (targets.length === 0) return;
  let failed = 0;
  let lastErr: unknown = null;
  for (const t of targets) {
    try {
      await fetchJson<CommandResponse>(
        `/api/boards/${encodeURIComponent(t.boardId)}/channels/${t.ch}/output/enable`,
        { method: 'POST' },
      );
    } catch (err) {
      failed += 1;
      lastErr = err;
    }
  }
  await syncAutoLeaseIfNeeded();
  if (failed === 0) {
    showToast(`GLOBAL HV ALL-ON enabled ${targets.length} channel${targets.length > 1 ? 's' : ''}`, 'ok');
  } else if (failed === targets.length && lastErr) {
    handleMutationError('HV ALL-ON failed', lastErr);
  } else {
    showToast(`HV ALL-ON finished with ${failed} error(s) — check channel states`, 'err', 4500);
  }
}

export async function dispatchChannelOutput(
  boardId: string,
  ch: number,
  action: 'enable' | 'disable' | 'kill',
): Promise<void> {
  try {
    const res = await fetchJson<CommandResponse>(
      `/api/boards/${encodeURIComponent(boardId)}/channels/${ch}/output/${action}`,
      { method: 'POST' },
    );
    await syncAutoLeaseIfNeeded();
    const verb = action === 'enable' ? 'HV enabled' : action === 'kill' ? 'Immediate kill' : 'Ramp-down started';
    showToast(res.message ? `${verb}: ${res.message}` : `CH${ch} ${verb}`, action === 'kill' ? 'warn' : 'ok');
  } catch (err) {
    handleMutationError(`CH${ch} ${action} failed`, err);
  }
}

export async function dispatchTargetVoltage(
  boardId: string,
  ch: number,
  targetVoltageV: number,
): Promise<void> {
  try {
    const res = await fetchJson<CommandResponse>(
      `/api/boards/${encodeURIComponent(boardId)}/channels/${ch}/target-voltage`,
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ targetVoltageV }),
      },
    );
    await syncAutoLeaseIfNeeded();
    const targetBoard = snapshot.value?.boards.find((b) => b.boardId === boardId);
    const vDec = voltageDecimals(targetBoard?.system.voltageUnitExp);
    showToast(
      res.message
        ? `CH${ch} target ${targetVoltageV.toFixed(vDec)} V: ${res.message}`
        : `CH${ch} target set to ${targetVoltageV.toFixed(vDec)} V`,
      'ok',
    );
  } catch (err) {
    handleMutationError('Set target failed', err);
  }
}

export async function dispatchChannelFaultCmd(
  boardId: string,
  ch: number,
  action: 'clear-active' | 'clear-history',
): Promise<void> {
  try {
    await fetchJson<CommandResponse>(
      `/api/boards/${encodeURIComponent(boardId)}/channels/${ch}/fault/${action}`,
      { method: 'POST' },
    );
    await syncAutoLeaseIfNeeded();
    showToast(`CH${ch} ${action === 'clear-active' ? 'active fault cleared' : 'fault history cleared'}`, 'ok');
  } catch (err) {
    handleMutationError('Fault command failed', err);
  }
}

export async function dispatchChannelParam(
  boardId: string,
  ch: number,
  action: 'save' | 'load',
): Promise<void> {
  try {
    await fetchJson<CommandResponse>(
      `/api/boards/${encodeURIComponent(boardId)}/channels/${ch}/params/${action}`,
      { method: 'POST' },
    );
    await syncAutoLeaseIfNeeded();
    showToast(`CH${ch} params ${action} completed`, 'ok');
  } catch (err) {
    handleMutationError(`Channel params ${action} failed`, err);
  }
}

export async function dispatchBoardPost(
  boardId: string,
  subpath: string,
  label: string,
  body?: Record<string, unknown>,
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(`/api/boards/${encodeURIComponent(boardId)}/${subpath}`, {
      method: 'POST',
      headers: body ? { 'Content-Type': 'application/json' } : undefined,
      body: body ? JSON.stringify(body) : undefined,
    });
    await syncAutoLeaseIfNeeded();
    showToast(`${boardId}: ${label} succeeded`, 'ok');
    return true;
  } catch (err) {
    handleMutationError(`${boardId}: ${label} failed`, err);
    return false;
  }
}

export async function dispatchChannelConfigPost(
  boardId: string,
  ch: number,
  subpath: string,
  label: string,
  body: Record<string, unknown>,
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>(
      `/api/boards/${encodeURIComponent(boardId)}/channels/${ch}/${subpath}`,
      {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(body),
      },
    );
    await syncAutoLeaseIfNeeded();
    showToast(`${boardId} CH${ch}: ${label} updated`, 'ok');
    return true;
  } catch (err) {
    handleMutationError(`${boardId} CH${ch}: ${label} failed`, err);
    return false;
  }
}

