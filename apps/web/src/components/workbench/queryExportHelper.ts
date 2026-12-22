import { getAccessToken } from '../../api/client';

export type AdvancedExportFormat = 'xlsx' | 'csv' | 'json' | 'sql' | 'markdown' | 'html' | 'ndjson';
export type XlsxHeaderMode = 'name_only' | 'name_and_comment' | 'two_row';

export interface ExportResultAdvancedOptions {
  minimalIdentifierQuoting?: boolean;
  escapeSpreadsheetFormulas?: boolean;
  csvNullText?: string;
  xlsxHeaderMode?: XlsxHeaderMode;
  columnComments?: string[];
}

export interface ExportResultAdvancedRequest {
  database?: string;
  schema?: string;
  tableName?: string;
  sheetName?: string;
  format: AdvancedExportFormat;
  columns: string[];
  columnTypes?: string[];
  rows: Array<Array<string | number | boolean | null>>;
  options?: ExportResultAdvancedOptions;
}

export interface ExportResultResponse {
  content: string;
  encoding: string;
  mimeType: string;
  rowCount: number;
}

export function inferTargetTableFromSql(sql: string, fallbackSchema = ''): { schema: string; tableName: string } {
  const match = /\bFROM\s+([^\s,;()]+)/i.exec(sql);
  const strip = (raw: string) => raw.replace(/^["`\[]+|["`\]]+$/g, '').trim();
  const parts = match ? match[1].split('.').map(strip).filter(Boolean) : [];
  return {
    schema: parts.length >= 2 ? parts[parts.length - 2] : fallbackSchema || '',
    tableName: parts.length >= 1 ? parts[parts.length - 1] : 'exported_table'
  };
}

export function decodeBase64ToBytes(b64: string): Uint8Array<ArrayBuffer> {
  const binary = atob(b64);
  const buf = new ArrayBuffer(binary.length);
  const bytes = new Uint8Array(buf);
  for (let i = 0; i < binary.length; i += 1) bytes[i] = binary.charCodeAt(i);
  return bytes;
}

export async function requestAdvancedExport(
  assetId: string,
  payload: ExportResultAdvancedRequest
): Promise<ExportResultResponse> {
  const token = getAccessToken();
  const res = await fetch(`/api/v1/workbench/${encodeURIComponent(assetId)}/export-result`, {
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      ...(token ? { Authorization: `Bearer ${token}` } : {})
    },
    body: JSON.stringify(payload)
  });
  if (!res.ok) {
    let msg = `导出失败 (HTTP ${res.status})`;
    try {
      const body = (await res.json()) as { message?: string; error?: string };
      if (body.message || body.error) msg = body.message || body.error || msg;
    } catch {
      // keep default message
    }
    throw new Error(msg);
  }
  return (await res.json()) as ExportResultResponse;
}

export async function triggerExportDownloadOrCopy(
  fmt: AdvancedExportFormat,
  res: ExportResultResponse,
  filePrefix = 'quesail-export',
  copyMarkdown = false
): Promise<'copied' | 'downloaded'> {
  if (fmt === 'markdown' && copyMarkdown && navigator.clipboard?.writeText) {
    await navigator.clipboard.writeText(res.content);
    return 'copied';
  }
  const ext = fmt === 'markdown' ? 'md' : fmt;
  const blobPart: BlobPart =
    res.encoding === 'base64' ? decodeBase64ToBytes(res.content) : res.content;
  const blob = new Blob([blobPart], { type: res.mimeType || 'application/octet-stream' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = `${filePrefix}-${Date.now()}.${ext}`;
  a.click();
  URL.revokeObjectURL(url);
  return 'downloaded';
}
