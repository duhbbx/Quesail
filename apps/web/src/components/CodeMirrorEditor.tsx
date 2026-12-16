import React, { useEffect, useRef } from 'react';
import { basicSetup } from 'codemirror';
import { EditorState, Compartment } from '@codemirror/state';
import { EditorView, keymap } from '@codemirror/view';
import { defaultKeymap, indentWithTab } from '@codemirror/commands';
import { sql, PostgreSQL, MySQL } from '@codemirror/lang-sql';
import { json } from '@codemirror/lang-json';
import { xml } from '@codemirror/lang-xml';
import { yaml } from '@codemirror/lang-yaml';
import { foldGutter, bracketMatching } from '@codemirror/language';
import { useApp } from '../contexts/AppContext';

export type CodeLanguage = 'sql' | 'json' | 'xml' | 'yaml' | 'text';

interface CodeMirrorEditorProps {
  value: string;
  onChange?: (val: string) => void;
  onSelectionChange?: (selectedText: string) => void;
  language?: CodeLanguage;
  dialect?: string;
  readOnly?: boolean;
  height?: string | number;
  schemaTables?: Record<string, string[]>;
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
  language = 'sql',
  dialect,
  readOnly = false,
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
  onChangeRef.current = onChange;
  onSelectionRef.current = onSelectionChange;

  const { themeSpec } = useApp();

  const buildThemeExt = () => {
    const ed = themeSpec.editor;
    return EditorView.theme(
      {
        '&': {
          backgroundColor: ed.background,
          color: ed.foreground,
          height: '100%'
        },
        '.cm-content': {
          caretColor: themeSpec.colors.accent
        },
        '.cm-cursor, .cm-dropCursor': {
          borderLeftColor: themeSpec.colors.accent
        },
        '&.cm-focused .cm-selectionBackground, .cm-selectionBackground, .cm-content ::selection': {
          backgroundColor: ed.selectionBg,
          color: ed.selectionFg
        },
        '.cm-activeLine': {
          backgroundColor: ed.currentLineBg
        },
        '.cm-gutters': {
          backgroundColor: ed.gutterBg,
          color: ed.gutterText,
          borderRight: `1px solid ${themeSpec.colors.borderSubtle}`
        },
        '.cm-activeLineGutter': {
          backgroundColor: ed.currentLineBg,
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
    const sqlDialect = dialect === 'mysql' ? MySQL : PostgreSQL;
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
          if (update.selectionSet) {
            const sel = update.state.selection.main;
            const text = sel.empty ? '' : update.state.sliceDoc(sel.from, sel.to);
            onSelectionRef.current?.(text);
          }
        })
      ]
    });

    const view = new EditorView({ state, parent: hostRef.current });
    viewRef.current = view;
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

  return <div ref={hostRef} className="qs-cm-wrapper" style={{ height }} />;
};
