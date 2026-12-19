import type { LocalAnalyticsTablePayload } from '../api/sqlKernelClient';

export function sanitizeTableIdent(fileName: string, fallback: string): string {
  const stem = fileName.replace(/\.[^.]+$/, '').trim().replace(/[^A-Za-z0-9_]+/g, '_');
  if (!stem) return fallback;
  return /^[A-Za-z_]/.test(stem) ? stem.toLowerCase() : `t_${stem.toLowerCase()}`;
}

function parseScalar(raw: string): string | number | null {
  const trimmed = raw.trim();
  if (trimmed === '' || trimmed.toLowerCase() === 'null') return null;
  if (/^-?\d+(\.\d+)?$/.test(trimmed)) {
    const n = Number(trimmed);
    if (Number.isFinite(n) && Math.abs(n) <= Number.MAX_SAFE_INTEGER) {
      return n;
    }
  }
  return raw;
}

export function parseDelimitedText(text: string, delimiter: ',' | '\t'): { columns: string[]; rows: Array<Array<string | number | boolean | null>> } {
  const records: string[][] = [];
  let row: string[] = [];
  let field = '';
  let inQuotes = false;

  for (let i = 0; i < text.length; i++) {
    const ch = text[i];
    if (inQuotes) {
      if (ch === '"') {
        if (text[i + 1] === '"') {
          field += '"';
          i++;
        } else {
          inQuotes = false;
        }
      } else {
        field += ch;
      }
      continue;
    }
    if (ch === '"') {
      inQuotes = true;
    } else if (ch === delimiter) {
      row.push(field);
      field = '';
    } else if (ch === '\r') {
      if (text[i + 1] === '\n') i++;
      row.push(field);
      if (row.some((cell) => cell.length > 0)) records.push(row);
      row = [];
      field = '';
    } else if (ch === '\n') {
      row.push(field);
      if (row.some((cell) => cell.length > 0)) records.push(row);
      row = [];
      field = '';
    } else {
      field += ch;
    }
  }
  row.push(field);
  if (row.some((cell) => cell.length > 0)) records.push(row);

  if (records.length === 0) return { columns: [], rows: [] };
  const header = records[0].map((c, idx) => c.trim() || `col_${idx + 1}`);
  const rows = records.slice(1, 10001).map((r) => header.map((_, idx) => parseScalar(r[idx] ?? '')));
  return { columns: header, rows };
}

export function parseJsonRecords(text: string): { columns: string[]; rows: Array<Array<string | number | boolean | null>> } {
  const trimmed = text.trim();
  if (!trimmed) return { columns: [], rows: [] };
  let items: unknown[] = [];
  try {
    const parsed = JSON.parse(trimmed) as unknown;
    items = Array.isArray(parsed) ? parsed : [parsed];
  } catch {
    items = trimmed
      .split(/\r?\n/)
      .map((line) => line.trim())
      .filter(Boolean)
      .map((line) => JSON.parse(line) as unknown);
  }
  const objList = items.slice(0, 10000).map((item) =>
    item && typeof item === 'object' && !Array.isArray(item)
      ? (item as Record<string, unknown>)
      : { value: item }
  );
  const colSet = new Set<string>();
  for (const obj of objList) {
    Object.keys(obj).forEach((k) => {
      if (colSet.size < 100) colSet.add(k);
    });
  }
  const columns = Array.from(colSet);
  const rows = objList.map((obj) =>
    columns.map((c) => {
      const v = obj[c];
      if (v === null || v === undefined) return null;
      if (typeof v === 'string' || typeof v === 'number' || typeof v === 'boolean') return v;
      return JSON.stringify(v);
    })
  );
  return { columns, rows };
}

export async function parseLocalFileToTable(file: File, index: number): Promise<LocalAnalyticsTablePayload> {
  if (file.size > 8 * 1024 * 1024) {
    throw new Error(`文件 ${file.name} 超过 8 MB 限制`);
  }
  const text = await file.text();
  const ext = file.name.toLowerCase().split('.').pop() || '';
  const name = sanitizeTableIdent(file.name, `t${index + 1}`);
  if (ext === 'json' || ext === 'ndjson' || ext === 'jsonl') {
    const { columns, rows } = parseJsonRecords(text);
    return { name, columns, rows };
  }
  const delimiter: ',' | '\t' = ext === 'tsv' ? '\t' : ',';
  const { columns, rows } = parseDelimitedText(text, delimiter);
  return { name, columns, rows };
}
