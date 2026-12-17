import React, { useEffect, useRef } from 'react';
import { basicSetup } from 'codemirror';
import { EditorState, Compartment, Prec, RangeSetBuilder, StateEffect, StateField } from '@codemirror/state';
import { Decoration, type DecorationSet, EditorView, hoverTooltip, keymap } from '@codemirror/view';
import { defaultKeymap, indentWithTab } from '@codemirror/commands';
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
import { foldGutter, bracketMatching } from '@codemirror/language';
import { useApp } from '../contexts/AppContext';
import type { CompleteSqlResponse, SqlDiagnosticItem, SymbolInfoResponse } from '../types/api';

export type CodeLanguage = 'sql' | 'json' | 'xml' | 'yaml' | 'text';

export interface CompletionRequest {
  sql: string;
  cursor: number;
  explicit: boolean;
  signal?: AbortSignal;
}

interface CmCompletionContext {
  pos: number;
  explicit: boolean;
  aborted?: boolean;
  state: EditorState;
  matchBefore: (expr: RegExp) => { from: number; to: number; text: string } | null;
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
    'CREATE INDEX',
    'ALTER TABLE'
  ];
  let formatted = input.replace(/\s+/g, ' ').trim();
  for (const kw of keywords) {
    const re = new RegExp(`\\b${kw}\\b`, 'gi');
    formatted = formatted.replace(re, `\n${kw}`);
  }
  return formatted
    .replace(/^\n+/, '')
    .split('\n')
    .map((line) => (line.startsWith('AND ') || line.startsWith('OR ') ? `  ${line}` : line))
    .join('\n');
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
  const onChangeRef = useRef(onChange);
  const onSelectionRef = useRef(onSelectionChange);
  const onCursorChangeRef = useRef(onCursorChange);
  const onRunShortcutRef = useRef(onRunShortcut);
  const onRequestCompletionsRef = useRef(onRequestCompletions);
  const onLookupSymbolRef = useRef(onLookupSymbol);
  const onGotoSymbolRef = useRef(onGotoSymbol);
  const diagnosticsRef = useRef<SqlDiagnosticItem[]>(diagnostics || []);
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
          overflow: 'auto',
          alignItems: 'stretch'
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
          minHeight: '100%',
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
    const backendCompletionExt = EditorState.languageData.of(() => [
      {
        autocomplete: async (context: CmCompletionContext) => {
          const requester = onRequestCompletionsRef.current;
          if (!requester) return null;

          const word = context.matchBefore(/[\w$]+/);
          const dotMatch = context.matchBefore(/\.[\w$]*$/);
          if (!context.explicit && !word && !dotMatch) return null;

          if (completionAbortRef.current) {
            completionAbortRef.current.abort();
          }
          const controller = new AbortController();
          completionAbortRef.current = controller;

          if (!context.explicit && !dotMatch) {
            await new Promise<void>((resolve) => window.setTimeout(resolve, 50));
            if (controller.signal.aborted || context.aborted) return null;
          }

          const res = await requester({
            sql: context.state.doc.toString(),
            cursor: context.pos,
            explicit: context.explicit,
            signal: controller.signal
          });
          if (!res || res.suppressed || controller.signal.aborted || !res.items || res.items.length === 0) {
            return null;
          }

          const fallbackFrom = word ? word.from : context.pos;
          const from = typeof res.from === 'number' && res.from >= 0 ? res.from : fallbackFrom;
          const to = typeof res.to === 'number' && res.to >= from ? res.to : context.pos;
          return {
            from,
            to,
            options: res.items.map((item) => ({
              label: item.label,
              apply: item.insertText || item.label,
              type: mapCompletionKind(item.kind),
              detail: item.detail || undefined,
              info: item.comment || undefined,
              boost: 25 + Math.min(Math.max(item.priority || 0, 0), 70)
            })),
            validFor: /^[\w$]*$/
          };
        }
      }
    ]);
    const symbolHoverExt = hoverTooltip(
      async (view, pos) => {
        const diagHit = findDiagnosticsAtPos(view.state.doc, pos, diagnosticsRef.current);
        const lookup = onLookupSymbolRef.current;
        const docStr = view.state.doc.toString();
        const ch = docStr[pos] || docStr[pos - 1] || '';

        let info: SymbolInfoResponse | null = null;
        if (lookup && /[\w$]/.test(ch)) {
          try {
            info = await lookup({ sql: docStr, cursor: pos });
          } catch {
            info = null;
          }
        }
        const symbolFound = Boolean(info && info.found);

        if (diagHit.matches.length === 0 && !symbolFound) {
          return null;
        }

        const start =
          symbolFound && typeof info?.from === 'number' && info.from >= 0
            ? info.from
            : diagHit.matches.length > 0
            ? diagHit.from
            : pos;
        const end =
          symbolFound && typeof info?.to === 'number' && info.to >= start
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
                const hint = document.createElement('div');
                hint.className = 'qs-cm-hover-hint';
                hint.textContent = '⌘/Ctrl+单击跳转';
                card.appendChild(hint);
              }
            }

            return { dom: card };
          }
        };
      },
      { hoverTime: 320 }
    );

    const symbolGotoExt = EditorView.domEventHandlers({
      mousedown: (event, view) => {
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

    return [sql({ dialect: sqlDialect, schema: schemaTables }), backendCompletionExt, symbolHoverExt, symbolGotoExt];
  };

  useEffect(() => {
    if (!hostRef.current) return;
    const state = EditorState.create({
      doc: value,
      extensions: [
        basicSetup,
        foldGutter(),
        bracketMatching(),
        diagnosticsField,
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
            }
          ])
        ),
        keymap.of([...defaultKeymap, indentWithTab]),
        themeComp.current.of(buildThemeExt()),
        langComp.current.of(buildLangExt()),
        readOnlyComp.current.of([
          EditorState.readOnly.of(readOnly),
          EditorView.editable.of(!readOnly)
        ]),
        EditorView.updateListener.of((update) => {
          if (update.docChanged) {
            onChangeRef.current?.(update.state.doc.toString());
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
    return () => {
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
  }, [language, dialect, schemaTables]);

  useEffect(() => {
    viewRef.current?.dispatch({
      effects: readOnlyComp.current.reconfigure([
        EditorState.readOnly.of(readOnly),
        EditorView.editable.of(!readOnly)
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
