import React, { useEffect, useRef } from 'react';
import { basicSetup } from 'codemirror';
import { EditorState, Compartment, Prec, RangeSetBuilder, StateEffect, StateField } from '@codemirror/state';
import { Decoration, type DecorationSet, EditorView, hoverTooltip, keymap } from '@codemirror/view';
import { indentWithTab } from '@codemirror/commands';
import {
  autocompletion,
  acceptCompletion,
  pickedCompletion,
  startCompletion,
  completionStatus,
  type Completion,
  type CompletionContext,
  type CompletionResult
} from '@codemirror/autocomplete';
import {
  sql,
  Cassandra,
  MariaSQL,
  MSSQL,
  MySQL,
  PLSQL,
  PostgreSQL,
  SQLite,
  StandardSQL
} from '@codemirror/lang-sql';
import { json } from '@codemirror/lang-json';
import { xml } from '@codemirror/lang-xml';
import { yaml } from '@codemirror/lang-yaml';
import { LanguageSupport } from '@codemirror/language';
import { useApp } from '../contexts/AppContext';
import type { CompleteSqlResponse, SqlDiagnosticItem, SymbolInfoResponse } from '../types/api';
import { findStarExpansionAtCursor } from '../utils/sqlStarExpand';

export type CodeLanguage = 'sql' | 'json' | 'xml' | 'yaml' | 'text';

export interface CompletionRequest {
  sql: string;
  cursor: number;
  explicit: boolean;
  signal?: AbortSignal;
}

interface CodeMirrorEditorProps {
  value: string;
  onChange?: (val: string) => void;
  onSelectionChange?: (selectedText: string) => void;
  onCursorChange?: (pos: { line: number; offset: number }) => void;
  onRunShortcut?: () => void;
  onRequestCompletions?: (req: CompletionRequest) => Promise<CompleteSqlResponse | null>;
  onLookupSymbol?: (req: { sql: string; cursor: number }) => Promise<SymbolInfoResponse | null>;
  onGotoSymbol?: (info: SymbolInfoResponse) => void;
  diagnostics?: SqlDiagnosticItem[];
  jumpToLine?: { line: number; nonce: number } | null;
  language?: CodeLanguage;
  dialect?: string;
  readOnly?: boolean;
  flat?: boolean;
  height?: string | number;
  schemaTables?: Record<string, string[]>;
}

const setDiagnosticsEffect = StateEffect.define<SqlDiagnosticItem[]>();

const SEVERITY_RANK: Record<SqlDiagnosticItem['severity'], number> = {
  error: 3,
  warning: 2,
  info: 1
};

function buildDiagnosticsDecorations(doc: EditorState['doc'], items: SqlDiagnosticItem[]): DecorationSet {
  if (!items || items.length === 0 || doc.lines === 0) return Decoration.none;
  const perLine = new Map<number, SqlDiagnosticItem['severity']>();
  const decoEntries: Array<{ from: number; to: number; side: number; deco: Decoration }> = [];

  for (const item of items) {
    const startLineNum = Math.max(1, Math.min(item.line || 1, doc.lines));
    const endLineNum = Math.max(startLineNum, Math.min(item.endLine || startLineNum, doc.lines));
    const existing = perLine.get(startLineNum);
    if (!existing || SEVERITY_RANK[item.severity] > SEVERITY_RANK[existing]) {
      perLine.set(startLineNum, item.severity);
    }
    if (item.column && item.column >= 1 && (item.severity === 'error' || item.severity === 'warning')) {
      const startLine = doc.line(startLineNum);
      const endLine = doc.line(endLineNum);
      const startPos = Math.min(startLine.from + item.column - 1, startLine.to);
      const rawEndCol = item.endColumn && item.endColumn >= 1 ? item.endColumn : item.column + 1;
      let endPos = Math.min(endLine.from + Math.max(0, rawEndCol - 1), endLine.to);
      if (endPos <= startPos && startPos < startLine.to) {
        endPos = Math.min(startLine.to, startPos + 1);
      }
      if (endPos > startPos) {
        const cls = item.severity === 'error' ? 'qs-cm-diag-error-mark' : 'qs-cm-diag-warning-mark';
        decoEntries.push({
          from: startPos,
          to: endPos,
          side: 1,
          deco: Decoration.mark({ class: cls })
        });
      }
    }
  }

  for (const [lineNum, sev] of perLine.entries()) {
    const line = doc.line(lineNum);
    const cls =
      sev === 'error'
        ? 'qs-cm-diag-error-line'
        : sev === 'warning'
        ? 'qs-cm-diag-warning-line'
        : 'qs-cm-diag-info-line';
    decoEntries.push({
      from: line.from,
      to: line.from,
      side: -1,
      deco: Decoration.line({ class: cls })
    });
  }

  decoEntries.sort((a, b) => a.from - b.from || a.side - b.side || a.to - b.to);
  const builder = new RangeSetBuilder<Decoration>();
  for (const entry of decoEntries) {
    builder.add(entry.from, entry.to, entry.deco);
  }
  return builder.finish();
}

interface MatchedDiagnostic {
  diag: SqlDiagnosticItem;
  from: number;
  to: number;
}

function findDiagnosticsAtPos(
  doc: EditorState['doc'],
  pos: number,
  items: SqlDiagnosticItem[]
): { matches: SqlDiagnosticItem[]; from: number; to: number } {
  if (!items || items.length === 0 || doc.lines === 0) {
    return { matches: [], from: pos, to: pos };
  }
  const clampedPos = Math.max(0, Math.min(pos, doc.length));
  const cursorLine = doc.lineAt(clampedPos);
  const onLine: MatchedDiagnostic[] = [];
  const colMatched: MatchedDiagnostic[] = [];

  for (const item of items) {
    const startLineNum = Math.max(1, Math.min(item.line || 1, doc.lines));
    const endLineNum = Math.max(startLineNum, Math.min(item.endLine || startLineNum, doc.lines));
    if (cursorLine.number < startLineNum || cursorLine.number > endLineNum) {
      continue;
    }
    const startLine = doc.line(startLineNum);
    const endLine = doc.line(endLineNum);

    if (item.column && item.column >= 1) {
      const startPos = Math.min(startLine.from + item.column - 1, startLine.to);
      const rawEndCol = item.endColumn && item.endColumn >= 1 ? item.endColumn : item.column + 1;
      let endPos = Math.min(endLine.from + Math.max(0, rawEndCol - 1), endLine.to);
      if (endPos <= startPos && startPos < startLine.to) {
        endPos = Math.min(startLine.to, startPos + 1);
      }
      onLine.push({ diag: item, from: startPos, to: endPos });
      if (clampedPos >= startPos && clampedPos <= endPos) {
        colMatched.push({ diag: item, from: startPos, to: endPos });
      }
    } else {
      onLine.push({ diag: item, from: startLine.from, to: endLine.to });
    }
  }

  if (onLine.length === 0) {
    return { matches: [], from: pos, to: pos };
  }

  const lineWideNoCol = onLine.filter((m) => !m.diag.column || m.diag.column < 1);
  const chosen = colMatched.length > 0 ? [...colMatched, ...lineWideNoCol] : onLine;
  const from = Math.min(...chosen.map((m) => m.from));
  const to = Math.max(...chosen.map((m) => m.to));
  return {
    matches: chosen.map((m) => m.diag),
    from,
    to
  };
}

const diagnosticsField = StateField.define<DecorationSet>({
  create() {
    return Decoration.none;
  },
  update(decorations, tr) {
    for (const eff of tr.effects) {
      if (eff.is(setDiagnosticsEffect)) {
        return buildDiagnosticsDecorations(tr.state.doc, eff.value);
      }
    }
    if (tr.docChanged) {
      return decorations.map(tr.changes);
    }
    return decorations;
  },
  provide: (f) => EditorView.decorations.from(f)
});

function resolveSqlDialect(dialect?: string) {
  const d = (dialect || '').toLowerCase();
  if (d.includes('sqlite')) return SQLite;
  if (d.includes('mariadb')) return MariaSQL;
  if (['mysql', 'tidb', 'doris', 'starrocks', 'greatsql', 'polardb_mysql', 'oceanbase'].some((k) => d.includes(k))) {
    return MySQL;
  }
  if (['mssql', 'sqlserver', 'sql_server', 'sybase'].some((k) => d.includes(k))) {
    return MSSQL;
  }
  if (['oracle', 'dameng', 'dm', 'oceanbase_oracle', 'db2', 'yashan'].some((k) => d.includes(k))) {
    return PLSQL;
  }
  if (d.includes('cassandra') || d.includes('scylla')) {
    return Cassandra;
  }
  if (['postgres', 'pg', 'opengauss', 'kingbase', 'mogdb', 'greenplum', 'cockroach', 'duckdb', 'clickhouse', 'trino', 'presto'].some((k) => d.includes(k))) {
    return PostgreSQL;
  }
  return StandardSQL;
}

function mapCompletionKind(kind: string): string {
  switch (kind) {
    case 'table':
    case 'view':
    case 'materializedView':
      return 'class';
    case 'column':
      return 'property';
    case 'function':
    case 'procedure':
    case 'package':
      return 'function';
    case 'keyword':
      return 'keyword';
    case 'schema':
    case 'database':
      return 'namespace';
    case 'snippet':
      return 'snippet';
    case 'alias':
    case 'variable':
    case 'parameter':
      return 'variable';
    case 'type':
      return 'type';
    default:
      return 'text';
  }
}

function completionBadgeLabel(type?: string): string {
  switch (type) {
    case 'class':
      return '表/视图';
    case 'property':
      return '列';
    case 'function':
      return '函数';
    case 'variable':
      return '别名';
    case 'namespace':
      return '库/域';
    case 'keyword':
      return '关键字';
    case 'type':
      return '类型';
    case 'snippet':
      return '片段';
    default:
      return '建议';
  }
}

const CLAUSE_TRIGGER_RE =
  /\b(SELECT|FROM|JOIN|LEFT|RIGHT|INNER|OUTER|CROSS|FULL|UPDATE|INTO|TABLE|VIEW|WHERE|ON|AND|OR|SET|BY|HAVING|USING|VALUES|CALL|EXEC|EXECUTE|DESC|ASC|AS|DELETE|INSERT|TRUNCATE|ALTER|DROP|CREATE)\s+$/i;

function shouldAutoTriggerCompletion(textBeforeCursor: string): boolean {
  return /(?:\.|,|\()\s*$/.test(textBeforeCursor) || CLAUSE_TRIGGER_RE.test(textBeforeCursor);
}

const ALIAS_STOP_WORDS = new Set([
  'where',
  'on',
  'set',
  'left',
  'right',
  'inner',
  'outer',
  'cross',
  'full',
  'natural',
  'join',
  'group',
  'order',
  'having',
  'limit',
  'offset',
  'union',
  'except',
  'intersect',
  'values',
  'select',
  'from',
  'using',
  'as',
  'and',
  'or',
  'when',
  'then',
  'else',
  'end',
  'fetch',
  'for',
  'into',
  'returning',
  'with'
]);

const LOCAL_SQL_KEYWORDS = [
  'SELECT',
  'DISTINCT',
  'FROM',
  'WHERE',
  'JOIN',
  'LEFT JOIN',
  'INNER JOIN',
  'RIGHT JOIN',
  'FULL JOIN',
  'ON',
  'AND',
  'OR',
  'NOT',
  'IN',
  'EXISTS',
  'BETWEEN',
  'LIKE',
  'ILIKE',
  'IS NULL',
  'IS NOT NULL',
  'GROUP BY',
  'HAVING',
  'ORDER BY',
  'ASC',
  'DESC',
  'LIMIT',
  'OFFSET',
  'AS',
  'CASE',
  'WHEN',
  'THEN',
  'ELSE',
  'END',
  'INSERT INTO',
  'VALUES',
  'UPDATE',
  'SET',
  'DELETE FROM',
  'CREATE TABLE',
  'ALTER TABLE',
  'DROP TABLE',
  'UNION ALL',
  'WITH'
];

const LOCAL_SQL_FUNCTIONS = [
  'COUNT',
  'SUM',
  'AVG',
  'MIN',
  'MAX',
  'COALESCE',
  'NULLIF',
  'CAST',
  'NOW',
  'CURRENT_TIMESTAMP',
  'LOWER',
  'UPPER',
  'TRIM',
  'SUBSTRING',
  'CONCAT',
  'LENGTH',
  'DATE_TRUNC',
  'EXTRACT'
];

function extractCurrentStatement(fullSql: string, cursorPos: number): string {
  const before = fullSql.slice(0, cursorPos);
  const after = fullSql.slice(cursorPos);
  const start = before.lastIndexOf(';') + 1;
  const endRel = after.indexOf(';');
  const end = endRel >= 0 ? cursorPos + endRel : fullSql.length;
  return fullSql.slice(start, end);
}

function extractStatementAliases(stmtSql: string): {
  aliases: Map<string, string>;
  referencedTables: Set<string>;
} {
  const aliases = new Map<string, string>();
  const referencedTables = new Set<string>();
  const re =
    /\b(?:FROM|JOIN|UPDATE|INTO)\s+(?:[\w$"`[\]]+\.)?([\w$"`[\]]+)(?:\s+(?:AS\s+)?([\w$]+))?/gi;
  let match: RegExpExecArray | null;
  while ((match = re.exec(stmtSql)) !== null) {
    const rawTable = (match[1] || '').replace(/["`[\]]/g, '').toLowerCase();
    if (!rawTable) continue;
    referencedTables.add(rawTable);
    const rawAlias = (match[2] || '').toLowerCase();
    if (rawAlias && !ALIAS_STOP_WORDS.has(rawAlias)) {
      aliases.set(rawAlias, rawTable);
    }
  }
  return { aliases, referencedTables };
}

function findSchemaColumnsForTable(
  tableLower: string,
  entries: Array<[string, string[]]>
): Array<{ tableKey: string; cols: string[] }> {
  const hits: Array<{ tableKey: string; cols: string[] }> = [];
  for (const [tblKey, cols] of entries) {
    const lowerKey = tblKey.toLowerCase();
    const bareTbl = lowerKey.includes('.') ? lowerKey.split('.').pop() || lowerKey : lowerKey;
    if (lowerKey === tableLower || bareTbl === tableLower) {
      hits.push({ tableKey: tblKey, cols });
    }
  }
  return hits;
}

function buildLocalSqlCompletions(
  fullSql: string,
  cursorPos: number,
  linePrefix: string,
  word: { from: number; to: number; text: string } | null,
  schemaMap?: Record<string, string[]>,
  optionsOnlyObjects = false
): Completion[] {
  const entries = schemaMap ? Object.entries(schemaMap) : [];
  const stmtSql = extractCurrentStatement(fullSql, cursorPos);
  const { aliases, referencedTables } = extractStatementAliases(stmtSql);
  const out: Completion[] = [];
  const seen = new Set<string>();

  const pushUnique = (opt: Completion) => {
    const key = `${opt.type || 'text'}:${opt.label.toLowerCase()}`;
    if (seen.has(key)) return;
    seen.add(key);
    out.push(opt);
  };

  const dotQualifierMatch = linePrefix.match(/([\w$]+)\.([\w$]*)$/);
  if (dotQualifierMatch) {
    const qual = dotQualifierMatch[1].toLowerCase();
    const colPrefix = (dotQualifierMatch[2] || '').toLowerCase();
    const resolvedTable = aliases.get(qual) || qual;

    const tableHits = findSchemaColumnsForTable(resolvedTable, entries);
    for (const hit of tableHits) {
      hit.cols.forEach((col, idx) => {
        const lowerCol = col.toLowerCase();
        if (!colPrefix || lowerCol.startsWith(colPrefix) || lowerCol.includes(colPrefix)) {
          const boostBase = lowerCol.startsWith(colPrefix) ? 94 : 80;
          pushUnique({
            label: col,
            type: 'property',
            detail: `${hit.tableKey} 列`,
            boost: boostBase - Math.min(idx, 30) * 0.2
          });
        }
      });
    }

    // Also match schema-qualified tables like public.orders when typing public.
    for (const [tblKey, cols] of entries) {
      const lowerKey = tblKey.toLowerCase();
      if (lowerKey.startsWith(`${qual}.`)) {
        const bareName = tblKey.slice(qual.length + 1);
        const lowerBare = bareName.toLowerCase();
        if (!colPrefix || lowerBare.startsWith(colPrefix) || lowerBare.includes(colPrefix)) {
          pushUnique({
            label: bareName,
            type: 'class',
            detail: `${cols.length} 列`,
            boost: lowerBare.startsWith(colPrefix) ? 90 : 76
          });
        }
      }
    }

    return out.slice(0, 80);
  }

  const prefix = (word?.text || '').toLowerCase();
  const matchesPrefix = (candidate: string) => {
    if (!prefix) return true;
    const lc = candidate.toLowerCase();
    return lc.startsWith(prefix) || lc.includes(prefix);
  };
  const prefixBoost = (candidate: string, exactStartBoost: number, containsBoost: number) =>
    !prefix || candidate.toLowerCase().startsWith(prefix) ? exactStartBoost : containsBoost;

  const isTableClause =
    /\b(FROM|JOIN|UPDATE|INTO|TABLE|VIEW|TRUNCATE|DESC|DESCRIBE|EXPLAIN)\s+[\w$]*$/i.test(linePrefix);
  const isExprClause =
    /(?:\b(?:SELECT|WHERE|ON|AND|OR|SET|BY|HAVING|CASE|WHEN)|,|\()\s+[\w$]*$/i.test(linePrefix);
  const afterSelectProjection = /\bSELECT(?:\s+(?:ALL|DISTINCT))?\s+[\w$]*$/i.test(linePrefix);
  const hasFromInStmt = /\bFROM\b/i.test(stmtSql) || referencedTables.size > 0;

  if (afterSelectProjection && !hasFromInStmt && !optionsOnlyObjects) {
    if (!prefix || '*'.startsWith(prefix)) {
      pushUnique({
        label: '* FROM',
        type: 'snippet',
        detail: '查询全部字段并指定表',
        boost: 98,
        apply: (view, completion, from, to) => {
          const insertText = '* FROM table_name';
          view.dispatch({
            changes: { from, to, insert: insertText },
            selection: { anchor: from + 7, head: from + 17 },
            userEvent: 'input.complete',
            annotations: pickedCompletion.of(completion)
          });
        }
      });
      pushUnique({
        label: '*',
        type: 'snippet',
        detail: '所有列',
        boost: 95
      });
    }
    if (!prefix || 'count(*)'.startsWith(prefix)) {
      pushUnique({
        label: 'COUNT(*)',
        type: 'snippet',
        detail: '统计行数',
        boost: 92,
        apply: (view, completion, from, to) => {
          const insertText = 'COUNT(*) FROM table_name';
          view.dispatch({
            changes: { from, to, insert: insertText },
            selection: { anchor: from + 14, head: from + 24 },
            userEvent: 'input.complete',
            annotations: pickedCompletion.of(completion)
          });
        }
      });
    }
    if (!prefix || 'distinct'.startsWith(prefix)) {
      pushUnique({
        label: 'DISTINCT',
        type: 'keyword',
        detail: '去重',
        boost: 90
      });
    }
  }

  if (entries.length > 0 && (!isTableClause || isExprClause)) {
    for (const refTbl of referencedTables) {
      const hits = findSchemaColumnsForTable(refTbl, entries);
      for (const hit of hits) {
        hit.cols.forEach((col, idx) => {
          if (matchesPrefix(col)) {
            pushUnique({
              label: col,
              type: 'property',
              detail: `${hit.tableKey} 列`,
              boost: prefixBoost(col, 92, 74) - Math.min(idx, 25) * 0.2
            });
          }
        });
      }
    }
  }

  const allowTableSuggestions = isTableClause || !afterSelectProjection || hasFromInStmt || Boolean(prefix);
  if (allowTableSuggestions) {
    for (const [tblKey, cols] of entries) {
      if (matchesPrefix(tblKey)) {
        const defaultStartBoost = isTableClause ? 95 : afterSelectProjection && !hasFromInStmt ? 28 : 82;
        const defaultContainsBoost = isTableClause ? 78 : afterSelectProjection && !hasFromInStmt ? 18 : 66;
        pushUnique({
          label: tblKey,
          type: 'class',
          detail: `${cols.length} 列`,
          boost: prefixBoost(tblKey, defaultStartBoost, defaultContainsBoost) - (tblKey.includes('.') ? 3 : 0)
        });
      }
    }
  }

  if (optionsOnlyObjects) {
    return out.slice(0, 80);
  }

  if (!isTableClause) {
    LOCAL_SQL_FUNCTIONS.forEach((fn, idx) => {
      if (matchesPrefix(fn)) {
        pushUnique({
          label: fn,
          type: 'function',
          detail: 'SQL 函数',
          boost: prefixBoost(fn, 62, 42) - idx * 0.2,
          apply: (view, completion, from, to) => {
            const insertText = `${fn}()`;
            view.dispatch({
              changes: { from, to, insert: insertText },
              selection: { anchor: from + fn.length + 1 },
              userEvent: 'input.complete',
              annotations: pickedCompletion.of(completion)
            });
          }
        });
      }
    });
  }

  LOCAL_SQL_KEYWORDS.forEach((kw, idx) => {
    if (matchesPrefix(kw)) {
      pushUnique({
        label: kw,
        type: 'keyword',
        detail: '关键字',
        boost: prefixBoost(kw, 56, 36) - idx * 0.2
      });
    }
  });

  out.sort((a, b) => (b.boost ?? 0) - (a.boost ?? 0));
  return out.slice(0, 80);
}

function splitStatementsForFormat(input: string): Array<{ body: string; hasSemicolon: boolean }> {
  const result: Array<{ body: string; hasSemicolon: boolean }> = [];
  let start = 0;
  let inSingle = false;
  let inDouble = false;
  let inBacktick = false;
  let inLineComment = false;
  let inBlockComment = false;

  for (let i = 0; i < input.length; i++) {
    const ch = input[i];
    const nxt = input[i + 1] || '';
    if (inLineComment) {
      if (ch === '\n') inLineComment = false;
      continue;
    }
    if (inBlockComment) {
      if (ch === '*' && nxt === '/') {
        inBlockComment = false;
        i++;
      }
      continue;
    }
    if (!inSingle && !inDouble && !inBacktick) {
      if (ch === '-' && nxt === '-') {
        inLineComment = true;
        i++;
        continue;
      }
      if (ch === '/' && nxt === '*') {
        inBlockComment = true;
        i++;
        continue;
      }
      if (ch === ';') {
        const piece = input.slice(start, i).trim();
        if (piece) result.push({ body: piece, hasSemicolon: true });
        start = i + 1;
        continue;
      }
    }
    if (ch === "'" && !inDouble && !inBacktick) {
      if (inSingle && nxt === "'") i++;
      else inSingle = !inSingle;
    } else if (ch === '"' && !inSingle && !inBacktick) {
      inDouble = !inDouble;
    } else if (ch === '`' && !inSingle && !inDouble) {
      inBacktick = !inBacktick;
    }
  }
  const tail = input.slice(start).trim();
  if (tail) result.push({ body: tail, hasSemicolon: false });
  return result;
}

export function formatSqlQuick(input: string): string {
  const keywords = [
    'SELECT',
    'FROM',
    'WHERE',
    'GROUP BY',
    'ORDER BY',
    'HAVING',
    'LIMIT',
    'OFFSET',
    'LEFT JOIN',
    'RIGHT JOIN',
    'INNER JOIN',
    'JOIN',
    'ON',
    'AND',
    'OR',
    'INSERT INTO',
    'VALUES',
    'UPDATE',
    'SET',
    'DELETE FROM',
    'CREATE TABLE',
    'CREATE OR REPLACE VIEW',
    'CREATE INDEX',
    'ALTER TABLE'
  ];
  const stmts = splitStatementsForFormat(input);
  if (stmts.length === 0) return '';
  return stmts
    .map(({ body, hasSemicolon }) => {
      let formatted = body.replace(/\s+/g, ' ').trim();
      for (const kw of keywords) {
        const re = new RegExp(`\\b${kw}\\b`, 'gi');
        formatted = formatted.replace(re, `\n${kw}`);
      }
      const clean = formatted
        .replace(/^\n+/, '')
        .split('\n')
        .map((line) => (line.startsWith('AND ') || line.startsWith('OR ') ? `  ${line}` : line))
        .join('\n');
      return hasSemicolon ? `${clean};` : clean;
    })
    .join('\n\n');
}

export function formatJsonQuick(input: string): string {
  try {
    return JSON.stringify(JSON.parse(input), null, 2);
  } catch {
    return input;
  }
}

export const CodeMirrorEditor: React.FC<CodeMirrorEditorProps> = ({
  value,
  onChange,
  onSelectionChange,
  onCursorChange,
  onRunShortcut,
  onRequestCompletions,
  onLookupSymbol,
  onGotoSymbol,
  diagnostics,
  jumpToLine,
  language = 'sql',
  dialect,
  readOnly = false,
  flat = false,
  height = '100%',
  schemaTables
}) => {
  const hostRef = useRef<HTMLDivElement>(null);
  const viewRef = useRef<EditorView | null>(null);
  const themeComp = useRef(new Compartment());
  const langComp = useRef(new Compartment());
  const readOnlyComp = useRef(new Compartment());
  const completionAbortRef = useRef<AbortController | null>(null);
  const languageRef = useRef<CodeLanguage>(language);
  const dialectRef = useRef<string | undefined>(dialect);
  const readOnlyRef = useRef<boolean>(readOnly);
  const schemaTablesRef = useRef<Record<string, string[]> | undefined>(schemaTables);
  const onChangeRef = useRef(onChange);
  const onSelectionRef = useRef(onSelectionChange);
  const onCursorChangeRef = useRef(onCursorChange);
  const onRunShortcutRef = useRef(onRunShortcut);
  const onRequestCompletionsRef = useRef(onRequestCompletions);
  const onLookupSymbolRef = useRef(onLookupSymbol);
  const onGotoSymbolRef = useRef(onGotoSymbol);
  const diagnosticsRef = useRef<SqlDiagnosticItem[]>(diagnostics || []);
  languageRef.current = language;
  dialectRef.current = dialect;
  readOnlyRef.current = readOnly;
  schemaTablesRef.current = schemaTables;
  onChangeRef.current = onChange;
  onSelectionRef.current = onSelectionChange;
  onCursorChangeRef.current = onCursorChange;
  onRunShortcutRef.current = onRunShortcut;
  onRequestCompletionsRef.current = onRequestCompletions;
  onLookupSymbolRef.current = onLookupSymbol;
  onGotoSymbolRef.current = onGotoSymbol;
  diagnosticsRef.current = diagnostics || [];

  const { themeSpec } = useApp();

  const buildThemeExt = () => {
    const ed = themeSpec.editor;
    return EditorView.theme(
      {
        '&': {
          backgroundColor: ed.background,
          color: ed.foreground,
          height: '100%',
          width: '100%'
        },
        '.cm-scroller': {
          overflow: 'auto'
        },
        '.cm-content': {
          caretColor: themeSpec.colors.accent,
          minHeight: '100%',
          paddingBottom: '28px'
        },
        '.cm-cursor, .cm-dropCursor': {
          borderLeftColor: themeSpec.colors.accent
        },
        '&.cm-focused .cm-selectionBackground': {
          backgroundColor: `${ed.selectionBg} !important`
        },
        '.cm-selectionBackground': {
          backgroundColor: `color-mix(in srgb, ${ed.selectionBg} 60%, transparent) !important`
        },
        '.cm-content ::selection': {
          backgroundColor: ed.selectionBg,
          color: ed.selectionFg
        },
        '.cm-activeLine': {
          backgroundColor: `color-mix(in srgb, ${themeSpec.colors.bgHover} 42%, transparent)`
        },
        '.cm-gutters': {
          backgroundColor: ed.gutterBg,
          color: ed.gutterText,
          borderRight: `1px solid ${themeSpec.colors.borderSubtle}`
        },
        '.cm-activeLineGutter': {
          backgroundColor: `color-mix(in srgb, ${themeSpec.colors.bgHover} 58%, transparent)`,
          color: themeSpec.colors.textPrimary
        },
        '.cm-foldPlaceholder': {
          backgroundColor: ed.foldBadgeBg,
          color: ed.foldBadgeFg,
          border: 'none',
          padding: '0 4px',
          borderRadius: '3px'
        },
        '.cm-matchingBracket': {
          backgroundColor: ed.pairBg,
          outline: `1px solid ${themeSpec.colors.accentBorder}`
        }
      },
      { dark: themeSpec.isDark }
    );
  };

  const buildLangExt = () => {
    if (language === 'json') return json();
    if (language === 'xml') return xml();
    if (language === 'yaml') return yaml();
    if (language === 'text') return [];
    const sqlDialect = resolveSqlDialect(dialect);
    return onRequestCompletionsRef.current
      ? new LanguageSupport(sqlDialect.language)
      : sql({ dialect: sqlDialect, schema: schemaTables });
  };

  useEffect(() => {
    if (!hostRef.current) return;

    const stableSqlCompletionSource = async (context: CompletionContext): Promise<CompletionResult | null> => {
      if (languageRef.current !== 'sql') return null;
      const requester = onRequestCompletionsRef.current;

      const fullSql = context.state.doc.toString();
      const lineObj = context.state.doc.lineAt(context.pos);
      const linePrefix = lineObj.text.slice(0, context.pos - lineObj.from);
      const word = context.matchBefore(/[\w$]+/);
      const dotMatch = context.matchBefore(/\.[\w$]*$/);
      const clauseReady = shouldAutoTriggerCompletion(linePrefix);
      const starMatch = findStarExpansionAtCursor(
        fullSql,
        context.pos,
        schemaTablesRef.current,
        dialectRef.current,
        true
      );
      const isQualifiedStarTrigger =
        context.pos >= 2 && fullSql[context.pos - 1] === '*' && fullSql[context.pos - 2] === '.';
      if (!context.explicit && !word && !dotMatch && !clauseReady && !starMatch && !isQualifiedStarTrigger) {
        return null;
      }

      if (completionAbortRef.current) {
        completionAbortRef.current.abort();
      }
      const controller = new AbortController();
      completionAbortRef.current = controller;

      let res: CompleteSqlResponse | null = null;
      if (requester) {
        try {
          res = await requester({
            sql: fullSql,
            cursor: context.pos,
            explicit: context.explicit,
            signal: controller.signal
          });
        } catch {
          res = null;
        }
      }
      if (controller.signal.aborted || context.aborted) {
        return null;
      }
      if (res?.suppressed && !context.explicit && !starMatch && !isQualifiedStarTrigger) {
        return null;
      }

      const fallbackFrom = starMatch && starMatch.from < starMatch.to ? starMatch.from : word ? word.from : context.pos;
      const fallbackTo = starMatch && starMatch.from < starMatch.to ? starMatch.to : context.pos;
      const items = res?.items || [];
      const hasServerItems = items.length > 0;
      let resultFrom =
        hasServerItems && res && typeof res.from === 'number' && res.from >= 0
          ? res.from
          : fallbackFrom;
      let resultTo =
        hasServerItems && res && typeof res.to === 'number' && res.to >= resultFrom
          ? res.to
          : fallbackTo;
      const total = Math.max(items.length, 1);

      let options: Completion[] = items.map((item, idx) => {
        const cmType = mapCompletionKind(item.kind);
        const itemFrom = typeof item.from === 'number' && item.from >= 0 ? item.from : resultFrom;
        const itemTo = typeof item.to === 'number' && item.to >= itemFrom ? item.to : resultTo;
        const insertText = item.insertText || item.label;
        const hasCursorOffset =
          typeof item.cursor === 'number' && item.cursor >= 0 && item.cursor <= insertText.length;

        return {
          label: item.label,
          type: cmType,
          detail: item.detail || undefined,
          info: item.comment || undefined,
          boost: Math.max(-99, Math.min(99, 99 - Math.floor((idx / total) * 90))),
          apply: (view, completion, from, to) => {
            const docLen = view.state.doc.length;
            const startDelta = Math.max(0, resultFrom - itemFrom);
            const endDelta = Math.max(0, itemTo - resultTo);
            const replaceFrom = Math.max(0, Math.min(docLen, from - startDelta));
            const replaceTo = Math.max(replaceFrom, Math.min(docLen, to + endDelta));
            const anchor = replaceFrom + (hasCursorOffset ? item.cursor! : insertText.length);
            const selLen =
              hasCursorOffset && typeof item.selection === 'number' ? Math.max(0, item.selection) : 0;
            const head = Math.min(replaceFrom + insertText.length, anchor + selLen);
            view.dispatch({
              changes: { from: replaceFrom, to: replaceTo, insert: insertText },
              selection: { anchor, head },
              userEvent: 'input.complete',
              annotations: pickedCompletion.of(completion)
            });
          }
        };
      });

      const coldMergeEligible =
        Boolean(dotMatch) ||
        /\b(FROM|JOIN|UPDATE|INTO|TABLE|VIEW|TRUNCATE|DESC|DESCRIBE|EXPLAIN)\s+[\w$]*$/i.test(linePrefix) ||
        /\b(?:FROM|JOIN|UPDATE|INTO)\b/i.test(extractCurrentStatement(fullSql, context.pos));
      if (options.length > 0 && res && !res.metadataFresh && coldMergeEligible && schemaTablesRef.current) {
        const localObjs = buildLocalSqlCompletions(
          fullSql,
          context.pos,
          linePrefix,
          word,
          schemaTablesRef.current,
          true
        );
        if (localObjs.length > 0) {
          const seenLabels = new Set(options.map((o) => o.label.toLowerCase()));
          const extraObjs = localObjs.filter((o) => !seenLabels.has(o.label.toLowerCase()));
          if (extraObjs.length > 0) {
            const firstKwIdx = options.findIndex((o) => o.type === 'keyword');
            if (firstKwIdx >= 0) {
              options = [
                ...options.slice(0, firstKwIdx),
                ...extraObjs,
                ...options.slice(firstKwIdx)
              ];
            } else {
              options = [...options, ...extraObjs];
            }
          }
        }
      }

      if (options.length === 0) {
        options = buildLocalSqlCompletions(
          fullSql,
          context.pos,
          linePrefix,
          word,
          schemaTablesRef.current,
          false
        );
      }

      if (starMatch && !options.some((o) => o.label === '展开全部字段')) {
        if (options.length === 0) {
          resultFrom = starMatch.from;
          resultTo = starMatch.to;
        }
        const expandCompletion: Completion = {
          label: '展开全部字段',
          type: 'snippet',
          detail: `${starMatch.ownerLabel} · ${starMatch.columnCount} 列`,
          info: starMatch.previewText,
          boost: 100,
          apply: (view, completion) => {
            const docLen = view.state.doc.length;
            const replaceFrom = Math.max(0, Math.min(docLen, starMatch.from));
            const replaceTo = Math.max(replaceFrom, Math.min(docLen, starMatch.to));
            view.dispatch({
              changes: { from: replaceFrom, to: replaceTo, insert: starMatch.insertText },
              selection: { anchor: replaceFrom + starMatch.insertText.length },
              userEvent: 'input.complete',
              annotations: pickedCompletion.of(completion)
            });
          }
        };
        options = [expandCompletion, ...options];
      }

      if (options.length === 0) return null;

      const typedPrefix = context.state.sliceDoc(resultFrom, resultTo).toLowerCase();

      return {
        from: resultFrom,
        to: resultTo,
        options,
        filter: false,
        getMatch: (completion) => {
          if (!typedPrefix || typedPrefix === '*') return [];
          const idx = completion.label.toLowerCase().indexOf(typedPrefix);
          return idx >= 0 ? [idx, idx + typedPrefix.length] : [];
        }
      };
    };

    const backendCompletionExt = EditorState.languageData.of(() => [
      {
        autocomplete: stableSqlCompletionSource
      }
    ]);

    const symbolHoverExt = hoverTooltip(
      async (view, pos) => {
        if (languageRef.current !== 'sql') return null;
        const diagHit = findDiagnosticsAtPos(view.state.doc, pos, diagnosticsRef.current);
        const lookup = onLookupSymbolRef.current;
        const docStr = view.state.doc.toString();
        const ch = docStr[pos] || docStr[pos - 1] || '';

        const hoverStar =
          !readOnlyRef.current && (docStr[pos] === '*' || docStr[pos - 1] === '*')
            ? findStarExpansionAtCursor(
                docStr,
                docStr[pos] === '*' ? pos + 1 : pos,
                schemaTablesRef.current,
                dialectRef.current,
                false
              )
            : null;

        let info: SymbolInfoResponse | null = null;
        if (lookup && /[\w$]/.test(ch)) {
          try {
            info = await lookup({ sql: docStr, cursor: pos });
          } catch {
            info = null;
          }
        }
        const symbolFound = Boolean(info && info.found);

        if (diagHit.matches.length === 0 && !symbolFound && !hoverStar) {
          return null;
        }

        const start =
          hoverStar
            ? hoverStar.from
            : symbolFound && typeof info?.from === 'number' && info.from >= 0
            ? info.from
            : diagHit.matches.length > 0
            ? diagHit.from
            : pos;
        const end =
          hoverStar
            ? hoverStar.to
            : symbolFound && typeof info?.to === 'number' && info.to >= start
            ? info.to
            : diagHit.matches.length > 0
            ? diagHit.to
            : pos;

        return {
          pos: start,
          end,
          above: true,
          create: () => {
            const card = document.createElement('div');
            card.className = 'qs-cm-hover-card';

            if (diagHit.matches.length > 0) {
              diagHit.matches.forEach((diag) => {
                const diagEl = document.createElement('div');
                const sev = diag.severity === 'error' || diag.severity === 'warning' ? diag.severity : 'info';
                diagEl.className = `qs-cm-hover-diag qs-cm-hover-diag--${sev}`;

                const head = document.createElement('div');
                head.className = 'qs-cm-hover-diag-head';

                const sevPill = document.createElement('span');
                sevPill.className = 'qs-cm-hover-diag-sev';
                sevPill.textContent = sev === 'error' ? '错误' : sev === 'warning' ? '警告' : '信息';
                head.appendChild(sevPill);

                if (diag.code) {
                  const codeEl = document.createElement('span');
                  codeEl.className = 'qs-cm-hover-diag-code qs-mono';
                  codeEl.textContent = `[${diag.code}]`;
                  head.appendChild(codeEl);
                }

                const locEl = document.createElement('span');
                locEl.className = 'qs-cm-hover-diag-loc qs-mono';
                locEl.textContent = `L${diag.line || 1}:C${diag.column || 1}`;
                head.appendChild(locEl);

                diagEl.appendChild(head);

                const msgEl = document.createElement('div');
                msgEl.className = 'qs-cm-hover-diag-msg';
                msgEl.textContent = diag.message;
                diagEl.appendChild(msgEl);

                card.appendChild(diagEl);
              });
            }

            if (symbolFound && info) {
              if (diagHit.matches.length > 0) {
                const divider = document.createElement('div');
                divider.className = 'qs-cm-hover-divider';
                card.appendChild(divider);
              }

              const header = document.createElement('div');
              header.className = 'qs-cm-hover-header';
              const badge = document.createElement('span');
              badge.className = 'qs-cm-hover-kind';
              badge.textContent = (info.kind || 'OBJECT').toUpperCase();
              const title = document.createElement('strong');
              title.className = 'qs-cm-hover-name qs-mono';
              title.textContent = info.schema ? `${info.schema}.${info.name}` : info.name;
              header.appendChild(badge);
              header.appendChild(title);
              card.appendChild(header);

              const detailText = info.signature || info.detail;
              if (detailText) {
                const det = document.createElement('div');
                det.className = 'qs-cm-hover-detail qs-mono';
                det.textContent = detailText;
                card.appendChild(det);
              }

              if (info.comment) {
                const cmt = document.createElement('div');
                cmt.className = 'qs-cm-hover-comment';
                cmt.textContent = info.comment;
                card.appendChild(cmt);
              }

              if (Array.isArray(info.columns) && info.columns.length > 0) {
                const colsWrap = document.createElement('div');
                colsWrap.className = 'qs-cm-hover-cols';
                info.columns.slice(0, 8).forEach((col) => {
                  const row = document.createElement('div');
                  row.className = 'qs-cm-hover-col-row qs-mono';
                  const colLeft = document.createElement('span');
                  colLeft.textContent = col.primaryKey ? `PK ${col.name}` : col.name;
                  const colRight = document.createElement('span');
                  colRight.className = 'qs-cm-hover-col-type';
                  colRight.textContent = col.type;
                  row.appendChild(colLeft);
                  row.appendChild(colRight);
                  colsWrap.appendChild(row);
                });
                if (info.columns.length > 8) {
                  const more = document.createElement('div');
                  more.className = 'qs-cm-hover-col-more';
                  more.textContent = `+${info.columns.length - 8} 个字段`;
                  colsWrap.appendChild(more);
                }
                card.appendChild(colsWrap);
              }

              if (onGotoSymbolRef.current) {
                const btn = document.createElement('button');
                btn.type = 'button';
                btn.className = 'qs-cm-hover-hint qs-cm-hover-goto-btn';
                btn.textContent = '查看对象定义（⌘/Ctrl+单击）';
                btn.addEventListener('mousedown', (ev) => {
                  ev.preventDefault();
                  ev.stopPropagation();
                });
                btn.addEventListener('click', (ev) => {
                  ev.preventDefault();
                  ev.stopPropagation();
                  onGotoSymbolRef.current?.(info);
                });
                card.appendChild(btn);
              }
            }

            if (hoverStar) {
              if (diagHit.matches.length > 0 || (symbolFound && info)) {
                const divider = document.createElement('div');
                divider.className = 'qs-cm-hover-divider';
                card.appendChild(divider);
              }
              const header = document.createElement('div');
              header.className = 'qs-cm-hover-header';
              const badge = document.createElement('span');
              badge.className = 'qs-cm-hover-kind';
              badge.textContent = 'SELECT *';
              const title = document.createElement('strong');
              title.className = 'qs-cm-hover-name qs-mono';
              title.textContent = `${hoverStar.ownerLabel} · ${hoverStar.columnCount} 列`;
              header.appendChild(badge);
              header.appendChild(title);
              card.appendChild(header);

              const det = document.createElement('div');
              det.className = 'qs-cm-hover-detail qs-mono';
              det.textContent =
                hoverStar.previewText.length > 160
                  ? `${hoverStar.previewText.slice(0, 157)}...`
                  : hoverStar.previewText;
              card.appendChild(det);

              const expandBtn = document.createElement('button');
              expandBtn.type = 'button';
              expandBtn.className = 'qs-cm-hover-hint qs-cm-hover-goto-btn';
              expandBtn.textContent = `展开全部字段 (${hoverStar.columnCount} 列)`;
              expandBtn.addEventListener('mousedown', (ev) => {
                ev.preventDefault();
                ev.stopPropagation();
              });
              expandBtn.addEventListener('click', (ev) => {
                ev.preventDefault();
                ev.stopPropagation();
                const docLen = view.state.doc.length;
                const rFrom = Math.max(0, Math.min(docLen, hoverStar.from));
                const rTo = Math.max(rFrom, Math.min(docLen, hoverStar.to));
                view.dispatch({
                  changes: { from: rFrom, to: rTo, insert: hoverStar.insertText },
                  selection: { anchor: rFrom + hoverStar.insertText.length }
                });
                view.focus();
              });
              card.appendChild(expandBtn);
            }

            return { dom: card };
          }
        };
      },
      { hoverTime: 320 }
    );

    const symbolGotoExt = EditorView.domEventHandlers({
      mousedown: (event, view) => {
        if (languageRef.current !== 'sql') return false;
        if (!(event.metaKey || event.ctrlKey) || event.button !== 0) return false;
        const lookup = onLookupSymbolRef.current;
        const gotoFn = onGotoSymbolRef.current;
        if (!lookup || !gotoFn) return false;
        const pos = view.posAtCoords({ x: event.clientX, y: event.clientY });
        if (pos === null) return false;
        const docStr = view.state.doc.toString();
        const ch = docStr[pos] || docStr[pos - 1] || '';
        if (!/[\w$]/.test(ch)) return false;

        event.preventDefault();
        void lookup({ sql: docStr, cursor: pos }).then((info) => {
          if (info && info.found) {
            gotoFn(info);
          }
        });
        return true;
      }
    });

    const state = EditorState.create({
      doc: value,
      extensions: [
        basicSetup,
        autocompletion({
          icons: false,
          maxRenderedOptions: 80,
          closeOnBlur: true,
          activateOnTyping: true,
          activateOnTypingDelay: 25,
          interactionDelay: 20,
          selectOnOpen: true,
          addToOptions: [
            {
              render: (completion) => {
                const badge = document.createElement('span');
                const kindKey = completion.type || 'text';
                badge.className = `qs-cm-comp-badge qs-cm-comp-badge--${kindKey}`;
                badge.textContent = completionBadgeLabel(kindKey);
                return badge;
              },
              position: 20
            }
          ]
        }),
        diagnosticsField,
        backendCompletionExt,
        symbolHoverExt,
        symbolGotoExt,
        Prec.highest(
          keymap.of([
            {
              key: 'Mod-Enter',
              run: () => {
                if (onRunShortcutRef.current) {
                  onRunShortcutRef.current();
                  return true;
                }
                return false;
              }
            },
            {
              key: 'Ctrl-Space',
              run: (view) => startCompletion(view)
            },
            {
              key: 'Alt-Space',
              run: (view) => startCompletion(view)
            },
            {
              key: 'Tab',
              run: (view) => (completionStatus(view.state) === 'active' ? acceptCompletion(view) : false)
            }
          ])
        ),
        keymap.of([indentWithTab]),
        themeComp.current.of(buildThemeExt()),
        langComp.current.of(buildLangExt()),
        readOnlyComp.current.of([
          EditorState.readOnly.of(readOnly)
        ]),
        EditorView.updateListener.of((update) => {
          if (update.docChanged) {
            onChangeRef.current?.(update.state.doc.toString());
            const isUserInput = update.transactions.some((tr) => tr.isUserEvent('input.type'));
            if (isUserInput && onRequestCompletionsRef.current) {
              const head = update.state.selection.main.head;
              const lineObj = update.state.doc.lineAt(head);
              const linePrefix = lineObj.text.slice(0, head - lineObj.from);
              if (shouldAutoTriggerCompletion(linePrefix) && !completionStatus(update.state)) {
                window.requestAnimationFrame(() => {
                  if (viewRef.current && !completionStatus(viewRef.current.state)) {
                    startCompletion(viewRef.current);
                  }
                });
              }
            }
          }
          if (update.selectionSet || update.docChanged) {
            const sel = update.state.selection.main;
            const text = sel.empty ? '' : update.state.sliceDoc(sel.from, sel.to);
            onSelectionRef.current?.(text);
            const lineInfo = update.state.doc.lineAt(sel.head);
            onCursorChangeRef.current?.({ line: lineInfo.number, offset: sel.head });
          }
        })
      ]
    });

    const view = new EditorView({ state, parent: hostRef.current });
    viewRef.current = view;
    if (diagnostics && diagnostics.length > 0) {
      view.dispatch({ effects: setDiagnosticsEffect.of(diagnostics) });
    }
    const resizeObserver =
      typeof ResizeObserver !== 'undefined'
        ? new ResizeObserver((entries) => {
            const entry = entries[0];
            if (entry && entry.contentRect.width > 0 && entry.contentRect.height > 0) {
              view.requestMeasure();
            }
          })
        : null;
    if (resizeObserver && hostRef.current) {
      resizeObserver.observe(hostRef.current);
    }
    return () => {
      resizeObserver?.disconnect();
      completionAbortRef.current?.abort();
      view.destroy();
      viewRef.current = null;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    const view = viewRef.current;
    if (!view) return;
    const current = view.state.doc.toString();
    if (current !== value) {
      view.dispatch({
        changes: { from: 0, to: current.length, insert: value }
      });
    }
  }, [value]);

  useEffect(() => {
    const view = viewRef.current;
    if (!view) return;
    view.dispatch({
      effects: setDiagnosticsEffect.of(diagnostics || [])
    });
  }, [diagnostics]);

  useEffect(() => {
    const view = viewRef.current;
    if (!view || !jumpToLine || jumpToLine.line < 1) return;
    const clampedLine = Math.min(jumpToLine.line, view.state.doc.lines);
    const lineInfo = view.state.doc.line(clampedLine);
    view.dispatch({
      selection: { anchor: lineInfo.from },
      effects: EditorView.scrollIntoView(lineInfo.from, { y: 'center' })
    });
    view.focus();
  }, [jumpToLine]);

  useEffect(() => {
    viewRef.current?.dispatch({
      effects: themeComp.current.reconfigure(buildThemeExt())
    });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [themeSpec]);

  useEffect(() => {
    viewRef.current?.dispatch({
      effects: langComp.current.reconfigure(buildLangExt())
    });
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [language, dialect]);

  useEffect(() => {
    viewRef.current?.dispatch({
      effects: readOnlyComp.current.reconfigure([
        EditorState.readOnly.of(readOnly)
      ])
    });
  }, [readOnly]);

  return (
    <div
      ref={hostRef}
      className={flat ? 'qs-cm-wrapper qs-cm-wrapper--flat' : 'qs-cm-wrapper'}
      style={{
        height,
        flex: height === '100%' ? '1 1 0' : undefined,
        minHeight: 0,
        minWidth: 0
      }}
    />
  );
};
