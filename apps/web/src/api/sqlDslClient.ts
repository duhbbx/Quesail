import { getAccessToken } from './client';

export interface TeamRewritePack {
  id: string;
  name: string;
  sourceDialect: string;
  targetDialect: string;
  content: string;
  updatedAt?: string;
  updatedBy?: string;
}

export interface SavedDialectManifest {
  id: string;
  displayName: string;
  baseDialect: string;
  manifest: string;
  registered: boolean;
  updatedAt?: string;
  updatedBy?: string;
}

export interface RewriteApplyResponse {
  ok: boolean;
  sourceDialect?: string;
  targetDialect?: string;
  rewrittenSql?: string;
  appliedEdits?: Array<{ begin: number; end: number; replacement: string; ruleId: string; title: string; priority: number; note: string }>;
  skippedConflicts?: Array<{ begin: number; end: number; ruleId: string; title: string; conflictingRuleId: string; reason: string }>;
  diagnostics?: Array<{ severity: string; message: string; line: number; column: number }>;
  error?: string;
}

export interface TableChildBatchResponse {
  ok: boolean;
  action: string;
  kind: string;
  table: string;
  count?: number;
  sql?: string;
  removed?: string[];
  rolledBack?: boolean;
  error?: string;
}

async function dslFetch<T>(url: string, init: RequestInit = {}): Promise<T> {
  const token = getAccessToken();
  const res = await fetch(url, {
    ...init,
    headers: {
      'Content-Type': 'application/json',
      ...(token ? { Authorization: `Bearer ${token}` } : {}),
      ...(init.headers || {})
    }
  });
  const text = await res.text();
  let data: unknown = null;
  try {
    data = text ? JSON.parse(text) : null;
  } catch {
    data = null;
  }
  if (!res.ok) {
    const obj = (data || {}) as { message?: string; error?: string };
    throw new Error(obj.message || obj.error || `请求失败 (HTTP ${res.status})`);
  }
  return data as T;
}

export const sqlDslApi = {
  applyRewritePack: (body: { sourceDialect: string; targetDialect: string; sql: string; rulePackJson: string }) =>
    dslFetch<RewriteApplyResponse>('/api/v1/sql/rewrite-pack/apply', { method: 'POST', body: JSON.stringify(body) }),
  listRewritePacks: () => dslFetch<{ packs: TeamRewritePack[]; available: boolean }>('/api/v1/sql/rewrite-packs'),
  saveRewritePacks: (packs: TeamRewritePack[]) =>
    dslFetch<{ ok: boolean; packs: TeamRewritePack[] }>('/api/v1/sql/rewrite-packs', { method: 'PUT', body: JSON.stringify({ packs }) }),
  listManifests: () => dslFetch<{ manifests: SavedDialectManifest[]; available: boolean }>('/api/v1/sql/dialect-manifests'),
  registerManifest: (manifest: string) =>
    dslFetch<{ ok: boolean; manifest: SavedDialectManifest; manifests: SavedDialectManifest[] }>('/api/v1/sql/dialect-manifests/register', {
      method: 'POST',
      body: JSON.stringify({ manifest })
    }),
  deleteManifest: (id: string) =>
    dslFetch<{ ok: boolean; manifests: SavedDialectManifest[] }>(`/api/v1/sql/dialect-manifests/${encodeURIComponent(id)}`, { method: 'DELETE' }),
  tableChildBatch: (
    assetId: string,
    body: { database?: string; schema?: string; table: string; kind: 'index' | 'foreignKey'; names: string[]; action: 'ddl_create' | 'ddl_alter' | 'ddl_drop' | 'drop' }
  ) =>
    dslFetch<TableChildBatchResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/table-child-batch`, {
      method: 'POST',
      body: JSON.stringify(body)
    })
};
