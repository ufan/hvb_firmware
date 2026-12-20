// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef, useState } from 'preact/hooks';
import { formatCurrentValue, formatSignedVoltage } from '../format';
import { IconPower, IconWarning } from '../icons';
import { cancelPendingExitWait, closeBlockedRequest, confirmExitAfterAllOff, snapshot } from '../store';

interface ActiveExitChannel {
  boardId: string;
  ch: number;
  alias?: string;
  voltageV?: number;
  currentText?: string;
  offline?: boolean;
}

export function HvCloseBlockedDialog() {
  const req = closeBlockedRequest.value;
  const snap = snapshot.value;
  const dialogRef = useRef<HTMLDialogElement>(null);
  const keepOpenRef = useRef<HTMLButtonElement>(null);
  const actionSeqRef = useRef(0);
  const [busyMode, setBusyMode] = useState<'none' | 'graceful' | 'kill' | 'force'>('none');
  const [exitError, setExitError] = useState<string>('');

  useEffect(() => {
    const dlg = dialogRef.current;
    if (!dlg) return;
    if (req) {
      setExitError('');
      setBusyMode('none');
      if (!dlg.open) {
        dlg.returnValue = '';
        dlg.showModal();
        // Mandatory HV safety rule: place initial focus strictly on the safe action (Keep Window Open).
        keepOpenRef.current?.focus();
      }
    } else if (dlg.open) {
      dlg.returnValue = '';
      dlg.close();
    }
  }, [req]);

  const handleKeepOpen = () => {
    if (busyMode === 'kill' || busyMode === 'force') return;
    if (busyMode === 'graceful') {
      cancelPendingExitWait();
      actionSeqRef.current += 1;
      setBusyMode('none');
    }
    const dlg = dialogRef.current;
    if (dlg) {
      dlg.returnValue = '';
    }
    setExitError('');
    closeBlockedRequest.value = null;
  };

  const handleShutdownAndExit = async (immediate: boolean, force = false) => {
    if (busyMode !== 'none' && !(immediate && busyMode === 'graceful')) return;
    const mySeq = ++actionSeqRef.current;
    setExitError('');
    setBusyMode(force ? 'force' : immediate ? 'kill' : 'graceful');
    try {
      const res = await confirmExitAfterAllOff(immediate, force);
      if (mySeq !== actionSeqRef.current || res.cancelled) {
        return;
      }
      if (!res.ok) {
        setExitError(res.error || 'Failed to shut down active outputs.');
      }
    } finally {
      if (mySeq === actionSeqRef.current) {
        setBusyMode('none');
      }
    }
  };

  // Combine payload channels with live snapshot energized channels so operator sees exact live values.
  const activeChannels: ActiveExitChannel[] = [];
  const seen = new Set<string>();
  for (const b of snap?.boards ?? []) {
    if (b.state !== 'online') continue;
    for (const c of b.channels) {
      if (c.online && c.isOn) {
        const key = `${b.boardId}:${c.ch}`;
        seen.add(key);
        const rawAlias = (b.channelAliases?.[c.ch] || c.name || '').trim();
        const alias =
          rawAlias !== '' && rawAlias.toUpperCase() !== `CH${c.ch}` ? rawAlias : undefined;
        activeChannels.push({
          boardId: b.boardId,
          ch: c.ch,
          alias,
          voltageV: c.voltageV,
          currentText: formatCurrentValue(c.currentA, b.system.currentUnitExp),
        });
      }
    }
  }
  for (const item of req?.channels ?? []) {
    const key = `${item.boardId}:${item.ch}`;
    if (!seen.has(key)) {
      seen.add(key);
      activeChannels.push({
        boardId: item.boardId,
        ch: item.ch,
        alias: item.alias,
        voltageV: item.voltageV,
        offline: item.offline,
      });
    }
  }

  const activeCount = activeChannels.length || req?.activeCount || 0;
  const busy = busyMode !== 'none';

  return (
    <dialog
      ref={dialogRef}
      class="safety-dialog hv-exit-dialog"
      aria-labelledby="hv-exit-dialog-title"
      onCancel={(e) => {
        e.preventDefault();
        handleKeepOpen();
      }}
    >
      {req && (
        <div class="safety-dialog-inner">
          <div class="safety-dialog-header">
            <span class="safety-dialog-icon hv-exit-dialog-icon" aria-hidden="true">
              <IconWarning size={18} />
            </span>
            <h2 id="hv-exit-dialog-title" class="safety-dialog-title">
              Outputs Active on Exit
            </h2>
          </div>

          <p class="safety-dialog-sub">
            {req.message ||
              `${activeCount > 0 ? `${activeCount} output channel${activeCount === 1 ? ' is' : 's are'}` : 'One or more output channels are'} still energized. Closing now would leave hardware outputs active without host monitoring.`}
          </p>

          {activeChannels.length > 0 && (
            <dl class="safety-kv safety-all-list">
              {activeChannels.map((c) => (
                <div key={`${c.boardId}:${c.ch}`} class="safety-kv-row">
                  <dt class="telemetry-num">
                    {c.boardId} / CH{c.ch}
                    {c.alias ? ` (${c.alias})` : ''}
                  </dt>
                  <dd class="telemetry-num">
                    {c.offline
                      ? 'OFFLINE · LAST ACTIVE'
                      : c.voltageV !== undefined
                        ? `${formatSignedVoltage(c.voltageV, 1)}\u00A0V`
                        : 'ACTIVE'}
                    {c.currentText ? ` · ${c.currentText}` : ''}
                  </dd>
                </div>
              ))}
            </dl>
          )}

          {exitError && (
            <div class="hv-exit-error" role="alert">
              {exitError}
            </div>
          )}

          <div class="hv-exit-actions">
            <button
              ref={keepOpenRef}
              type="button"
              class="btn-safety-cancel"
              autofocus
              disabled={busyMode === 'kill' || busyMode === 'force'}
              onClick={handleKeepOpen}
            >
              Keep Window Open
            </button>

            <button
              type="button"
              class="btn-safety-confirm"
              disabled={busy}
              onClick={() => void handleShutdownAndExit(false)}
            >
              {busyMode === 'graceful' ? 'Waiting for Ramp-Off…' : 'Graceful Ramp All-Off & Exit'}
            </button>

            <button
              type="button"
              class="btn-emergency-kill hv-exit-kill-btn"
              disabled={busyMode === 'kill' || busyMode === 'force'}
              onClick={() => void handleShutdownAndExit(true)}
            >
              <IconPower size={13} />
              <span>
                {busyMode === 'kill' ? 'Cutting Output…' : 'Immediate Kill & Exit'}
              </span>
            </button>

            {exitError && (
              <button
                type="button"
                class="btn-mini conn-btn-danger is-armed"
                disabled={busy}
                onClick={() => void handleShutdownAndExit(true, true)}
              >
                {busyMode === 'force' ? 'Closing…' : 'Force Exit Anyway'}
              </button>
            )}
          </div>
        </div>
      )}
    </dialog>
  );
}
