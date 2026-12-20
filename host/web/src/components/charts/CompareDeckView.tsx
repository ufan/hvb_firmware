// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import type { JSX } from 'preact';
import { channelRefKey, setPlotDeckMode } from '../../store';
import {
  computeWaterVaporPressureHpa,
  getBoardEnvCapabilities,
  isBoardRhValid,
  isBoardTempValid,
  isExtEnvLiveFresh,
  pickCurrentUnit,
  voltageDecimals,
  type CurrentUnitSpec,
} from '../../format';
import type {
  BoardSnapshot,
  ChannelRef,
  CompareLayout,
  CompareMetricsConfig,
  EnvPoint,
  SeriesResponse,
  SnapshotResponse,
} from '../../types';
import { CompareChannelPane } from './CompareChannelPane';
import { MetricOverlayPane } from './MetricOverlayPane';
import { OVERLAY_PALETTE, type OverlayTraceDef } from './chart_series';

export function resolvePinnedAlias(snap: SnapshotResponse | null, ref: ChannelRef): string {
    const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
    const pch = pb?.channels.find((c) => c.ch === ref.ch);
    for (const g of snap?.groups ?? []) {
      const gm = g.channels.find((m) => m.boardId === ref.boardId && m.ch === ref.ch);
      if (gm && gm.alias.trim()) return gm.alias.trim();
    }
    const rawBoardAlias = (pb?.channelAliases?.[ref.ch] || pch?.name || '').trim();
    if (rawBoardAlias !== '' && rawBoardAlias.toUpperCase() !== `CH${ref.ch}`) {
      return rawBoardAlias;
    }
    return '';
  };

export function hasPinnedEnvCapabilities(
  snap: SnapshotResponse | null,
  pinnedList: ChannelRef[],
  pSeriesMap: Record<string, SeriesResponse>,
): { anyPinnedTempRh: boolean; anyPinnedPress: boolean } {
  const uniquePinnedBoards: BoardSnapshot[] = [];
  const seenPinnedBoardIds = new Set<string>();
  for (const ref of pinnedList) {
    if (seenPinnedBoardIds.has(ref.boardId)) continue;
    seenPinnedBoardIds.add(ref.boardId);
    const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
    if (pb) uniquePinnedBoards.push(pb);
  }
  const findBoardEnvPoints = (boardId: string): EnvPoint[] => {
    for (const ref of pinnedList) {
      if (ref.boardId !== boardId) continue;
      const ser = pSeriesMap[channelRefKey(ref.boardId, ref.ch)];
      if (ser && ser.env.length > 0) return ser.env;
    }
    return [];
  };

  const anyPinnedTempRh = uniquePinnedBoards.some((pb) => {
    const c = getBoardEnvCapabilities(pb);
    const envPts = findBoardEnvPoints(pb.boardId);
    return (
      c.hasBoardEnv ||
      c.hasExtEnv ||
      envPts.some((e) => e.extTempC !== null || e.extRhPct !== null)
    );
  });
  const anyPinnedPress = uniquePinnedBoards.some((pb) => {
    const c = getBoardEnvCapabilities(pb);
    const envPts = findBoardEnvPoints(pb.boardId);
    return c.hasExtEnv || envPts.some((e) => e.extPressHpa !== null);
  });
  return { anyPinnedTempRh, anyPinnedPress };
}

export function CompareDeckView({
  snap,
  pinnedList,
  pSeriesMap,
  cmpLayout,
  cmpMetrics,
  selBoardId,
  ch,
  currentTheme,
  fromMs,
  toMs,
  tickVer,
}: {
  snap: SnapshotResponse | null;
  pinnedList: ChannelRef[];
  pSeriesMap: Record<string, SeriesResponse>;
  cmpLayout: CompareLayout;
  cmpMetrics: CompareMetricsConfig;
  selBoardId: string;
  ch: number;
  currentTheme: string;
  fromMs: number;
  toMs: number;
  tickVer: number;
}) {
  const resolveAlias = (ref: ChannelRef) => resolvePinnedAlias(snap, ref);
  const uniquePinnedBoards: BoardSnapshot[] = [];
  const seenPinnedBoardIds = new Set<string>();
  for (const ref of pinnedList) {
    if (seenPinnedBoardIds.has(ref.boardId)) continue;
    seenPinnedBoardIds.add(ref.boardId);
    const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
    if (pb) uniquePinnedBoards.push(pb);
  }
  const findBoardEnvPoints = (boardId: string): EnvPoint[] => {
    for (const ref of pinnedList) {
      if (ref.boardId !== boardId) continue;
      const ser = pSeriesMap[channelRefKey(ref.boardId, ref.ch)];
      if (ser && ser.env.length > 0) return ser.env;
    }
    return [];
  };

  const anyPinnedTempRh = uniquePinnedBoards.some((pb) => {
    const c = getBoardEnvCapabilities(pb);
    const envPts = findBoardEnvPoints(pb.boardId);
    return (
      c.hasBoardEnv ||
      c.hasExtEnv ||
      envPts.some((e) => e.extTempC !== null || e.extRhPct !== null)
    );
  });
  const anyPinnedPress = uniquePinnedBoards.some((pb) => {
    const c = getBoardEnvCapabilities(pb);
    const envPts = findBoardEnvPoints(pb.boardId);
    return c.hasExtEnv || envPts.some((e) => e.extPressHpa !== null);
  });

  const renderByMetricPanes = () => {
    const panes: JSX.Element[] = [];

    // Reserve right Y-axis width on all stacked compare panes whenever Current Overlay
    // mixes HV (nA/µA) and LV (mA/A) scales so datetime axes stay vertically aligned.
    const pinnedUnitExps = pinnedList.map((ref) => {
      const key = channelRefKey(ref.boardId, ref.ch);
      const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
      const ser = pSeriesMap[key];
      return ser?.currentUnitExp ?? pb?.system.currentUnitExp ?? -12;
    });
    const reserveMetricRightAxis =
      cmpMetrics.i &&
      pinnedUnitExps.some((e) => e <= -7) &&
      pinnedUnitExps.some((e) => e > -7);

    if (cmpMetrics.v) {
      const vTraces: OverlayTraceDef[] = pinnedList.map((ref, idx) => {
        const key = channelRefKey(ref.boardId, ref.ch);
        const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
        const pch = pb?.channels.find((c) => c.ch === ref.ch);
        const alias = resolveAlias(ref);
        const label = alias ? `${alias} (${ref.boardId}:CH${ref.ch})` : `${ref.boardId}:CH${ref.ch}`;
        const ser = pSeriesMap[key];
        const pts = (ser?.points ?? []).map((p) => ({ tsMs: p.tsMs, val: p.vAvg }));
        const latestVal = pch ? pch.voltageV : pts.length > 0 ? pts[pts.length - 1].val : null;
        return {
          key: `v:${key}`,
          label,
          color: OVERLAY_PALETTE[idx % OVERLAY_PALETTE.length],
          scaleKey: 'y',
          unit: 'V',
          decimals: voltageDecimals(ser?.voltageUnitExp ?? pb?.system.voltageUnitExp ?? -3),
          points: pts,
          latestVal,
        };
      });
      panes.push(
        <MetricOverlayPane
          key="metric-v"
          title="Voltage Overlay"
          traces={vTraces}
          leftAxisLabel="V"
          leftAxisDecimals={1}
          reserveRightAxis={reserveMetricRightAxis}
          currentTheme={currentTheme}
          fromMs={fromMs}
          toMs={toMs}
          tickVer={tickVer}
        />,
      );
    }

    if (cmpMetrics.i) {
      // Determine whether pinned channels mix HV (nA/µA) and LV (mA/A) current scales
      const chanMeta = pinnedList.map((ref, idx) => {
        const key = channelRefKey(ref.boardId, ref.ch);
        const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
        const pch = pb?.channels.find((c) => c.ch === ref.ch);
        const ser = pSeriesMap[key];
        const unitExp = ser?.currentUnitExp ?? pb?.system.currentUnitExp ?? -12;
        const isHv = unitExp <= -7;
        let maxAbsA = pch ? Math.abs(pch.currentA) : 0;
        for (const p of ser?.points ?? []) {
          const a = Math.abs(p.iAvgA);
          if (a > maxAbsA) maxAbsA = a;
        }
        return { ref, idx, key, pb, pch, ser, unitExp, isHv, maxAbsA };
      });

      const hasHv = chanMeta.some((m) => m.isHv);
      const hasLv = chanMeta.some((m) => !m.isHv);
      const splitDualAxis = hasHv && hasLv;

      let leftSpec: CurrentUnitSpec;
      let rightSpec: CurrentUnitSpec | undefined;

      if (splitDualAxis) {
        let maxHvA = 0;
        let maxLvA = 0;
        for (const m of chanMeta) {
          if (m.isHv) maxHvA = Math.max(maxHvA, m.maxAbsA);
          else maxLvA = Math.max(maxLvA, m.maxAbsA);
        }
        leftSpec = pickCurrentUnit(-10, maxHvA);
        rightSpec = pickCurrentUnit(-3, maxLvA);
      } else {
        let maxA = 0;
        let minExp = 0;
        for (const m of chanMeta) {
          maxA = Math.max(maxA, m.maxAbsA);
          if (m.unitExp < minExp) minExp = m.unitExp;
        }
        leftSpec = pickCurrentUnit(chanMeta.length > 0 ? minExp : -10, maxA);
      }

      const iTraces: OverlayTraceDef[] = chanMeta.map((m) => {
        const alias = resolveAlias(m.ref);
        const baseLabel = alias
          ? `${alias} (${m.ref.boardId}:CH${m.ref.ch})`
          : `${m.ref.boardId}:CH${m.ref.ch}`;
        const useRight = splitDualAxis && !m.isHv;
        const spec = useRight && rightSpec ? rightSpec : leftSpec;
        const pts = (m.ser?.points ?? []).map((p) => ({
          tsMs: p.tsMs,
          val: p.iAvgA * spec.scale,
        }));
        const latestVal = m.pch
          ? m.pch.currentA * spec.scale
          : pts.length > 0
            ? pts[pts.length - 1].val
            : null;
        return {
          key: `i:${m.key}`,
          label: splitDualAxis ? `${baseLabel} [${useRight ? 'R' : 'L'}]` : baseLabel,
          color: OVERLAY_PALETTE[m.idx % OVERLAY_PALETTE.length],
          scaleKey: useRight ? 'y2' : 'y',
          unit: spec.unit,
          decimals: spec.decimals,
          points: pts,
          latestVal,
        };
      });

      panes.push(
        <MetricOverlayPane
          key="metric-i"
          title="Current Overlay"
          traces={iTraces}
          leftAxisLabel={splitDualAxis ? `HV ${leftSpec.unit}` : leftSpec.unit}
          leftAxisDecimals={leftSpec.decimals}
          rightAxisLabel={rightSpec ? `LV ${rightSpec.unit}` : undefined}
          rightAxisDecimals={rightSpec?.decimals}
          currentTheme={currentTheme}
          fromMs={fromMs}
          toMs={toMs}
          tickVer={tickVer}
        />,
      );
    }

    if (cmpMetrics.temp && anyPinnedTempRh) {
      const tempTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const caps = getBoardEnvCapabilities(pb);
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasExtTemp = caps.hasExtEnv || envPts.some((e) => e.extTempC !== null);
        if (!caps.hasBoardEnv && !hasExtTemp) continue;
        const col = OVERLAY_PALETTE[colorIdx % OVERLAY_PALETTE.length];
        colorIdx += 1;
        if (caps.hasBoardEnv) {
          tempTraces.push({
            key: `temp-sht:${pb.boardId}`,
            label: `${pb.boardId} SHT31`,
            color: col,
            scaleKey: 'y',
            unit: '°C',
            decimals: 1,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: isBoardTempValid(e.boardTempC) ? e.boardTempC : null,
            })),
            latestVal:
              pb.state === 'online' && isBoardTempValid(pb.system.boardTempC)
                ? pb.system.boardTempC
                : null,
          });
        }
        if (hasExtTemp) {
          tempTraces.push({
            key: `temp-bme:${pb.boardId}`,
            label: `${pb.boardId} BME280`,
            color: caps.hasBoardEnv ? OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length] : col,
            dash: caps.hasBoardEnv ? [5, 3] : undefined,
            scaleKey: 'y',
            unit: '°C',
            decimals: 1,
            points: envPts.map((e) => ({ tsMs: e.tsMs, val: e.extTempC })),
            latestVal: isExtEnvLiveFresh(pb) ? pb.extEnv.temperatureC : null,
          });
        }
      }
      if (tempTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-temp"
            title="Temperature Overlay"
            traces={tempTraces}
            leftAxisLabel="°C"
            leftAxisDecimals={1}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (cmpMetrics.rh && anyPinnedTempRh) {
      const rhTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const caps = getBoardEnvCapabilities(pb);
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasExtRh = caps.hasExtEnv || envPts.some((e) => e.extRhPct !== null);
        if (!caps.hasBoardEnv && !hasExtRh) continue;
        const col = OVERLAY_PALETTE[colorIdx % OVERLAY_PALETTE.length];
        colorIdx += 1;
        if (caps.hasBoardEnv) {
          rhTraces.push({
            key: `rh-sht:${pb.boardId}`,
            label: `${pb.boardId} SHT31`,
            color: col,
            scaleKey: 'y',
            unit: '%',
            decimals: 1,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: isBoardRhValid(e.boardRhPct) ? e.boardRhPct : null,
            })),
            latestVal:
              pb.state === 'online' && isBoardRhValid(pb.system.boardHumidityPct)
                ? pb.system.boardHumidityPct
                : null,
          });
        }
        if (hasExtRh) {
          rhTraces.push({
            key: `rh-bme:${pb.boardId}`,
            label: `${pb.boardId} BME280`,
            color: caps.hasBoardEnv ? OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length] : col,
            dash: caps.hasBoardEnv ? [5, 3] : undefined,
            scaleKey: 'y',
            unit: '%',
            decimals: 1,
            points: envPts.map((e) => ({ tsMs: e.tsMs, val: e.extRhPct })),
            latestVal: isExtEnvLiveFresh(pb) ? pb.extEnv.humidityPct : null,
          });
        }
      }
      if (rhTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-rh"
            title="Humidity Overlay"
            traces={rhTraces}
            leftAxisLabel="%RH"
            leftAxisDecimals={1}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (cmpMetrics.vp && anyPinnedTempRh) {
      const vpTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const caps = getBoardEnvCapabilities(pb);
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasExtVp =
          caps.hasExtEnv ||
          envPts.some((e) => computeWaterVaporPressureHpa(e.extTempC, e.extRhPct) !== null);
        if (!caps.hasBoardEnv && !hasExtVp) continue;
        const col = OVERLAY_PALETTE[colorIdx % OVERLAY_PALETTE.length];
        colorIdx += 1;
        if (caps.hasBoardEnv) {
          vpTraces.push({
            key: `vp-sht:${pb.boardId}`,
            label: `${pb.boardId} SHT31`,
            color: col,
            scaleKey: 'y',
            unit: 'hPa',
            decimals: 2,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: computeWaterVaporPressureHpa(e.boardTempC, e.boardRhPct),
            })),
            latestVal:
              pb.state === 'online'
                ? computeWaterVaporPressureHpa(pb.system.boardTempC, pb.system.boardHumidityPct)
                : null,
          });
        }
        if (hasExtVp) {
          vpTraces.push({
            key: `vp-bme:${pb.boardId}`,
            label: `${pb.boardId} BME280`,
            color: caps.hasBoardEnv ? OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length] : col,
            dash: caps.hasBoardEnv ? [5, 3] : undefined,
            scaleKey: 'y',
            unit: 'hPa',
            decimals: 2,
            points: envPts.map((e) => ({
              tsMs: e.tsMs,
              val: computeWaterVaporPressureHpa(e.extTempC, e.extRhPct),
            })),
            latestVal: isExtEnvLiveFresh(pb)
              ? computeWaterVaporPressureHpa(pb.extEnv.temperatureC, pb.extEnv.humidityPct)
              : null,
          });
        }
      }
      if (vpTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-vp"
            title="Water Vapor Pressure Overlay"
            traces={vpTraces}
            leftAxisLabel="hPa"
            leftAxisDecimals={2}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (cmpMetrics.press && anyPinnedPress) {
      const pressTraces: OverlayTraceDef[] = [];
      let colorIdx = 0;
      for (const pb of uniquePinnedBoards) {
        const envPts = findBoardEnvPoints(pb.boardId);
        const hasPress =
          getBoardEnvCapabilities(pb).hasExtEnv || envPts.some((e) => e.extPressHpa !== null);
        if (!hasPress) continue;
        pressTraces.push({
          key: `press-bme:${pb.boardId}`,
          label: `${pb.boardId} BME280`,
          color: OVERLAY_PALETTE[colorIdx++ % OVERLAY_PALETTE.length],
          scaleKey: 'y',
          unit: 'hPa',
          decimals: 1,
          points: envPts.map((e) => ({ tsMs: e.tsMs, val: e.extPressHpa })),
          latestVal: isExtEnvLiveFresh(pb) ? pb.extEnv.pressureHpa : null,
        });
      }
      if (pressTraces.length > 0) {
        panes.push(
          <MetricOverlayPane
            key="metric-press"
            title="Pressure Overlay"
            traces={pressTraces}
            leftAxisLabel="hPa"
            leftAxisDecimals={1}
            reserveRightAxis={reserveMetricRightAxis}
            currentTheme={currentTheme}
            fromMs={fromMs}
            toMs={toMs}
            tickVer={tickVer}
          />,
        );
      }
    }

    if (panes.length === 0) {
      return (
        <div class="compare-empty-state">
          <p>No metrics selected for overlay.</p>
          <p class="compare-empty-hint">
            Enable Voltage, Current, or available Environment chips in the toolbar above.
          </p>
        </div>
      );
    }

    return panes;
  };

  return (
    <div class="compare-panes-stack" aria-label="Pinned correlated multi-channel oscilloscope">
          {pinnedList.length === 0 ? (
            <div class="compare-empty-state">
              <p>No channels pinned for correlated comparison.</p>
              <p class="compare-empty-hint">
                Click the eye icon on any channel in the left rack to pin up to 6 synchronized panes.
              </p>
              <button
                type="button"
                class="btn-apply is-primary"
                onClick={() => setPlotDeckMode('single')}
              >
                Return to 1-CH Detail
              </button>
            </div>
          ) : cmpLayout === 'by-metric' ? (
            renderByMetricPanes()
          ) : (
            pinnedList.map((ref) => {
              const key = channelRefKey(ref.boardId, ref.ch);
              const pb = snap?.boards.find((b) => b.boardId === ref.boardId);
              const resolvedAlias = resolveAlias(ref);
              return (
                <CompareChannelPane
                  key={key}
                  chanRef={ref}
                  board={pb}
                  alias={resolvedAlias}
                  series={pSeriesMap[key]}
                  isFocused={ref.boardId === selBoardId && ref.ch === ch}
                  currentTheme={currentTheme}
                  fromMs={fromMs}
                  toMs={toMs}
                  tickVer={tickVer}
                />
              );
            })
          )}
    </div>
  );
}
