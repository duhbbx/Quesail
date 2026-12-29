import { getAccessToken } from './client';
import type {
  BatchObjectSqlRequest,
  BatchObjectSqlResponse,
  ChangeExpiredPasswordRequest,
  ChangeExpiredPasswordResponse,
  ColumnImpactRequest,
  ColumnImpactResponse,
  ConvertProceduralRequest,
  ConvertProceduralResponse,
  EsClearIndexRequest,
  ExportDictionaryRequest,
  ExportDictionaryResponse,
  FullTextSearchRequest,
  FullTextSearchResponse,
  ProfileResultRequest,
  ProfileResultResponse,
  RenameNamespaceExecuteResponse,
  RenameNamespacePlanResponse,
  RenameNamespaceRequest,
  ScanPiiRequest,
  ScanPiiResponse,
  ObjectStorageOpRequest,
  ObjectStorageOpResponse,
  VectorOpRequest,
  VectorOpResponse,
  SqlOverrideRequest
} from '../types/webSyncTypes';

async function webSyncFetch<T>(url: string, body: unknown): Promise<T> {
  const token = getAccessToken();
  const res = await fetch(url, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      ...(token ? { Authorization: `Bearer ${token}` } : {})
    },
    body: JSON.stringify(body)
  });
  const text = await res.text();
  let data: unknown = null;
  try {
    data = text ? JSON.parse(text) : null;
  } catch {
    data = null;
  }
  if (!res.ok) {
    const errObj = (data || {}) as { message?: string; error?: string; code?: string };
    const err = new Error(errObj.message || errObj.error || `请求失败 (HTTP ${res.status})`);
    (err as Error & { code?: string; status?: number }).code = errObj.code;
    (err as Error & { status?: number }).status = res.status;
    throw err;
  }
  return data as T;
}

export const webSyncApi = {
  exportDictionary: (assetId: string, payload: ExportDictionaryRequest) =>
    webSyncFetch<ExportDictionaryResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/export-dictionary`, payload),

  fullTextSearch: (assetId: string, payload: FullTextSearchRequest) =>
    webSyncFetch<FullTextSearchResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/fulltext-search`, payload),

  renameNamespacePlan: (assetId: string, payload: RenameNamespaceRequest) =>
    webSyncFetch<RenameNamespacePlanResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/rename-namespace/plan`, payload),

  renameNamespaceExecute: (assetId: string, payload: RenameNamespaceRequest) =>
    webSyncFetch<RenameNamespaceExecuteResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/rename-namespace/execute`, payload),

  columnImpact: (assetId: string, payload: ColumnImpactRequest) =>
    webSyncFetch<ColumnImpactResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/column-impact`, payload),

  batchObjectSql: (assetId: string, payload: BatchObjectSqlRequest) =>
    webSyncFetch<BatchObjectSqlResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/batch-object-sql`, payload),

  profileResult: (assetId: string, payload: ProfileResultRequest) =>
    webSyncFetch<ProfileResultResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/profile-result`, payload),

  esClearIndex: (assetId: string, payload: EsClearIndexRequest) =>
    webSyncFetch<{ cleared: boolean; index: string; result?: unknown }>(
      `/api/v1/workbench/${encodeURIComponent(assetId)}/es-clear-index`,
      payload
    ),

  changeExpiredPassword: (assetId: string, payload: ChangeExpiredPasswordRequest) =>
    webSyncFetch<ChangeExpiredPasswordResponse>(
      `/api/v1/assets/${encodeURIComponent(assetId)}/change-expired-password`,
      payload
    ),

  convertProcedural: (payload: ConvertProceduralRequest) =>
    webSyncFetch<ConvertProceduralResponse>('/api/v1/sql/convert-procedural', payload),

  scanPii: (assetId: string, payload: ScanPiiRequest) =>
    webSyncFetch<ScanPiiResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/scan-pii`, payload),

  objectStorageOp: (assetId: string, payload: ObjectStorageOpRequest) =>
    webSyncFetch<ObjectStorageOpResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/object-storage`, payload),

  vectorOp: (assetId: string, payload: VectorOpRequest) =>
    webSyncFetch<VectorOpResponse>(`/api/v1/workbench/${encodeURIComponent(assetId)}/vector-op`, payload),

  sqlWithOverride: <T = Record<string, unknown>>(assetId: string, payload: SqlOverrideRequest) =>
    webSyncFetch<T>(`/api/v1/workbench/${encodeURIComponent(assetId)}/sql-override`, payload)
};
