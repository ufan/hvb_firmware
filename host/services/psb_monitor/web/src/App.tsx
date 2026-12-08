// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect } from 'preact/hooks';
import { bottomPanel, startMonitorStore, toast } from './store';
import { TopBar } from './components/TopBar';
import { ChannelRail } from './components/ChannelRail';
import { TelemetryCharts } from './components/TelemetryCharts';
import { HistogramRail } from './components/HistogramRail';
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

  return (
    <div class="instrument-shell">
      <a href="#telemetry-main" class="skip-link">
        Skip to telemetry charts
      </a>

      <TopBar />
      <SearchPopover />

      <div class="workspace-stack">
        <ChannelRail />
        <TelemetryCharts />
        {activeBottom === 'histograms' && <HistogramRail />}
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
