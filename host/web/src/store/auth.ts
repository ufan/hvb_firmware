// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  apiRequest,
  getParticipantId,
  setApiKey,
  setLeaseId,
  type ApiError,
} from '../transport';
import type { AuthStatus, BootstrapResponse, WriteLeaseState } from '../types';
import {
  activeLeaseId,
  authBusy,
  authError,
  authStatus,
  events,
  health,
  isAuthRequired,
  isAuthenticated,
  leaseState,
  runtimeRefs,
  showToast,
  snapshot,
  sseConnected,
  tabHoldsLease,
} from './state';
import { refreshEvents, refreshHealth } from './history';
import { handleIncomingSnapshot } from './live';

function syncLocalLeaseId(leaseId: string): void {
  setLeaseId(leaseId);
  activeLeaseId.value = leaseId;
}


let leaseRenewTimer: number | null = null;

export function stopLeaseRenew(): void {
  if (leaseRenewTimer !== null) {
    window.clearInterval(leaseRenewTimer);
    leaseRenewTimer = null;
  }
}

async function renewActiveLeaseTick(): Promise<void> {
  const expectedLeaseId = activeLeaseId.value;
  if (!expectedLeaseId || !isAuthRequired.value || !isAuthenticated.value) {
    stopLeaseRenew();
    return;
  }
  try {
    const res = await apiRequest<WriteLeaseState>('POST', '/api/lease/renew', {
      expectedLeaseId,
      participantId: getParticipantId(),
    });
    if (res.leaseId) {
      syncLocalLeaseId(res.leaseId);
    }
    applyLeaseSnapshot(res);
  } catch (err) {
    const apiErr = err as Partial<ApiError>;
    if (apiErr.status === 401 || apiErr.status === 409) {
      syncLocalLeaseId('');
      stopLeaseRenew();
      if (apiErr.data && typeof (apiErr.data as WriteLeaseState).held === 'boolean') {
        applyLeaseSnapshot(apiErr.data as WriteLeaseState);
      } else {
        void refreshAuthStatus();
      }
      showToast(`Write control lost: ${(err as Error).message}`, 'warn', 4500);
    }
  }
}

function startLeaseRenew(): void {
  if (leaseRenewTimer !== null || !isAuthRequired.value) return;
  leaseRenewTimer = window.setInterval(() => {
    void renewActiveLeaseTick();
  }, 5000);
}

export function applyLeaseSnapshot(lease: WriteLeaseState | null | undefined): void {
  const nextLease = lease ?? null;
  leaseState.value = nextLease;
  const auth = authStatus.value;
  if (!auth?.authRequired || !auth.authenticated || !nextLease || !nextLease.held) {
    if (activeLeaseId.value) syncLocalLeaseId('');
    stopLeaseRenew();
    return;
  }
  if (auth.operator && nextLease.ownerId !== auth.operator.id) {
    if (activeLeaseId.value) syncLocalLeaseId('');
    stopLeaseRenew();
    return;
  }
  if (activeLeaseId.value && nextLease.leaseId !== activeLeaseId.value) {
    syncLocalLeaseId('');
    stopLeaseRenew();
    return;
  }
  if (activeLeaseId.value && nextLease.leaseId === activeLeaseId.value) {
    startLeaseRenew();
  }
}

export function applyAuthStatus(auth: AuthStatus | null, leaseOverride?: WriteLeaseState | null): void {
  authStatus.value = auth;
  const effectiveLease = leaseOverride !== undefined ? leaseOverride : (auth?.lease ?? null);
  applyLeaseSnapshot(effectiveLease);
}

export async function syncAutoLeaseIfNeeded(): Promise<void> {
  if (isAuthRequired.value && !tabHoldsLease.value) {
    await refreshAuthStatus();
  }
}

export function handleMutationError(prefix: string, err: unknown): void {
  const apiErr = err as Partial<ApiError>;
  const msg = err instanceof Error ? err.message : String(err);
  if (apiErr.status === 401) {
    void refreshAuthStatus();
    showToast(`${prefix}: Authentication required — enter API key`, 'err', 4500);
    return;
  }
  if (apiErr.status === 409) {
    if (apiErr.data && typeof (apiErr.data as WriteLeaseState).held === 'boolean') {
      applyLeaseSnapshot(apiErr.data as WriteLeaseState);
    } else {
      void refreshAuthStatus();
    }
    showToast(`${prefix}: ${msg}`, 'warn', 4500);
    return;
  }
  showToast(`${prefix}: ${msg}`, 'err', 4500);
}

export async function refreshAuthStatus(): Promise<AuthStatus | null> {
  try {
    const st = await apiRequest<AuthStatus>('GET', '/api/auth/status');
    applyAuthStatus(st, st.lease ?? null);
    return st;
  } catch {
    return null;
  }
}

export async function unlockWithApiKey(rawKey: string): Promise<boolean> {
  const trimmed = rawKey.trim();
  if (!trimmed) {
    authError.value = 'API key is required';
    return false;
  }
  authBusy.value = true;
  authError.value = '';
  try {
    setApiKey(trimmed);
    const st = await apiRequest<AuthStatus>('GET', '/api/auth/status');
    applyAuthStatus(st, st.lease ?? null);
    if (st.authRequired && !st.authenticated) {
      setApiKey('');
      syncLocalLeaseId('');
      authError.value = 'Invalid API key';
      return false;
    }
    const boot = await apiRequest<BootstrapResponse>('GET', '/api/bootstrap').catch(() => null);
    if (boot) {
      applyAuthStatus(boot.auth, boot.lease);
      handleIncomingSnapshot(boot);
    }
    void refreshHealth();
    void refreshEvents();
    runtimeRefs.liveStreamController?.reconnect();
    showToast(
      st.operator ? `Signed in as ${st.operator.displayName || st.operator.id}` : 'Session unlocked',
      'ok',
    );
    return true;
  } catch (err) {
    const apiErr = err as Partial<ApiError>;
    if (apiErr.status === 401) {
      setApiKey('');
      syncLocalLeaseId('');
      authError.value = 'Invalid API key';
    } else {
      authError.value = (err as Error).message || 'Authentication failed';
    }
    return false;
  } finally {
    authBusy.value = false;
  }
}

export async function signOutOperator(): Promise<void> {
  authBusy.value = true;
  try {
    if (tabHoldsLease.value && activeLeaseId.value) {
      await apiRequest<WriteLeaseState>('POST', '/api/lease/close', {
        expectedLeaseId: activeLeaseId.value,
        participantId: getParticipantId(),
      }).catch(() => {});
    }
  } finally {
    stopLeaseRenew();
    runtimeRefs.liveStreamController?.close();
    sseConnected.value = false;
    setApiKey('');
    syncLocalLeaseId('');
    snapshot.value = null;
    health.value = null;
    events.value = [];
    authError.value = '';
    await refreshAuthStatus();
    authBusy.value = false;
    showToast('Signed out', 'ok');
  }
}

export async function takeWriteControl(): Promise<boolean> {
  authBusy.value = true;
  try {
    const res = await apiRequest<WriteLeaseState>('POST', '/api/lease/acquire', {
      participantId: getParticipantId(),
    });
    if (res.leaseId) {
      syncLocalLeaseId(res.leaseId);
    }
    applyLeaseSnapshot(res);
    showToast('Write control acquired', 'ok');
    return true;
  } catch (err) {
    handleMutationError('Take Control failed', err);
    return false;
  } finally {
    authBusy.value = false;
  }
}

export async function releaseWriteControl(): Promise<boolean> {
  authBusy.value = true;
  try {
    const res = await apiRequest<WriteLeaseState>('POST', '/api/lease/release', {
      expectedLeaseId: activeLeaseId.value || undefined,
      participantId: getParticipantId(),
    });
    syncLocalLeaseId('');
    stopLeaseRenew();
    applyLeaseSnapshot(res);
    showToast('Released write lease (Read-Only mode)', 'ok');
    return true;
  } catch (err) {
    handleMutationError('Release lease failed', err);
    return false;
  } finally {
    authBusy.value = false;
  }
}

export async function forceTakeoverWriteControl(reason = 'operator force takeover'): Promise<boolean> {
  authBusy.value = true;
  try {
    const res = await apiRequest<WriteLeaseState>('POST', '/api/lease/force-acquire', {
      participantId: getParticipantId(),
      reason,
    });
    if (res.leaseId) {
      syncLocalLeaseId(res.leaseId);
    }
    applyLeaseSnapshot(res);
    showToast('Force-acquired write control', 'warn');
    return true;
  } catch (err) {
    handleMutationError('Force Takeover failed', err);
    return false;
  } finally {
    authBusy.value = false;
  }
}

export async function forceReleaseWriteControl(reason = 'admin force release'): Promise<boolean> {
  authBusy.value = true;
  try {
    const res = await apiRequest<WriteLeaseState>('POST', '/api/lease/force-release', {
      reason,
    });
    syncLocalLeaseId('');
    stopLeaseRenew();
    applyLeaseSnapshot(res);
    showToast('Write lease force-released', 'warn');
    return true;
  } catch (err) {
    handleMutationError('Force Release failed', err);
    return false;
  }
}

