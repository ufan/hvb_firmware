// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import {
  isFixedRange,
  type EnvMoistureMode,
  type PlotPaneId,
  type YAxisRanges,
} from './chart_series';

export interface YAxisRangeControlProps {
  paneId: PlotPaneId;
  unit1: string;
  unit2?: string;
  envMoistureMode: EnvMoistureMode;
  yRanges: YAxisRanges;
  editingYPane: PlotPaneId | null;
  yDraftMin: string;
  yDraftMax: string;
  yDraftMin2: string;
  yDraftMax2: string;
  onOpenEditor: (paneId: PlotPaneId) => void;
  onCloseEditor: () => void;
  onApplyEditor: (paneId: PlotPaneId) => void;
  onResetPane: (paneId: PlotPaneId) => void;
  onDraftMinChange: (v: string) => void;
  onDraftMaxChange: (v: string) => void;
  onDraftMin2Change: (v: string) => void;
  onDraftMax2Change: (v: string) => void;
}

export function YAxisRangeControl(props: YAxisRangeControlProps) {
  const {
    paneId,
    unit1,
    unit2,
    envMoistureMode,
    yRanges,
    editingYPane,
    yDraftMin,
    yDraftMax,
    yDraftMin2,
    yDraftMax2,
    onOpenEditor,
    onCloseEditor,
    onApplyEditor,
    onResetPane,
    onDraftMinChange,
    onDraftMaxChange,
    onDraftMin2Change,
    onDraftMax2Change,
  } = props;

  const isDual = paneId === 'boardEnv' || paneId === 'extEnv';
  const isVp = isDual && envMoistureMode === 'vp';
  const r1 =
    paneId === 'v'
      ? yRanges.v
      : paneId === 'i'
        ? yRanges.i
        : paneId === 'boardEnv'
          ? yRanges.boardTemp
          : paneId === 'extEnv'
            ? yRanges.extTemp
            : yRanges.extPress;
  const r2 =
    paneId === 'boardEnv'
      ? isVp
        ? yRanges.boardVp
        : yRanges.boardRh
      : paneId === 'extEnv'
        ? isVp
          ? yRanges.extVp
          : yRanges.extRh
        : undefined;
  const fixed1 = isFixedRange(r1);
  const fixed2 = isFixedRange(r2);
  const anyFixed = fixed1 || fixed2;
  const rightSuffix = isVp ? ' hPa' : '%';

  const pillText = !anyFixed
    ? 'Y: Auto'
    : isDual
      ? `Y: ${fixed1 ? `${r1.min}–${r1.max}°` : 'Auto'} / ${fixed2 ? `${r2.min}–${r2.max}${rightSuffix}` : 'Auto'}`
      : `Y: ${r1!.min}–${r1!.max}`;

  return (
    <div class="yaxis-ctrl">
      <button
        type="button"
        class={`yaxis-pill telemetry-num${anyFixed ? ' is-fixed' : ''}${editingYPane === paneId ? ' is-open' : ''}`}
        aria-expanded={editingYPane === paneId}
        title="Configure fixed Y-axis range or reset to Auto"
        onClick={() => onOpenEditor(paneId)}
      >
        {pillText}
      </button>

      {editingYPane === paneId && (
        <div class="yaxis-popover" role="dialog" aria-label="Configure Y-axis range">
          <div class="yaxis-pop-row">
            <span class="yaxis-pop-label">{isDual ? `T (${unit1})` : unit1}</span>
            <input
              type="number"
              step="any"
              placeholder="Min"
              class="yaxis-input telemetry-num"
              value={yDraftMin}
              onInput={(e) => onDraftMinChange((e.currentTarget as HTMLInputElement).value)}
              onKeyDown={(e) => {
                if (e.key === 'Enter') onApplyEditor(paneId);
                if (e.key === 'Escape') onCloseEditor();
              }}
            />
            <span class="yaxis-dash">–</span>
            <input
              type="number"
              step="any"
              placeholder="Max"
              class="yaxis-input telemetry-num"
              value={yDraftMax}
              onInput={(e) => onDraftMaxChange((e.currentTarget as HTMLInputElement).value)}
              onKeyDown={(e) => {
                if (e.key === 'Enter') onApplyEditor(paneId);
                if (e.key === 'Escape') onCloseEditor();
              }}
            />
          </div>

          {isDual && (
            <div class="yaxis-pop-row">
              <span class="yaxis-pop-label">{isVp ? `VP (${unit2})` : `RH (${unit2})`}</span>
              <input
                type="number"
                step="any"
                placeholder="Min"
                class="yaxis-input telemetry-num"
                value={yDraftMin2}
                onInput={(e) => onDraftMin2Change((e.currentTarget as HTMLInputElement).value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter') onApplyEditor(paneId);
                  if (e.key === 'Escape') onCloseEditor();
                }}
              />
              <span class="yaxis-dash">–</span>
              <input
                type="number"
                step="any"
                placeholder="Max"
                class="yaxis-input telemetry-num"
                value={yDraftMax2}
                onInput={(e) => onDraftMax2Change((e.currentTarget as HTMLInputElement).value)}
                onKeyDown={(e) => {
                  if (e.key === 'Enter') onApplyEditor(paneId);
                  if (e.key === 'Escape') onCloseEditor();
                }}
              />
            </div>
          )}

          <div class="yaxis-pop-actions">
            <button type="button" class="btn-mini" onClick={() => onResetPane(paneId)}>
              Auto
            </button>
            <button type="button" class="btn-apply is-primary" onClick={() => onApplyEditor(paneId)}>
              Apply
            </button>
          </div>
        </div>
      )}
    </div>
  );
}
