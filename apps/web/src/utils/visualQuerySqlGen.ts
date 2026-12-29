export interface VisualTableNode {
  id: string;
  schema?: string;
  table: string;
  alias: string;
  selectedColumns: string[];
  columns: string[];
}

export type VisualJoinType = 'INNER' | 'LEFT' | 'RIGHT' | 'FULL';

export interface VisualJoinEdge {
  id: string;
  sourceTableId: string;
  sourceColumn: string;
  targetTableId: string;
  targetColumn: string;
  joinType: VisualJoinType;
}

export interface VisualFilterItem {
  id: string;
  tableAlias: string;
  column: string;
  op: '=' | '!=' | '>' | '>=' | '<' | '<=' | 'LIKE' | 'IS NULL' | 'IS NOT NULL';
  value: string;
}

export interface VisualAggregateItem {
  fn: 'COUNT' | 'SUM' | 'AVG' | 'MIN' | 'MAX';
  tableAlias: string;
  column: string;
  alias?: string;
}

export interface VisualQueryState {
  tables: VisualTableNode[];
  joins: VisualJoinEdge[];
  filters: VisualFilterItem[];
  aggregates: VisualAggregateItem[];
  groupBy: string[];
  orderBy?: string;
  orderDir?: 'ASC' | 'DESC';
  limit?: number;
  dialect?: string;
}

function quoteIdent(ident: string, dialect?: string): string {
  const clean = ident.trim();
  if (!clean || clean === '*') return clean;
  const d = (dialect || '').toLowerCase();
  if (d.includes('mysql') || d.includes('maria') || d.includes('tidb') || d.includes('doris') || d.includes('starrocks') || d.includes('hive') || d.includes('spark')) {
    return `\`${clean.replace(/`/g, '``')}\``;
  }
  if (d.includes('sqlserver') || d.includes('mssql')) {
    return `[${clean.replace(/]/g, ']]')}]`;
  }
  return `"${clean.replace(/"/g, '""')}"`;
}

function qualifyTable(node: VisualTableNode, dialect?: string): string {
  const base = node.schema
    ? `${quoteIdent(node.schema, dialect)}.${quoteIdent(node.table, dialect)}`
    : quoteIdent(node.table, dialect);
  return node.alias ? `${base} ${quoteIdent(node.alias, dialect)}` : base;
}

function formatLiteral(raw: string): string {
  const t = raw.trim();
  if (/^-?\d+(\.\d+)?$/.test(t)) return t;
  return `'${t.replace(/'/g, "''")}'`;
}

export function generateVisualQuerySql(state: VisualQueryState): string {
  if (!state.tables.length) return '-- 请先从左侧添加表节点';
  const d = state.dialect;
  const tableById = new Map(state.tables.map((t) => [t.id, t]));

  const selectParts: string[] = [];
  for (const t of state.tables) {
    const pref = t.alias ? `${quoteIdent(t.alias, d)}.` : '';
    for (const col of t.selectedColumns) {
      selectParts.push(`${pref}${quoteIdent(col, d)}`);
    }
  }
  for (const agg of state.aggregates) {
    const expr = agg.column === '*'
      ? `${agg.fn}(*)`
      : `${agg.fn}(${agg.tableAlias ? `${quoteIdent(agg.tableAlias, d)}.` : ''}${quoteIdent(agg.column, d)})`;
    selectParts.push(agg.alias ? `${expr} AS ${quoteIdent(agg.alias, d)}` : expr);
  }
  if (selectParts.length === 0) selectParts.push('*');

  const lines: string[] = [];
  lines.push(`SELECT ${selectParts.join(', ')}`);

  const first = state.tables[0];
  lines.push(`FROM ${qualifyTable(first, d)}`);
  const joined = new Set<string>([first.id]);

  for (const edge of state.joins) {
    const src = tableById.get(edge.sourceTableId);
    const tgt = tableById.get(edge.targetTableId);
    if (!src || !tgt) continue;
    const nextNode = joined.has(tgt.id) ? src : tgt;
    const leftRef = `${quoteIdent(src.alias || src.table, d)}.${quoteIdent(edge.sourceColumn, d)}`;
    const rightRef = `${quoteIdent(tgt.alias || tgt.table, d)}.${quoteIdent(edge.targetColumn, d)}`;
    if (!joined.has(nextNode.id)) {
      lines.push(`${edge.joinType} JOIN ${qualifyTable(nextNode, d)} ON ${leftRef} = ${rightRef}`);
      joined.add(nextNode.id);
    }
  }
  for (const t of state.tables) {
    if (!joined.has(t.id)) {
      lines.push(`CROSS JOIN ${qualifyTable(t, d)}`);
      joined.add(t.id);
    }
  }

  const whereParts: string[] = [];
  for (const f of state.filters) {
    if (!f.column.trim()) continue;
    const lhs = `${f.tableAlias ? `${quoteIdent(f.tableAlias, d)}.` : ''}${quoteIdent(f.column, d)}`;
    if (f.op === 'IS NULL' || f.op === 'IS NOT NULL') {
      whereParts.push(`${lhs} ${f.op}`);
    } else {
      whereParts.push(`${lhs} ${f.op} ${formatLiteral(f.value)}`);
    }
  }
  if (whereParts.length > 0) lines.push(`WHERE ${whereParts.join(' AND ')}`);
  if (state.groupBy.length > 0) {
    lines.push(`GROUP BY ${state.groupBy.map((g) => {
      const [al, col] = g.includes('.') ? g.split('.', 2) : ['', g];
      return al ? `${quoteIdent(al, d)}.${quoteIdent(col, d)}` : quoteIdent(col, d);
    }).join(', ')}`);
  }
  if (state.orderBy && state.orderBy.trim()) {
    const ob = state.orderBy.trim();
    const [al, col] = ob.includes('.') ? ob.split('.', 2) : ['', ob];
    const ref = al ? `${quoteIdent(al, d)}.${quoteIdent(col, d)}` : quoteIdent(col, d);
    lines.push(`ORDER BY ${ref} ${state.orderDir || 'ASC'}`);
  }
  const lim = state.limit && state.limit > 0 ? Math.min(state.limit, 10000) : 100;
  const dl = (d || '').toLowerCase();
  if (dl.includes('sqlserver') || dl.includes('mssql')) {
    lines[0] = lines[0].replace(/^SELECT /, `SELECT TOP (${lim}) `);
  } else {
    lines.push(`LIMIT ${lim}`);
  }
  return `${lines.join('\n')};`;
}
