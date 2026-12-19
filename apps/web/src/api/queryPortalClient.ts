import { request } from './client';

export interface QueryParamSpec {
  name: string;
  label: string;
  type: 'text' | 'number' | 'date' | 'select';
  required?: boolean;
  defaultValue?: string;
  options?: string[];
}

export interface QueryRevisionRecord {
  version: number;
  sql: string;
  updatedBy: string;
  updatedMs: number;
  note?: string;
}

export interface QueryLibraryMeta {
  queryId: string;
  folder?: string;
  paramSpecs?: QueryParamSpec[];
  revisions?: QueryRevisionRecord[];
  updatedMs: number;
}

export interface ReadOnlyShareRecord {
  id: string;
  kind: 'query_result' | 'inspection_report' | 'er_diagram';
  title: string;
  assetName?: string;
  envTier?: string;
  watermarkText?: string;
  createdBy: string;
  createdById: string;
  createdMs: number;
  expiresMs: number;
  revoked?: boolean;
  payload?: unknown;
}

export const queryPortalApi = {
  listMeta: () =>
    request<{ items: Record<string, QueryLibraryMeta> }>('/query-library/meta', { method: 'GET' }),

  saveMeta: (
    queryId: string,
    payload: { folder?: string; paramSpecs?: QueryParamSpec[]; sql?: string; note?: string }
  ) =>
    request<{ item: QueryLibraryMeta }>(`/query-library/${encodeURIComponent(queryId)}/meta`, {
      method: 'PUT',
      body: JSON.stringify(payload)
    }),

  createShare: (payload: {
    kind: ReadOnlyShareRecord['kind'];
    title: string;
    assetName?: string;
    envTier?: string;
    watermarkText?: string;
    ttlHours: number;
    payload: unknown;
  }) =>
    request<{ share: ReadOnlyShareRecord; sharePath: string }>('/shares', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  listShares: () =>
    request<{ items: ReadOnlyShareRecord[] }>('/shares', { method: 'GET' }),

  getShare: (shareId: string) =>
    request<{ share: ReadOnlyShareRecord; viewer: string }>(`/shares/${encodeURIComponent(shareId)}`, {
      method: 'GET'
    }),

  revokeShare: (shareId: string) =>
    request<{ revoked: boolean; shareId: string }>(`/shares/${encodeURIComponent(shareId)}`, {
      method: 'DELETE'
    })
};
