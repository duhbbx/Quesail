import type { SqlDiagnosticItem } from '../types/api';
import type { DeepLintResponse } from '../api/sqlKernelApi';

export interface PostfixCompletionOption {
  from: number;
  to: number;
  label: string;
  apply: string;
  detail: string;
}

const POSTFIX_TRIGGERS = ['sel', 'cnt', 'grp', 'ord', 'lim', 'nn', 'null', 'coalesce', 'cast'] as const;

export function expandSqlPostfixAtCursor(
  docText: string,
  pos: number,
  dialect?: string
): PostfixCompletionOption | null {
  const clamped = Math.max(0, Math.min(pos, docText.length));
  const prefix = docText.slice(0, clamped);
  const match = prefix.match(/([a-zA-Z_][a-zA-Z0-9_.]*)\.([a-zA-Z]*)$/);
  if (!match) return null;
  const receiver = match[1];
  const typed = (match[2] || '').toLowerCase();
  if (!receiver || !typed) return null;
  const hit = POSTFIX_TRIGGERS.find((t) => t === typed);
  if (!hit) return null;

  const d = (dialect || '').toLowerCase();
  let apply = '';
  let detail = 'Postfix 语义模板';
  switch (hit) {
    case 'sel':
      apply = `SELECT * FROM ${receiver}`;
      break;
    case 'cnt':
      apply = `SELECT COUNT(*) FROM ${receiver}`;
      break;
    case 'grp':
      apply = `GROUP BY ${receiver}`;
      break;
    case 'ord':
      apply = `ORDER BY ${receiver} DESC`;
      break;
    case 'lim':
      if (d.includes('sqlserver') || d.includes('mssql')) {
        apply = `SELECT TOP 100 * FROM ${receiver}`;
      } else if (d.includes('oracle') || d.includes('dameng')) {
        apply = `SELECT * FROM ${receiver} FETCH FIRST 100 ROWS ONLY`;
      } else {
        apply = `SELECT * FROM ${receiver} LIMIT 100`;
      }
      detail = '方言感知分页模板';
      break;
    case 'nn':
      apply = `${receiver} IS NOT NULL`;
      break;
    case 'null':
      apply = `${receiver} IS NULL`;
      break;
    case 'coalesce':
      apply = `COALESCE(${receiver}, 0)`;
      break;
    case 'cast':
      apply = `CAST(${receiver} AS BIGINT)`;
      break;
  }

  return {
    from: clamped - match[0].length,
    to: clamped,
    label: `.${hit}`,
    apply,
    detail
  };
}

function byteOffsetToLineCol(sqlText: string, byteOffset: number): { line: number; column: number } {
  const encoder = new TextEncoder();
  const bytes = encoder.encode(sqlText);
  const target = Math.max(0, Math.min(byteOffset, bytes.length));
  let line = 1;
  let col = 1;
  for (let i = 0; i < target; i++) {
    const b = bytes[i];
    if (b === 0x0a) {
      line++;
      col = 1;
    } else if ((b & 0xc0) !== 0x80) {
      col++;
    }
  }
  return { line, column: col };
}

export function mergeDeepLintIntoEditorDiagnostics(
  baseDiags: SqlDiagnosticItem[],
  deepRes: DeepLintResponse | null | undefined,
  sqlText: string
): SqlDiagnosticItem[] {
  const out = [...(baseDiags || [])];
  if (!deepRes || !deepRes.diagnostics || deepRes.diagnostics.length === 0) return out;
  const seen = new Set<string>(
    out.map((d) => `${d.line || 0}:${d.column || 0}:${(d as SqlDiagnosticItem & { ruleId?: string }).ruleId || ''}:${d.message}`)
  );
  for (const d of deepRes.diagnostics) {
    const pos = d.line && d.line > 0 ? { line: d.line, column: d.column || 1 } : byteOffsetToLineCol(sqlText, d.range?.begin || 0);
    const key = `${pos.line}:${pos.column}:${d.ruleId || ''}:${d.message}`;
    if (seen.has(key)) continue;
    seen.add(key);
    const endPos =
      d.endLine && d.endLine > 0
        ? { line: d.endLine, column: d.endColumn || pos.column + 1 }
        : d.range && d.range.end > d.range.begin
        ? byteOffsetToLineCol(sqlText, d.range.end)
        : { line: pos.line, column: pos.column + 1 };
    const severity = d.severity === 'error' ? 'error' : d.severity === 'info' || d.severity === 'hint' ? 'info' : 'warning';
    const item = {
      line: pos.line,
      column: pos.column,
      endLine: endPos.line,
      endColumn: endPos.column,
      severity,
      ruleId: d.ruleId,
      message: d.message,
      quickFixes: d.quickFixes
    } as SqlDiagnosticItem;
    out.push(item);
  }
  return out;
}
