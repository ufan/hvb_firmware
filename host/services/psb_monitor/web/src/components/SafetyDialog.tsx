// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef, useState } from 'preact/hooks';
import { safetyRequest } from '../store';
import { IconBolt, IconWarning } from '../icons';

export function SafetyDialog() {
  const req = safetyRequest.value;
  const dialogRef = useRef<HTMLDialogElement>(null);
  const cancelRef = useRef<HTMLButtonElement>(null);
  const [submitting, setSubmitting] = useState(false);

  useEffect(() => {
    const dlg = dialogRef.current;
    if (!dlg) return;
    if (req) {
      if (!dlg.open) {
        dlg.returnValue = '';
        dlg.showModal();
        // Mandatory HV safety rule: place focus strictly on Cancel so accidental Enter cannot energize HV.
        cancelRef.current?.focus();
      }
    } else if (dlg.open) {
      dlg.returnValue = '';
      dlg.close();
    }
  }, [req]);

  const handleClose = () => {
    const dlg = dialogRef.current;
    if (dlg) {
      dlg.returnValue = '';
    }
    setSubmitting(false);
    safetyRequest.value = null;
  };

  const handleConfirm = async () => {
    if (!req || submitting) return;
    setSubmitting(true);
    try {
      await req.onConfirm();
    } finally {
      handleClose();
    }
  };

  const deltaV = req ? req.targetV - req.currentV : 0;
  const deltaSign = deltaV >= 0 ? '+' : '';

  return (
    <dialog
      ref={dialogRef}
      class="safety-dialog"
      aria-labelledby="safety-dialog-title"
      onCancel={(e) => {
        e.preventDefault();
        handleClose();
      }}
    >
      {req && (
        <div class="safety-dialog-inner">
          <div class="safety-dialog-header">
            <span class="safety-dialog-icon">
              {req.action === 'enable' || req.action === 'enable_all' ? (
                <IconBolt size={18} />
              ) : (
                <IconWarning size={18} />
              )}
            </span>
            <h2 id="safety-dialog-title" class="safety-dialog-title">
              {req.action === 'enable_all'
                ? 'Confirm GLOBAL HV ALL-ON'
                : req.action === 'enable'
                  ? 'Confirm High-Voltage Output Enable'
                  : 'Confirm Large Voltage Step'}
            </h2>
          </div>

          {req.action === 'enable_all' && req.targets ? (
            <>
              <p class="safety-dialog-sub">
                Verify hardware clearance and interlocks before energizing{' '}
                <strong>
                  {req.targets.length} channel{req.targets.length > 1 ? 's' : ''}
                </strong>
                {req.scopeLabel ? (
                  <>
                    {' '}
                    in <strong>{req.scopeLabel}</strong>
                  </>
                ) : (
                  ' simultaneously'
                )}
                .
              </p>
              <dl class="safety-kv safety-all-list">
                {req.targets.map((t) => (
                  <div key={`${t.boardId}:${t.ch}`} class="safety-kv-row">
                    <dt class="telemetry-num">
                      {t.boardId} / CH{t.ch}
                      {t.alias ? ` (${t.alias})` : ''}
                    </dt>
                    <dd class="telemetry-num">
                      {t.currentV.toFixed(1)}&nbsp;V → <strong>{t.targetV.toFixed(1)}&nbsp;V</strong> ·{' '}
                      {t.limitText}
                    </dd>
                  </div>
                ))}
              </dl>
            </>
          ) : (
            <>
              <p class="safety-dialog-sub">
                Verify hardware clearance and interlocks before applying voltage on{' '}
                <strong>
                  {req.boardLabel} · CH{req.ch} ({req.chName})
                </strong>
                .
              </p>

              <dl class="safety-kv">
                <div class="safety-kv-row">
                  <dt>Channel</dt>
                  <dd class="telemetry-num">
                    {req.boardLabel} / CH{req.ch}
                  </dd>
                </div>
                <div class="safety-kv-row">
                  <dt>Voltage Transition</dt>
                  <dd class="telemetry-num safety-transition">
                    {req.currentV.toFixed(1)} V → {req.targetV.toFixed(1)} V ({deltaSign}
                    {deltaV.toFixed(1)} V)
                  </dd>
                </div>
                <div class="safety-kv-row">
                  <dt>Current Limit</dt>
                  <dd class="telemetry-num">
                    {req.ocpLimitText} · {req.ocpMode}
                  </dd>
                </div>
              </dl>
            </>
          )}

          <div class="safety-dialog-actions">
            <button
              ref={cancelRef}
              type="button"
              class="btn-safety-cancel"
              autofocus
              disabled={submitting}
              onClick={handleClose}
            >
              Cancel
            </button>
            <button
              type="button"
              class="btn-safety-confirm"
              disabled={submitting}
              onClick={() => void handleConfirm()}
            >
              {submitting
                ? 'Applying…'
                : req.action === 'enable_all'
                  ? `Confirm & Enable All (${req.targets?.length ?? 0})`
                  : req.action === 'enable'
                    ? 'Confirm & Enable HV'
                    : 'Confirm Voltage Step'}
            </button>
          </div>
        </div>
      )}
    </dialog>
  );
}
