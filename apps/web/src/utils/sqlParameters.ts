const PARAM_BIND_STORAGE_KEY = 'quesail_sql_param_bindings_v2';

export interface SqlParamSpan {
  start: number;
  end: number;
  key: string;
}

/**
 * Scans SQL text for parameter placeholders (`{{param}}`, `${param}`, `:param`, `@param`),
 * ignoring string literals, quoted identifiers, and SQL comments.
 */
export function scanSqlParameters(sqlText: string): {
  params: string[];
  spans: SqlParamSpan[];
} {
  const spans: SqlParamSpan[] = [];
  const seen = new Set<string>();
  const params: string[] = [];

  let inSingle = false;
  let inDouble = false;
  let inBacktick = false;
  let inLineComment = false;
  let inBlockComment = false;

  for (let i = 0; i < sqlText.length; i++) {
    const ch = sqlText[i];
    const nxt = sqlText[i + 1] || '';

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
    if (inSingle) {
      if (ch === "'" && nxt === "'") i++;
      else if (ch === '\\' && nxt) i++;
      else if (ch === "'") inSingle = false;
      continue;
    }
    if (inDouble) {
      if (ch === '"' && nxt === '"') i++;
      else if (ch === '"') inDouble = false;
      continue;
    }
    if (inBacktick) {
      if (ch === '`') inBacktick = false;
      continue;
    }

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
    if (ch === "'") {
      inSingle = true;
      continue;
    }
    if (ch === '"') {
      inDouble = true;
      continue;
    }
    if (ch === '`') {
      inBacktick = true;
      continue;
    }

    // {{var}}
    if (ch === '{' && nxt === '{') {
      const m = /^\{\{\s*([a-zA-Z_][a-zA-Z0-9_]*)\s*\}\}/.exec(sqlText.slice(i));
      if (m) {
        const key = m[0];
        spans.push({ start: i, end: i + key.length, key });
        if (!seen.has(key)) {
          seen.add(key);
          params.push(key);
        }
        i += key.length - 1;
        continue;
      }
    }

    // ${var}
    if (ch === '$' && nxt === '{') {
      const m = /^\$\{([a-zA-Z_][a-zA-Z0-9_]*)\}/.exec(sqlText.slice(i));
      if (m) {
        const key = m[0];
        spans.push({ start: i, end: i + key.length, key });
        if (!seen.has(key)) {
          seen.add(key);
          params.push(key);
        }
        i += key.length - 1;
        continue;
      }
    }

    // :param (exclude ::cast) or @param (exclude @@global)
    if (ch === ':' || ch === '@') {
      const prev = i > 0 ? sqlText[i - 1] : '';
      if (prev !== ch && nxt !== ch && !/[a-zA-Z0-9_]/.test(prev) && /[a-zA-Z_]/.test(nxt)) {
        const m = /^[:@]([a-zA-Z_][a-zA-Z0-9_]*)/.exec(sqlText.slice(i));
        if (m) {
          const key = m[0];
          spans.push({ start: i, end: i + key.length, key });
          if (!seen.has(key)) {
            seen.add(key);
            params.push(key);
          }
          i += key.length - 1;
        }
      }
    }
  }

  return { params, spans };
}

export function formatSqlParamLiteral(rawVal: string, autoQuote: boolean): string {
  const trimmed = rawVal.trim();
  if (trimmed === '') return "''";
  if (!autoQuote) return rawVal;
  if (/^-?\d+(\.\d+)?$/.test(trimmed)) return trimmed;
  if (/^(NULL|TRUE|FALSE)$/i.test(trimmed)) return trimmed.toUpperCase();
  if (/^'.*'$/.test(trimmed)) return trimmed;
  return `'${rawVal.replace(/'/g, "''")}'`;
}

export function substituteSqlParameters(
  sqlText: string,
  values: Record<string, string>,
  autoQuote: boolean
): string {
  const { spans } = scanSqlParameters(sqlText);
  if (spans.length === 0) return sqlText;
  let out = '';
  let cursor = 0;
  for (const sp of spans) {
    out += sqlText.slice(cursor, sp.start);
    const val = values[sp.key] ?? '';
    out += formatSqlParamLiteral(val, autoQuote);
    cursor = sp.end;
  }
  out += sqlText.slice(cursor);
  return out;
}

export function loadSavedParamBindings(): Record<string, string> {
  try {
    const raw = localStorage.getItem(PARAM_BIND_STORAGE_KEY);
    return raw ? (JSON.parse(raw) as Record<string, string>) : {};
  } catch {
    return {};
  }
}

export function saveParamBindings(values: Record<string, string>): void {
  try {
    const prev = loadSavedParamBindings();
    localStorage.setItem(PARAM_BIND_STORAGE_KEY, JSON.stringify({ ...prev, ...values }));
  } catch {
    // ignore storage errors
  }
}
