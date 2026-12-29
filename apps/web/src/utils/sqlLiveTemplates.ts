import type { DatasetProfileReportDTO, ColumnProfileDTO } from '../api/profileClient';

export interface SqlLiveTemplate {
  id: string;
  trigger: string;
  label: string;
  dialects: string[]; // empty = all dialects
  body: string;
  description: string;
}

export const SQL_LIVE_TEMPLATES: SqlLiveTemplate[] = [
  {
    id: 'sel_limit',
    trigger: 'sel',
    label: 'SELECT TOP/LIMIT 100',
    dialects: [],
    body: 'SELECT *\nFROM table_name\nLIMIT 100;',
    description: '基础查询并限制返回行数'
  },
  {
    id: 'sel_count_group',
    trigger: 'cntg',
    label: 'COUNT + GROUP BY 统计',
    dialects: [],
    body: 'SELECT col_name, COUNT(*) AS cnt\nFROM table_name\nGROUP BY col_name\nORDER BY cnt DESC\nLIMIT 50;',
    description: '按列分组统计频次并降序排列'
  },
  {
    id: 'cte_tpl',
    trigger: 'cte',
    label: 'WITH CTE 模板',
    dialects: [],
    body: 'WITH cte_data AS (\n  SELECT *\n  FROM table_name\n  WHERE 1 = 1\n)\nSELECT *\nFROM cte_data\nLIMIT 100;',
    description: '公用表表达式查询模板'
  },
  {
    id: 'win_rn',
    trigger: 'rownum',
    label: 'ROW_NUMBER 去重窗口',
    dialects: [],
    body: 'SELECT *\nFROM (\n  SELECT t.*, ROW_NUMBER() OVER (PARTITION BY t.group_col ORDER BY t.updated_at DESC) AS rn\n  FROM table_name t\n) s\nWHERE s.rn = 1;',
    description: '按分组取最新一条记录'
  },
  {
    id: 'pg_explain',
    trigger: 'expa',
    label: 'PG EXPLAIN ANALYZE BUFFERS',
    dialects: ['postgresql', 'greenplum', 'kingbase', 'opengauss', 'gaussdb'],
    body: 'EXPLAIN (ANALYZE, BUFFERS, VERBOSE)\nSELECT *\nFROM table_name;',
    description: 'PostgreSQL 家族执行计划与缓冲统计'
  },
  {
    id: 'pg_do_block',
    trigger: 'dob',
    label: 'PG PL/pgSQL DO 匿名块',
    dialects: ['postgresql', 'kingbase', 'opengauss'],
    body: "DO $$\nDECLARE\n  v_cnt BIGINT;\nBEGIN\n  SELECT COUNT(*) INTO v_cnt FROM table_name;\n  RAISE NOTICE 'count = %', v_cnt;\nEND $$;",
    description: '匿名块执行与 RAISE NOTICE 输出'
  },
  {
    id: 'mysql_upsert',
    trigger: 'upsert',
    label: 'MySQL ON DUPLICATE KEY UPDATE',
    dialects: ['mysql', 'mariadb', 'tidb', 'doris', 'starrocks', 'oceanbase'],
    body: 'INSERT INTO table_name (id, name, updated_at)\nVALUES (1, \'demo\', NOW())\nON DUPLICATE KEY UPDATE\n  name = VALUES(name),\n  updated_at = NOW();',
    description: 'MySQL 家族幂等写入/更新'
  },
  {
    id: 'oracle_plsql',
    trigger: 'plb',
    label: 'Oracle PL/SQL 匿名块',
    dialects: ['oracle', 'dameng'],
    body: "DECLARE\n  v_cnt NUMBER;\nBEGIN\n  SELECT COUNT(*) INTO v_cnt FROM table_name;\n  DBMS_OUTPUT.PUT_LINE('count = ' || v_cnt);\nEND;",
    description: 'PL/SQL 匿名块与 DBMS_OUTPUT 输出'
  },
  {
    id: 'mssql_tsql_top',
    trigger: 'top100',
    label: 'SQL Server SELECT TOP 100',
    dialects: ['sqlserver', 'mssql'],
    body: 'SELECT TOP (100) *\nFROM dbo.table_name WITH (NOLOCK)\nORDER BY 1 DESC;',
    description: 'SQL Server Top 查询模板'
  },
  {
    id: 'mssql_print',
    trigger: 'tsqlb',
    label: 'SQL Server 批处理 PRINT',
    dialects: ['sqlserver', 'mssql'],
    body: "DECLARE @cnt INT = (SELECT COUNT(*) FROM dbo.table_name);\nPRINT CONCAT('count = ', @cnt);",
    description: 'T-SQL 变量与 PRINT 服务端输出'
  },
  {
    id: 'ch_top',
    trigger: 'chstat',
    label: 'ClickHouse 表体积与行数',
    dialects: ['clickhouse'],
    body: "SELECT table, formatReadableQuantity(sum(rows)) AS rows, formatReadableSize(sum(bytes_on_disk)) AS disk\nFROM system.parts\nWHERE active\nGROUP BY table\nORDER BY sum(bytes_on_disk) DESC;",
    description: 'ClickHouse 活跃分区存储统计'
  }
];

export function matchLiveTemplates(dialect: string | undefined, prefix: string): SqlLiveTemplate[] {
  const normDialect = (dialect || '').toLowerCase();
  const q = prefix.trim().toLowerCase();
  return SQL_LIVE_TEMPLATES.filter((tpl) => {
    const dialectOk =
      tpl.dialects.length === 0 ||
      normDialect === '' ||
      tpl.dialects.some((d) => normDialect.includes(d));
    if (!dialectOk) return false;
    if (!q) return true;
    return tpl.trigger.startsWith(q) || tpl.label.toLowerCase().includes(q);
  });
}

export function buildLocalProfileDiffMarkdown(
  left: DatasetProfileReportDTO,
  right: DatasetProfileReportDTO
): string {
  const rightMap = new Map<string, ColumnProfileDTO>(right.columns.map((c) => [c.columnName, c]));
  const lines: string[] = [
    `# 数据分布漂移对比 (${left.title} vs ${right.title})`,
    '',
    `- 左样本行数: ${left.totalRows} | 右样本行数: ${right.totalRows}`,
    `- 左平均填充率: ${left.avgFillRatePercent.toFixed(1)}% | 右平均填充率: ${right.avgFillRatePercent.toFixed(1)}%`,
    '',
    '| 列名 | 填充率 Δ | 基数 Δ | 均值 Δ | 漂移提示 |',
    '| --- | ---: | ---: | ---: | --- |'
  ];
  for (const lc of left.columns) {
    const rc = rightMap.get(lc.columnName);
    if (!rc) {
      lines.push(`| ${lc.columnName} | - | - | - | 已移除 |`);
      continue;
    }
    const fillDelta = rc.fillRatePercent - lc.fillRatePercent;
    const cardDelta = rc.cardinalityPercent - lc.cardinalityPercent;
    const meanDelta =
      lc.hasNumeric && rc.hasNumeric && lc.mean !== 0
        ? `${(((rc.mean - lc.mean) / Math.abs(lc.mean)) * 100).toFixed(1)}%`
        : '-';
    const drifted = Math.abs(fillDelta) >= 10 || Math.abs(cardDelta) >= 15;
    lines.push(
      `| ${lc.columnName} | ${fillDelta >= 0 ? '+' : ''}${fillDelta.toFixed(1)}% | ${cardDelta >= 0 ? '+' : ''}${cardDelta.toFixed(1)}% | ${meanDelta} | ${drifted ? '显著漂移' : '稳定'} |`
    );
  }
  return lines.join('\n');
}
