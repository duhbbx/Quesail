import React, { useMemo, useState } from 'react';
import { Button, Empty, Input, Select, Space, Tag, Typography, message } from 'antd';
import { CopyOutlined, ThunderboltOutlined } from '@ant-design/icons';
import type { ServerOutputLine, SqlQuickFix } from '../../types/webSyncTypes';

export const DIALECT_OVERRIDE_OPTIONS = [
  { value: '', label: '自动识别方言' },
  { value: 'postgresql', label: 'PostgreSQL' },
  { value: 'mysql', label: 'MySQL / MariaDB' },
  { value: 'oracle', label: 'Oracle PL/SQL' },
  { value: 'sqlserver', label: 'SQL Server T-SQL' },
  { value: 'clickhouse', label: 'ClickHouse' },
  { value: 'doris', label: 'Apache Doris' },
  { value: 'starrocks', label: 'StarRocks' },
  { value: 'tidb', label: 'TiDB' },
  { value: 'oceanbase', label: 'OceanBase' },
  { value: 'dameng', label: '达梦 DM8' },
  { value: 'kingbase', label: '人大金仓 KingbaseES' },
  { value: 'gaussdb', label: 'GaussDB / openGauss' },
  { value: 'sqlite', label: 'SQLite' },
  { value: 'snowflake', label: 'Snowflake' },
  { value: 'bigquery', label: 'BigQuery' },
  { value: 'sparksql', label: 'Spark SQL' },
  { value: 'hive', label: 'Hive' }
];

export function applySqlQuickFix(sql: string, fix: SqlQuickFix): string {
  if (!fix.edits || fix.edits.length === 0) return sql;
  const sorted = [...fix.edits].sort((a, b) => b.begin - a.begin || b.end - a.end);
  let out = sql;
  for (const edit of sorted) {
    const start = Math.max(0, Math.min(edit.begin, out.length));
    const end = Math.max(start, Math.min(edit.end, out.length));
    out = out.slice(0, start) + edit.replacement + out.slice(end);
  }
  return out;
}

export const DialectOverrideSelect: React.FC<{
  value: string;
  onChange: (dialect: string) => void;
}> = ({ value, onChange }) => (
  <Select
    size="small"
    value={value}
    onChange={onChange}
    style={{ width: 148 }}
    options={DIALECT_OVERRIDE_OPTIONS}
    placeholder="方言覆盖"
    showSearch
    optionFilterProp="label"
  />
);

export const ServerOutputPanel: React.FC<{
  lines: ServerOutputLine[];
  truncated?: boolean;
}> = ({ lines, truncated }) => {
  const [filter, setFilter] = useState('');
  const filtered = useMemo(() => {
    const q = filter.trim().toLowerCase();
    if (!q) return lines;
    return lines.filter((l) => l.text.toLowerCase().includes(q) || l.channel.toLowerCase().includes(q));
  }, [lines, filter]);

  const copyAll = async () => {
    try {
      await navigator.clipboard.writeText(filtered.map((l) => `[${l.channel}] ${l.text}`).join('\n'));
      message.success(`已复制 ${filtered.length} 行服务端输出`);
    } catch {
      message.warning('剪贴板不可用');
    }
  };

  if (lines.length === 0) {
    return (
      <div style={{ padding: 24, display: 'flex', justifyContent: 'center' }}>
        <Empty description="暂无服务端输出 (DBMS_OUTPUT / RAISE NOTICE / PRINT)" />
      </div>
    );
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%' }}>
      <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', padding: '4px 8px', gap: 8, borderBottom: '1px solid var(--qs-borderSubtle)' }}>
        <Space size={6}>
          <Tag color="geekblue" style={{ margin: 0 }}>{lines.length} 行</Tag>
          {truncated && <Tag color="warning" style={{ margin: 0 }}>已截断</Tag>}
          <Input.Search
            size="small"
            allowClear
            placeholder="过滤输出"
            value={filter}
            onChange={(e) => setFilter(e.target.value)}
            style={{ width: 180 }}
          />
        </Space>
        <Button size="small" icon={<CopyOutlined />} onClick={() => void copyAll()}>
          复制输出
        </Button>
      </div>
      <div style={{ flex: 1, minHeight: 0, overflow: 'auto', padding: '6px 10px', fontFamily: 'var(--qs-font-mono)', fontSize: 12 }}>
        {filtered.map((l, idx) => (
          <div key={`${l.line}-${idx}`} style={{ display: 'flex', gap: 8, padding: '1px 0', whiteSpace: 'pre-wrap' }}>
            <Typography.Text type="secondary" style={{ minWidth: 32, textAlign: 'right', fontSize: 11 }}>{l.line || idx + 1}</Typography.Text>
            <Tag style={{ margin: 0, fontSize: 10, lineHeight: '16px' }}>{l.channel || 'output'}</Tag>
            <span>{l.text}</span>
          </div>
        ))}
      </div>
    </div>
  );
};

export const SqlQuickFixActions: React.FC<{
  fixes?: SqlQuickFix[];
  onApply?: (fix: SqlQuickFix) => void;
}> = ({ fixes, onApply }) => {
  if (!fixes || fixes.length === 0 || !onApply) return null;
  return (
    <Space size={4} wrap>
      {fixes.map((fix) => (
        <Button
          key={fix.id}
          size="small"
          type={fix.isPreferred ? 'primary' : 'default'}
          ghost={fix.isPreferred}
          icon={<ThunderboltOutlined />}
          onClick={(e) => {
            e.stopPropagation();
            onApply(fix);
          }}
        >
          {fix.title}
        </Button>
      ))}
    </Space>
  );
};
