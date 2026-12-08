// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect } from 'preact/hooks';
import { startMonitorStore, toast } from './store';
import { TopBar } from './components/TopBar';
import { ChannelRail } from './components/ChannelRail';
import { TelemetryCharts } from './components/TelemetryCharts';
import { HistogramRail } from './components/HistogramRail';
import { SearchPopover } from './components/SearchPopover';
import { SafetyDialog } from './components/SafetyDialog';
import { DebugDrawer } from './components/DebugDrawer';

export function App() {
  useEffect(() => {
    return startMonitorStore();
  }, []);

  const currentToast = toast.value;

  return (
    <div class="instrument-shell">
      <TopBar />
      <SearchPopover />

      <div class="workspace-grid">
        <ChannelRail />
        <div class="center-column">
          <TelemetryCharts />
          <DebugDrawer />
        </div>
        <HistogramRail />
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
