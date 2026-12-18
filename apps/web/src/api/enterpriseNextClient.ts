import { request } from './client';
import type { AuthUser } from '../types/api';

export interface ERModelTableDef {
  schema?: string;
  name: string;
  comment?: string;
  columns: Array<{
    name: string;
    type: string;
    nullable: boolean;
    primaryKey: boolean;
    comment?: string;
  }>;
  foreignKeys?: Array<{
    name: string;
    column: string;
    refSchema?: string;
    refTable: string;
    refColumn: string;
  }>;
  posX?: number;
  posY?: number;
}

export interface ERModelProjectItem {
  id: string;
  modelName: string;
  driverKey: string;
  databaseName: string;
  schemaName: string;
  description: string;
  versionNo: number;
  modelJson: { tables: ERModelTableDef[] };
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ERModelSnapshotItem {
  id: string;
  modelId: string;
  versionNo: number;
  note: string;
  modelJson: { tables: ERModelTableDef[] };
  createdBy: string;
  createdMs: number;
}

export interface ERDiffResult {
  sourceDriver: string;
  targetDriver: string;
  diffCount: number;
  diffs: Array<{
    object: string;
    changeKind: string;
    property: string;
    modelValue: string;
    baselineValue: string;
  }>;
  migrationSql: string;
}

export interface LOBChunkResult {
  totalBytes: number;
  offset: number;
  chunkBytes: number;
  hasMore: boolean;
  nextOffset: number;
  encoding: string;
  data: string;
}

export interface EnterpriseSSOConfig {
  feishu: { enabled: boolean; appId: string; appSecret?: string; redirectUri: string; deptRoleMap: Record<string, string>; defaultRole: string };
  dingtalk: { enabled: boolean; appId: string; appSecret?: string; redirectUri: string; deptRoleMap: Record<string, string>; defaultRole: string };
  wecom: { enabled: boolean; corpId: string; agentId: string; appSecret?: string; redirectUri: string; deptRoleMap: Record<string, string>; defaultRole: string };
  saml: { enabled: boolean; idpEntityId: string; idpSsoUrl: string; spEntityId: string; acsUrl: string; groupAttribute: string; roleMapping: Record<string, string>; defaultRole: string };
  orgSync: { autoCreateUsers: boolean; autoRevokeGrantsOnOffboard: boolean; syncIntervalMinutes: number };
}

export interface PublicEnterpriseSSO {
  feishu: { enabled: boolean; authorizeUrl: string };
  dingtalk: { enabled: boolean; authorizeUrl: string };
  wecom: { enabled: boolean; authorizeUrl: string };
  saml: { enabled: boolean; ssoUrl: string; spEntityId: string };
}

export interface OrgSyncRunItem {
  id: string;
  provider: string;
  triggerMode: string;
  totalFetched: number;
  createdUsers: number;
  updatedUsers: number;
  disabledUsers: number;
  revokedGrants: number;
  revokedSessions: number;
  status: string;
  detail: string;
  actorUsername: string;
  createdMs: number;
}

export interface EdgeTopologyNode {
  agentId: string;
  agentName: string;
  zoneId: string;
  parentZone?: string;
  mtlsEnabled: boolean;
  online: boolean;
  healthState: 'healthy' | 'degraded' | 'unhealthy' | 'offline' | string;
  activeTunnels: number;
  failures: number;
  lastSeenMs: number;
  remoteIp?: string;
  agentVer?: string;
}

export interface TelemetryTraceItem {
  traceId: string;
  rootName: string;
  status: string;
  startedUnixMs: number;
  totalDurationMs: number;
  spans: Array<{
    traceId: string;
    spanId: string;
    parentSpanId?: string;
    layer: 'web' | 'go' | 'worker' | 'db' | string;
    name: string;
    status: string;
    error?: string;
    startUnixMs: number;
    durationMs: number;
  }>;
}

export interface QueryGuardSnapshot {
  config: {
    enabled: boolean;
    maxConcurrentPerTenant: number;
    maxConcurrentPerAsset: number;
    slowThresholdMs: number;
    breakerTripCount: number;
    breakerWindowSec: number;
    breakerCooldownSec: number;
  };
  tenantActive: Record<string, number>;
  assets: Array<{
    assetId: string;
    inFlight: number;
    state: 'closed' | 'open' | 'half_open' | string;
    recentSlowCount: number;
    openUntilMs: number;
    trippedCount: number;
    lastReason?: string;
  }>;
  totalRejected: number;
  totalTripped: number;
}

export interface JITRevocationLogItem {
  id: string;
  sessionId: string;
  sessionNo: string;
  userId: string;
  username: string;
  assetId: string;
  assetName: string;
  reason: string;
  killedSessions: number;
  killDetails: string;
  revokedBy: string;
  revokedMs: number;
}

export interface AIOpsIncidentItem {
  id: string;
  assetId: string;
  assetName: string;
  triggerKind: string;
  severity: 'critical' | 'warning' | 'info' | string;
  summary: string;
  rootCauses: Array<{
    rank: number;
    title: string;
    category: string;
    confidence: number;
    summary: string;
    evidence: string[];
  }>;
  mitigationDrafts: Array<{
    kind: string;
    title: string;
    readOnly: boolean;
    sql: string;
    targetNote: string;
  }>;
  evidence: {
    sessionCount?: number;
    activeSessions?: number;
    rootBlockers?: string[];
    explainPreview?: string;
    recentTickets?: Array<{ ticketNo: string; title: string; state: string; created: number }>;
  };
  createdBy: string;
  createdMs: number;
}

export const enterpriseNextApi = {
  // ER .qmodel
  listERModels(): Promise<{ items: ERModelProjectItem[] }> {
    return request('/er-models');
  },
  saveERModel(payload: {
    id?: string;
    modelName: string;
    driverKey: string;
    databaseName?: string;
    schemaName?: string;
    description?: string;
    note?: string;
    modelJson: { tables: ERModelTableDef[] };
  }): Promise<{ model: ERModelProjectItem }> {
    return request('/er-models', { method: 'POST', body: JSON.stringify(payload) });
  },
  deleteERModel(modelId: string): Promise<{ ok: boolean }> {
    return request(`/er-models/${modelId}`, { method: 'DELETE' });
  },
  listERModelSnapshots(modelId: string): Promise<{ items: ERModelSnapshotItem[] }> {
    return request(`/er-models/${modelId}/snapshots`);
  },
  importERModel(doc: Record<string, unknown>): Promise<{ model: ERModelProjectItem }> {
    return request('/er-models/import', { method: 'POST', body: JSON.stringify(doc) });
  },
  diffERModels(payload: {
    mode: 'model_vs_model' | 'model_vs_live';
    modelId?: string;
    sourceDriver?: string;
    targetDriver?: string;
    modelJson?: { tables: ERModelTableDef[] };
    baselineModelJson?: { tables: ERModelTableDef[] };
    targetAssetId?: string;
    targetDatabase?: string;
    targetSchema?: string;
  }): Promise<ERDiffResult> {
    return request('/er-models/diff', { method: 'POST', body: JSON.stringify(payload) });
  },

  // LOB streaming cursor
  fetchLOBChunk(
    assetId: string,
    payload: {
      database?: string;
      schema?: string;
      table: string;
      column: string;
      pkValues: Record<string, unknown>;
      offset: number;
      chunkBytes?: number;
    }
  ): Promise<LOBChunkResult> {
    return request(`/workbench/${assetId}/lob-chunk`, { method: 'POST', body: JSON.stringify(payload) });
  },

  // IM QR SSO, SAML 2.0 & Org Sync
  getPublicEnterpriseSSO(): Promise<PublicEnterpriseSSO> {
    return request('/auth/sso/public');
  },
  loginIMCallback(provider: 'feishu' | 'dingtalk' | 'wecom', code: string): Promise<{ accessToken: string; expiresInSec: number; user: AuthUser }> {
    return request(`/auth/sso/im/${provider}/callback`, { method: 'POST', body: JSON.stringify({ code }) });
  },
  getEnterpriseSSOConfig(): Promise<{ config: EnterpriseSSOConfig }> {
    return request('/admin/sso/enterprise');
  },
  saveEnterpriseSSOConfig(config: EnterpriseSSOConfig): Promise<{ config: EnterpriseSSOConfig }> {
    return request('/admin/sso/enterprise', { method: 'PUT', body: JSON.stringify(config) });
  },
  runOrgSync(payload: {
    provider: string;
    members: Array<{ username: string; displayName?: string; email?: string; departments?: string[]; status: 'active' | 'offboarded' }>;
  }): Promise<{ run: OrgSyncRunItem }> {
    return request('/admin/org-sync/run', { method: 'POST', body: JSON.stringify(payload) });
  },
  listOrgSyncRuns(): Promise<{ items: OrgSyncRunItem[] }> {
    return request('/admin/org-sync/runs');
  },

  // Edge Topology & Failover
  getEdgeTopology(): Promise<{ zones: Record<string, EdgeTopologyNode[]> }> {
    return request('/edge/topology');
  },
  testEdgeFailover(
    zoneId: string,
    payload: { fallbackZones?: string[]; host: string; port: number }
  ): Promise<{ ok: boolean; error?: string; hops: Array<{ zoneId: string; agentId?: string; ok: boolean; latencyMs: number; error?: string }> }> {
    return request(`/edge/zones/${encodeURIComponent(zoneId)}/failover-test`, { method: 'POST', body: JSON.stringify(payload) });
  },

  // OpenTelemetry & Stability Guard
  listTelemetryTraces(q?: string): Promise<{ config: { enabled: boolean; serviceName: string; otlpEndpoint: string; sampleRate: number }; items: TelemetryTraceItem[] }> {
    return request(`/telemetry/traces${q ? `?q=${encodeURIComponent(q)}` : ''}`);
  },
  saveTelemetryConfig(cfg: { enabled: boolean; serviceName: string; otlpEndpoint: string; sampleRate: number }): Promise<{ config: unknown }> {
    return request('/telemetry/config', { method: 'PUT', body: JSON.stringify(cfg) });
  },
  getStabilityGuard(): Promise<QueryGuardSnapshot> {
    return request('/stability/guard');
  },
  saveStabilityGuardConfig(cfg: QueryGuardSnapshot['config']): Promise<{ config: QueryGuardSnapshot['config'] }> {
    return request('/stability/guard/config', { method: 'PUT', body: JSON.stringify(cfg) });
  },
  resetStabilityGuardAsset(assetId: string): Promise<{ ok: boolean }> {
    return request(`/stability/guard/reset/${assetId}`, { method: 'POST' });
  },

  // JIT Revocations
  reapExpiredJIT(): Promise<{ reaped: number; items: JITRevocationLogItem[] }> {
    return request('/break-glass/reap-expired', { method: 'POST' });
  },
  listJITRevocations(): Promise<{ items: JITRevocationLogItem[] }> {
    return request('/break-glass/revocations');
  },

  // AIOps Incident Attribution
  attributeAIOpsIncident(assetId: string, payload: { triggerKind: string; lookbackHours?: number }): Promise<{ report: AIOpsIncidentItem }> {
    return request(`/aiops/${assetId}/attribute`, { method: 'POST', body: JSON.stringify(payload) });
  },
  listAIOpsIncidents(assetId?: string): Promise<{ items: AIOpsIncidentItem[] }> {
    return request(`/aiops/incidents${assetId ? `?assetId=${encodeURIComponent(assetId)}` : ''}`);
  }
};
