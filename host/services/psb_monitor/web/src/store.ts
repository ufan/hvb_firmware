// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { computed, signal } from '@preact/signals';
import type {
  BoardSnapshot,
  ChannelSnapshot,
  CommandResponse,
  EventsResponse,
  HealthResponse,
  HistogramResponse,
  SafetyConfirmationRequest,
  SearchEpisode,
  SearchResponse,
  SeriesPoint,
  SeriesResponse,
  ServiceEvent,
  SnapshotResponse,
  ThemeMode,
  TimePreset,
  UiMode,
} from './types';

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
export const sseConnected = signal<boolean>(false);

export const selectedBoardId = signal<string>('');
export const selectedChannel = signal<number>(0);

export const timePreset = signal<TimePreset>('6h');
export const liveFollow = signal<boolean>(true);
export const windowFromMs = signal<number>(nowInit - PRESET_DURATION_MS['6h']);
export const windowToMs = signal<number>(nowInit);

export const uiMode = signal<UiMode>('normal');
export const bottomPanel = signal<'none' | 'histograms' | 'debug'>('none');
export const theme = signal<ThemeMode>(loadInitialTheme());
export const showEnvChart = signal<boolean>(true);
export const searchOpen = signal<boolean>(false);
export const safetyRequest = signal<SafetyConfirmationRequest | null>(null);

export function setUiMode(mode: UiMode): void {
  uiMode.value = mode;
  if (mode === 'debug') {
    bottomPanel.value = 'debug';
  } else if (bottomPanel.value === 'debug') {
    bottomPanel.value = 'none';
  }
}

export function toggleHistogramsPanel(): void {
  if (bottomPanel.value === 'histograms') {
    bottomPanel.value = 'none';
  } else {
    uiMode.value = 'normal';
    bottomPanel.value = 'histograms';
    void refreshHistory(false);
  }
}

export const seriesData = signal<SeriesResponse | null>(null);
export const overviewData = signal<SeriesResponse | null>(null);
export const histogramData = signal<HistogramResponse | null>(null);
export const anomalies = signal<SearchEpisode[]>([]);
export const events = signal<ServiceEvent[]>([]);
export const historyLoading = signal<boolean>(false);

export const toast = signal<{ text: string; tone: 'ok' | 'warn' | 'err' } | null>(null);
export const livePointCounter = signal<number>(0);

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
    meta.setAttribute('content', mode === 'light' ? '#f3f5f9' : '#080c14');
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

async function fetchJson<T>(url: string, init?: RequestInit): Promise<T> {
  const resp = await fetch(url, init);
  const data = (await resp.json()) as T;
  if (!resp.ok) {
    const errObj = data as unknown as { error?: string; message?: string };
    throw new Error(errObj?.error || errObj?.message || `HTTP ${resp.status}`);
  }
  return data;
}

let historySeq = 0;
let lastHistogramRefreshMs = 0;

export async function refreshHistory(includeOverview = false): Promise<void> {
  const board = activeBoard.value?.boardId || selectedBoardId.value;
  if (!board) return;
  const ch = selectedChannel.value;
  const from = Math.floor(windowFromMs.value);
  const to = Math.floor(windowToMs.value);
  const mySeq = ++historySeq;

  historyLoading.value = true;
  try {
    const qs = `board=${encodeURIComponent(board)}&ch=${ch}&from=${from}&to=${to}`;
    const promises: Promise<unknown>[] = [
      fetchJson<SeriesResponse>(`/api/history/series?${qs}&buckets=1000`),
      fetchJson<HistogramResponse>(`/api/history/histogram?${qs}&bins=40`),
      fetchJson<SearchResponse>(`/api/history/search?${qs}&limit=30`),
    ];
    if (includeOverview) {
      const ovTo = Math.max(to, Date.now());
      const ovFrom = ovTo - PRESET_DURATION_MS['7d'];
      promises.push(
        fetchJson<SeriesResponse>(
          `/api/history/series?board=${encodeURIComponent(board)}&ch=${ch}&from=${Math.floor(ovFrom)}&to=${Math.floor(ovTo)}&buckets=400`,
        ),
      );
    }

    const results = await Promise.all(promises);
    if (mySeq !== historySeq) return;

    seriesData.value = results[0] as SeriesResponse;
    histogramData.value = results[1] as HistogramResponse;
    const searchRes = results[2] as SearchResponse;
    anomalies.value = searchRes.episodes ?? [];
    if (includeOverview && results[3]) {
      overviewData.value = results[3] as SeriesResponse;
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
    void refreshHistory(true);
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
export async function dispatchAllHvOff(immediate: boolean): Promise<void> {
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
    } else {
      showToast('HV ALL-OFF completed with partial errors — check channel states', 'err', 4500);
    }
  } catch (err) {
    showToast(`HV ALL-OFF failed: ${(err as Error).message}`, 'err', 4500);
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
    const verb = action === 'enable' ? 'HV enabled' : action === 'kill' ? 'Immediate kill' : 'Ramp-down started';
    showToast(res.message ? `${verb}: ${res.message}` : `CH${ch} ${verb}`, action === 'kill' ? 'warn' : 'ok');
  } catch (err) {
    showToast(`CH${ch} ${action} failed: ${(err as Error).message}`, 'err', 4500);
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
    showToast(
      res.message
        ? `CH${ch} target ${targetVoltageV.toFixed(1)} V: ${res.message}`
        : `CH${ch} target set to ${targetVoltageV.toFixed(1)} V`,
      'ok',
    );
  } catch (err) {
    showToast(`Set target failed: ${(err as Error).message}`, 'err', 4500);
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
    showToast(`CH${ch} ${action === 'clear-active' ? 'active fault cleared' : 'fault history cleared'}`, 'ok');
  } catch (err) {
    showToast(`Fault command failed: ${(err as Error).message}`, 'err', 4500);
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
    showToast(`CH${ch} params ${action} completed`, 'ok');
  } catch (err) {
    showToast(`Channel params ${action} failed: ${(err as Error).message}`, 'err', 4500);
  }
}

export async function dispatchBoardPost(
  boardId: string,
  subpath: string,
  label: string,
  body?: Record<string, unknown>,
): Promise<void> {
  try {
    await fetchJson<CommandResponse>(`/api/boards/${encodeURIComponent(boardId)}/${subpath}`, {
      method: 'POST',
      headers: body ? { 'Content-Type': 'application/json' } : undefined,
      body: body ? JSON.stringify(body) : undefined,
    });
    showToast(`${boardId}: ${label} succeeded`, 'ok');
  } catch (err) {
    showToast(`${boardId}: ${label} failed: ${(err as Error).message}`, 'err', 4500);
  }
}

function handleIncomingSnapshot(snap: SnapshotResponse): void {
  const firstInit = snapshot.value === null;
  snapshot.value = snap;

  if (snap.boards.length > 0) {
    const hasSelected = snap.boards.some((b) => b.boardId === selectedBoardId.value);
    if (!hasSelected) {
      selectedBoardId.value = snap.boards[0].boardId;
      selectedChannel.value = snap.boards[0].channels[0]?.ch ?? 0;
    }
  }

  if (firstInit) {
    const now = snap.tsMs || Date.now();
    windowToMs.value = now;
    windowFromMs.value = now - PRESET_DURATION_MS[timePreset.value === 'custom' ? '6h' : timePreset.value];
    void refreshHistory(true);
    return;
  }

  // Append live sample directly into active seriesData without remounting uPlot
  if (liveFollow.value && seriesData.value) {
    const b = snap.boards.find((x) => x.boardId === selectedBoardId.value) ?? snap.boards[0];
    const ch = b?.channels.find((c) => c.ch === selectedChannel.value);
    if (b && ch && snap.tsMs > 0) {
      const span =
        timePreset.value !== 'custom'
          ? PRESET_DURATION_MS[timePreset.value]
          : Math.max(60_000, windowToMs.value - windowFromMs.value);
      const nextTo = snap.tsMs;
      const nextFrom = nextTo - span;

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
          // Trim points older than windowFromMs (keep a small buffer)
          const cutoff = nextFrom - 10_000;
          while (pts.length > 2 && pts[0].tsMs < cutoff) {
            pts.shift();
          }
          cur.env.push({
            tsMs: snap.tsMs,
            boardTempC: b.system.boardTempC,
            boardRhPct: b.system.boardHumidityPct,
            extTempC: b.extEnv.temperatureC,
            extRhPct: b.extEnv.humidityPct,
            extPressHpa: b.extEnv.pressureHpa,
            extStatus: b.extEnv.status,
          });
          while (cur.env.length > 2 && cur.env[0].tsMs < cutoff) {
            cur.env.shift();
          }
          windowToMs.value = nextTo;
          windowFromMs.value = nextFrom;
          livePointCounter.value = livePointCounter.value + 1;
        }
      }

      // Periodically refresh anomalies (and histograms when drawer is open) every 10s while live
      if (Date.now() - lastHistogramRefreshMs > 10_000) {
        lastHistogramRefreshMs = Date.now();
        const qs = `board=${encodeURIComponent(b.boardId)}&ch=${ch.ch}&from=${Math.floor(nextFrom)}&to=${Math.floor(nextTo)}`;
        void fetchJson<SearchResponse>(`/api/history/search?${qs}&limit=30`)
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
    }
  }
}

let started = false;

export function startMonitorStore(): () => void {
  if (started) return () => {};
  started = true;

  let es: EventSource | null = null;
  let reconnectTimer: number | null = null;
  let fallbackPollTimer: number | null = null;

  const stopFallbackPoll = () => {
    if (fallbackPollTimer !== null) {
      window.clearInterval(fallbackPollTimer);
      fallbackPollTimer = null;
    }
  };

  const startFallbackPoll = () => {
    if (fallbackPollTimer !== null) return;
    fallbackPollTimer = window.setInterval(() => {
      void fetchJson<SnapshotResponse>('/api/snapshot')
        .then(handleIncomingSnapshot)
        .catch(() => {});
    }, 2000);
  };

  const connectSse = () => {
    if (es) {
      es.close();
      es = null;
    }
    es = new EventSource('/api/live/stream');
    es.onopen = () => {
      sseConnected.value = true;
      stopFallbackPoll();
    };
    es.addEventListener('snapshot', (ev: MessageEvent) => {
      sseConnected.value = true;
      stopFallbackPoll();
      try {
        const parsed = JSON.parse(ev.data) as SnapshotResponse;
        handleIncomingSnapshot(parsed);
      } catch {
        // ignore malformed frame
      }
    });
    es.addEventListener('service_event', (ev: MessageEvent) => {
      try {
        const parsed = JSON.parse(ev.data) as ServiceEvent;
        const next = [parsed, ...events.value].slice(0, 200);
        events.value = next;
      } catch {
        // ignore
      }
    });
    es.onerror = () => {
      sseConnected.value = false;
      es?.close();
      es = null;
      startFallbackPoll();
      if (reconnectTimer !== null) window.clearTimeout(reconnectTimer);
      reconnectTimer = window.setTimeout(connectSse, 3000);
    };
  };

  // Initial synchronous-feel fetches
  void fetchJson<SnapshotResponse>('/api/snapshot')
    .then(handleIncomingSnapshot)
    .catch(() => {});
  void refreshHealth();
  void refreshEvents();
  connectSse();

  const healthInterval = window.setInterval(() => {
    void refreshHealth();
  }, 5000);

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
    es?.close();
    stopFallbackPoll();
    if (reconnectTimer !== null) window.clearTimeout(reconnectTimer);
    window.clearInterval(healthInterval);
    window.removeEventListener('keydown', onKeyDown);
  };
}
