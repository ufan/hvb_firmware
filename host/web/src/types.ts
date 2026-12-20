// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

export interface InfluxStatus {
  enabled: boolean;
  connected: boolean;
  pushedRows: number;
  lagRows: number;
  lastPushMs: number;
  lastError: string;
}

export interface InfluxConfig {
  editable: boolean;
  enabled: boolean;
  url: string;
  org: string;
  bucket: string;
  hasToken: boolean;
  batchSize: number;
  intervalMs: number;
  requestTimeoutSec: number;
  configPath: string;
}

export interface InfluxConfigResponse {
  ok: boolean;
  config: InfluxConfig;
  status: InfluxStatus;
}

export interface InfluxConfigUpdateRequest {
  enabled: boolean;
  url: string;
  org: string;
  bucket: string;
  token?: string;
  clearToken?: boolean;
  batchSize: number;
  intervalMs: number;
  requestTimeoutSec: number;
  persist?: boolean;
}

export interface RetentionStatus {
  rawRetentionDays: number;
  rollupRetentionDays: number;
  lastPruneMs: number;
  lastDeletedRows: number;
}

export interface HealthResponse {
  ok: boolean;
  status: string;
  uptimeMs: number;
  boardsOnline: number;
  boardsTotal: number;
  sampleCount: number;
  dbSizeBytes: number;
  influx: InfluxStatus;
  retention?: RetentionStatus;
}

export interface BoardSystemInfo {
  protoMajor: number;
  protoMinor: number;
  variantId: number;
  variantName: string;
  hwRevision: number;
  hwRevisionLabel: string;
  sysCapFlags: number;
  supportedChannels: number;
  activeChMask: number;
  boardTempC: number;
  boardTempRaw: number;
  boardHumidityPct: number;
  boardHumidityRaw: number;
  uptimeSec: number;
  fwVersion: number;
  activeOpMode: string;
  sysStatus: number;
  faultCause: number;
  voltageUnitExp?: number;
  currentUnitExp: number;
}

export interface ExtEnvInfo {
  supported: boolean;
  valid: boolean;
  status: number;
  statusText: string;
  pollIntervalSec: number;
  temperatureRaw: number;
  humidityRaw: number;
  pressureRaw: number;
  temperatureC: number | null;
  humidityPct: number | null;
  pressureHpa: number | null;
}

export interface SystemConfigInfo {
  operatingMode: string;
  startupChannelPolicy: number;
  slaveAddr: number;
  baudRateCode: number;
  extEnvPollIntervalSec: number;
}

export interface ChannelConfigInfo {
  configuredTargetVRaw: number;
  outputEnabledCfg: number;
  rampUpStepRaw: number;
  rampUpStepV?: number;
  rampUpInterval: number;
  rampDownStepRaw: number;
  rampDownStepV?: number;
  rampDownInterval: number;
  recoveryPolicy: string;
  autoRetryDelay: number;
  autoRetryMaxCount: number;
  autoRetryWindow: number;
  currentSafeBandPct: number;
  iProtMode: string;
  iProtOutputAction: string;
  iLimitThresholdRaw: number;
  iLimitThresholdA: number;
  derateStepRaw: number;
  derateStepV?: number;
}

export interface ChannelCalibrationInfo {
  outCalK: number;
  outCalKExp: number;
  outCalB: number;
  measVCalK: number;
  measVCalKExp: number;
  measVCalB: number;
  measICalK: number;
  measICalKExp: number;
  measICalB: number;
}

export interface ChannelSnapshot {
  ch: number;
  name: string;
  online: boolean;
  capabilityFlags: number;
  isOn: boolean;
  voltageV: number;
  voltageRaw: number;
  currentA: number;
  currentRaw: number;
  targetVoltageV: number;
  targetVoltageRaw: number;
  opTargetVoltageV: number;
  opTargetVoltageRaw: number;
  status: number;
  activeFault: number;
  faultHistory: number;
  lastProtOutputAction: number;
  retryCount: number;
  cooldownSec: number;
  lastFaultTimestamp: number;
  rawAdcVoltage: number;
  rawAdcCurrent: number;
  config: ChannelConfigInfo;
  calibration: ChannelCalibrationInfo;
}

export interface BoardSnapshot {
  boardId: string;
  busName?: string;
  channelAliases?: string[];
  port: string;
  baudRate: number;
  slaveId: number;
  state: 'offline' | 'connecting' | 'online';
  lastError: string;
  system: BoardSystemInfo;
  extEnv: ExtEnvInfo;
  systemConfig: SystemConfigInfo;
  channels: ChannelSnapshot[];
}

export interface TopologyBoardConfig {
  boardId: string;
  slaveId: number;
  channelAliases: string[];
}

export interface TopologyBus {
  name: string;
  port: string;
  baudRate: number;
  boardIds?: string[];
  boards?: TopologyBoardConfig[];
}

export interface TopologyGroupChannel {
  groupChannelId?: string;
  alias: string;
  boardId: string;
  ch: number;
}

export interface TopologyGroup {
  groupId: string;
  channels: TopologyGroupChannel[];
}

export interface SnapshotResponse {
  ok: boolean;
  tsMs: number;
  serviceInstanceId: string;
  topologyPath?: string;
  topologyRevision: number;
  eventSequence: number;
  influx: InfluxStatus;
  boards: BoardSnapshot[];
  buses?: TopologyBus[];
  groups: TopologyGroup[];
}

export interface SerialPortInfo {
  port: string;
  inUse: boolean;
  busName: string;
  baudRate: number;
}

export interface SerialPortsResponse {
  ok: boolean;
  ports: SerialPortInfo[];
  baudRates: number[];
}

export interface DiscoveredBoard {
  slaveId: number;
  variantId: number;
  variantName: string;
  hwRevision: number;
  hwRevisionLabel: string;
  fwVersion: number;
  supportedChannels: number;
}

export interface SerialScanResponse {
  ok: boolean;
  discovered: DiscoveredBoard[];
}

export interface TopologyResponse {
  ok: boolean;
  topologyPath: string;
  revision: number;
  buses: TopologyBus[];
  groups: TopologyGroup[];
}

export interface SeriesPoint {
  tsMs: number;
  sampleCount: number;
  vMin: number;
  vMax: number;
  vAvg: number;
  targetV: number;
  iMinA: number;
  iMaxA: number;
  iAvgA: number;
  statusOr: number;
  faultOr: number;
}

export interface EnvPoint {
  tsMs: number;
  boardTempC: number;
  boardRhPct: number;
  extTempC: number | null;
  extRhPct: number | null;
  extPressHpa: number | null;
  extStatus: number;
}

export interface SeriesResponse {
  ok: boolean;
  boardId: string;
  ch: number;
  tier: 'raw' | 'rollup_1m';
  voltageUnitExp?: number;
  currentUnitExp: number;
  points: SeriesPoint[];
  env: EnvPoint[];
}

export interface HistogramBin {
  lo: number;
  hi: number;
  count: number;
}

export interface AxisHistogram {
  sampleCount: number;
  mean: number;
  stddev: number;
  min: number;
  max: number;
  p99: number;
  bins: HistogramBin[];
}

export interface HistogramResponse {
  ok: boolean;
  boardId: string;
  ch: number;
  voltageUnitExp?: number;
  currentUnitExp: number;
  voltage: AxisHistogram;
  current: AxisHistogram;
}

export interface SearchEpisode {
  kind: string;
  boardId: string;
  ch: number;
  startMs: number;
  endMs: number;
  durationMs: number;
  sampleCount: number;
  peakIA: number;
  peakV: number;
  maxVErrV: number;
  statusOr: number;
  faultOr: number;
  summary: string;
}

export interface SearchResponse {
  ok: boolean;
  episodes: SearchEpisode[];
}

export interface ServiceEvent {
  eventId?: number;
  sequence: number;
  tsMs: number;
  kind: number;
  source: string;
  text: string;
}

export interface EventsResponse {
  ok: boolean;
  events: ServiceEvent[];
}

export interface CommandResponse {
  ok: boolean;
  status?: string;
  accepted?: boolean;
  completed?: boolean;
  message?: string;
  error?: string;
}

export type TimePreset = '5m' | '1h' | '6h' | '24h' | '7d' | 'custom';
export type UiMode = 'operation' | 'expert' | 'connections';
export type BottomPanel = 'none' | 'histograms' | 'anomalies' | 'debug';
export type ThemeMode = 'dark' | 'light';
export type PlotDeckMode = 'single' | 'compare';
export type CompareLayout = 'by-channel' | 'by-metric';

export interface CompareMetricsConfig {
  v: boolean;
  i: boolean;
  temp: boolean;
  rh: boolean;
  vp: boolean;
  press: boolean;
}

export interface ChannelRef {
  boardId: string;
  ch: number;
}

export type ActiveScope =
  | { kind: 'board'; boardId: string }
  | { kind: 'group'; groupId: string };

export interface SafetyConfirmationRequest {
  action: 'enable' | 'set_target' | 'enable_all';
  boardId: string;
  boardLabel: string;
  ch: number;
  chName: string;
  currentV: number;
  targetV: number;
  ocpLimitText: string;
  ocpMode: string;
  scopeLabel?: string;
  targets?: Array<{
    boardId: string;
    ch: number;
    alias?: string;
    currentV: number;
    targetV: number;
    limitText: string;
  }>;
  onConfirm: () => Promise<void>;
}

export interface OperatorIdentity {
  id: string;
  displayName: string;
  credentialType: 'individual' | 'shared' | string;
  roles: string[];
}

export interface WriteLeaseState {
  ok?: boolean;
  error?: string;
  held: boolean;
  leaseId: string;
  ownerId: string;
  ownerDisplayName: string;
  credentialType: string;
  scope: string;
  participantCount: number;
  forceAcquired: boolean;
  expiresAtUnixMs: number;
  ttlMs: number;
}

export interface AuthStatus {
  ok?: boolean;
  authRequired: boolean;
  authenticated: boolean;
  allowWrites: boolean;
  allowSharedWriteLease: boolean;
  canRead: boolean;
  canWrite: boolean;
  canForceLease: boolean;
  operator: OperatorIdentity | null;
  lease?: WriteLeaseState | null;
}

export interface BootstrapResponse extends SnapshotResponse {
  auth: AuthStatus;
  lease: WriteLeaseState;
}

export interface HvCloseBlockedChannel {
  boardId: string;
  ch: number;
  alias?: string;
  voltageV?: number;
  currentA?: number;
  offline?: boolean;
}

export interface HvCloseBlockedState {
  message?: string;
  activeCount?: number;
  channels?: HvCloseBlockedChannel[];
}
