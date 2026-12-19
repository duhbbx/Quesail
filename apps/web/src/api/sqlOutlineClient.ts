import { getAccessToken } from './client';

export interface SqlOutlineNode {
  label: string;
  begin: number;
  end: number;
  line: number;
  endLine: number;
  recovered?: boolean;
  children?: SqlOutlineNode[];
}

export interface SqlFoldRegion {
  startLine: number;
  endLine: number;
  kind: 'statement' | 'cte' | 'subquery' | 'block' | 'comment' | 'region' | 'join' | string;
  label?: string;
}

export interface SqlOutlineResponse {
  roots: SqlOutlineNode[];
  folds: SqlFoldRegion[];
  partial?: boolean;
  truncated?: boolean;
}

export async function fetchSqlOutline(
  assetId: string,
  body: { driver?: string; sql: string },
  signal?: AbortSignal
): Promise<SqlOutlineResponse> {
  const token = getAccessToken();
  const res = await fetch(`/api/v1/workbench/${encodeURIComponent(assetId)}/outline-sql`, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      ...(token ? { Authorization: `Bearer ${token}` } : {})
    },
    body: JSON.stringify(body),
    signal
  });
  if (!res.ok) {
    let msg = `SQL 结构解析失败 (${res.status})`;
    try {
      const errData = (await res.json()) as { error?: string; message?: string };
      if (errData?.message) msg = errData.message;
      else if (errData?.error) msg = errData.error;
    } catch {
      // Keep fallback status message when response is non-JSON.
    }
    throw new Error(msg);
  }
  const data = (await res.json()) as Partial<SqlOutlineResponse>;
  return {
    roots: Array.isArray(data.roots) ? data.roots : [],
    folds: Array.isArray(data.folds) ? data.folds : [],
    partial: Boolean(data.partial),
    truncated: Boolean(data.truncated)
  };
}
