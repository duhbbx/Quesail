export interface StarExpansionMatch {
  from: number;
  to: number;
  insertText: string;
  previewText: string;
  ownerLabel: string;
  columnCount: number;
  columns: string[];
  isQualified: boolean;
}

interface SqlToken {
  kind: 'word' | 'symbol';
  text: string;
  upper: string;
  rawText: string;
  quoted: boolean;
  start: number;
  end: number;
}

interface TableRef {
  schemaName?: string;
  tableName: string;
  alias?: string;
  rawQualifier: string;
}

interface SelectProjectionBlock {
  selectTokenIdx: number;
  projStartIdx: number;
  fromTokenIdx: number;
  depth: number;
  tables: TableRef[];
}

const RESERVED_IDENT_WORDS = new Set([
  'order',
  'group',
  'select',
  'from',
  'where',
  'join',
  'user',
  'desc',
  'asc',
  'key',
  'index',
  'table',
  'column',
  'values',
  'default',
  'primary',
  'references',
  'check',
  'limit',
  'offset',
  'union',
  'all',
  'distinct'
]);

const TABLE_ALIAS_STOP_WORDS = new Set([
  'where',
  'on',
  'using',
  'join',
  'left',
  'right',
  'inner',
  'outer',
  'cross',
  'full',
  'natural',
  'straight_join',
  'group',
  'order',
  'having',
  'limit',
  'offset',
  'fetch',
  'for',
  'union',
  'except',
  'intersect',
  'into',
  'set',
  'values',
  'returning',
  'window',
  'qualify',
  'prewhere',
  'sample',
  'as'
]);

const STATEMENT_BOUNDARY_KEYWORDS = new Set([
  'WHERE',
  'GROUP',
  'HAVING',
  'ORDER',
  'LIMIT',
  'OFFSET',
  'FETCH',
  'UNION',
  'EXCEPT',
  'INTERSECT',
  'FOR',
  'INTO',
  'WINDOW',
  'QUALIFY',
  'PREWHERE',
  'RETURNING'
]);

const JOIN_MODIFIER_WORDS = new Set([
  'LEFT',
  'RIGHT',
  'INNER',
  'OUTER',
  'CROSS',
  'FULL',
  'NATURAL',
  'LATERAL'
]);

function unquoteIdent(raw: string): { clean: string; quoted: boolean } {
  if (raw.length >= 2) {
    const first = raw[0];
    const last = raw[raw.length - 1];
    if (first === '"' && last === '"') {
      return { clean: raw.slice(1, -1).replace(/""/g, '"'), quoted: true };
    }
    if (first === '`' && last === '`') {
      return { clean: raw.slice(1, -1).replace(/``/g, '`'), quoted: true };
    }
    if (first === '[' && last === ']') {
      return { clean: raw.slice(1, -1).replace(/\]\]/g, ']'), quoted: true };
    }
  }
  return { clean: raw, quoted: false };
}

export function quoteIdentIfNeeded(ident: string, dialect?: string): string {
  const needsQuote =
    !/^[a-zA-Z_][a-zA-Z0-9_$]*$/.test(ident) || RESERVED_IDENT_WORDS.has(ident.toLowerCase());
  if (!needsQuote) return ident;
  const d = (dialect || '').toLowerCase();
  if (d.includes('mysql') || d.includes('maria') || d.includes('tidb') || d.includes('doris') || d.includes('starrocks')) {
    return `\`${ident.replace(/`/g, '``')}\``;
  }
  if (d.includes('sqlserver') || d.includes('mssql')) {
    return `[${ident.replace(/\]/g, ']]')}]`;
  }
  return `"${ident.replace(/"/g, '""')}"`;
}

function tokenizeSql(sql: string): SqlToken[] {
  const tokens: SqlToken[] = [];
  const n = sql.length;
  let i = 0;

  while (i < n) {
    const ch = sql[i];
    const nxt = sql[i + 1] || '';

    // Whitespace
    if (/\s/.test(ch)) {
      i++;
      continue;
    }

    // Line comment --
    if (ch === '-' && nxt === '-') {
      i += 2;
      while (i < n && sql[i] !== '\n') i++;
      continue;
    }

    // Block comment /* ... */
    if (ch === '/' && nxt === '*') {
      i += 2;
      while (i < n - 1 && !(sql[i] === '*' && sql[i + 1] === '/')) i++;
      i = Math.min(n, i + 2);
      continue;
    }

    // Single-quoted string '...'
    if (ch === "'") {
      const start = i;
      i++;
      while (i < n) {
        if (sql[i] === "'") {
          if (sql[i + 1] === "'") {
            i += 2;
            continue;
          }
          i++;
          break;
        }
        if (sql[i] === '\\' && i + 1 < n) {
          i += 2;
          continue;
        }
        i++;
      }
      const rawText = sql.slice(start, i);
      tokens.push({
        kind: 'symbol',
        text: rawText,
        upper: rawText,
        rawText,
        quoted: true,
        start,
        end: i
      });
      continue;
    }

    // Quoted identifiers "...", `...`, [...]
    if (ch === '"' || ch === '`' || ch === '[') {
      const closeCh = ch === '[' ? ']' : ch;
      const start = i;
      i++;
      while (i < n) {
        if (sql[i] === closeCh) {
          if (sql[i + 1] === closeCh) {
            i += 2;
            continue;
          }
          i++;
          break;
        }
        i++;
      }
      const rawText = sql.slice(start, i);
      const { clean, quoted } = unquoteIdent(rawText);
      tokens.push({
        kind: 'word',
        text: clean,
        upper: clean.toUpperCase(),
        rawText,
        quoted,
        start,
        end: i
      });
      continue;
    }

    // Unquoted word / identifier / number
    if (/[a-zA-Z0-9_$]/.test(ch)) {
      const start = i;
      i++;
      while (i < n && /[a-zA-Z0-9_$]/.test(sql[i])) i++;
      const rawText = sql.slice(start, i);
      tokens.push({
        kind: 'word',
        text: rawText,
        upper: rawText.toUpperCase(),
        rawText,
        quoted: false,
        start,
        end: i
      });
      continue;
    }

    // Single-char symbol
    tokens.push({
      kind: 'symbol',
      text: ch,
      upper: ch,
      rawText: ch,
      quoted: false,
      start: i,
      end: i + 1
    });
    i++;
  }

  return tokens;
}

function getStatementTokenSlice(tokens: SqlToken[], cursorPos: number): SqlToken[] {
  let depth = 0;
  let stmtStartIdx = 0;
  let lastMatchedSlice: SqlToken[] | null = null;

  for (let i = 0; i < tokens.length; i++) {
    const t = tokens[i];
    if (t.kind === 'symbol' && !t.quoted) {
      if (t.text === '(') depth++;
      else if (t.text === ')') depth = Math.max(0, depth - 1);
      else if (t.text === ';' && depth === 0) {
        if (cursorPos <= t.start) {
          return tokens.slice(stmtStartIdx, i);
        }
        lastMatchedSlice = tokens.slice(stmtStartIdx, i);
        stmtStartIdx = i + 1;
        depth = 0;
      }
    }
  }
  const tail = tokens.slice(stmtStartIdx);
  if (tail.length === 0 && lastMatchedSlice && cursorPos > 0) {
    return lastMatchedSlice;
  }
  return tail;
}

function parseFromClauseTables(tokens: SqlToken[], fromTokenIdx: number, blockDepth: number): TableRef[] {
  const tables: TableRef[] = [];
  let depth = blockDepth;
  let i = fromTokenIdx + 1;
  let expectTable = true;

  while (i < tokens.length) {
    const t = tokens[i];
    if (t.kind === 'symbol' && !t.quoted) {
      if (t.text === '(') {
        depth++;
        // Derived subquery in FROM/JOIN; skip until closing paren and read optional alias after ')'
        let subDepth = 1;
        i++;
        while (i < tokens.length && subDepth > 0) {
          const inner = tokens[i];
          if (inner.kind === 'symbol' && !inner.quoted) {
            if (inner.text === '(') subDepth++;
            else if (inner.text === ')') subDepth--;
          }
          i++;
        }
        depth = blockDepth;
        expectTable = false;
        // Skip optional alias after derived subquery
        if (i < tokens.length && tokens[i].kind === 'word' && !tokens[i].quoted && tokens[i].upper === 'AS') {
          i += 2;
        } else if (
          i < tokens.length &&
          tokens[i].kind === 'word' &&
          !TABLE_ALIAS_STOP_WORDS.has(tokens[i].text.toLowerCase())
        ) {
          i++;
        }
        continue;
      }
      if (t.text === ')') {
        if (depth <= blockDepth) break;
        depth--;
        i++;
        continue;
      }
      if (t.text === ';' && depth === blockDepth) {
        break;
      }
      if (t.text === ',' && depth === blockDepth) {
        expectTable = true;
        i++;
        continue;
      }
    }

    if (depth === blockDepth && t.kind === 'word' && !t.quoted) {
      if (STATEMENT_BOUNDARY_KEYWORDS.has(t.upper)) {
        break;
      }
      if (t.upper === 'JOIN' || JOIN_MODIFIER_WORDS.has(t.upper)) {
        if (t.upper === 'JOIN') expectTable = true;
        i++;
        continue;
      }
      if (t.upper === 'ON' || t.upper === 'USING') {
        expectTable = false;
        i++;
        continue;
      }
      if (expectTable) {
        const parts: SqlToken[] = [t];
        let j = i + 1;
        while (
          j + 1 < tokens.length &&
          tokens[j].kind === 'symbol' &&
          tokens[j].text === '.' &&
          tokens[j + 1].kind === 'word'
        ) {
          parts.push(tokens[j + 1]);
          j += 2;
        }
        const tableTok = parts[parts.length - 1];
        const schemaTok = parts.length >= 2 ? parts[parts.length - 2] : undefined;
        let alias: string | undefined;
        let rawAlias: string | undefined;

        if (j < tokens.length && tokens[j].kind === 'word' && !tokens[j].quoted && tokens[j].upper === 'AS') {
          if (j + 1 < tokens.length && tokens[j + 1].kind === 'word') {
            alias = tokens[j + 1].text;
            rawAlias = tokens[j + 1].rawText;
            j += 2;
          } else {
            j++;
          }
        } else if (
          j < tokens.length &&
          tokens[j].kind === 'word' &&
          (tokens[j].quoted || !TABLE_ALIAS_STOP_WORDS.has(tokens[j].text.toLowerCase()))
        ) {
          alias = tokens[j].text;
          rawAlias = tokens[j].rawText;
          j++;
        }

        tables.push({
          schemaName: schemaTok?.text,
          tableName: tableTok.text,
          alias,
          rawQualifier: rawAlias || tableTok.rawText
        });
        expectTable = false;
        i = j;
        continue;
      }
    }

    i++;
  }

  return tables;
}

function buildSelectBlocks(stmtTokens: SqlToken[]): SelectProjectionBlock[] {
  const blocks: SelectProjectionBlock[] = [];
  const stack: Array<{ selectTokenIdx: number; projStartIdx: number; depth: number }> = [];
  let depth = 0;

  for (let i = 0; i < stmtTokens.length; i++) {
    const t = stmtTokens[i];
    if (t.kind === 'symbol' && !t.quoted) {
      if (t.text === '(') {
        depth++;
        continue;
      }
      if (t.text === ')') {
        while (stack.length > 0 && stack[stack.length - 1].depth >= depth) {
          stack.pop();
        }
        depth = Math.max(0, depth - 1);
        continue;
      }
    }

    if (t.kind === 'word' && !t.quoted && t.upper === 'SELECT') {
      let projStart = i + 1;
      if (
        projStart < stmtTokens.length &&
        stmtTokens[projStart].kind === 'word' &&
        !stmtTokens[projStart].quoted &&
        (stmtTokens[projStart].upper === 'ALL' || stmtTokens[projStart].upper === 'DISTINCT')
      ) {
        projStart++;
      }
      stack.push({ selectTokenIdx: i, projStartIdx: projStart, depth });
      continue;
    }

    if (t.kind === 'word' && !t.quoted && t.upper === 'FROM' && stack.length > 0) {
      const top = stack[stack.length - 1];
      if (top.depth === depth) {
        stack.pop();
        const tables = parseFromClauseTables(stmtTokens, i, depth);
        blocks.push({
          selectTokenIdx: top.selectTokenIdx,
          projStartIdx: top.projStartIdx,
          fromTokenIdx: i,
          depth,
          tables
        });
      }
    }
  }

  return blocks;
}

function lookupColumnsForTable(
  ref: TableRef,
  schemaTables?: Record<string, string[]>
): string[] | null {
  if (!schemaTables) return null;
  const entries = Object.entries(schemaTables);
  if (entries.length === 0) return null;

  const targetLower = ref.tableName.toLowerCase();
  const fullLower = ref.schemaName ? `${ref.schemaName.toLowerCase()}.${targetLower}` : '';

  if (fullLower) {
    for (const [k, cols] of entries) {
      if (k.toLowerCase() === fullLower && cols.length > 0) return cols;
    }
  }

  for (const [k, cols] of entries) {
    const kl = k.toLowerCase();
    const bare = kl.includes('.') ? kl.split('.').pop() || kl : kl;
    if ((kl === targetLower || bare === targetLower) && cols.length > 0) {
      return cols;
    }
  }

  return null;
}

function resolveQualifierTable(qualifierChain: string[], tables: TableRef[]): TableRef | null {
  if (qualifierChain.length === 0 || tables.length === 0) return null;

  if (qualifierChain.length === 1) {
    const qLower = qualifierChain[0].toLowerCase();
    const matches = tables.filter((t) => {
      if (t.alias) return t.alias.toLowerCase() === qLower;
      return t.tableName.toLowerCase() === qLower;
    });
    return matches.length === 1 ? matches[0] : null;
  }

  const schemaLower = qualifierChain[qualifierChain.length - 2].toLowerCase();
  const tableLower = qualifierChain[qualifierChain.length - 1].toLowerCase();
  const matches = tables.filter(
    (t) =>
      t.tableName.toLowerCase() === tableLower &&
      (!t.schemaName || t.schemaName.toLowerCase() === schemaLower)
  );
  return matches.length === 1 ? matches[0] : null;
}

function isProjectionSlotStart(
  stmtTokens: SqlToken[],
  projStartIdx: number,
  idx: number
): boolean {
  if (idx === projStartIdx) return true;
  if (idx <= projStartIdx) return false;
  const prev = stmtTokens[idx - 1];
  return prev.kind === 'symbol' && !prev.quoted && prev.text === ',';
}

function isProjectionSlotEnd(stmtTokens: SqlToken[], fromTokenIdx: number, idxAfter: number): boolean {
  if (idxAfter === fromTokenIdx) return true;
  if (idxAfter > fromTokenIdx) return false;
  const next = stmtTokens[idxAfter];
  return next.kind === 'symbol' && !next.quoted && (next.text === ',' || next.text === ';');
}

function collectProjectionStarEntries(
  stmtTokens: SqlToken[],
  blocks: SelectProjectionBlock[]
): Array<{
  starToken: SqlToken;
  block: SelectProjectionBlock;
  qualifierTokens: SqlToken[];
}> {
  const entries: Array<{
    starToken: SqlToken;
    block: SelectProjectionBlock;
    qualifierTokens: SqlToken[];
  }> = [];

  for (const block of blocks) {
    let depth = block.depth;
    for (let i = block.projStartIdx; i < block.fromTokenIdx; i++) {
      const t = stmtTokens[i];
      if (t.kind === 'symbol' && !t.quoted) {
        if (t.text === '(') {
          depth++;
          continue;
        }
        if (t.text === ')') {
          depth = Math.max(block.depth, depth - 1);
          continue;
        }
      }

      if (depth !== block.depth) continue;
      if (t.kind === 'symbol' && !t.quoted && t.text === '*') {
        // Check end of slot right after '*'
        if (!isProjectionSlotEnd(stmtTokens, block.fromTokenIdx, i + 1)) {
          continue;
        }

        // Case A: bare '*'
        if (isProjectionSlotStart(stmtTokens, block.projStartIdx, i)) {
          entries.push({ starToken: t, block, qualifierTokens: [] });
          continue;
        }

        // Case B: qualified 'qual.*' or 'schema.table.*'
        if (i >= block.projStartIdx + 2 && stmtTokens[i - 1].kind === 'symbol' && stmtTokens[i - 1].text === '.') {
          const chain: SqlToken[] = [];
          let k = i - 2;
          while (k >= block.projStartIdx && stmtTokens[k].kind === 'word') {
            chain.unshift(stmtTokens[k]);
            if (k - 1 >= block.projStartIdx && stmtTokens[k - 1].kind === 'symbol' && stmtTokens[k - 1].text === '.') {
              k -= 2;
            } else {
              break;
            }
          }
          const chainStartIdx = i - chain.length * 2;
          if (chain.length > 0 && isProjectionSlotStart(stmtTokens, block.projStartIdx, chainStartIdx)) {
            entries.push({ starToken: t, block, qualifierTokens: chain });
          }
        }
      }
    }
  }

  return entries;
}

export function findProjectionStarOffsets(fullSql: string, cursorPos: number): number[] {
  const tokens = tokenizeSql(fullSql);
  const stmtTokens = getStatementTokenSlice(tokens, cursorPos);
  const blocks = buildSelectBlocks(stmtTokens);
  return collectProjectionStarEntries(stmtTokens, blocks).map((e) => e.starToken.end);
}

export function findAllStarExpansionsInStatement(
  fullSql: string,
  cursorPos: number,
  schemaTables?: Record<string, string[]>,
  dialect?: string
): StarExpansionMatch[] {
  const tokens = tokenizeSql(fullSql);
  const stmtTokens = getStatementTokenSlice(tokens, cursorPos);
  const blocks = buildSelectBlocks(stmtTokens);
  if (blocks.length === 0) return [];

  const starEntries = collectProjectionStarEntries(stmtTokens, blocks);
  const matches: StarExpansionMatch[] = [];

  for (const entry of starEntries) {
    const { starToken, block, qualifierTokens } = entry;
    if (block.tables.length === 0) continue;

    if (qualifierTokens.length > 0) {
      const qualNames = qualifierTokens.map((qt) => qt.text);
      const target = resolveQualifierTable(qualNames, block.tables);
      if (!target) continue;
      const rawCols = lookupColumnsForTable(target, schemaTables);
      if (!rawCols || rawCols.length === 0) continue;

      const typedPrefix = qualifierTokens.map((qt) => qt.rawText).join('.');
      const formattedCols = rawCols.map((c) => quoteIdentIfNeeded(c, dialect));
      const insertParts = formattedCols.map((c, idx) => (idx === 0 ? c : `${typedPrefix}.${c}`));
      const previewParts = formattedCols.map((c) => `${typedPrefix}.${c}`);

      matches.push({
        from: starToken.start,
        to: starToken.end,
        insertText: insertParts.join(', '),
        previewText: previewParts.join(', '),
        ownerLabel: typedPrefix,
        columnCount: rawCols.length,
        columns: rawCols,
        isQualified: true
      });
      continue;
    }

    // Bare '*'
    if (block.tables.length === 1) {
      const target = block.tables[0];
      const rawCols = lookupColumnsForTable(target, schemaTables);
      if (!rawCols || rawCols.length === 0) continue;
      const formattedCols = rawCols.map((c) => quoteIdentIfNeeded(c, dialect));
      const text = formattedCols.join(', ');
      matches.push({
        from: starToken.start,
        to: starToken.end,
        insertText: text,
        previewText: text,
        ownerLabel: target.alias || target.tableName,
        columnCount: rawCols.length,
        columns: rawCols,
        isQualified: false
      });
    } else {
      // Multi-table JOIN/FROM: qualify each table's columns by its alias or table name
      const allParts: string[] = [];
      const allRawCols: string[] = [];
      const owners: string[] = [];
      let allResolved = true;

      for (const tbl of block.tables) {
        const rawCols = lookupColumnsForTable(tbl, schemaTables);
        if (!rawCols || rawCols.length === 0) {
          allResolved = false;
          break;
        }
        const qual = tbl.rawQualifier;
        owners.push(tbl.alias || tbl.tableName);
        for (const col of rawCols) {
          allRawCols.push(col);
          allParts.push(`${qual}.${quoteIdentIfNeeded(col, dialect)}`);
        }
      }

      if (!allResolved || allParts.length === 0) continue;
      const text = allParts.join(', ');
      matches.push({
        from: starToken.start,
        to: starToken.end,
        insertText: text,
        previewText: text,
        ownerLabel: owners.join(', '),
        columnCount: allRawCols.length,
        columns: allRawCols,
        isQualified: false
      });
    }
  }

  // Deduplicate if nested blocks ever overlap same offset; keep innermost (last/smallest range)
  const byOffset = new Map<number, StarExpansionMatch>();
  for (const m of matches) {
    byOffset.set(m.from, m);
  }
  return Array.from(byOffset.values()).sort((a, b) => a.from - b.from);
}

export function findStarExpansionAtCursor(
  fullSql: string,
  cursorPos: number,
  schemaTables?: Record<string, string[]>,
  dialect?: string,
  allowDotPrefix = false
): StarExpansionMatch | null {
  const all = findAllStarExpansionsInStatement(fullSql, cursorPos, schemaTables, dialect);
  for (const m of all) {
    if (cursorPos >= m.from && cursorPos <= m.to) {
      return m;
    }
  }

  if (!allowDotPrefix) return null;

  // Support cursor immediately after 'alias.' in SELECT projection (e.g. SELECT o.| FROM orders o)
  const tokens = tokenizeSql(fullSql);
  const stmtTokens = getStatementTokenSlice(tokens, cursorPos);
  const blocks = buildSelectBlocks(stmtTokens);
  for (const block of blocks) {
    if (block.tables.length === 0) continue;
    let depth = block.depth;
    for (let i = block.projStartIdx; i < block.fromTokenIdx; i++) {
      const t = stmtTokens[i];
      if (t.kind === 'symbol' && !t.quoted) {
        if (t.text === '(') {
          depth++;
          continue;
        }
        if (t.text === ')') {
          depth = Math.max(block.depth, depth - 1);
          continue;
        }
      }
      if (depth !== block.depth) continue;
      if (
        t.kind === 'symbol' &&
        !t.quoted &&
        t.text === '.' &&
        t.end === cursorPos &&
        isProjectionSlotEnd(stmtTokens, block.fromTokenIdx, i + 1)
      ) {
        const chain: SqlToken[] = [];
        let k = i - 1;
        while (k >= block.projStartIdx && stmtTokens[k].kind === 'word') {
          chain.unshift(stmtTokens[k]);
          if (k - 1 >= block.projStartIdx && stmtTokens[k - 1].kind === 'symbol' && stmtTokens[k - 1].text === '.') {
            k -= 2;
          } else {
            break;
          }
        }
        const chainStartIdx = i - chain.length * 2 + 1;
        if (chain.length > 0 && isProjectionSlotStart(stmtTokens, block.projStartIdx, chainStartIdx)) {
          const target = resolveQualifierTable(
            chain.map((qt) => qt.text),
            block.tables
          );
          if (!target) continue;
          const rawCols = lookupColumnsForTable(target, schemaTables);
          if (!rawCols || rawCols.length === 0) continue;
          const typedPrefix = chain.map((qt) => qt.rawText).join('.');
          const formattedCols = rawCols.map((c) => quoteIdentIfNeeded(c, dialect));
          const insertParts = formattedCols.map((c, idx) => (idx === 0 ? c : `${typedPrefix}.${c}`));
          const previewParts = formattedCols.map((c) => `${typedPrefix}.${c}`);
          return {
            from: cursorPos,
            to: cursorPos,
            insertText: insertParts.join(', '),
            previewText: previewParts.join(', '),
            ownerLabel: typedPrefix,
            columnCount: rawCols.length,
            columns: rawCols,
            isQualified: true
          };
        }
      }
    }
  }

  return null;
}

export function expandStatementStars(
  fullSql: string,
  cursorPos: number,
  schemaTables?: Record<string, string[]>,
  dialect?: string
): { sql: string; expandedCount: number; columnCount: number } | null {
  const matches = findAllStarExpansionsInStatement(fullSql, cursorPos, schemaTables, dialect);
  if (matches.length === 0) return null;

  let nextSql = fullSql;
  let totalCols = 0;
  for (let i = matches.length - 1; i >= 0; i--) {
    const m = matches[i];
    nextSql = `${nextSql.slice(0, m.from)}${m.insertText}${nextSql.slice(m.to)}`;
    totalCols += m.columnCount;
  }

  return {
    sql: nextSql,
    expandedCount: matches.length,
    columnCount: totalCols
  };
}
