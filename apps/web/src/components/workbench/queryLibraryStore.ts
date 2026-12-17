export interface SavedQueryItem {
  id: string;
  title: string;
  sql: string;
  description: string;
  tags: string[];
  assetId?: string;
  database?: string;
  updatedMs: number;
}

const STORAGE_KEY = 'quesail_query_library_v1';

const SEED_QUERIES: SavedQueryItem[] = [
  {
    id: 'seed-orders-param-template',
    title: '订单状态与时间区间参数化排查',
    description: '带 :status 和 {{start_date}} 参数占位符的可复用排查模板',
    tags: ['参数化模板', '订单'],
    sql: `SELECT id, order_no, user_id, status, amount_cents, created_at\nFROM public.orders\nWHERE status = :status\n  AND created_at >= {{start_date}}\nORDER BY id DESC\nLIMIT 100;`,
    updatedMs: 1734337000000
  },
  {
    id: 'seed-orders-trend',
    title: '订单按日成交趋势统计',
    description: '按天与状态统计订单量、GMV 金额汇总（可直接配合图表页签使用）',
    tags: ['统计分析', '订单', '图表友好'],
    sql: `SELECT DATE(created_at) AS biz_day,\n       status,\n       COUNT(*) AS order_count,\n       SUM(amount_cents) AS gmv_cents\nFROM orders\nGROUP BY DATE(created_at), status\nORDER BY biz_day DESC\nLIMIT 50;`,
    updatedMs: 1734336000000
  },
  {
    id: 'seed-top-customers',
    title: '高价值客户消费排行 (Top 20)',
    description: '汇总各客户累计订单数及总消费金额，按消费总额降序',
    tags: ['运营报表', 'TopN'],
    sql: `SELECT c.id AS customer_id,\n       c.full_name,\n       COUNT(o.id) AS order_count,\n       COALESCE(SUM(o.amount_cents), 0) AS total_amount_cents\nFROM customers c\nLEFT JOIN orders o ON o.user_id = c.id\nGROUP BY c.id, c.full_name\nORDER BY total_amount_cents DESC\nLIMIT 20;`,
    updatedMs: 1734335000000
  },
  {
    id: 'seed-pg-active-sessions',
    title: 'PostgreSQL 活跃耗时会话排查',
    description: '查看当前耗时超过 1 秒的活跃 SQL 与等待事件',
    tags: ['PostgreSQL', '慢查询', '运维诊断'],
    sql: `SELECT pid,\n       usename,\n       datname,\n       state,\n       wait_event_type,\n       wait_event,\n       NOW() - query_start AS elapsed,\n       LEFT(query, 240) AS sql_snippet\nFROM pg_stat_activity\nWHERE state <> 'idle'\nORDER BY query_start ASC\nLIMIT 30;`,
    updatedMs: 1734334000000
  },
  {
    id: 'seed-audit-table-ddl',
    title: '标准业务审计日志建表模板',
    description: '包含主键、时间索引与 JSON 载荷字段的标准建表脚本',
    tags: ['DDL 模板', '规范'],
    sql: `CREATE TABLE public.biz_change_audit (\n  id BIGINT PRIMARY KEY,\n  actor VARCHAR(64) NOT NULL,\n  target_object VARCHAR(128) NOT NULL,\n  action_kind VARCHAR(32) NOT NULL,\n  payload JSONB,\n  created_at TIMESTAMPTZ NOT NULL DEFAULT CURRENT_TIMESTAMP\n);`,
    updatedMs: 1734333000000
  }
];

function emitChange(): void {
  window.dispatchEvent(new CustomEvent('quesail:query-library-changed'));
}

export function loadSavedQueries(): SavedQueryItem[] {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (!raw) {
      localStorage.setItem(STORAGE_KEY, JSON.stringify(SEED_QUERIES));
      return [...SEED_QUERIES];
    }
    const parsed = JSON.parse(raw);
    if (Array.isArray(parsed)) {
      return parsed.map((item) => ({
        id: String(item.id || `q-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`),
        title: String(item.title || '未命名查询'),
        sql: String(item.sql || ''),
        description: String(item.description || ''),
        tags: Array.isArray(item.tags) ? item.tags.map((t: unknown) => String(t)) : [],
        assetId: item.assetId ? String(item.assetId) : undefined,
        database: item.database ? String(item.database) : undefined,
        updatedMs: Number(item.updatedMs || Date.now())
      }));
    }
  } catch {
    // ignore storage errors
  }
  return [...SEED_QUERIES];
}

export function saveQueryItem(input: Omit<SavedQueryItem, 'id' | 'updatedMs'> & { id?: string }): SavedQueryItem {
  const list = loadSavedQueries();
  const id = input.id || `qlib-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`;
  const entry: SavedQueryItem = {
    id,
    title: input.title.trim() || '未命名查询',
    sql: input.sql,
    description: input.description.trim(),
    tags: input.tags.map((t) => t.trim()).filter(Boolean),
    assetId: input.assetId,
    database: input.database,
    updatedMs: Date.now()
  };
  const idx = list.findIndex((x) => x.id === id);
  const next = idx >= 0 ? list.map((x, i) => (i === idx ? entry : x)) : [entry, ...list];
  try {
    localStorage.setItem(STORAGE_KEY, JSON.stringify(next));
  } catch {
    // ignore
  }
  emitChange();
  return entry;
}

export function deleteQueryItem(id: string): SavedQueryItem[] {
  const next = loadSavedQueries().filter((x) => x.id !== id);
  try {
    localStorage.setItem(STORAGE_KEY, JSON.stringify(next));
  } catch {
    // ignore
  }
  emitChange();
  return next;
}

export function exportSavedQueriesJson(): string {
  return JSON.stringify(loadSavedQueries(), null, 2);
}

export function importSavedQueriesJson(rawText: string): number {
  const parsed = JSON.parse(rawText);
  if (!Array.isArray(parsed)) {
    throw new Error('JSON 格式无效：根节点必须为查询数组');
  }
  const existing = loadSavedQueries();
  const byId = new Map(existing.map((x) => [x.id, x]));
  let imported = 0;
  for (const row of parsed) {
    if (!row || typeof row !== 'object' || !row.sql) continue;
    const item: SavedQueryItem = {
      id: String(row.id || `qlib-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`),
      title: String(row.title || '导入查询'),
      sql: String(row.sql),
      description: String(row.description || ''),
      tags: Array.isArray(row.tags) ? row.tags.map((t: unknown) => String(t)).filter(Boolean) : ['导入'],
      assetId: row.assetId ? String(row.assetId) : undefined,
      database: row.database ? String(row.database) : undefined,
      updatedMs: Number(row.updatedMs || Date.now())
    };
    byId.set(item.id, item);
    imported += 1;
  }
  const merged = Array.from(byId.values()).sort((a, b) => b.updatedMs - a.updatedMs);
  localStorage.setItem(STORAGE_KEY, JSON.stringify(merged));
  emitChange();
  return imported;
}
