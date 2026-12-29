import React, { useState } from 'react';
import { Button, Checkbox, Empty, Input, Select, Space, Table, Tag, Typography, message } from 'antd';
import { SearchOutlined } from '@ant-design/icons';
import { webSyncApi } from '../../api/webSyncClient';
import type { FullTextMatch, FullTextSearchResponse } from '../../types/webSyncTypes';

interface FullTextDataSearchPaneProps {
  assetId: string;
  database?: string;
  schema?: string;
  onOpenQuery?: (sql: string) => void;
}

export const FullTextDataSearchPane: React.FC<FullTextDataSearchPaneProps> = ({
  assetId,
  database,
  schema,
  onOpenQuery
}) => {
  const [query, setQuery] = useState('');
  const [mode, setMode] = useState<'contains' | 'exact' | 'prefix' | 'regex'>('contains');
  const [columnScope, setColumnScope] = useState<'text' | 'all'>('text');
  const [caseSensitive, setCaseSensitive] = useState(false);
  const [loading, setLoading] = useState(false);
  const [result, setResult] = useState<FullTextSearchResponse | null>(null);

  const runSearch = async () => {
    if (!query.trim()) {
      message.warning('请输入要检索的关键字');
      return;
    }
    setLoading(true);
    try {
      const res = await webSyncApi.fullTextSearch(assetId, {
        database,
        schema,
        query: query.trim(),
        mode,
        columnScope,
        caseSensitive,
        maxMatchesPerTable: 20,
        maxTotalMatches: 200
      });
      setResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '全库数据搜索失败');
    } finally {
      setLoading(false);
    }
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 10, height: '100%', padding: 10 }}>
      <Space wrap>
        <Input
          style={{ width: 280 }}
          placeholder="输入关键词跨表搜索数据值"
          value={query}
          onChange={(e) => setQuery(e.target.value)}
          onPressEnter={() => void runSearch()}
        />
        <Select
          size="middle"
          style={{ width: 110 }}
          value={mode}
          onChange={(v) => setMode(v as typeof mode)}
          options={[
            { value: 'contains', label: '包含' },
            { value: 'exact', label: '精确' },
            { value: 'prefix', label: '前缀' },
            { value: 'regex', label: '正则' }
          ]}
        />
        <Select
          size="middle"
          style={{ width: 120 }}
          value={columnScope}
          onChange={(v) => setColumnScope(v as typeof columnScope)}
          options={[
            { value: 'text', label: '仅文本列' },
            { value: 'all', label: '全部列' }
          ]}
        />
        <Checkbox checked={caseSensitive} onChange={(e) => setCaseSensitive(e.target.checked)}>区分大小写</Checkbox>
        <Button type="primary" icon={<SearchOutlined />} loading={loading} onClick={() => void runSearch()}>
          搜索数据
        </Button>
      </Space>

      {result && (
        <Space size={8} wrap>
          <Tag color="blue">扫描 {result.tablesScanned} 表</Tag>
          <Tag color="success">命中 {result.tablesMatched} 表 / {result.matches.length} 处</Tag>
          {result.truncated && <Tag color="warning">结果已截断</Tag>}
        </Space>
      )}

      <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
        {!result ? (
          <Empty description="输入关键词后点击搜索数据（自动限制单表与总命中上限）" />
        ) : (
          <Table<FullTextMatch>
            size="small"
            rowKey={(r, i) => `${r.schema}.${r.table}.${r.column}-${i}`}
            dataSource={result.matches}
            pagination={{ pageSize: 30, size: 'small' }}
            columns={[
              { title: '表', dataIndex: 'table', width: 180, render: (t: string, r) => <span className="qs-mono">{r.schema ? `${r.schema}.${t}` : t}</span> },
              { title: '字段', dataIndex: 'column', width: 150, render: (c: string) => <span className="qs-mono">{c}</span> },
              { title: '命中值', dataIndex: 'value', ellipsis: true },
              { title: '行摘要', dataIndex: 'rowSummary', ellipsis: true, render: (s: string) => <Typography.Text type="secondary">{s}</Typography.Text> },
              ...(onOpenQuery
                ? [{
                    title: '操作',
                    key: 'act',
                    width: 100,
                    render: (_: unknown, r: FullTextMatch) => (
                      <Button size="small" type="link" onClick={() => onOpenQuery(r.previewSql)}>
                        定位查询
                      </Button>
                    )
                  }]
                : [])
            ]}
          />
        )}
      </div>
    </div>
  );
};
