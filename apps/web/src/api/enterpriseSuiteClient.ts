import { request } from './client';

export interface NotebookCell {
  id: string;
  kind: 'markdown' | 'sql';
  title?: string;
  content: string;
  chartKind?: string;
}

export interface SQLNotebook {
  id: string;
  title: string;
  description?: string;
  assetId?: string;
  database?: string;
  schema?: string;
  shared: boolean;
  cells: NotebookCell[];
  ownerId?: string;
  ownerName?: string;
  updatedMs?: number;
}

export interface LineageNode {
  id: string;
  kind: string;
  label: string;
  table?: string;
  column?: string;
  detail?: string;
}

export interface LineageEdge {
  source: string;
  target: string;
  relation: string;
}

export interface ColumnLineageResponse {
  tableName: string;
  columnName?: string;
  nodes: LineageNode[];
  edges: LineageEdge[];
  blastRadius: {
    totalImpacted: number;
    byKind: Record<string, number>;
  };
}

export interface QueryGitConfig {
  enabled: boolean;
  provider: 'github' | 'gitlab';
  repo: string;
  branch: string;
  pathPrefix: string;
  apiBaseUrl?: string;
  hasToken?: boolean;
  canEdit?: boolean;
  updatedMs?: number;
}

export interface QueryGitDiffItem {
  fileName: string;
  status: 'added' | 'modified' | 'deleted' | 'unchanged';
  localSql?: string;
  remoteSql?: string;
}

export interface RLSPolicy {
  id: string;
  name: string;
  enabled: boolean;
  assetId?: string;
  tableName: string;
  roles?: string[];
  predicate: string;
}

export interface UEBAConfig {
  enabled: boolean;
  maxQueriesPerMin: number;
  quietHoursStart: number;
  quietHoursEnd: number;
  largeRowThreshold: number;
  autoAlert: boolean;
}

export interface UEBAAlert {
  id: string;
  userId: string;
  username: string;
  assetId?: string;
  rule: string;
  severity: string;
  message: string;
  status: string;
  createdMs: number;
  resolvedBy?: string;
}

export interface ComplianceSection {
  code: string;
  title: string;
  status: 'pass' | 'warn';
  metrics: string;
  detail: string;
}

export interface ComplianceReportResponse {
  standard: string;
  standardLabel: string;
  days: number;
  generatedAt: string;
  score: number;
  sections: ComplianceSection[];
  markdownReport: string;
  htmlReport: string;
}

export const enterpriseApi = {
  listNotebooks: () => request<{ items: SQLNotebook[] }>('/notebooks'),
  saveNotebook: (payload: Partial<SQLNotebook>) =>
    request<{ item: SQLNotebook }>('/notebooks', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  deleteNotebook: (id: string) =>
    request<{ deleted: boolean }>(`/notebooks/${encodeURIComponent(id)}`, { method: 'DELETE' }),

  columnLineage: (
    assetId: string,
    payload: { tableName: string; columnName?: string; schema?: string; database?: string }
  ) =>
    request<ColumnLineageResponse>(`/workbench/${encodeURIComponent(assetId)}/column-lineage`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  getQueryGitConfig: () => request<QueryGitConfig>('/query-library/git-config'),
  saveQueryGitConfig: (payload: Partial<QueryGitConfig> & { token?: string }) =>
    request<QueryGitConfig>('/query-library/git-config', {
      method: 'PUT',
      body: JSON.stringify(payload)
    }),
  syncQueryGit: (payload: { action: 'diff' | 'pull' | 'push'; branch?: string; commitMessage?: string; queryIds?: string[] }) =>
    request<{ action: string; branch: string; diffs?: QueryGitDiffItem[]; pulled?: string[]; pushed?: string[] }>(
      '/query-library/git-sync',
      { method: 'POST', body: JSON.stringify(payload) }
    ),

  getRLSPolicies: () => request<{ items: RLSPolicy[]; canEdit: boolean }>('/governance/rls-policies'),
  saveRLSPolicies: (items: RLSPolicy[]) =>
    request<{ items: RLSPolicy[]; canEdit: boolean }>('/governance/rls-policies', {
      method: 'PUT',
      body: JSON.stringify({ items })
    }),
  previewRLSRewrite: (payload: { assetId?: string; sql: string; policies?: RLSPolicy[]; asRole?: string }) =>
    request<{ originalSql: string; rewrittenSql: string; appliedRules?: string[] }>(
      '/governance/rls-policies/preview',
      { method: 'POST', body: JSON.stringify(payload) }
    ),

  getUEBAConfig: () => request<{ config: UEBAConfig }>('/security/ueba/config'),
  saveUEBAConfig: (cfg: UEBAConfig) =>
    request<{ config: UEBAConfig }>('/security/ueba/config', {
      method: 'PUT',
      body: JSON.stringify(cfg)
    }),
  listUEBAAlerts: () => request<{ items: UEBAAlert[] }>('/security/ueba/alerts'),
  mitigateUEBAAlert: (id: string, action: 'dismiss' | 'mitigate') =>
    request<{ ok: boolean }>(`/security/ueba/alerts/${encodeURIComponent(id)}/mitigate`, {
      method: 'POST',
      body: JSON.stringify({ action })
    }),

  generateComplianceReport: (payload: { standard: 'mlps2' | 'soc2' | 'iso27001'; days: number }) =>
    request<ComplianceReportResponse>('/compliance/reports/generate', {
      method: 'POST',
      body: JSON.stringify(payload)
    })
};
