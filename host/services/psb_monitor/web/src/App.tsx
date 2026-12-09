// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect } from 'preact/hooks';
import { bottomPanel, startMonitorStore, toast, uiMode } from './store';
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
import { DebugDrawer } from './components/DebugDrawer';
import { StatusBar } from './components/StatusBar';

export function App() {
  useEffect(() => {
    return startMonitorStore();
  }, []);

  const currentToast = toast.value;
  const activeBottom = bottomPanel.value;
  const mode = uiMode.value;

  return (
    <div class="instrument-shell">
      <a href="#telemetry-main" class="skip-link">
        Skip to telemetry charts
      </a>

      <TopBar />
      <SearchPopover />

      <div class="workspace-stack">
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
        <StatusBar />
      </div>

      <SafetyDialog />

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
