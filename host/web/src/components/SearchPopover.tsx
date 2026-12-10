// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { useEffect, useRef, useState } from 'preact/hooks';
import {
  activeBoard,
  jumpToRange,
  searchHistory,
  searchOpen,
  selectedChannel,
} from '../store';
import {
  formatCurrentValue,
  formatDateTimeShort,
  formatDurationMs,
  pickCurrentUnit,
} from '../format';
import { IconClose, IconSearch } from '../icons';
import type { SearchEpisode } from '../types';

const KINDS = [
  { id: 'all', label: 'All' },
  { id: 'spike', label: 'Spikes' },
  { id: 'fault', label: 'Faults' },
  { id: 'tracking', label: 'Tracking' },
  { id: 'event', label: 'Events' },
] as const;

export function SearchPopover() {
  const isOpen = searchOpen.value;
  const board = activeBoard.value;
  const ch = selectedChannel.value;

  const [kind, setKind] = useState<string>('all');
  const [query, setQuery] = useState<string>('');
  const [iThreshInput, setIThreshInput] = useState<string>('5');
  const [results, setResults] = useState<SearchEpisode[]>([]);
  const [loading, setLoading] = useState<boolean>(false);
  const inputRef = useRef<HTMLInputElement>(null);

  const unitExp = board?.system.currentUnitExp ?? -10;
  const unitSpec = pickCurrentUnit(unitExp);

  const runSearch = async () => {
    setLoading(true);
    try {
      const threshVal = Number.parseFloat(iThreshInput);
      // Convert physical unit value back to raw LSB via unitSpec.scale & 10^unitExp
      let iThresholdRaw: number | undefined;
      if (Number.isFinite(threshVal) && threshVal > 0) {
        const amps = threshVal / unitSpec.scale;
        iThresholdRaw = Math.max(1, Math.round(amps / Math.pow(10, unitExp)));
      }
      const now = Date.now();
      const eps = await searchHistory({
        board: board?.boardId,
        ch,
        kind,
        iThresholdRaw,
        q: query,
        fromMs: now - 7 * 24 * 3600 * 1000,
        toMs: now,
        limit: 50,
      });
      setResults(eps);
    } catch {
      setResults([]);
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    if (isOpen) {
      window.setTimeout(() => inputRef.current?.focus(), 20);
      void runSearch();
    }
  }, [isOpen, kind, board?.boardId, ch]);

  if (!isOpen) return null;

  return (
    <div
      id="psb-search-popover"
      class="search-popover"
      role="region"
      aria-label="Search and locate telemetry anomalies"
    >
      <div class="search-pop-head">
        <div class="search-pop-input-wrap">
          <IconSearch size={14} class="search-trigger-icon" />
          <input
            ref={inputRef}
            type="search"
            name="anomaly_filter_q"
            autocomplete="off"
            class="search-pop-input"
            placeholder="Filter event text or summary…"
            aria-label="Filter anomalies and events"
            value={query}
            onInput={(e) => setQuery((e.currentTarget as HTMLInputElement).value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter') void runSearch();
            }}
          />
        </div>
        <button
          type="button"
          class="icon-btn icon-btn--sm"
          aria-label="Close search panel"
          onClick={() => {
            searchOpen.value = false;
          }}
        >
          <IconClose size={14} />
        </button>
      </div>

      <div class="search-pop-filters">
        <div class="chip-row" role="group" aria-label="Anomaly category">
          {KINDS.map((k) => (
            <button
              key={k.id}
              type="button"
              class={`filter-chip${kind === k.id ? ' is-active' : ''}`}
              aria-pressed={kind === k.id}
              onClick={() => setKind(k.id)}
            >
              {k.label}
            </button>
          ))}
        </div>

        <label class="thresh-field">
          <span>I &gt;</span>
          <input
            type="number"
            name="anomaly_i_threshold"
            inputMode="decimal"
            autocomplete="off"
            step="0.5"
            min="0"
            class="thresh-input telemetry-num"
            value={iThreshInput}
            onInput={(e) => setIThreshInput((e.currentTarget as HTMLInputElement).value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter') void runSearch();
            }}
          />
          <span>{unitSpec.unit}</span>
          <button
            type="button"
            class="btn-mini"
            onClick={() => void runSearch()}
          >
            Find
          </button>
        </label>
      </div>

      <div class="search-pop-results">
        {loading ? (
          <div class="search-empty">Searching 7-day SQLite history…</div>
        ) : results.length === 0 ? (
          <div class="search-empty">No matching episodes found in the last 7 days.</div>
        ) : (
          results.map((ep, idx) => (
            <button
              key={`${ep.kind}-${ep.startMs}-${idx}`}
              type="button"
              class={`episode-item episode-item--${ep.kind}`}
              onClick={() => {
                jumpToRange(ep.boardId || board?.boardId || '', ep.ch >= 0 ? ep.ch : ch, ep.startMs, ep.endMs);
              }}
            >
              <div class="episode-top">
                <span class="episode-title">
                  {ep.kind.toUpperCase()}
                  {ep.ch >= 0 ? ` · CH${ep.ch}` : ep.boardId ? ` · ${ep.boardId}` : ''}
                </span>
                <span class="episode-time telemetry-num">{formatDateTimeShort(ep.startMs)}</span>
              </div>
              <div class="episode-desc">
                {ep.summary ||
                  `Peak ${formatCurrentValue(ep.peakIA, unitExp)} (${formatDurationMs(ep.durationMs)})`}
              </div>
            </button>
          ))
        )}
      </div>
    </div>
  );
}
