import { request } from './client';

export interface SqlKernelStatus {
  available: boolean;
  abiVersion: number;
  libPath: string;
}

export interface SqlTextEdit {
  begin: number;
  end: number;
  replacement: string;
}

export interface SqlQuickFix {
  id: string;
  title: string;
  isPreferred: boolean;
  edits: SqlTextEdit[];
}

export interface SqlKernelDiagnostic {
  code: number;
  ruleId: string;
  severity: string;
  message: string;
  line: number;
  column: number;
  endLine: number;
  endColumn: number;
  range?: { begin: number; end: number };
  quickFixes?: SqlQuickFix[];
}

export interface SqlKernelLintResponse {
  engine: 'quesail_sql_c' | 'go_fallback';
  ok: boolean;
  abiVersion?: number;
  dialect: string;
  diagnostics: SqlKernelDiagnostic[];
  errorCount: number;
  warningCount: number;
  infoCount: number;
  hintCount: number;
  blocked: boolean;
  error?: string;
}

export interface CustomLintPackResponse {
  yamlText: string;
  enabled: boolean;
  updatedMs: number;
  updatedBy?: string;
  canEdit: boolean;
}

export interface ExplainFeedbackFinding {
  ruleId?: string;
  severity?: string;
  title?: string;
  message?: string;
  recommendation?: string;
  suggestedSql?: string;
  node?: string;
  estimatedRows?: number;
  actualRows?: number;
  ratio?: number;
  [k: string]: unknown;
}

export interface ExplainFeedbackResponse {
  ok: boolean;
  abiVersion?: number;
  dialect: string;
  parsed: boolean;
  analyzeData: boolean;
  hasActualStats: boolean;
  joinFeedbackCount: number;
  beforeCost?: number;
  afterCost?: number;
  calibratedNodes: number;
  compatible?: boolean;
  summary?: string;
  findings?: ExplainFeedbackFinding[];
  calibratedTables?: Array<Record<string, unknown>>;
  error?: string;
}

export interface ObjectUsageItem {
  source: 'saved_query' | 'bi_report' | 'schedule' | 'pipeline' | 'catalog_object';
  id: string;
  title: string;
  snippet: string;
  line: number;
  kind?: string;
}

export interface FindUsagesResponse {
  objectName: string;
  columnName?: string;
  schema?: string;
  totalCount: number;
  usages: ObjectUsageItem[];
  catalogNote?: string;
}

export interface LocalAnalyticsTablePayload {
  name: string;
  columns: string[];
  rows: Array<Array<string | number | boolean | null>>;
}

export interface LocalAnalyticsQueryResponse {
  columns: string[];
  rows: Array<Array<string | number | boolean | null>>;
  rowCount: number;
  truncated: boolean;
  durationMs: number;
}

export interface RedisSlowlogItem {
  id: number;
  timestamp: number;
  durationUs: number;
  command: string;
  clientAddr?: string;
  clientName?: string;
}

export const sqlKernelApi = {
  status: () => request<SqlKernelStatus>('/sql/kernel/status'),
  lint: (payload: {
    dialect: string;
    sql: string;
    envTier?: string;
    lintConfigYaml?: string;
  }) =>
    request<SqlKernelLintResponse>('/sql/lint', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  explainFeedback: (payload: {
    dialect: string;
    sql?: string;
    explainText: string;
  }) =>
    request<ExplainFeedbackResponse>('/sql/explain-feedback', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  getCustomLintPack: () => request<CustomLintPackResponse>('/sql-lint/custom-pack'),
  saveCustomLintPack: (payload: { yamlText: string; enabled: boolean }) =>
    request<CustomLintPackResponse>('/sql-lint/custom-pack', {
      method: 'PUT',
      body: JSON.stringify(payload)
    }),
  findUsages: (
    assetId: string,
    payload: { objectName: string; schema?: string; database?: string; columnName?: string }
  ) =>
    request<FindUsagesResponse>(`/workbench/${encodeURIComponent(assetId)}/find-usages`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  runFileAnalyticsQuery: (payload: {
    tables: LocalAnalyticsTablePayload[];
    sql: string;
    maxRows?: number;
  }) =>
    request<LocalAnalyticsQueryResponse>('/workbench/file-analytics/query', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),
  redisSlowlog: (assetId: string, count = 50) =>
    request<{ count: number; items: RedisSlowlogItem[] }>(
      `/multimodal/${encodeURIComponent(assetId)}/redis/slowlog`,
      {
        method: 'POST',
        body: JSON.stringify({ count })
      }
    )
};

/**
 * Applies UTF-8 byte-span text edits returned by C++ libquesail_sql_c safely
 * without corrupting multi-byte UTF-8 characters (e.g. Chinese SQL comments).
 */
export function applyUtf8TextEdits(sql: string, edits: SqlTextEdit[]): string {
  if (!edits || edits.length === 0) return sql;
  const encoder = new TextEncoder();
  const decoder = new TextDecoder('utf-8');
  const bytes = encoder.encode(sql);
  const sorted = [...edits].sort((a, b) => b.begin - a.begin || b.end - a.end);
  let buf = bytes;
  for (const edit of sorted) {
    const start = Math.max(0, Math.min(edit.begin, buf.length));
    const end = Math.max(start, Math.min(edit.end, buf.length));
    const repl = encoder.encode(edit.replacement);
    const next = new Uint8Array(buf.length - (end - start) + repl.length);
    next.set(buf.subarray(0, start), 0);
    next.set(repl, start);
    next.set(buf.subarray(end), start + repl.length);
    buf = next;
  }
  return decoder.decode(buf);
}
