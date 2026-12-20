// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  apiRequest,
  fetchJson,
  getParticipantId,
  isDesktopShell,
  sendUnloadBeacon,
  subscribeLiveEvents,
  type ApiError,
} from '../transport';
import { isExtEnvLiveFresh } from '../format';
import type {
  BootstrapResponse,
  HistogramResponse,
  SearchResponse,
  SeriesPoint,
  SeriesResponse,
  SnapshotResponse,
} from '../types';
import {
  PRESET_DURATION_MS,
  SPARKLINE_MAX_SAMPLES,
  activeLeaseId,
  activeScope,
  anomalies,
  bottomPanel,
  channelRefKey,
  closeBlockedRequest,
  events,
  histogramData,
  isAuthRequired,
  isAuthenticated,
  liveFollow,
  livePointCounter,
  overviewAnomalies,
  overviewData,
  pinnedChannels,
  pinnedSeriesMap,
  plotDeckMode,
  runtimeRefs,
  savePinned,
  searchOpen,
  selectedBoardId,
  selectedChannel,
  seriesData,
  snapshot,
  sparklineBacking,
  sparklines,
  sseConnected,
  tabHoldsLease,
  timePreset,
  uiMode,
  windowFromMs,
  windowToMs,
} from './state';
import { applyAuthStatus, refreshAuthStatus, stopLeaseRenew } from './auth';
import { refreshEvents, refreshHealth, refreshHistory } from './history';

export async function refreshSnapshotNow(): Promise<void> {
  try {
    const snap = await fetchJson<SnapshotResponse>('/api/snapshot');
    handleIncomingSnapshot(snap);
  } catch {
    // ignore transient poll errors; SSE stream will catch up
  }
}


export function handleIncomingSnapshot(snap: SnapshotResponse): void {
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
      if (nowMs - runtimeRefs.lastHistogramRefreshMs > 10_000) {
        runtimeRefs.lastHistogramRefreshMs = nowMs;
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
      if (nowMs - runtimeRefs.lastOverviewRefreshMs > 30_000) {
        runtimeRefs.lastOverviewRefreshMs = nowMs;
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

  runtimeRefs.liveStreamController = {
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
    runtimeRefs.liveStreamController = null;
    closeLive();
    stopLeaseRenew();
    window.clearInterval(statusInterval);
    window.removeEventListener('pagehide', onPageHide);
    window.removeEventListener('keydown', onKeyDown);
  };
}
