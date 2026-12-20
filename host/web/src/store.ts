// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { computed, signal } from '@preact/signals';
import {
  apiRequest,
  confirmDesktopClose,
  downloadExport,
  fetchJson,
  getLeaseId,
  getParticipantId,
  isDesktopShell,
  openTextEndpoint,
  sendUnloadBeacon,
  setApiKey,
  setLeaseId,
  subscribeLiveEvents,
  type ApiError,
} from './transport';
import type {
  ActiveScope,
  AuthStatus,
  BoardSnapshot,
  BootstrapResponse,
  BottomPanel,
  ChannelRef,
  ChannelSnapshot,
  CommandResponse,
  CompareLayout,
  CompareMetricsConfig,
  DiscoveredBoard,
  EventsResponse,
  HealthResponse,
  HistogramResponse,
  HvCloseBlockedState,
  InfluxConfig,
  InfluxConfigResponse,
  InfluxConfigUpdateRequest,
  PlotDeckMode,
  SafetyConfirmationRequest,
  SearchEpisode,
  SearchResponse,
  SerialPortsResponse,
  SerialScanResponse,
  SeriesPoint,
  SeriesResponse,
  ServiceEvent,
  SnapshotResponse,
  ThemeMode,
  TimePreset,
  TopologyGroup,
  TopologyResponse,
  UiMode,
  WriteLeaseState,
} from './types';
import { isExtEnvLiveFresh, voltageDecimals } from './format';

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

export function toggleDebugPanel(): void {
  if (bottomPanel.value === 'debug') {
    bottomPanel.value = 'none';
  } else {
    bottomPanel.value = 'debug';
    void refreshHealth();
    void refreshEvents();
  }
}

export function openDatabaseSettings(): void {
  if (bottomPanel.value === 'debug' && debugTab.value === 'databases') {
    bottomPanel.value = 'none';
    return;
  }
  debugTab.value = 'databases';
  bottomPanel.value = 'debug';
  void refreshHealth();
  void refreshEvents();
}

export function toggleHistogramsPanel(): void {
  if (bottomPanel.value === 'histograms') {
    bottomPanel.value = 'none';
  } else {
    bottomPanel.value = 'histograms';
    void refreshHistory(false);
  }
}

export function toggleAnomaliesPanel(): void {
  if (bottomPanel.value === 'anomalies') {
    bottomPanel.value = 'none';
  } else {
    bottomPanel.value = 'anomalies';
    void refreshHistory(false);
  }
}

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

export function togglePinChannel(boardId: string, ch: number): void {
  const cur = pinnedChannels.value;
  const idx = cur.findIndex((p) => p.boardId === boardId && p.ch === ch);
  if (idx >= 0) {
    const next = cur.filter((_, i) => i !== idx);
    pinnedChannels.value = next;
    savePinned(next);
    const key = channelRefKey(boardId, ch);
    if (key in pinnedSeriesMap.value) {
      const nextMap = { ...pinnedSeriesMap.value };
      delete nextMap[key];
      pinnedSeriesMap.value = nextMap;
    }
    if (next.length === 0 && plotDeckMode.value === 'compare') {
      plotDeckMode.value = 'single';
    }
  } else {
    if (cur.length >= MAX_PINNED_CHANNELS) {
      showToast(`Maximum ${MAX_PINNED_CHANNELS} pinned channels in Compare view`, 'warn');
      return;
    }
    const next = [...cur, { boardId, ch }];
    pinnedChannels.value = next;
    savePinned(next);
    if (plotDeckMode.value === 'compare') {
      void refreshPinnedSeries();
    }
  }
}

export function pinChannelGroup(refs: ChannelRef[]): void {
  const seen = new Set<string>();
  const next: ChannelRef[] = [];
  for (const r of refs) {
    const k = channelRefKey(r.boardId, r.ch);
    if (!seen.has(k)) {
      seen.add(k);
      next.push({ boardId: r.boardId, ch: r.ch });
      if (next.length >= MAX_PINNED_CHANNELS) break;
    }
  }
  if (next.length === 0) return;
  pinnedChannels.value = next;
  savePinned(next);
  plotDeckMode.value = 'compare';
  void refreshPinnedSeries();
}

export function togglePinChannelGroup(refs: ChannelRef[]): void {
  const uniqueRefs: ChannelRef[] = [];
  const seen = new Set<string>();
  for (const r of refs) {
    const k = channelRefKey(r.boardId, r.ch);
    if (!seen.has(k)) {
      seen.add(k);
      uniqueRefs.push({ boardId: r.boardId, ch: r.ch });
    }
  }
  if (uniqueRefs.length === 0) return;

  const cur = pinnedChannels.value;
  const curKeys = new Set(cur.map((p) => channelRefKey(p.boardId, p.ch)));
  const allPinned = uniqueRefs.every((r) => curKeys.has(channelRefKey(r.boardId, r.ch)));

  if (allPinned) {
    const removeKeys = new Set(uniqueRefs.map((r) => channelRefKey(r.boardId, r.ch)));
    const next = cur.filter((p) => !removeKeys.has(channelRefKey(p.boardId, p.ch)));
    pinnedChannels.value = next;
    savePinned(next);
    const nextMap: Record<string, SeriesResponse> = {};
    for (const [k, v] of Object.entries(pinnedSeriesMap.value)) {
      if (!removeKeys.has(k)) nextMap[k] = v;
    }
    pinnedSeriesMap.value = nextMap;
    if (next.length === 0 && plotDeckMode.value === 'compare') {
      plotDeckMode.value = 'single';
    }
    return;
  }

  const next = [...cur];
  let truncated = false;
  for (const r of uniqueRefs) {
    const k = channelRefKey(r.boardId, r.ch);
    if (curKeys.has(k)) continue;
    if (next.length >= MAX_PINNED_CHANNELS) {
      truncated = true;
      break;
    }
    curKeys.add(k);
    next.push(r);
  }
  if (truncated) {
    showToast(`Pinned up to maximum ${MAX_PINNED_CHANNELS} channels in Compare view`, 'warn');
  }
  pinnedChannels.value = next;
  savePinned(next);
  plotDeckMode.value = 'compare';
  void refreshPinnedSeries();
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

export function setPlotDeckMode(mode: PlotDeckMode): void {
  if (mode === 'compare') {
    if (pinnedChannels.value.length === 0) {
      const auto: ChannelRef[] = [];
      const curB = activeBoard.value?.boardId || selectedBoardId.value;
      const curC = selectedChannel.value;
      if (curB) {
        auto.push({ boardId: curB, ch: curC });
      }
      // Auto-pin a second channel if another exists on any board
      const boards = snapshot.value?.boards ?? [];
      outer: for (const b of boards) {
        for (const c of b.channels) {
          if (b.boardId !== curB || c.ch !== curC) {
            auto.push({ boardId: b.boardId, ch: c.ch });
            break outer;
          }
        }
      }
      if (auto.length > 0) {
        pinnedChannels.value = auto;
        savePinned(auto);
      }
    }
    plotDeckMode.value = 'compare';
    void refreshPinnedSeries();
  } else {
    plotDeckMode.value = 'single';
  }
}

let pinnedHistorySeq = 0;

export async function refreshPinnedSeries(): Promise<void> {
  const list = pinnedChannels.value;
  if (list.length === 0) {
    pinnedSeriesMap.value = {};
    return;
  }
  const from = Math.floor(windowFromMs.value);
  const to = Math.floor(windowToMs.value);
  const mySeq = ++pinnedHistorySeq;

  const settled = await Promise.allSettled(
    list.map((ref) => {
      const qs = `board=${encodeURIComponent(ref.boardId)}&ch=${ref.ch}&from=${from}&to=${to}&buckets=600`;
      return fetchJson<SeriesResponse>(`/api/history/series?${qs}`).then((res) => ({
        key: channelRefKey(ref.boardId, ref.ch),
        res,
      }));
    }),
  );

  if (mySeq !== pinnedHistorySeq) return;

  const validKeys = new Set(pinnedChannels.value.map((p) => channelRefKey(p.boardId, p.ch)));
  const nextMap: Record<string, SeriesResponse> = {};
  for (const [k, v] of Object.entries(pinnedSeriesMap.value)) {
    if (validKeys.has(k)) {
      nextMap[k] = v;
    }
  }
  for (const item of settled) {
    if (item.status === 'fulfilled' && validKeys.has(item.value.key)) {
      nextMap[item.value.key] = item.value.res;
    }
  }
  pinnedSeriesMap.value = nextMap;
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
  if (toastTimer !== null) window.clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => {
    toast.value = null;
    toastTimer = null;
  }, ms);
}

function syncThemeDom(mode: ThemeMode): void {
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

function syncLocalLeaseId(leaseId: string): void {
  setLeaseId(leaseId);
  activeLeaseId.value = leaseId;
}

let leaseRenewTimer: number | null = null;
let liveStreamController: { reconnect: () => void; close: () => void } | null = null;

function stopLeaseRenew(): void {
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

function applyLeaseSnapshot(lease: WriteLeaseState | null | undefined): void {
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

function applyAuthStatus(auth: AuthStatus | null, leaseOverride?: WriteLeaseState | null): void {
  authStatus.value = auth;
  const effectiveLease = leaseOverride !== undefined ? leaseOverride : (auth?.lease ?? null);
  applyLeaseSnapshot(effectiveLease);
}

async function syncAutoLeaseIfNeeded(): Promise<void> {
  if (isAuthRequired.value && !tabHoldsLease.value) {
    await refreshAuthStatus();
  }
}

function handleMutationError(prefix: string, err: unknown): void {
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
    liveStreamController?.reconnect();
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
    liveStreamController?.close();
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

export async function exportChannelCsv(
  boardId: string,
  ch: number,
  fromMs: number,
  toMs: number,
): Promise<void> {
  const qs = `board=${encodeURIComponent(boardId)}&ch=${ch}&from=${Math.floor(fromMs)}&to=${Math.floor(toMs)}`;
  const safeBoard = boardId.replace(/[^a-zA-Z0-9_.-]+/g, '_');
  try {
    await downloadExport(`/api/export/csv?${qs}`, `psb_${safeBoard}_ch${ch}.csv`);
  } catch (err) {
    handleMutationError('CSV export failed', err);
  }
}

export async function exportSqliteArchive(): Promise<void> {
  try {
    await downloadExport('/api/export/sqlite', 'psb_monitor_snapshot.sqlite');
  } catch (err) {
    handleMutationError('SQLite export failed', err);
  }
}

export async function exportTopologyFile(): Promise<void> {
  try {
    await downloadExport('/api/export/topology.toml', 'topology.toml');
  } catch (err) {
    handleMutationError('Topology export failed', err);
  }
}

export async function openMetricsView(): Promise<void> {
  try {
    await openTextEndpoint('/metrics', 'psb_metrics.txt');
  } catch (err) {
    handleMutationError('Metrics export failed', err);
  }
}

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

let historySeq = 0;
let lastHistogramRefreshMs = 0;
let lastOverviewRefreshMs = 0;

export async function refreshHistory(includeOverview = false): Promise<void> {
  const board = activeBoard.value?.boardId || selectedBoardId.value;
  if (!board) return;
  const ch = selectedChannel.value;
  const from = Math.floor(windowFromMs.value);
  const to = Math.floor(windowToMs.value);
  const mySeq = ++historySeq;

  if (plotDeckMode.value === 'compare') {
    void refreshPinnedSeries();
  }

  historyLoading.value = true;
  try {
    const qs = `board=${encodeURIComponent(board)}&ch=${ch}&from=${from}&to=${to}`;
    const promises: Promise<unknown>[] = [
      fetchJson<SeriesResponse>(`/api/history/series?${qs}&buckets=1000`),
      fetchJson<HistogramResponse>(`/api/history/histogram?${qs}&bins=40`),
      fetchJson<SearchResponse>(`/api/history/search?${qs}&kind=anomalies&limit=100`),
    ];
    if (includeOverview) {
      const ovTo = Math.max(to, Date.now());
      const ovFrom = ovTo - PRESET_DURATION_MS['7d'];
      const ovQs = `board=${encodeURIComponent(board)}&ch=${ch}&from=${Math.floor(ovFrom)}&to=${Math.floor(ovTo)}`;
      promises.push(fetchJson<SeriesResponse>(`/api/history/series?${ovQs}&buckets=400`));
      promises.push(fetchJson<SearchResponse>(`/api/history/search?${ovQs}&kind=anomalies&limit=200`));
    }

    const results = await Promise.all(promises);
    if (mySeq !== historySeq) return;

    seriesData.value = results[0] as SeriesResponse;
    histogramData.value = results[1] as HistogramResponse;
    const searchRes = results[2] as SearchResponse;
    anomalies.value = searchRes.episodes ?? [];
    if (includeOverview && results[3]) {
      overviewData.value = results[3] as SeriesResponse;
      if (results[4]) {
        overviewAnomalies.value = (results[4] as SearchResponse).episodes ?? [];
      }
      lastOverviewRefreshMs = Date.now();
    }
    lastHistogramRefreshMs = Date.now();
  } catch (err) {
    if (mySeq === historySeq) {
      console.warn('refreshHistory error:', err);
    }
  } finally {
    if (mySeq === historySeq) {
      historyLoading.value = false;
    }
  }
}

export async function refreshHealth(): Promise<void> {
  try {
    health.value = await fetchJson<HealthResponse>('/api/health');
  } catch {
    // ignore transient health poll errors
  }
}

export async function refreshInfluxConfig(): Promise<InfluxConfig | null> {
  try {
    const resp = await fetchJson<InfluxConfigResponse>('/api/storage/influx');
    if (resp && resp.config) {
      influxConfig.value = resp.config;
      return resp.config;
    }
  } catch {
    // ignore transient errors
  }
  return null;
}

export async function updateInfluxConfig(
  payload: InfluxConfigUpdateRequest,
): Promise<boolean> {
  try {
    const resp = await fetchJson<InfluxConfigResponse>('/api/storage/influx', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(payload),
    });
    if (resp && resp.config) {
      influxConfig.value = resp.config;
    }
    await syncAutoLeaseIfNeeded();
    await refreshHealth();
    showToast(
      payload.enabled
        ? `InfluxDB telemetry push enabled (${payload.url})`
        : 'InfluxDB telemetry push disabled and saved',
      'ok',
    );
    return true;
  } catch (err) {
    showToast(
      `Failed to save InfluxDB config: ${err instanceof Error ? err.message : String(err)}`,
      'err',
    );
    return false;
  }
}

export async function updateStorageRetention(
  rawRetentionDays: number,
  rollupRetentionDays: number,
): Promise<boolean> {
  try {
    await fetchJson<CommandResponse>('/api/storage/retention', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ rawRetentionDays, rollupRetentionDays }),
    });
    await syncAutoLeaseIfNeeded();
    await refreshHealth();
    showToast(
      `SQLite retention policy saved (raw: ${rawRetentionDays === 0 ? 'unlimited' : `${rawRetentionDays}d`}, rollups: ${rollupRetentionDays === 0 ? 'unlimited' : `${rollupRetentionDays}d`})`,
      'ok',
    );
    return true;
  } catch (err) {
    handleMutationError('Failed to update retention policy', err);
    return false;
  }
}

export async function pruneStorageNow(): Promise<boolean> {
  try {
    const res = await fetchJson<CommandResponse & { deletedRows?: number }>('/api/storage/prune', {
      method: 'POST',
    });
    await syncAutoLeaseIfNeeded();
    await refreshHealth();
    const deleted = typeof res.deletedRows === 'number' ? res.deletedRows : health.value?.retention?.lastDeletedRows;
    showToast(
      deleted !== undefined
        ? `SQLite prune & compact complete (${deleted.toLocaleString('en-US')} rows removed)`
        : 'SQLite prune & compact complete',
      'ok',
    );
    return true;
  } catch (err) {
    handleMutationError('SQLite prune failed', err);
    return false;
  }
}

export async function refreshEvents(): Promise<void> {
  try {
    const res = await fetchJson<EventsResponse>('/api/events?limit=120');
    events.value = res.events ?? [];
  } catch {
    // ignore
  }
}

export function selectBoardAndChannel(boardId: string, ch: number): void {
  const changed = selectedBoardId.value !== boardId || selectedChannel.value !== ch;
  selectedBoardId.value = boardId;
  selectedChannel.value = ch;
  if (changed) {
    anomalies.value = [];
    overviewAnomalies.value = [];
    void refreshHistory(true);
  }
}

export function selectBoardScope(boardId: string, ch = 0): void {
  activeScope.value = { kind: 'board', boardId };
  selectBoardAndChannel(boardId, ch);
}

export function selectGroupScope(groupId: string): void {
  activeScope.value = { kind: 'group', groupId };
  const grp = snapshot.value?.groups.find((g) => g.groupId === groupId);
  if (grp && grp.channels.length > 0) {
    const isMember = grp.channels.some(
      (m) => m.boardId === selectedBoardId.value && m.ch === selectedChannel.value,
    );
    if (!isMember) {
      const first = grp.channels[0];
      selectBoardAndChannel(first.boardId, first.ch);
    }
  }
}

export function selectTimePreset(preset: Exclude<TimePreset, 'custom'>): void {
  timePreset.value = preset;
  liveFollow.value = true;
  const now = Date.now();
  windowToMs.value = now;
  windowFromMs.value = now - PRESET_DURATION_MS[preset];
  void refreshHistory(false);
}

export function setCustomWindow(fromMs: number, toMs: number, pauseLive = true): void {
  const lo = Math.min(fromMs, toMs);
  const hi = Math.max(fromMs, toMs);
  if (hi - lo < 2000) return;
  windowFromMs.value = lo;
  windowToMs.value = hi;
  if (pauseLive) {
    liveFollow.value = false;
    timePreset.value = 'custom';
  }
  void refreshHistory(false);
}

export function resumeLive(): void {
  liveFollow.value = true;
  const span =
    timePreset.value !== 'custom'
      ? PRESET_DURATION_MS[timePreset.value]
      : Math.max(60_000, windowToMs.value - windowFromMs.value);
  const now = Date.now();
  windowToMs.value = now;
  windowFromMs.value = now - span;
  void refreshHistory(false);
}

export function jumpToRange(boardId: string, ch: number, startMs: number, endMs: number): void {
  const dur = Math.max(10_000, endMs - startMs);
  const pad = Math.max(60_000, Math.round(dur * 2));
  const scope = activeScope.value;
  if (scope.kind === 'board' && boardId && scope.boardId !== boardId) {
    activeScope.value = { kind: 'board', boardId };
  } else if (scope.kind === 'group' && boardId) {
    const grp = snapshot.value?.groups.find((g) => g.groupId === scope.groupId);
    const inGroup = grp?.channels.some((m) => m.boardId === boardId && m.ch === ch) ?? false;
    if (!inGroup) {
      activeScope.value = { kind: 'board', boardId };
    }
  }
  selectedBoardId.value = boardId;
  selectedChannel.value = ch;
  liveFollow.value = false;
  timePreset.value = 'custom';
  windowFromMs.value = startMs - pad;
  windowToMs.value = endMs + pad;
  void refreshHistory(true);
}

export async function searchHistory(params: {
  board?: string;
  ch?: number;
  kind?: string;
  iThresholdRaw?: number;
  q?: string;
  fromMs?: number;
  toMs?: number;
  limit?: number;
}): Promise<SearchEpisode[]> {
  const usp = new URLSearchParams();
  if (params.board) usp.set('board', params.board);
  if (params.ch !== undefined) usp.set('ch', String(params.ch));
  if (params.kind && params.kind !== 'all') usp.set('kind', params.kind);
  if (params.iThresholdRaw !== undefined && params.iThresholdRaw > 0) {
    usp.set('i_threshold_raw', String(Math.round(params.iThresholdRaw)));
  }
  if (params.q && params.q.trim()) usp.set('q', params.q.trim());
  if (params.fromMs !== undefined) usp.set('from', String(Math.floor(params.fromMs)));
  if (params.toMs !== undefined) usp.set('to', String(Math.floor(params.toMs)));
  usp.set('limit', String(params.limit ?? 60));

  const res = await fetchJson<SearchResponse>(`/api/history/search?${usp.toString()}`);
  return res.episodes ?? [];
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

async function refreshSnapshotNow(): Promise<void> {
  try {
    const snap = await fetchJson<SnapshotResponse>('/api/snapshot');
    handleIncomingSnapshot(snap);
  } catch {
    // ignore transient poll errors; SSE stream will catch up
  }
}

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

function handleIncomingSnapshot(snap: SnapshotResponse): void {
  const firstInit = snapshot.value === null;
  const prevBoardId = selectedBoardId.value;
  const prevCh = selectedChannel.value;
  snapshot.value = snap;

  // Update per-channel live sparklines for every online board/channel (zero extra HTTP calls)
  // and prune entries belonging to boards removed from snap.boards.
  let sparkUpdated = false;
  const liveBoardIdSet = new Set(snap.boards.map((b) => b.boardId));
  for (const k of Object.keys(sparklineBacking)) {
    const colon = k.indexOf(':');
    const bId = colon >= 0 ? k.slice(0, colon) : k;
    if (!liveBoardIdSet.has(bId)) {
      delete sparklineBacking[k];
      sparkUpdated = true;
    }
  }
  for (const b of snap.boards) {
    if (b.state !== 'online') continue;
    for (const c of b.channels) {
      if (!c.online) continue;
      const key = channelRefKey(b.boardId, c.ch);
      let entry = sparklineBacking[key];
      if (!entry) {
        entry = { i: [], v: [] };
        sparklineBacking[key] = entry;
      }
      entry.i.push(c.currentA);
      entry.v.push(c.voltageV);
      if (entry.i.length > SPARKLINE_MAX_SAMPLES) entry.i.shift();
      if (entry.v.length > SPARKLINE_MAX_SAMPLES) entry.v.shift();
      sparkUpdated = true;
    }
  }
  if (sparkUpdated) {
    sparklines.value = { ...sparklineBacking };
  }

  // Prune any pinnedChannels whose board was removed from snap.boards
  if (pinnedChannels.value.length > 0) {
    const boardIdSet = new Set(snap.boards.map((b) => b.boardId));
    const pruned = pinnedChannels.value.filter((p) => boardIdSet.has(p.boardId));
    if (pruned.length !== pinnedChannels.value.length) {
      pinnedChannels.value = pruned;
      savePinned(pruned);
      const validKeys = new Set(pruned.map((p) => channelRefKey(p.boardId, p.ch)));
      const nextMap: Record<string, SeriesResponse> = {};
      for (const [k, v] of Object.entries(pinnedSeriesMap.value)) {
        if (validKeys.has(k)) nextMap[k] = v;
      }
      pinnedSeriesMap.value = nextMap;
      if (pruned.length === 0 && plotDeckMode.value === 'compare') {
        plotDeckMode.value = 'single';
      }
    }
  }

  const fallbackBoardId = snap.boards[0]?.boardId ?? '';
  const curScope = activeScope.value;

  if (curScope.kind === 'group') {
    const grp = snap.groups.find((g) => g.groupId === curScope.groupId);
    if (!grp) {
      activeScope.value = { kind: 'board', boardId: fallbackBoardId };
      if (!snap.boards.some((b) => b.boardId === selectedBoardId.value)) {
        selectedBoardId.value = fallbackBoardId;
        selectedChannel.value = snap.boards[0]?.channels[0]?.ch ?? 0;
      }
    } else if (grp.channels.length > 0) {
      const isMember = grp.channels.some(
        (m) => m.boardId === selectedBoardId.value && m.ch === selectedChannel.value,
      );
      if (!isMember || !snap.boards.some((b) => b.boardId === selectedBoardId.value)) {
        const validMember =
          grp.channels.find((m) => snap.boards.some((b) => b.boardId === m.boardId)) ??
          grp.channels[0];
        selectedBoardId.value = validMember.boardId;
        selectedChannel.value = validMember.ch;
      }
    } else if (!snap.boards.some((b) => b.boardId === selectedBoardId.value)) {
      selectedBoardId.value = fallbackBoardId;
      selectedChannel.value = snap.boards[0]?.channels[0]?.ch ?? 0;
    }
  } else {
    const scopeBoard = snap.boards.find((b) => b.boardId === curScope.boardId);
    if (!scopeBoard) {
      activeScope.value = { kind: 'board', boardId: fallbackBoardId };
      selectedBoardId.value = fallbackBoardId;
      selectedChannel.value = snap.boards[0]?.channels[0]?.ch ?? 0;
    } else {
      if (selectedBoardId.value !== scopeBoard.boardId) {
        selectedBoardId.value = scopeBoard.boardId;
      }
      if (
        scopeBoard.channels.length > 0 &&
        !scopeBoard.channels.some((c) => c.ch === selectedChannel.value)
      ) {
        selectedChannel.value = scopeBoard.channels[0].ch;
      }
    }
  }

  if (firstInit) {
    if (snap.boards.length === 0) {
      uiMode.value = 'connections';
    }
    const now = snap.tsMs || Date.now();
    windowToMs.value = now;
    windowFromMs.value = now - PRESET_DURATION_MS[timePreset.value === 'custom' ? '6h' : timePreset.value];
    if (selectedBoardId.value) {
      void refreshHistory(true);
    }
    return;
  }

  if (
    selectedBoardId.value &&
    (selectedBoardId.value !== prevBoardId || selectedChannel.value !== prevCh)
  ) {
    anomalies.value = [];
    overviewAnomalies.value = [];
    void refreshHistory(true);
  }

  // Append live sample directly into active seriesData & pinnedSeriesMap without remounting uPlot
  if (liveFollow.value && snap.tsMs > 0) {
    const span =
      timePreset.value !== 'custom'
        ? PRESET_DURATION_MS[timePreset.value]
        : Math.max(60_000, windowToMs.value - windowFromMs.value);
    const nextTo = snap.tsMs;
    const nextFrom = nextTo - span;
    const cutoff = nextFrom - 10_000;
    let liveBumped = false;

    const b = snap.boards.find((x) => x.boardId === selectedBoardId.value) ?? snap.boards[0];
    const ch = b?.channels.find((c) => c.ch === selectedChannel.value);

    if (seriesData.value && b && b.state === 'online' && ch && ch.online) {
      const cur = seriesData.value;
      if (cur.boardId === b.boardId && cur.ch === ch.ch) {
        const pts = cur.points;
        const lastTs = pts.length > 0 ? pts[pts.length - 1].tsMs : 0;
        if (snap.tsMs > lastTs) {
          const pt: SeriesPoint = {
            tsMs: snap.tsMs,
            sampleCount: 1,
            vMin: ch.voltageV,
            vMax: ch.voltageV,
            vAvg: ch.voltageV,
            targetV: ch.targetVoltageV,
            iMinA: ch.currentA,
            iMaxA: ch.currentA,
            iAvgA: ch.currentA,
            statusOr: ch.status,
            faultOr: ch.activeFault,
          };
          pts.push(pt);
          while (pts.length > 2 && pts[0].tsMs < cutoff) {
            pts.shift();
          }
          const extFresh = isExtEnvLiveFresh(b);
          cur.env.push({
            tsMs: snap.tsMs,
            boardTempC: b.system.boardTempC,
            boardRhPct: b.system.boardHumidityPct,
            extTempC: extFresh ? b.extEnv.temperatureC : null,
            extRhPct: extFresh ? b.extEnv.humidityPct : null,
            extPressHpa: extFresh ? b.extEnv.pressureHpa : null,
            extStatus: b.extEnv.status,
          });
          while (cur.env.length > 2 && cur.env[0].tsMs < cutoff) {
            cur.env.shift();
          }
          windowToMs.value = nextTo;
          windowFromMs.value = nextFrom;

          // Keep the 7-Day Timeline trailing bucket live so it never freezes
          const curOv = overviewData.value;
          if (curOv && curOv.boardId === b.boardId && curOv.ch === ch.ch) {
            const ovPts = curOv.points;
            const lastOv = ovPts.length > 0 ? ovPts[ovPts.length - 1] : null;
            if (lastOv && snap.tsMs >= lastOv.tsMs && snap.tsMs - lastOv.tsMs < 60_000) {
              const prevCnt = Math.max(1, lastOv.sampleCount);
              lastOv.sampleCount = prevCnt + 1;
              lastOv.vMin = Math.min(lastOv.vMin, ch.voltageV);
              lastOv.vMax = Math.max(lastOv.vMax, ch.voltageV);
              lastOv.vAvg = (lastOv.vAvg * prevCnt + ch.voltageV) / lastOv.sampleCount;
              lastOv.targetV = ch.targetVoltageV;
              lastOv.iMinA = Math.min(lastOv.iMinA, ch.currentA);
              lastOv.iMaxA = Math.max(lastOv.iMaxA, ch.currentA);
              lastOv.iAvgA = (lastOv.iAvgA * prevCnt + ch.currentA) / lastOv.sampleCount;
              lastOv.statusOr |= ch.status;
              lastOv.faultOr |= ch.activeFault;
            } else if (!lastOv || snap.tsMs > lastOv.tsMs) {
              ovPts.push({ ...pt });
              const ovCutoff = snap.tsMs - PRESET_DURATION_MS['7d'] - 60_000;
              while (ovPts.length > 2 && ovPts[0].tsMs < ovCutoff) {
                ovPts.shift();
              }
            }
          }

          liveBumped = true;
        }
      }
    }

    // Append live 1 Hz samples to every entry in pinnedSeriesMap while liveFollow is true
    const pMap = pinnedSeriesMap.value;
    for (const ser of Object.values(pMap)) {
      const pb = snap.boards.find((x) => x.boardId === ser.boardId);
      if (!pb || pb.state !== 'online') continue;
      const pch = pb.channels.find((c) => c.ch === ser.ch);
      if (!pch || !pch.online) continue;
      const pts = ser.points;
      const lastTs = pts.length > 0 ? pts[pts.length - 1].tsMs : 0;
      if (snap.tsMs > lastTs) {
        pts.push({
          tsMs: snap.tsMs,
          sampleCount: 1,
          vMin: pch.voltageV,
          vMax: pch.voltageV,
          vAvg: pch.voltageV,
          targetV: pch.targetVoltageV,
          iMinA: pch.currentA,
          iMaxA: pch.currentA,
          iAvgA: pch.currentA,
          statusOr: pch.status,
          faultOr: pch.activeFault,
        });
        while (pts.length > 2 && pts[0].tsMs < cutoff) {
          pts.shift();
        }
        const pbExtFresh = isExtEnvLiveFresh(pb);
        ser.env.push({
          tsMs: snap.tsMs,
          boardTempC: pb.system.boardTempC,
          boardRhPct: pb.system.boardHumidityPct,
          extTempC: pbExtFresh ? pb.extEnv.temperatureC : null,
          extRhPct: pbExtFresh ? pb.extEnv.humidityPct : null,
          extPressHpa: pbExtFresh ? pb.extEnv.pressureHpa : null,
          extStatus: pb.extEnv.status,
        });
        while (ser.env.length > 2 && ser.env[0].tsMs < cutoff) {
          ser.env.shift();
        }
        liveBumped = true;
      }
    }

    if (liveBumped) {
      windowToMs.value = nextTo;
      windowFromMs.value = nextFrom;
      livePointCounter.value = livePointCounter.value + 1;
    }

    if (b && ch) {
      // Periodically refresh anomalies (and histograms when drawer is open) every 10s while live
      const nowMs = Date.now();
      if (nowMs - lastHistogramRefreshMs > 10_000) {
        lastHistogramRefreshMs = nowMs;
        const qs = `board=${encodeURIComponent(b.boardId)}&ch=${ch.ch}&from=${Math.floor(nextFrom)}&to=${Math.floor(nextTo)}`;
        void fetchJson<SearchResponse>(`/api/history/search?${qs}&kind=anomalies&limit=100`)
          .then((res) => {
            if (selectedBoardId.value === b.boardId && selectedChannel.value === ch.ch) {
              anomalies.value = res.episodes ?? [];
            }
          })
          .catch(() => {});
        if (bottomPanel.value === 'histograms') {
          void fetchJson<HistogramResponse>(`/api/history/histogram?${qs}&bins=40`)
            .then((h) => {
              if (selectedBoardId.value === b.boardId && selectedChannel.value === ch.ch) {
                histogramData.value = h;
              }
            })
            .catch(() => {});
        }
      }

      // Periodically refresh 7-day overview series & 7-day anomaly pins every 30s while live
      if (nowMs - lastOverviewRefreshMs > 30_000) {
        lastOverviewRefreshMs = nowMs;
        const ovTo = Math.max(nextTo, nowMs);
        const ovFrom = ovTo - PRESET_DURATION_MS['7d'];
        const ovQs = `board=${encodeURIComponent(b.boardId)}&ch=${ch.ch}&from=${Math.floor(ovFrom)}&to=${Math.floor(ovTo)}`;
        void Promise.all([
          fetchJson<SeriesResponse>(`/api/history/series?${ovQs}&buckets=400`),
          fetchJson<SearchResponse>(`/api/history/search?${ovQs}&kind=anomalies&limit=200`),
        ])
          .then(([ovSeries, ovSearch]) => {
            if (selectedBoardId.value === b.boardId && selectedChannel.value === ch.ch) {
              overviewData.value = ovSeries;
              overviewAnomalies.value = ovSearch.episodes ?? [];
            }
          })
          .catch(() => {});
      }
    }
  }
}

let started = false;

export function startMonitorStore(): () => void {
  if (started) return () => {};
  started = true;

  let unsubscribeLive: (() => void) | null = null;
  let reconnectTimer: number | null = null;
  let fallbackPollTimer: number | null = null;

  const stopFallbackPoll = () => {
    if (fallbackPollTimer !== null) {
      window.clearInterval(fallbackPollTimer);
      fallbackPollTimer = null;
    }
  };

  const closeLive = () => {
    if (reconnectTimer !== null) {
      window.clearTimeout(reconnectTimer);
      reconnectTimer = null;
    }
    if (unsubscribeLive) {
      unsubscribeLive();
      unsubscribeLive = null;
    }
    stopFallbackPoll();
  };

  const startFallbackPoll = () => {
    if (fallbackPollTimer !== null || isDesktopShell()) return;
    fallbackPollTimer = window.setInterval(() => {
      if (!isAuthenticated.value) return;
      void fetchJson<SnapshotResponse>('/api/snapshot')
        .then(handleIncomingSnapshot)
        .catch((err) => {
          const apiErr = err as Partial<ApiError>;
          if (apiErr.status === 401) {
            void refreshAuthStatus();
            stopFallbackPoll();
          }
        });
    }, 2000);
  };

  const connectLive = () => {
    closeLive();
    if (!isAuthenticated.value) return;

    unsubscribeLive = subscribeLiveEvents({
      onOpen: () => {
        sseConnected.value = true;
        stopFallbackPoll();
      },
      onSnapshot: (parsed) => {
        sseConnected.value = true;
        stopFallbackPoll();
        handleIncomingSnapshot(parsed);
      },
      onServiceEvent: (parsed) => {
        const next = [parsed, ...events.value].slice(0, 200);
        events.value = next;
        if (
          isAuthRequired.value &&
          typeof parsed.text === 'string' &&
          (parsed.text.includes('lease') || parsed.text.includes('override'))
        ) {
          void refreshAuthStatus();
        }
      },
      onHvCloseBlocked: (data) => {
        closeBlockedRequest.value = data ?? {};
      },
      onError: () => {
        sseConnected.value = false;
        closeLive();
        if (!isAuthenticated.value) return;
        startFallbackPoll();
        reconnectTimer = window.setTimeout(() => {
          if (isAuthenticated.value) {
            connectLive();
          }
        }, 3000);
      },
    });
  };

  liveStreamController = {
    reconnect: connectLive,
    close: closeLive,
  };

  const bootstrap = async () => {
    try {
      const boot = await apiRequest<BootstrapResponse>('GET', '/api/bootstrap');
      applyAuthStatus(boot.auth, boot.lease);
      handleIncomingSnapshot(boot);
      void refreshHealth();
      void refreshEvents();
      connectLive();
    } catch (err) {
      const apiErr = err as Partial<ApiError>;
      if (apiErr.status === 401) {
        await refreshAuthStatus();
        closeLive();
        return;
      }
      if (apiErr.status === 404) {
        await refreshAuthStatus();
        if (isAuthenticated.value) {
          await refreshSnapshotNow();
          void refreshHealth();
          void refreshEvents();
          connectLive();
        }
        return;
      }
      // Transient startup error — retry bootstrap cleanly until service responds
      reconnectTimer = window.setTimeout(() => {
        void bootstrap();
      }, 2000);
    }
  };

  void bootstrap();

  const statusInterval = window.setInterval(() => {
    if (isAuthenticated.value) {
      void refreshHealth();
    }
    if (isAuthRequired.value) {
      void refreshAuthStatus();
    }
  }, 5000);

  const onPageHide = () => {
    if (isAuthRequired.value && tabHoldsLease.value && activeLeaseId.value) {
      sendUnloadBeacon('/api/lease/close', {
        expectedLeaseId: activeLeaseId.value,
        participantId: getParticipantId(),
      });
    }
  };
  window.addEventListener('pagehide', onPageHide);

  const onKeyDown = (e: KeyboardEvent) => {
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'k') {
      e.preventDefault();
      searchOpen.value = !searchOpen.value;
    } else if (e.key === 'Escape' && searchOpen.value) {
      searchOpen.value = false;
    }
  };
  window.addEventListener('keydown', onKeyDown);

  return () => {
    started = false;
    liveStreamController = null;
    closeLive();
    stopLeaseRenew();
    window.clearInterval(statusInterval);
    window.removeEventListener('pagehide', onPageHide);
    window.removeEventListener('keydown', onKeyDown);
  };
}
