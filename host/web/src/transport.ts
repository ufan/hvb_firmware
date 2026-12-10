// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import type { HvCloseBlockedState, ServiceEvent, SnapshotResponse } from './types';

export interface DesktopInvokeRequest {
  method: string;
  url: string;
  headers?: Record<string, string>;
  body?: string;
}

export interface DesktopInvokeResponse {
  status: number;
  contentType: string;
  body: string;
  isBase64?: boolean;
}

export interface DesktopPushMessage {
  event: string;
  data: unknown;
}

declare global {
  interface Window {
    psbInvoke?: (req: DesktopInvokeRequest) => Promise<DesktopInvokeResponse>;
    __psbOnPush?: (msg: DesktopPushMessage) => void;
  }
}

export interface ApiError extends Error {
  status: number;
  data?: unknown;
}

export interface LiveEventHandlers {
  onOpen?: () => void;
  onError?: () => void;
  onSnapshot: (data: SnapshotResponse) => void;
  onServiceEvent: (data: ServiceEvent) => void;
  onHvCloseBlocked?: (data: HvCloseBlockedState) => void;
}

const API_KEY_STORAGE_KEY = 'psb-api-key';
const LEASE_ID_STORAGE_KEY = 'psb-lease-id';
const PARTICIPANT_ID_STORAGE_KEY = 'psb-participant-id';

let memoryApiKey = '';
let memoryLeaseId = '';
let memoryParticipantId = '';

export function isDesktopShell(): boolean {
  return typeof (window as unknown as { psbInvoke?: unknown }).psbInvoke === 'function';
}

export function getApiKey(): string {
  if (memoryApiKey) return memoryApiKey;
  try {
    const fromLocal = localStorage.getItem(API_KEY_STORAGE_KEY);
    if (fromLocal) {
      memoryApiKey = fromLocal;
      return fromLocal;
    }
  } catch {
    // ignore storage errors
  }
  try {
    const fromSession = sessionStorage.getItem(API_KEY_STORAGE_KEY);
    if (fromSession) {
      memoryApiKey = fromSession;
      return fromSession;
    }
  } catch {
    // ignore storage errors
  }
  return '';
}

export function setApiKey(key: string): void {
  const trimmed = key.trim();
  memoryApiKey = trimmed;
  try {
    if (trimmed) {
      localStorage.setItem(API_KEY_STORAGE_KEY, trimmed);
    } else {
      localStorage.removeItem(API_KEY_STORAGE_KEY);
    }
  } catch {
    // ignore storage errors
  }
  try {
    if (!trimmed) {
      sessionStorage.removeItem(API_KEY_STORAGE_KEY);
    }
  } catch {
    // ignore storage errors
  }
}

export function getLeaseId(): string {
  if (memoryLeaseId) return memoryLeaseId;
  try {
    const stored = sessionStorage.getItem(LEASE_ID_STORAGE_KEY);
    if (stored) {
      memoryLeaseId = stored;
      return stored;
    }
  } catch {
    // ignore storage errors
  }
  return '';
}

export function setLeaseId(leaseId: string): void {
  const clean = leaseId.trim();
  memoryLeaseId = clean;
  try {
    if (clean) {
      sessionStorage.setItem(LEASE_ID_STORAGE_KEY, clean);
    } else {
      sessionStorage.removeItem(LEASE_ID_STORAGE_KEY);
    }
  } catch {
    // ignore storage errors
  }
}

export function getParticipantId(): string {
  if (memoryParticipantId) return memoryParticipantId;
  try {
    const existing = sessionStorage.getItem(PARTICIPANT_ID_STORAGE_KEY);
    if (existing) {
      memoryParticipantId = existing;
      return existing;
    }
  } catch {
    // ignore storage errors
  }
  const generated = `tab-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 8)}`;
  memoryParticipantId = generated;
  try {
    sessionStorage.setItem(PARTICIPANT_ID_STORAGE_KEY, generated);
  } catch {
    // ignore storage errors
  }
  return generated;
}

function makeApiError(message: string, status: number, data?: unknown): ApiError {
  const err = new Error(message) as ApiError;
  err.name = 'ApiError';
  err.status = status;
  if (data !== undefined) {
    err.data = data;
  }
  return err;
}

function setHeaderCaseInsensitive(target: Record<string, string>, key: string, value: string): void {
  const lower = key.toLowerCase();
  for (const existing of Object.keys(target)) {
    if (existing.toLowerCase() === lower) {
      delete target[existing];
    }
  }
  target[key] = value;
}

function hasHeaderCaseInsensitive(target: Record<string, string>, key: string): boolean {
  const lower = key.toLowerCase();
  return Object.keys(target).some((k) => k.toLowerCase() === lower);
}

export function buildAuthHeaders(extra?: HeadersInit): Record<string, string> {
  const headers: Record<string, string> = {};
  const apiKey = getApiKey();
  const leaseId = getLeaseId();
  const participantId = getParticipantId();

  if (apiKey) headers['x-psb-api-key'] = apiKey;
  if (leaseId) headers['x-psb-lease-id'] = leaseId;
  if (participantId) headers['x-psb-participant-id'] = participantId;

  if (extra) {
    if (extra instanceof Headers) {
      extra.forEach((v, k) => setHeaderCaseInsensitive(headers, k, v));
    } else if (Array.isArray(extra)) {
      for (const [k, v] of extra) {
        setHeaderCaseInsensitive(headers, k, v);
      }
    } else {
      for (const [k, v] of Object.entries(extra)) {
        if (v !== undefined) {
          setHeaderCaseInsensitive(headers, k, v);
        }
      }
    }
  }
  return headers;
}

function base64ToUint8Array(base64: string): Uint8Array<ArrayBuffer> {
  const binary = atob(base64);
  const buffer = new ArrayBuffer(binary.length);
  const bytes = new Uint8Array(buffer);
  for (let i = 0; i < binary.length; i++) {
    bytes[i] = binary.charCodeAt(i);
  }
  return bytes;
}

function decodeDesktopText(resp: DesktopInvokeResponse): string {
  if (!resp.body) return '';
  if (resp.isBase64) {
    return new TextDecoder('utf-8').decode(base64ToUint8Array(resp.body));
  }
  return resp.body;
}

function parseJsonSafe(rawText: string): unknown {
  if (!rawText || !rawText.trim()) return {};
  try {
    return JSON.parse(rawText);
  } catch {
    return null;
  }
}

function extractErrorMessage(data: unknown, rawText: string, status: number): string {
  if (data && typeof data === 'object') {
    const obj = data as { error?: unknown; message?: unknown };
    if (typeof obj.error === 'string' && obj.error.trim()) return obj.error;
    if (typeof obj.message === 'string' && obj.message.trim()) return obj.message;
  }
  if (rawText && rawText.trim() && rawText.trim().length < 240) {
    return rawText.trim();
  }
  return `HTTP ${status}`;
}

export async function apiRequest<T>(
  method: string,
  url: string,
  body?: unknown,
  extraHeaders?: HeadersInit,
): Promise<T> {
  const upperMethod = method.toUpperCase();
  const headers = buildAuthHeaders(extraHeaders);

  let bodyStr: string | undefined;
  if (body !== undefined && body !== null) {
    if (typeof body === 'string') {
      bodyStr = body;
    } else {
      bodyStr = JSON.stringify(body);
    }
    if (!hasHeaderCaseInsensitive(headers, 'content-type')) {
      headers['Content-Type'] = 'application/json';
    }
  }

  if (isDesktopShell()) {
    const resp = await window.psbInvoke!({
      method: upperMethod,
      url,
      headers,
      body: bodyStr,
    });
    const rawText = decodeDesktopText(resp);
    const parsed = parseJsonSafe(rawText);
    if (resp.status >= 400) {
      throw makeApiError(extractErrorMessage(parsed, rawText, resp.status), resp.status, parsed);
    }
    if (parsed === null) {
      throw makeApiError(`Invalid JSON response from ${url}`, resp.status || 500);
    }
    return parsed as T;
  }

  const resp = await fetch(url, {
    method: upperMethod,
    headers,
    body: bodyStr,
  });
  const rawText = await resp.text();
  const parsed = parseJsonSafe(rawText);
  if (!resp.ok) {
    throw makeApiError(extractErrorMessage(parsed, rawText, resp.status), resp.status, parsed);
  }
  if (parsed === null) {
    throw makeApiError(`Invalid JSON response from ${url}`, resp.status || 500);
  }
  return parsed as T;
}

export function fetchJson<T>(url: string, init?: RequestInit): Promise<T> {
  const method = init?.method ?? 'GET';
  return apiRequest<T>(method, url, init?.body, init?.headers);
}

function parsePushData(data: unknown): unknown {
  if (typeof data === 'string') {
    try {
      return JSON.parse(data);
    } catch {
      return data;
    }
  }
  return data;
}

export function subscribeLiveEvents(handlers: LiveEventHandlers): () => void {
  if (isDesktopShell()) {
    const pushHandler = (msg: DesktopPushMessage) => {
      if (!msg || typeof msg.event !== 'string') return;
      const payload = parsePushData(msg.data);
      if (msg.event === 'snapshot' && payload && typeof payload === 'object') {
        handlers.onSnapshot(payload as SnapshotResponse);
      } else if (msg.event === 'service_event' && payload && typeof payload === 'object') {
        handlers.onServiceEvent(payload as ServiceEvent);
      } else if (msg.event === 'hv_close_blocked') {
        const blocked =
          payload && typeof payload === 'object' ? (payload as HvCloseBlockedState) : {};
        handlers.onHvCloseBlocked?.(blocked);
      }
    };
    window.__psbOnPush = pushHandler;
    handlers.onOpen?.();

    return () => {
      if (window.__psbOnPush === pushHandler) {
        delete window.__psbOnPush;
      }
    };
  }

  const key = getApiKey();
  const streamUrl = `/api/live/stream${key ? `?api_key=${encodeURIComponent(key)}` : ''}`;
  const es = new EventSource(streamUrl);
  let closed = false;

  es.onopen = () => {
    if (!closed) handlers.onOpen?.();
  };
  es.addEventListener('snapshot', (ev: MessageEvent) => {
    if (closed) return;
    try {
      handlers.onSnapshot(JSON.parse(ev.data) as SnapshotResponse);
    } catch {
      // ignore malformed frame
    }
  });
  es.addEventListener('service_event', (ev: MessageEvent) => {
    if (closed) return;
    try {
      handlers.onServiceEvent(JSON.parse(ev.data) as ServiceEvent);
    } catch {
      // ignore malformed frame
    }
  });
  es.addEventListener('hv_close_blocked', (ev: MessageEvent) => {
    if (closed) return;
    try {
      const parsed = ev.data ? (JSON.parse(ev.data) as HvCloseBlockedState) : {};
      handlers.onHvCloseBlocked?.(parsed);
    } catch {
      handlers.onHvCloseBlocked?.({});
    }
  });
  es.onerror = () => {
    if (!closed) handlers.onError?.();
  };

  return () => {
    closed = true;
    es.close();
  };
}

function parseFilenameFromDisposition(header: string | null): string | null {
  if (!header) return null;
  const quoted = header.match(/filename="([^"]+)"/i);
  if (quoted && quoted[1]) return quoted[1];
  const bare = header.match(/filename=([^;\s]+)/i);
  if (bare && bare[1]) return bare[1];
  return null;
}

function triggerBlobDownload(blob: Blob, filename: string): void {
  const objectUrl = URL.createObjectURL(blob);
  try {
    const a = document.createElement('a');
    a.href = objectUrl;
    a.download = filename;
    a.style.display = 'none';
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
  } finally {
    window.setTimeout(() => URL.revokeObjectURL(objectUrl), 1000);
  }
}

async function fetchExportBlob(
  url: string,
  suggestedFilename: string,
): Promise<{ blob: Blob; filename: string }> {
  const headers = buildAuthHeaders();

  if (isDesktopShell()) {
    const resp = await window.psbInvoke!({
      method: 'GET',
      url,
      headers,
    });
    if (resp.status >= 400) {
      const errText = decodeDesktopText(resp);
      const parsed = parseJsonSafe(errText);
      throw makeApiError(extractErrorMessage(parsed, errText, resp.status), resp.status, parsed);
    }
    const contentType = resp.contentType || 'application/octet-stream';
    const blob = resp.isBase64
      ? new Blob([base64ToUint8Array(resp.body)], { type: contentType })
      : new Blob([resp.body ?? ''], { type: contentType });
    return { blob, filename: suggestedFilename };
  }

  const resp = await fetch(url, {
    method: 'GET',
    headers,
  });
  if (!resp.ok) {
    const errText = await resp.text();
    const parsed = parseJsonSafe(errText);
    throw makeApiError(extractErrorMessage(parsed, errText, resp.status), resp.status, parsed);
  }
  const filename =
    parseFilenameFromDisposition(resp.headers.get('content-disposition')) || suggestedFilename;
  const blob = await resp.blob();
  return { blob, filename };
}

export async function downloadExport(url: string, suggestedFilename: string): Promise<void> {
  const { blob, filename } = await fetchExportBlob(url, suggestedFilename);
  triggerBlobDownload(blob, filename);
}

export async function openTextEndpoint(url: string, suggestedFilename: string): Promise<void> {
  const { blob, filename } = await fetchExportBlob(url, suggestedFilename);
  if (!isDesktopShell()) {
    const objectUrl = URL.createObjectURL(blob);
    const opened = window.open(objectUrl, '_blank', 'noopener,noreferrer');
    if (opened) {
      window.setTimeout(() => URL.revokeObjectURL(objectUrl), 60_000);
      return;
    }
    URL.revokeObjectURL(objectUrl);
  }
  triggerBlobDownload(blob, filename);
}

export function sendUnloadBeacon(url: string, body: unknown): void {
  if (isDesktopShell()) return;
  const headers = buildAuthHeaders({ 'Content-Type': 'application/json' });
  const payload = JSON.stringify(body);
  try {
    void fetch(url, {
      method: 'POST',
      keepalive: true,
      headers,
      body: payload,
    }).catch(() => {});
  } catch {
    if (typeof navigator !== 'undefined' && typeof navigator.sendBeacon === 'function') {
      const key = getApiKey();
      const targetUrl = key ? `${url}?api_key=${encodeURIComponent(key)}` : url;
      navigator.sendBeacon(targetUrl, new Blob([payload], { type: 'application/json' }));
    }
  }
}

export async function confirmDesktopClose(payload?: {
  immediate?: boolean;
  force?: boolean;
}): Promise<void> {
  if (!isDesktopShell()) return;
  const body = JSON.stringify(payload ?? {});
  const headers = { 'Content-Type': 'application/json' };
  const primary = await window.psbInvoke!({
    method: 'POST',
    url: '/__desktop/close-confirmed',
    headers,
    body,
  });
  if (primary.status === 404) {
    const fallback = await window.psbInvoke!({
      method: 'POST',
      url: '/__desktop/force-close',
      headers,
      body,
    });
    if (fallback.status >= 400) {
      const rawText = decodeDesktopText(fallback);
      const parsed = parseJsonSafe(rawText);
      throw makeApiError(
        extractErrorMessage(parsed, rawText, fallback.status),
        fallback.status,
        parsed,
      );
    }
    return;
  }
  if (primary.status >= 400) {
    const rawText = decodeDesktopText(primary);
    const parsed = parseJsonSafe(rawText);
    throw makeApiError(extractErrorMessage(parsed, rawText, primary.status), primary.status, parsed);
  }
}
