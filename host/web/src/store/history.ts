// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { downloadExport, fetchJson, openTextEndpoint } from '../transport';
import type {
  ChannelRef,
  CommandResponse,
  EventsResponse,
  HealthResponse,
  HistogramResponse,
  InfluxConfig,
  InfluxConfigResponse,
  InfluxConfigUpdateRequest,
  PlotDeckMode,
  SearchEpisode,
  SearchResponse,
  SeriesResponse,
  TimePreset,
} from '../types';
import {
  MAX_PINNED_CHANNELS,
  PRESET_DURATION_MS,
  activeBoard,
  activeScope,
  anomalies,
  bottomPanel,
  channelRefKey,
  debugTab,
  events,
  health,
  histogramData,
  historyLoading,
  influxConfig,
  liveFollow,
  overviewAnomalies,
  overviewData,
  pinnedChannels,
  pinnedSeriesMap,
  plotDeckMode,
  runtimeRefs,
  savePinned,
  selectedBoardId,
  selectedChannel,
  seriesData,
  showToast,
  snapshot,
  timePreset,
  windowFromMs,
  windowToMs,
} from './state';
import { handleMutationError, syncAutoLeaseIfNeeded } from './auth';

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


let historySeq = 0;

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
      runtimeRefs.lastOverviewRefreshMs = Date.now();
    }
    runtimeRefs.lastHistogramRefreshMs = Date.now();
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

