import { EditorState, RangeSetBuilder, StateEffect, StateField } from '@codemirror/state';
import { Decoration, type DecorationSet } from '@codemirror/view';
import { foldService } from '@codemirror/language';
import type { CompletionContext, CompletionResult } from '@codemirror/autocomplete';
import type { SqlDiagnosticItem } from '../types/api';
import type { SqlFoldRegion } from '../api/sqlOutlineClient';
import { matchLiveTemplates } from '../utils/sqlLiveTemplates';
import { expandSqlPostfixAtCursor } from '../utils/sqlV16LiveExtensions';

export const setSqlFoldsEffect = StateEffect.define<SqlFoldRegion[]>();

export const sqlFoldsField = StateField.define<SqlFoldRegion[]>({
  create() {
    return [];
  },
  update(folds, tr) {
    for (const e of tr.effects) {
      if (e.is(setSqlFoldsEffect)) {
        return e.value;
      }
    }
    return folds;
  }
});

export function createLiveTemplateCompletions(getDialect: () => string | undefined) {
  return (context: CompletionContext): CompletionResult | null => {
    const postfix = expandSqlPostfixAtCursor(context.state.doc.toString(), context.pos, getDialect());
    if (postfix) {
      return {
        from: postfix.from,
        to: postfix.to,
        options: [
          {
            label: postfix.label,
            detail: postfix.detail,
            type: 'snippet',
            apply: postfix.apply,
            boost: 20
          }
        ]
      };
    }
    const word = context.matchBefore(/[a-zA-Z_][a-zA-Z0-9_]*/);
    if (!word || (word.from === word.to && !context.explicit)) return null;
    const templates = matchLiveTemplates(getDialect(), word.text);
    if (templates.length === 0) return null;
    return {
      from: word.from,
      options: templates.map((tpl) => ({
        label: tpl.trigger,
        detail: tpl.label,
        info: tpl.description,
        type: 'snippet',
        apply: tpl.body,
        boost: 5
      }))
    };
  };
}

export function createCppSqlFoldExtension() {
  return foldService.of((state, lineStart) => {
    const folds = state.field(sqlFoldsField, false);
    if (!folds || folds.length === 0 || state.doc.lines === 0) return null;
    const lineNo = state.doc.lineAt(lineStart).number;
    let best: SqlFoldRegion | null = null;
    for (const region of folds) {
      if (region.startLine !== lineNo) continue;
      if (region.endLine <= region.startLine || region.endLine > state.doc.lines) continue;
      if (!best || region.endLine > best.endLine) {
        best = region;
      }
    }
    if (!best) return null;
    const startLineObj = state.doc.line(lineNo);
    const endLineObj = state.doc.line(best.endLine);
    if (endLineObj.to <= startLineObj.to) return null;
    return { from: startLineObj.to, to: endLineObj.to };
  });
}

const SEVERITY_RANK: Record<SqlDiagnosticItem['severity'], number> = {
  error: 3,
  warning: 2,
  info: 1
};

function isUnnecessaryDiagnostic(item: SqlDiagnosticItem): boolean {
  return Boolean(
    item.unnecessary ||
      item.code === 'QSQL085' ||
      item.code === 'lint.unused_cte_or_subquery_column' ||
      item.code === 'QSQL013' ||
      item.code === 'lint.unused_cte'
  );
}

export function buildDiagnosticsDecorations(doc: EditorState['doc'], items: SqlDiagnosticItem[]): DecorationSet {
  if (!items || items.length === 0 || doc.lines === 0) return Decoration.none;
  const perLine = new Map<number, SqlDiagnosticItem['severity']>();
  const decoEntries: Array<{ from: number; to: number; side: number; deco: Decoration }> = [];

  for (const item of items) {
    const startLineNum = Math.max(1, Math.min(item.line || 1, doc.lines));
    const endLineNum = Math.max(startLineNum, Math.min(item.endLine || startLineNum, doc.lines));
    const unnecessary = isUnnecessaryDiagnostic(item);
    if (!unnecessary) {
      const existing = perLine.get(startLineNum);
      if (!existing || SEVERITY_RANK[item.severity] > SEVERITY_RANK[existing]) {
        perLine.set(startLineNum, item.severity);
      }
    }
    if (item.column && item.column >= 1 && (unnecessary || item.severity === 'error' || item.severity === 'warning')) {
      const startLine = doc.line(startLineNum);
      const endLine = doc.line(endLineNum);
      const startPos = Math.min(startLine.from + item.column - 1, startLine.to);
      const rawEndCol = item.endColumn && item.endColumn >= 1 ? item.endColumn : item.column + 1;
      let endPos = Math.min(endLine.from + Math.max(0, rawEndCol - 1), endLine.to);
      if (endPos <= startPos && startPos < startLine.to) {
        endPos = Math.min(startLine.to, startPos + 1);
      }
      if (endPos > startPos) {
        const cls = unnecessary
          ? 'qs-cm-diag-unnecessary-mark'
          : item.severity === 'error'
          ? 'qs-cm-diag-error-mark'
          : 'qs-cm-diag-warning-mark';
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

export function findDiagnosticsAtPos(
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

export function appendQuickFixButtonsToCard(
  card: HTMLElement,
  diag: SqlDiagnosticItem,
  view: { state: EditorState; dispatch: (spec: { changes: Array<{ from: number; to: number; insert: string }> }) => void; focus: () => void }
): void {
  const fixes = (diag as SqlDiagnosticItem & { quickFixes?: Array<{ title: string; edits?: Array<{ begin: number; end: number; replacement: string }> }> }).quickFixes;
  if (!fixes || fixes.length === 0) return;
  for (const fix of fixes.slice(0, 3)) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'qs-cm-hover-hint qs-cm-hover-goto-btn';
    btn.textContent = `⚡ 修复: ${fix.title}`;
    btn.addEventListener('mousedown', (ev) => {
      ev.preventDefault();
      ev.stopPropagation();
    });
    btn.addEventListener('click', (ev) => {
      ev.preventDefault();
      ev.stopPropagation();
      const docLen = view.state.doc.length;
      const changes = (fix.edits || [])
        .map((ed) => ({
          from: Math.max(0, Math.min(docLen, ed.begin)),
          to: Math.max(0, Math.min(docLen, Math.max(ed.begin, ed.end))),
          insert: ed.replacement
        }))
        .sort((a, b) => b.from - a.from);
      if (changes.length > 0) {
        view.dispatch({ changes });
        view.focus();
      }
    });
    card.appendChild(btn);
  }
}
