// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { computed, signal } from '@preact/signals';
import { getLeaseId } from '../transport';
import type {
  ActiveScope,
  AuthStatus,
  BoardSnapshot,
  BottomPanel,
  ChannelRef,
  ChannelSnapshot,
  CompareLayout,
  CompareMetricsConfig,
  HealthResponse,
  HistogramResponse,
  HvCloseBlockedState,
  InfluxConfig,
  PlotDeckMode,
  SafetyConfirmationRequest,
  SearchEpisode,
  SeriesResponse,
  ServiceEvent,
  SnapshotResponse,
  ThemeMode,
  TimePreset,
  TopologyGroup,
  UiMode,
  WriteLeaseState,
} from '../types';

export const PRESET_DURATION_MS: Record<Exclude<TimePreset, 'custom'>, number> = {
  '5m': 5 * 60 * 1000,
  '1h': 60 * 60 * 1000,
  '6h': 6 * 60 * 60 * 1000,
  '24h': 24 * 60 * 60 * 1000,
  '7d': 7 * 24 * 60 * 60 * 1000,
};

const nowInit = Date.now();

export const snapshot = signal<SnapshotResponse | null>(null);
export const health = signal<HealthResponse | null>(null);
export const influxConfig = signal<InfluxConfig | null>(null);
export const sseConnected = signal<boolean>(false);

export const authStatus = signal<AuthStatus | null>(null);
export const leaseState = signal<WriteLeaseState | null>(null);
export const activeLeaseId = signal<string>(getLeaseId());
export const authError = signal<string>('');
export const authBusy = signal<boolean>(false);
export const closeBlockedRequest = signal<HvCloseBlockedState | null>(null);

export const isAuthRequired = computed<boolean>(() => Boolean(authStatus.value?.authRequired));
export const isAuthenticated = computed<boolean>(
  () => !isAuthRequired.value || Boolean(authStatus.value?.authenticated),
);
export const tabHoldsLease = computed<boolean>(() => {
  const auth = authStatus.value;
  const lease = leaseState.value;
  const localId = activeLeaseId.value;
  if (!auth?.authRequired) return true;
  if (!auth.authenticated || !auth.canWrite) return false;
  return Boolean(
    lease &&
      lease.held &&
      lease.leaseId &&
      localId === lease.leaseId &&
      auth.operator &&
      lease.ownerId === auth.operator.id,
  );
});
export const canNormalWrite = computed<boolean>(() => {
  const auth = authStatus.value;
  if (!auth || !auth.authRequired) {
    return auth ? auth.allowWrites && auth.canWrite : true;
  }
  return auth.authenticated && auth.allowWrites && auth.canWrite && tabHoldsLease.value;
});
export const canEmergencyWrite = computed<boolean>(() => {
  const auth = authStatus.value;
  if (!auth || !auth.authRequired) {
    return auth ? auth.allowWrites && auth.canWrite : true;
  }
  return auth.authenticated && auth.allowWrites && auth.canWrite;
});
export const normalWriteBlockReason = computed<string>(() => {
  const auth = authStatus.value;
  const lease = leaseState.value;
  if (!auth || !auth.authRequired) {
    if (auth && (!auth.allowWrites || !auth.canWrite)) {
      return 'Write operations are disabled by server policy';
    }
    return '';
  }
  if (!auth.authenticated) return 'Sign in with an API key to control outputs';
  if (!auth.allowWrites) return 'Server write operations are disabled';
  if (!auth.canWrite) return 'Current operator has read-only permissions';
  if (tabHoldsLease.value) return '';
  if (lease?.held && auth.operator && lease.ownerId !== auth.operator.id) {
    return `Write control held by ${lease.ownerDisplayName || lease.ownerId}`;
  }
  return 'Read-Only mode — click Take Control in top bar to edit';
});

export const selectedBoardId = signal<string>('');
export const selectedChannel = signal<number>(0);
export const activeScope = signal<ActiveScope>({ kind: 'board', boardId: '' });

export const timePreset = signal<TimePreset>('6h');
export const liveFollow = signal<boolean>(true);
export const windowFromMs = signal<number>(nowInit - PRESET_DURATION_MS['6h']);
export const windowToMs = signal<number>(nowInit);

export const uiMode = signal<UiMode>('operation');
export const bottomPanel = signal<BottomPanel>('none');
export const theme = signal<ThemeMode>(loadInitialTheme());
export const showEnvChart = signal<boolean>(true);
export const searchOpen = signal<boolean>(false);
export const safetyRequest = signal<SafetyConfirmationRequest | null>(null);

export function setUiMode(mode: UiMode): void {
  uiMode.value = mode;
}

export type DebugDrawerTab = 'connections' | 'databases' | 'registers' | 'events';
export const debugTab = signal<DebugDrawerTab>('connections');


export const seriesData = signal<SeriesResponse | null>(null);
export const overviewData = signal<SeriesResponse | null>(null);
export const histogramData = signal<HistogramResponse | null>(null);
export const anomalies = signal<SearchEpisode[]>([]);
export const overviewAnomalies = signal<SearchEpisode[]>([]);
export const events = signal<ServiceEvent[]>([]);
export const historyLoading = signal<boolean>(false);

export const toast = signal<{ text: string; tone: 'ok' | 'warn' | 'err' } | null>(null);
export const livePointCounter = signal<number>(0);

export const MAX_PINNED_CHANNELS = 6;
const SPARKLINE_MAX_SAMPLES = 90;
const PINNED_STORAGE_KEY = 'psb-monitor-pinned-channels';
const CONTROLS_COLLAPSED_KEY = 'psb-monitor-controls-collapsed';
const COMPARE_LAYOUT_KEY = 'psb-monitor-compare-layout';
const COMPARE_METRICS_KEY = 'psb-monitor-compare-metrics';
const SPARK_DEFAULT_KEY = 'psb-monitor-spark-default';
const SPARK_CHANNELS_KEY = 'psb-monitor-spark-channels';

export type SparklineMetric = 'i' | 'v' | 'both';

function loadInitialSparkDefault(): SparklineMetric {
  try {
    const raw = localStorage.getItem(SPARK_DEFAULT_KEY);
    if (raw === 'i' || raw === 'v' || raw === 'both') return raw;
  } catch {
    // ignore storage errors
  }
  return 'i';
}

function loadInitialSparkChannels(): Record<string, SparklineMetric> {
  try {
    const raw = localStorage.getItem(SPARK_CHANNELS_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw);
    if (!parsed || typeof parsed !== 'object') return {};
    const out: Record<string, SparklineMetric> = {};
    for (const [k, v] of Object.entries(parsed)) {
      if (v === 'i' || v === 'v' || v === 'both') out[k] = v;
    }
    return out;
  } catch {
    return {};
  }
}

const DEFAULT_COMPARE_METRICS: CompareMetricsConfig = {
  v: true,
  i: true,
  temp: false,
  rh: false,
  vp: false,
  press: false,
};

function loadInitialControlsCollapsed(): boolean {
  try {
    const saved = localStorage.getItem(CONTROLS_COLLAPSED_KEY);
    if (saved === '0' || saved === 'false') return false;
    if (saved === '1' || saved === 'true') return true;
  } catch {
    // ignore storage errors
  }
  return true;
}

function loadInitialCompareLayout(): CompareLayout {
  try {
    const saved = localStorage.getItem(COMPARE_LAYOUT_KEY);
    if (saved === 'by-channel' || saved === 'by-metric') return saved;
  } catch {
    // ignore storage errors
  }
  return 'by-channel';
}

function loadInitialCompareMetrics(): CompareMetricsConfig {
  try {
    const raw = localStorage.getItem(COMPARE_METRICS_KEY);
    if (!raw) return { ...DEFAULT_COMPARE_METRICS };
    const parsed = JSON.parse(raw) as Partial<CompareMetricsConfig>;
    if (parsed && typeof parsed === 'object') {
      return {
        v: typeof parsed.v === 'boolean' ? parsed.v : true,
        i: typeof parsed.i === 'boolean' ? parsed.i : true,
        temp: typeof parsed.temp === 'boolean' ? parsed.temp : false,
        rh: typeof parsed.rh === 'boolean' ? parsed.rh : false,
        vp: typeof parsed.vp === 'boolean' ? parsed.vp : false,
        press: typeof parsed.press === 'boolean' ? parsed.press : false,
      };
    }
  } catch {
    // ignore storage errors
  }
  return { ...DEFAULT_COMPARE_METRICS };
}

export function channelRefKey(boardId: string, ch: number): string {
  return `${boardId}:${ch}`;
}

function loadInitialPinned(): ChannelRef[] {
  try {
    const raw = localStorage.getItem(PINNED_STORAGE_KEY);
    if (!raw) return [];
    const parsed = JSON.parse(raw);
    if (!Array.isArray(parsed)) return [];
    const seen = new Set<string>();
    const out: ChannelRef[] = [];
    for (const item of parsed) {
      if (
        item &&
        typeof item.boardId === 'string' &&
        item.boardId.trim() !== '' &&
        typeof item.ch === 'number' &&
        Number.isInteger(item.ch) &&
        item.ch >= 0
      ) {
        const k = channelRefKey(item.boardId, item.ch);
        if (!seen.has(k)) {
          seen.add(k);
          out.push({ boardId: item.boardId, ch: item.ch });
          if (out.length >= MAX_PINNED_CHANNELS) break;
        }
      }
    }
    return out;
  } catch {
    return [];
  }
}

function savePinned(list: ChannelRef[]): void {
  try {
    localStorage.setItem(PINNED_STORAGE_KEY, JSON.stringify(list));
  } catch {
    // ignore storage errors
  }
}

const sparklineBacking: Record<string, { i: number[]; v: number[] }> = {};
export const sparklines = signal<Record<string, { i: number[]; v: number[] }>>({});
export const sparklineDefaultMetric = signal<SparklineMetric>(loadInitialSparkDefault());
export const sparklineChannelMetrics = signal<Record<string, SparklineMetric>>(loadInitialSparkChannels());
export const pinnedChannels = signal<ChannelRef[]>(loadInitialPinned());

export function getChannelSparklineMetric(boardId: string, ch: number): SparklineMetric {
  const key = channelRefKey(boardId, ch);
  return sparklineChannelMetrics.value[key] ?? sparklineDefaultMetric.value;
}

export function cycleChannelSparklineMetric(boardId: string, ch: number): void {
  const key = channelRefKey(boardId, ch);
  const cur = getChannelSparklineMetric(boardId, ch);
  const next: SparklineMetric = cur === 'i' ? 'v' : cur === 'v' ? 'both' : 'i';
  const updated = { ...sparklineChannelMetrics.value, [key]: next };
  sparklineChannelMetrics.value = updated;
  try {
    localStorage.setItem(SPARK_CHANNELS_KEY, JSON.stringify(updated));
  } catch {
    // ignore storage errors
  }
}

export function setAllSparklineMetric(mode: SparklineMetric): void {
  sparklineDefaultMetric.value = mode;
  sparklineChannelMetrics.value = {};
  try {
    localStorage.setItem(SPARK_DEFAULT_KEY, mode);
    localStorage.removeItem(SPARK_CHANNELS_KEY);
  } catch {
    // ignore storage errors
  }
}
export const plotDeckMode = signal<PlotDeckMode>('single');
export const rackCollapsed = signal<boolean>(false);
export const controlsCollapsed = signal<boolean>(loadInitialControlsCollapsed());
export const compareLayout = signal<CompareLayout>(loadInitialCompareLayout());
export const compareMetrics = signal<CompareMetricsConfig>(loadInitialCompareMetrics());
export const pinnedSeriesMap = signal<Record<string, SeriesResponse>>({});

export function setControlsCollapsed(collapsed: boolean): void {
  controlsCollapsed.value = collapsed;
  try {
    localStorage.setItem(CONTROLS_COLLAPSED_KEY, collapsed ? '1' : '0');
  } catch {
    // ignore storage errors
  }
}

export function toggleControlsDrawer(): void {
  setControlsCollapsed(!controlsCollapsed.value);
}

export function setCompareLayout(layout: CompareLayout): void {
  compareLayout.value = layout;
  try {
    localStorage.setItem(COMPARE_LAYOUT_KEY, layout);
  } catch {
    // ignore storage errors
  }
}

export function toggleCompareMetric(key: keyof CompareMetricsConfig): void {
  const cur = compareMetrics.value;
  const next: CompareMetricsConfig = { ...cur, [key]: !cur[key] };
  compareMetrics.value = next;
  try {
    localStorage.setItem(COMPARE_METRICS_KEY, JSON.stringify(next));
  } catch {
    // ignore storage errors
  }
}

export function isChannelPinned(boardId: string, ch: number): boolean {
  return pinnedChannels.value.some((p) => p.boardId === boardId && p.ch === ch);
}


export function clearPinnedChannels(): void {
  if (pinnedChannels.value.length === 0) return;
  pinnedChannels.value = [];
  pinnedSeriesMap.value = {};
  savePinned([]);
  if (plotDeckMode.value === 'compare') {
    plotDeckMode.value = 'single';
  }
}


export const activeBoard = computed<BoardSnapshot | null>(() => {
  const snap = snapshot.value;
  if (!snap || snap.boards.length === 0) return null;
  const found = snap.boards.find((b) => b.boardId === selectedBoardId.value);
  return found ?? snap.boards[0];
});

export const activeChannel = computed<ChannelSnapshot | null>(() => {
  const b = activeBoard.value;
  if (!b || b.channels.length === 0) return null;
  const found = b.channels.find((c) => c.ch === selectedChannel.value);
  return found ?? b.channels[0];
});

export const activeGroup = computed<TopologyGroup | null>(() => {
  const snap = snapshot.value;
  const scope = activeScope.value;
  if (!snap || scope.kind !== 'group') return null;
  return snap.groups.find((g) => g.groupId === scope.groupId) ?? null;
});

let toastTimer: number | null = null;
export function showToast(text: string, tone: 'ok' | 'warn' | 'err' = 'ok', ms = 3200): void {
  toast.value = { text, tone };
  if (typeof window === 'undefined') return;
  if (toastTimer !== null) window.clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => {
    toast.value = null;
    toastTimer = null;
  }, ms);
}

function syncThemeDom(mode: ThemeMode): void {
  if (typeof document === 'undefined') return;
  document.documentElement.setAttribute('data-theme', mode);
  const meta = document.querySelector('meta[name="theme-color"]');
  if (meta) {
    meta.setAttribute('content', mode === 'light' ? '#e6ecf4' : '#080c14');
  }
}

function loadInitialTheme(): ThemeMode {
  try {
    const saved = localStorage.getItem('psb-monitor-theme');
    if (saved === 'light' || saved === 'dark') {
      syncThemeDom(saved);
      return saved;
    }
  } catch {
    // ignore storage errors
  }
  syncThemeDom('dark');
  return 'dark';
}

export function toggleTheme(): void {
  const next: ThemeMode = theme.value === 'dark' ? 'light' : 'dark';
  theme.value = next;
  syncThemeDom(next);
  try {
    localStorage.setItem('psb-monitor-theme', next);
  } catch {
    // ignore
  }
}


export const runtimeRefs = {
  liveStreamController: null as { reconnect: () => void; close: () => void } | null,
  lastHistogramRefreshMs: 0,
  lastOverviewRefreshMs: 0,
};

export { SPARKLINE_MAX_SAMPLES, SPARK_CHANNELS_KEY, savePinned, sparklineBacking };
