import type { TicketKind } from '../types/api';

const SQL_DDL_KEYWORDS = new Set(['CREATE', 'ALTER', 'DROP', 'TRUNCATE', 'RENAME', 'COMMENT']);

const MONGO_DDL_KEYS = ['createIndexes', 'dropIndexes', 'create', 'collMod', 'drop', 'renameCollection'];

const STRUCTURAL_JSON_ACTIONS = new Set([
  'create_index',
  'delete_index',
  'put_mapping',
  'put_settings',
  'update_aliases',
  'create_topic',
  'delete_topic',
  'create_queue',
  'delete_queue',
  'create_exchange',
  'delete_exchange',
  'create_vhost',
  'create_namespace',
  'delete_namespace'
]);

/**
 * Strip leading `--` line comments and `/* ... * /` block comments from SQL text.
 */
function stripLeadingSqlComments(sql: string): string {
  let i = 0;
  const n = sql.length;
  while (i < n) {
    while (i < n && /\s/.test(sql[i])) {
      i++;
    }
    if (i + 1 < n && sql[i] === '-' && sql[i + 1] === '-') {
      const nl = sql.indexOf('\n', i);
      if (nl < 0) return '';
      i = nl + 1;
      continue;
    }
    if (i + 1 < n && sql[i] === '/' && sql[i + 1] === '*') {
      const end = sql.indexOf('*/', i + 2);
      if (end < 0) return '';
      i = end + 2;
      continue;
    }
    break;
  }
  return sql.slice(i);
}

/**
 * Split SQL text on top-level semicolons outside single/double quotes and comments.
 */
function splitStatementsQuoteAware(sql: string): string[] {
  const out: string[] = [];
  let cur = '';
  let inSingle = false;
  let inDouble = false;
  for (let i = 0; i < sql.length; i++) {
    const ch = sql[i];
    if (ch === "'" && !inDouble) {
      inSingle = !inSingle;
    } else if (ch === '"' && !inSingle) {
      inDouble = !inDouble;
    } else if (ch === ';' && !inSingle && !inDouble) {
      const trimmed = cur.trim();
      if (trimmed) out.push(trimmed);
      cur = '';
      continue;
    }
    cur += ch;
  }
  const rest = cur.trim();
  if (rest) out.push(rest);
  return out;
}

export function isChangeTicketKind(kind?: string): boolean {
  return kind === 'ddl_change' || kind === 'dml_change' || kind === 'sql_change';
}

export function inferChangeTicketKind(content?: string, _driverKey?: string): 'ddl_change' | 'dml_change' {
  const trimmed = (content || '').trim();
  if (!trimmed) {
    return 'dml_change';
  }

  if (trimmed.startsWith('{')) {
    try {
      const parsed = JSON.parse(trimmed) as Record<string, unknown>;
      if (parsed && typeof parsed === 'object') {
        for (const key of MONGO_DDL_KEYS) {
          if (key in parsed) {
            return 'ddl_change';
          }
        }
        const action = typeof parsed.action === 'string' ? parsed.action.trim().toLowerCase() : '';
        if (action && STRUCTURAL_JSON_ACTIONS.has(action)) {
          return 'ddl_change';
        }
        return 'dml_change';
      }
    } catch {
      // Fallback to SQL inspection below if not valid JSON
    }
  }

  const stmts = splitStatementsQuoteAware(trimmed);
  for (const stmt of stmts.length > 0 ? stmts : [trimmed]) {
    const clean = stripLeadingSqlComments(stmt).trim();
    if (!clean) continue;
    const match = /^([A-Za-z_][A-Za-z0-9_]*)/.exec(clean);
    if (match && SQL_DDL_KEYWORDS.has(match[1].toUpperCase())) {
      return 'ddl_change';
    }
  }
  return 'dml_change';
}

export function normalizeCreateTicketKind(
  kind?: TicketKind,
  content?: string,
  driverKey?: string
): TicketKind {
  if (kind === 'ddl_change' || kind === 'dml_change' || kind === 'data_export' || kind === 'perm_grant') {
    return kind;
  }
  return inferChangeTicketKind(content, driverKey);
}

export function getTicketKindColor(kind?: string): string {
  switch (kind) {
    case 'ddl_change':
      return 'purple';
    case 'dml_change':
      return 'blue';
    case 'data_export':
      return 'cyan';
    case 'perm_grant':
      return 'gold';
    default:
      return 'default';
  }
}

export function detectSqlKindMismatch(
  selectedKind: TicketKind,
  content: string,
  driverKey?: string
): 'ddl_change' | 'dml_change' | null {
  if (!content.trim() || (selectedKind !== 'ddl_change' && selectedKind !== 'dml_change')) {
    return null;
  }
  const inferred = inferChangeTicketKind(content, driverKey);
  return inferred !== selectedKind ? inferred : null;
}
