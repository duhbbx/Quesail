export function isMutatingSqlStatement(sqlText: string): boolean {
  const stripped = sqlText
    .replace(/^\s*(?:--[^\n]*\n|\/\*[\s\S]*?\*\/\s*)*/g, '')
    .trim();
  return /^(INSERT|UPDATE|DELETE|MERGE|REPLACE|UPSERT|CREATE|ALTER|DROP|TRUNCATE|RENAME)\b/i.test(stripped);
}

export function wrapStatementsInTransaction(stmts: string[], driverKey?: string): string {
  const cleaned = stmts.map((s) => s.trim().replace(/;+\s*$/, '') + ';').join('\n');
  const d = (driverKey || '').toLowerCase();
  if (d.includes('mysql') || d.includes('maria') || d.includes('tidb')) {
    return `START TRANSACTION;\n${cleaned}\nCOMMIT;`;
  }
  if (d.includes('sqlserver') || d.includes('mssql')) {
    return `BEGIN TRANSACTION;\n${cleaned}\nCOMMIT TRANSACTION;`;
  }
  if (d.includes('oracle') || d.includes('dameng') || d === 'dm' || d === 'dm8') {
    return `${cleaned}\nCOMMIT;`;
  }
  return `BEGIN;\n${cleaned}\nCOMMIT;`;
}

export const SQL_SNIPPETS: Array<{ key: string; label: string; sql: string }> = [
  {
    key: 'select',
    label: 'SELECT 分页查询',
    sql: 'SELECT id, order_no, status, amount_cents, created_at\nFROM public.orders\nWHERE status = \'PAID\'\nORDER BY id DESC\nLIMIT 100;'
  },
  {
    key: 'join',
    label: 'JOIN 关联查询',
    sql: 'SELECT o.id, o.order_no, o.amount_cents, c.full_name, c.phone\nFROM public.orders o\nINNER JOIN public.customers c ON c.id = o.user_id\nORDER BY o.id DESC\nLIMIT 100;'
  },
  {
    key: 'cte',
    label: 'CTE (WITH) 聚合统计',
    sql: 'WITH daily_orders AS (\n  SELECT date_trunc(\'day\', created_at) AS biz_day, status, amount_cents\n  FROM public.orders\n)\nSELECT biz_day, status, COUNT(*) AS cnt, SUM(amount_cents) AS gmv_cents\nFROM daily_orders\nGROUP BY biz_day, status\nORDER BY biz_day DESC;'
  },
  {
    key: 'create_table',
    label: 'CREATE TABLE 建表模板',
    sql: 'CREATE TABLE public.example_audit (\n  id BIGINT PRIMARY KEY,\n  biz_key VARCHAR(64) NOT NULL,\n  payload JSONB,\n  created_at TIMESTAMPTZ NOT NULL DEFAULT now()\n);'
  },
  {
    key: 'explain',
    label: 'EXPLAIN ANALYZE 模板',
    sql: 'EXPLAIN (ANALYZE, BUFFERS)\nSELECT id, order_no, status\nFROM public.orders\nWHERE status = \'PAID\'\nLIMIT 100;'
  }
];
