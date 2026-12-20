// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import type { JSX, RefObject } from 'preact';
import { IconRefresh } from '../../icons';
import { EnvStatusPill } from '../StatusBar';
import type { getExtEnvDisplayInfo } from '../../format';
import type { BoardSnapshot, TopologyGroup } from '../../types';
import type { EnvMoistureMode, PlotPaneId, SingleCurveKey } from './chart_series';

export interface DetailPaneCardProps {
  paneId: PlotPaneId;
  weight: number;
  board: BoardSnapshot | null;
  ch: number;
  multiBoardContext: boolean;
  group: TopologyGroup | null;
  isLive: boolean;
  isHvBoard: boolean;
  iUnit: string;
  peakText: string;
  spikeCount: number;
  envMoistureMode: EnvMoistureMode;
  hiddenCurves: Partial<Record<SingleCurveKey, boolean>>;
  showExtEnvEmptyNotice: boolean;
  extInfo: ReturnType<typeof getExtEnvDisplayInfo>;
  vWrapRef: RefObject<HTMLDivElement>;
  iWrapRef: RefObject<HTMLDivElement>;
  boardEnvWrapRef: RefObject<HTMLDivElement>;
  extEnvWrapRef: RefObject<HTMLDivElement>;
  extPressWrapRef: RefObject<HTMLDivElement>;
  onResumeLive: () => void;
  onToggleCurve: (key: SingleCurveKey) => void;
  onMoistureModeChange: (mode: EnvMoistureMode) => void;
  renderYControl: (paneId: PlotPaneId, unit1: string, unit2?: string) => JSX.Element;
}

export function DetailPaneCard(props: DetailPaneCardProps): JSX.Element {
  const {
    paneId,
    weight,
    board,
    ch,
    multiBoardContext,
    group,
    isLive,
    isHvBoard,
    iUnit,
    peakText,
    spikeCount,
    envMoistureMode,
    hiddenCurves,
    showExtEnvEmptyNotice,
    extInfo,
    vWrapRef,
    iWrapRef,
    boardEnvWrapRef,
    extEnvWrapRef,
    extPressWrapRef,
    onResumeLive,
    onToggleCurve,
    onMoistureModeChange,
    renderYControl,
  } = props;
    const flexStyle = { flex: `${weight} 1 0px` };
        const matchedGroupMember =
      group && board
        ? group?.channels.find((m) => m.boardId === board.boardId && m.ch === ch)
        : undefined;
    const chLabel =
      matchedGroupMember && board
        ? `${matchedGroupMember.alias} · ${board.boardId}:CH${ch}`
        : multiBoardContext && board
          ? `${board.boardId} · CH${ch}`
          : `CH${ch}`;
    const envPrefix = multiBoardContext && board ? `${board.boardId} · ` : '';

    switch (paneId) {
      case 'v':
        return (
          <section
            class="chart-panel chart-panel--v"
            style={flexStyle}
            aria-label={`${chLabel} voltage chart`}
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">{chLabel} Voltage (V)</h2>
              </div>

              <div class="chart-panel-legend">
                {!isLive && (
                  <button type="button" class="btn-resume-live" onClick={onResumeLive}>
                    <IconRefresh size={12} />
                    <span>Resume Live</span>
                  </button>
                )}
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.vMeas ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.vMeas}
                  title={hiddenCurves.vMeas ? 'Show measured voltage curve' : 'Hide measured voltage curve'}
                  onClick={() => onToggleCurve('vMeas')}
                >
                  <span class="legend-swatch legend-swatch--v" />
                  Meas
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.vTarget ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.vTarget}
                  title={hiddenCurves.vTarget ? 'Show target voltage curve' : 'Hide target voltage curve'}
                  onClick={() => onToggleCurve('vTarget')}
                >
                  <span class="legend-swatch legend-swatch--target" />
                  Target
                </button>
                {renderYControl('v', 'V')}
              </div>
            </div>
            <div ref={vWrapRef} class="uplot-host" />
          </section>
        );

      case 'i':
        return (
          <section
            class="chart-panel chart-panel--i"
            style={flexStyle}
            aria-label={`${chLabel} current chart`}
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  {chLabel} {isHvBoard ? 'Leakage Current' : 'Current'} ({iUnit})
                </h2>
              </div>

              <div class="chart-panel-legend">
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.iAvg ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.iAvg}
                  title={hiddenCurves.iAvg ? 'Show average current curve' : 'Hide average current curve'}
                  onClick={() => onToggleCurve('iAvg')}
                >
                  <span class="legend-swatch legend-swatch--i" />
                  Avg
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle telemetry-num${hiddenCurves.iPeak ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.iPeak}
                  title={hiddenCurves.iPeak ? 'Show peak current envelope' : 'Hide peak current envelope'}
                  onClick={() => onToggleCurve('iPeak')}
                >
                  <span class="legend-swatch legend-swatch--peak" />
                  Peak <strong>{peakText}</strong>
                </button>
                {spikeCount > 0 && (
                  <span class="legend-spike-pill telemetry-num">
                    {spikeCount} {spikeCount === 1 ? 'Spike' : 'Spikes'}
                  </span>
                )}
                {renderYControl('i', iUnit)}
              </div>
            </div>
            <div ref={iWrapRef} class="uplot-host" />
          </section>
        );

      case 'boardEnv': {
        const isVp = envMoistureMode === 'vp';
        const moistLabel = isVp ? 'VP' : 'RH';
        const moistUnit = isVp ? 'hPa' : '%';
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="On-board environment sensor chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  {envPrefix}On-Board SHT31 (°C / {isVp ? 'VP hPa' : '%RH'})
                </h2>
                {showExtEnvEmptyNotice && extInfo.badge && (
                  <span
                    class="chart-env-inline-status telemetry-num"
                    title={`External BME280 is ${board?.extEnv.statusText || extInfo.badge} with no valid samples in active time window (select a wider window such as 7d to view earlier recordings)`}
                  >
                    <span>Ext BME280</span>
                    <EnvStatusPill badge={extInfo.badge} tone={extInfo.tone} />
                  </span>
                )}
              </div>
              <div class="chart-panel-legend telemetry-num">
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.boardTemp ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.boardTemp}
                  title={hiddenCurves.boardTemp ? 'Show on-board temperature curve' : 'Hide on-board temperature curve'}
                  onClick={() => onToggleCurve('boardTemp')}
                >
                  <span class="legend-swatch legend-swatch--temp" />
                  Temp
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.boardRh ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.boardRh}
                  title={
                    hiddenCurves.boardRh
                      ? `Show on-board ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                      : `Hide on-board ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                  }
                  onClick={() => onToggleCurve('boardRh')}
                >
                  <span class={`legend-swatch ${isVp ? 'legend-swatch--vp' : 'legend-swatch--rh'}`} />
                  {moistLabel}
                </button>
                <div class="env-moisture-seg" role="group" aria-label="Right axis moisture unit">
                  <button
                    type="button"
                    class={`env-moisture-btn${!isVp ? ' is-active' : ''}`}
                    aria-pressed={!isVp}
                    title="Display Relative Humidity (%RH) on right Y-axis"
                    onClick={() => onMoistureModeChange('rh')}
                  >
                    %RH
                  </button>
                  <button
                    type="button"
                    class={`env-moisture-btn${isVp ? ' is-active' : ''}`}
                    aria-pressed={isVp}
                    title="Display Water Vapor Partial Pressure e (hPa) on right Y-axis"
                    onClick={() => onMoistureModeChange('vp')}
                  >
                    VP
                  </button>
                </div>
                {renderYControl('boardEnv', '°C', moistUnit)}
              </div>
            </div>
            <div ref={boardEnvWrapRef} class="uplot-host" />
          </section>
        );
      }

      case 'extEnv': {
        const isVp = envMoistureMode === 'vp';
        const moistLabel = isVp ? 'VP' : 'RH';
        const moistUnit = isVp ? 'hPa' : '%';
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="External environment sensor chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">
                  {envPrefix}External BME280 (°C / {isVp ? 'VP hPa' : '%RH'})
                </h2>
                {extInfo.supported && extInfo.badge && (
                  <EnvStatusPill badge={extInfo.badge} tone={extInfo.tone} />
                )}
              </div>
              <div class="chart-panel-legend telemetry-num">
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.extTemp ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.extTemp}
                  title={hiddenCurves.extTemp ? 'Show external temperature curve' : 'Hide external temperature curve'}
                  onClick={() => onToggleCurve('extTemp')}
                >
                  <span class="legend-swatch legend-swatch--temp" />
                  Temp
                </button>
                <button
                  type="button"
                  class={`legend-item legend-toggle${hiddenCurves.extRh ? ' is-hidden' : ''}`}
                  aria-pressed={!hiddenCurves.extRh}
                  title={
                    hiddenCurves.extRh
                      ? `Show external ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                      : `Hide external ${isVp ? 'water vapor partial pressure' : 'humidity'} curve`
                  }
                  onClick={() => onToggleCurve('extRh')}
                >
                  <span class={`legend-swatch ${isVp ? 'legend-swatch--vp' : 'legend-swatch--rh'}`} />
                  {moistLabel}
                </button>
                <div class="env-moisture-seg" role="group" aria-label="Right axis moisture unit">
                  <button
                    type="button"
                    class={`env-moisture-btn${!isVp ? ' is-active' : ''}`}
                    aria-pressed={!isVp}
                    title="Display Relative Humidity (%RH) on right Y-axis"
                    onClick={() => onMoistureModeChange('rh')}
                  >
                    %RH
                  </button>
                  <button
                    type="button"
                    class={`env-moisture-btn${isVp ? ' is-active' : ''}`}
                    aria-pressed={isVp}
                    title="Display Water Vapor Partial Pressure e (hPa) on right Y-axis"
                    onClick={() => onMoistureModeChange('vp')}
                  >
                    VP
                  </button>
                </div>
                {renderYControl('extEnv', '°C', moistUnit)}
              </div>
            </div>
            <div ref={extEnvWrapRef} class="uplot-host" />
          </section>
        );
      }

      case 'extPress':
        return (
          <section
            class="chart-panel chart-panel--env"
            style={flexStyle}
            aria-label="External barometric pressure chart"
          >
            <div class="chart-panel-head">
              <div class="chart-panel-title">
                <h2 class="plot-heading">{envPrefix}External Pressure (hPa)</h2>
              </div>
              <div class="chart-panel-legend telemetry-num">
                <span class="legend-item">
                  <span class="legend-swatch legend-swatch--hpa" />
                  hPa
                </span>
                {renderYControl('extPress', 'hPa')}
              </div>
            </div>
            <div ref={extPressWrapRef} class="uplot-host" />
          </section>
        );
    }
  }
