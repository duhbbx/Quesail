import { request } from './client';

export interface CatalogWikiEntry {
  id: string;
  assetId: string;
  assetName?: string;
  database?: string;
  schema?: string;
  tableName: string;
  columnName?: string;
  businessName: string;
  description?: string;
  owner?: string;
  sensitivity: 'P1' | 'P2' | 'P3' | 'P4';
  tags: string[];
  sampleSql?: string;
  suggestedSql?: string;
  dqcStatus?: 'none' | 'ok' | 'failing';
  failingRuleCount?: number;
  updatedBy?: string;
  updatedMs?: number;
}

export interface DQCRule {
  id: string;
  name: string;
  enabled: boolean;
  assetId: string;
  database?: string;
  schema?: string;
  tableName: string;
  columnName?: string;
  ruleType: 'not_null' | 'unique' | 'row_count_drift' | 'range' | 'freshness' | 'custom_sql';
  threshold: number;
  minVal?: number;
  maxVal?: number;
  maxDelayHours?: number;
  customSql?: string;
  cronExpr?: string;
  severity: 'error' | 'warning';
  owner?: string;
  lastStatus?: 'pass' | 'fail' | 'error';
  lastValue?: number;
  lastMessage?: string;
  lastRunMs?: number;
}

export interface DQCRunRecord {
  id: string;
  ruleId: string;
  ruleName: string;
  assetId: string;
  tableName: string;
  status: 'pass' | 'fail' | 'error';
  measuredValue?: number;
  baselineValue?: number;
  message: string;
  executedSql: string;
  durationMs: number;
  createdMs: number;
}

export interface SchemaSnapshot {
  id: string;
  assetId: string;
  assetName?: string;
  database?: string;
  schema?: string;
  tableName: string;
  ddlSql: string;
  source: 'manual' | 'ticket' | 'scheduled';
  ticketId?: string;
  ticketNo?: string;
  note?: string;
  createdBy?: string;
  createdMs: number;
}

export interface SchemaDiffResponse {
  from: SchemaSnapshot;
  to: SchemaSnapshot;
  lines: Array<{ type: 'same' | 'added' | 'removed'; text: string }>;
  addedLines: number;
  removedLines: number;
  rollbackSql: string;
}

export const catalogQualityApi = {
  listWiki: (params?: { q?: string; assetId?: string; sensitivity?: string }) => {
    const qs = new URLSearchParams();
    if (params?.q) qs.set('q', params.q);
    if (params?.assetId) qs.set('assetId', params.assetId);
    if (params?.sensitivity) qs.set('sensitivity', params.sensitivity);
    const s = qs.toString();
    return request<{ items: CatalogWikiEntry[] }>(`/catalog/wiki${s ? `?${s}` : ''}`);
  },
  saveWiki: (payload: Partial<CatalogWikiEntry>) =>
    request<{ item: CatalogWikiEntry }>('/catalog/wiki', { method: 'POST', body: JSON.stringify(payload) }),
  deleteWiki: (id: string) =>
    request<{ deleted: boolean }>(`/catalog/wiki/${encodeURIComponent(id)}`, { method: 'DELETE' }),
  searchWiki: (q: string) =>
    request<{ items: CatalogWikiEntry[] }>(`/catalog/wiki/search?q=${encodeURIComponent(q)}`),

  listDQCRules: (assetId?: string) =>
    request<{ items: DQCRule[]; summary: { total: number; pass: number; fail: number } }>(
      `/dqc/rules${assetId ? `?assetId=${encodeURIComponent(assetId)}` : ''}`
    ),
  saveDQCRule: (payload: Partial<DQCRule>) =>
    request<{ item: DQCRule }>('/dqc/rules', { method: 'POST', body: JSON.stringify(payload) }),
  deleteDQCRule: (id: string) =>
    request<{ deleted: boolean }>(`/dqc/rules/${encodeURIComponent(id)}`, { method: 'DELETE' }),
  runDQCRule: (id: string) =>
    request<{ run: DQCRunRecord; rule: DQCRule }>(`/dqc/rules/${encodeURIComponent(id)}/run`, { method: 'POST' }),
  listDQCRuns: (ruleId?: string) =>
    request<{ items: DQCRunRecord[] }>(`/dqc/runs${ruleId ? `?ruleId=${encodeURIComponent(ruleId)}` : ''}`),

  listSchemaSnapshots: (assetId?: string, tableName?: string) => {
    const qs = new URLSearchParams();
    if (assetId) qs.set('assetId', assetId);
    if (tableName) qs.set('tableName', tableName);
    const s = qs.toString();
    return request<{ items: SchemaSnapshot[] }>(`/schema-history${s ? `?${s}` : ''}`);
  },
  captureSchemaSnapshot: (payload: {
    assetId: string;
    assetName?: string;
    database?: string;
    schema?: string;
    tableName: string;
    ddlSql?: string;
    source?: string;
    ticketNo?: string;
    note?: string;
  }) => request<{ item: SchemaSnapshot }>('/schema-history/capture', { method: 'POST', body: JSON.stringify(payload) }),
  diffSchemaSnapshots: (fromSnapshotId: string, toSnapshotId: string) =>
    request<SchemaDiffResponse>('/schema-history/diff', {
      method: 'POST',
      body: JSON.stringify({ fromSnapshotId, toSnapshotId })
    }),
  deleteSchemaSnapshot: (id: string) =>
    request<{ deleted: boolean }>(`/schema-history/${encodeURIComponent(id)}`, { method: 'DELETE' })
};
