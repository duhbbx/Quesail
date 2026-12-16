import React, { useEffect, useRef } from 'react';
import { basicSetup } from 'codemirror';
import { EditorState, Compartment, Prec, RangeSetBuilder, StateEffect, StateField } from '@codemirror/state';
import { Decoration, type DecorationSet, EditorView, keymap } from '@codemirror/view';
import { defaultKeymap, indentWithTab } from '@codemirror/commands';
import { sql, PostgreSQL, MySQL } from '@codemirror/lang-sql';
import { json } from '@codemirror/lang-json';
import { xml } from '@codemirror/lang-xml';
import { yaml } from '@codemirror/lang-yaml';
import { foldGutter, bracketMatching } from '@codemirror/language';
import { useApp } from '../contexts/AppContext';
import type { SqlDiagnosticItem } from '../types/api';

export type CodeLanguage = 'sql' | 'json' | 'xml' | 'yaml' | 'text';

interface CodeMirrorEditorProps {
  value: string;
  onChange?: (val: string) => void;
  onSelectionChange?: (selectedText: string) => void;
  onCursorChange?: (pos: { line: number; offset: number }) => void;
  onRunShortcut?: () => void;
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
  for (const item of items) {
    const lineNum = Math.max(1, Math.min(item.line || 1, doc.lines));
    const existing = perLine.get(lineNum);
    if (!existing || SEVERITY_RANK[item.severity] > SEVERITY_RANK[existing]) {
      perLine.set(lineNum, item.severity);
    }
  }
  const sortedLines = Array.from(perLine.entries()).sort((a, b) => a[0] - b[0]);
  const builder = new RangeSetBuilder<Decoration>();
  for (const [lineNum, sev] of sortedLines) {
    const line = doc.line(lineNum);
    const cls =
      sev === 'error'
        ? 'qs-cm-diag-error-line'
        : sev === 'warning'
        ? 'qs-cm-diag-warning-line'
        : 'qs-cm-diag-info-line';
    builder.add(line.from, line.from, Decoration.line({ class: cls }));
  }
  return builder.finish();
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
  if (['mysql', 'mariadb', 'tidb', 'oceanbase'].some((k) => d.includes(k))) {
    return MySQL;
  }
  return PostgreSQL;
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
  const onChangeRef = useRef(onChange);
  const onSelectionRef = useRef(onSelectionChange);
  const onCursorChangeRef = useRef(onCursorChange);
  const onRunShortcutRef = useRef(onRunShortcut);
  onChangeRef.current = onChange;
  onSelectionRef.current = onSelectionChange;
  onCursorChangeRef.current = onCursorChange;
  onRunShortcutRef.current = onRunShortcut;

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
    return sql({ dialect: sqlDialect, schema: schemaTables });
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
