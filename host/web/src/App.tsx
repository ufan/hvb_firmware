// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useState } from 'preact/hooks';
import {
  authBusy,
  authError,
  bottomPanel,
  isAuthenticated,
  isAuthRequired,
  snapshot,
  startMonitorStore,
  toast,
  uiMode,
  unlockWithApiKey,
} from './store';
import { TopBar } from './components/TopBar';
import { GroupRackSidebar } from './components/GroupRackSidebar';
import { ChannelRail } from './components/ChannelRail';
import { TelemetryCharts } from './components/TelemetryCharts';
import { ExpertPortal } from './components/ExpertPortal';
import { ConnectionsPortal } from './components/ConnectionsPortal';
import { HistogramRail } from './components/HistogramRail';
import { AnomaliesDrawer } from './components/AnomaliesDrawer';
import { SearchPopover } from './components/SearchPopover';
import { SafetyDialog } from './components/SafetyDialog';
import { HvCloseBlockedDialog } from './components/HvCloseBlockedDialog';
import { DebugDrawer } from './components/DebugDrawer';
import { StatusBar } from './components/StatusBar';
import { IconKey } from './icons';

function SessionUnlockView() {
  const [keyInput, setKeyInput] = useState<string>('');
  const busy = authBusy.value;
  const err = authError.value;

  const handleSubmit = async (e: Event) => {
    e.preventDefault();
    const ok = await unlockWithApiKey(keyInput);
    if (ok) setKeyInput('');
  };

  return (
    <main class="auth-gate-screen" aria-label="Operator authentication">
      <div class="auth-gate-card">
        <div class="auth-gate-head">
          <span class="auth-gate-icon" aria-hidden="true">
            <IconKey size={16} />
          </span>
          <h2 class="auth-gate-title">Gateway Authentication Required</h2>
        </div>
        <p class="auth-gate-desc">
          Enter an operator or viewer API key to access live telemetry, history, and output controls.
        </p>
        <form class="auth-gate-form" onSubmit={(e) => void handleSubmit(e)}>
          <label class="auth-pop-label" for="psb-gate-api-key">
            API Key
          </label>
          <div class="auth-key-row">
            <input
              id="psb-gate-api-key"
              name="psb_gateway_api_key"
              type="password"
              autocomplete="current-password"
              spellcheck={false}
              placeholder="Enter operator API key…"
              class="expert-input auth-key-input"
              disabled={busy}
              value={keyInput}
              onInput={(e) => setKeyInput((e.currentTarget as HTMLInputElement).value)}
            />
            <button type="submit" class="auth-unlock-btn" disabled={busy}>
              {busy ? 'Unlocking…' : 'Unlock'}
            </button>
          </div>
          {err && (
            <div class="auth-pop-error" role="alert">
              {err}
            </div>
          )}
        </form>
      </div>
    </main>
  );
}

export function App() {
  useEffect(() => {
    return startMonitorStore();
  }, []);

  const currentToast = toast.value;
  const activeBottom = bottomPanel.value;
  const mode = uiMode.value;
  const lockedView = isAuthRequired.value && !isAuthenticated.value && snapshot.value === null;

  return (
    <div class="instrument-shell">
      <a href="#telemetry-main" class="skip-link">
        Skip to telemetry charts
      </a>

      <TopBar />
      <SearchPopover />

      <div class="workspace-stack">
        {lockedView ? (
          <SessionUnlockView />
        ) : (
          <>
            <div class={`operation-workspace${mode !== 'operation' ? ' is-hidden' : ''}`}>
              <GroupRackSidebar />
              <div class="operation-main-col">
                <TelemetryCharts />
              </div>
              <ChannelRail />
            </div>
            {mode === 'expert' && <ExpertPortal />}
            {mode === 'connections' && <ConnectionsPortal />}
            {activeBottom === 'histograms' && <HistogramRail />}
            {activeBottom === 'anomalies' && <AnomaliesDrawer />}
            {activeBottom === 'debug' && <DebugDrawer />}
          </>
        )}
        <StatusBar />
      </div>

      <SafetyDialog />
      <HvCloseBlockedDialog />

      {currentToast && (
        <div
          class={`toast toast--${currentToast.tone}`}
          role="status"
          aria-live="polite"
        >
          {currentToast.text}
        </div>
      )}
    </div>
  );
}
