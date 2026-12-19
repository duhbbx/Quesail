import { request } from './client';

export interface RunbookStepDef {
  id: string;
  title: string;
  action: string;
  description: string;
  requiresConfirmation: boolean;
}

export interface RunbookTemplate {
  id: string;
  title: string;
  description: string;
  steps: RunbookStepDef[];
}

export interface RunbookStepResult {
  stepId: string;
  status: string;
  summary: string;
  nextRecommendation?: string;
  draftTicketSql?: string;
  data?: unknown;
}

export interface BIDashboardCard {
  id: string;
  title: string;
  span: 6 | 12 | 24;
  chartKind: 'kpi' | 'bar' | 'line' | 'area' | 'pie' | 'table';
  sqlText: string;
  reportId?: string;
}

export interface BIDashboard {
  id: string;
  title: string;
  description?: string;
  assetId?: string;
  database?: string;
  refreshSec: number;
  shared: boolean;
  cards: BIDashboardCard[];
  updatedMs?: number;
}

export interface SubsetMaskPlanItem {
  tableName: string;
  colName: string;
  category: string;
  algorithm: string;
  sampleVal: string;
}

export interface DataLakeConnection {
  id: string;
  name: string;
  endpoint: string;
  region: string;
  bucket: string;
  accessKey: string;
  hasSecret?: boolean;
  usePathStyle: boolean;
}

export interface DataLakeObject {
  key: string;
  size: number;
  lastModified: string;
  format: string;
  s3Uri: string;
}

export interface OlapOverviewResponse {
  engine: string;
  sections: Record<string, { columns: string[]; rows: Array<Array<string | number | boolean | null>> }>;
  notes?: Record<string, string>;
}

export const aiBiLakeApi = {
  listRunbooks: () => request<{ items: RunbookTemplate[] }>('/ai/runbooks/templates'),
  executeRunbookStep: (payload: { assetId?: string; stepId: string; action: string; sql?: string; explainText?: string }) =>
    request<RunbookStepResult>('/ai/runbooks/execute-step', { method: 'POST', body: JSON.stringify(payload) }),

  listDashboards: () => request<{ items: BIDashboard[] }>('/bi/dashboards'),
  saveDashboard: (payload: Partial<BIDashboard>) =>
    request<{ item: BIDashboard }>('/bi/dashboards', { method: 'POST', body: JSON.stringify(payload) }),
  deleteDashboard: (id: string) =>
    request<{ deleted: boolean }>(`/bi/dashboards/${encodeURIComponent(id)}`, { method: 'DELETE' }),
  generateDashboard: (payload: { prompt: string; assetId?: string; database?: string; table?: string }) =>
    request<{ item: BIDashboard; mode: string }>('/bi/dashboards/generate', { method: 'POST', body: JSON.stringify(payload) }),

  previewSubsetMask: (payload: { sourceAssetId: string; tables: string[]; sampleRatio: number; maxRowsPerTable: number }) =>
    request<{ maskingCoverage: number; plan: SubsetMaskPlanItem[]; generatedSql: string }>(
      '/workbench/subset-mask/preview',
      { method: 'POST', body: JSON.stringify(payload) }
    ),

  listDataLakeConns: () => request<{ items: DataLakeConnection[] }>('/datalake/connections'),
  saveDataLakeConn: (payload: Partial<DataLakeConnection> & { secretKey?: string }) =>
    request<{ item: DataLakeConnection }>('/datalake/connections', { method: 'POST', body: JSON.stringify(payload) }),
  deleteDataLakeConn: (id: string) =>
    request<{ deleted: boolean }>(`/datalake/connections/${encodeURIComponent(id)}`, { method: 'DELETE' }),
  listDataLakeObjects: (id: string, prefix = '') =>
    request<{ bucket: string; prefix: string; objects: DataLakeObject[] }>(
      `/datalake/${encodeURIComponent(id)}/list`,
      { method: 'POST', body: JSON.stringify({ prefix }) }
    ),
  queryDataLake: (id: string, sql: string) =>
    request<{ engine: string; duckdbSql: string; columns: string[]; rows: Array<Array<string | number | boolean | null>>; rowCount: number; durationMs: number; truncated: boolean }>(
      `/datalake/${encodeURIComponent(id)}/query`,
      { method: 'POST', body: JSON.stringify({ sql }) }
    ),

  olapOverview: (assetId: string) =>
    request<OlapOverviewResponse>(`/workbench/${encodeURIComponent(assetId)}/olap/overview`, { method: 'POST' })
};
