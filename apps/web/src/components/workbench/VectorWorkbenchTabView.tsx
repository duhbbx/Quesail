import React, { useState } from 'react';
import { Button, Empty, Input, InputNumber, Select, Space, Table, Tag, message } from 'antd';
import { SearchOutlined, ThunderboltOutlined } from '@ant-design/icons';
import { webSyncApi } from '../../api/webSyncClient';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import type { AssetItem } from '../../types/api';

interface VectorWorkbenchTabViewProps {
  asset: AssetItem | null;
}

export const VectorWorkbenchTabView: React.FC<VectorWorkbenchTabViewProps> = ({ asset }) => {
  const [collection, setCollection] = useState('');
  const [topK, setTopK] = useState(10);
  const [commandText, setCommandText] = useState('{\n  "op": "list_collections"\n}');
  const [templates, setTemplates] = useState<Array<{ label: string; command: Record<string, unknown>; writes?: boolean }>>([]);
  const [columns, setColumns] = useState<string[]>([]);
  const [rows, setRows] = useState<unknown[][]>([]);
  const [loading, setLoading] = useState(false);

  const loadTemplates = async () => {
    if (!asset) return;
    setLoading(true);
    try {
      const res = await webSyncApi.vectorOp(asset.id, { action: 'templates', collection: collection.trim() || undefined });
      setTemplates(res.templates || []);
      message.success(`已加载 ${(res.templates || []).length} 个向量检索模板`);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '加载模板失败');
    } finally {
      setLoading(false);
    }
  };

  const runVectorCommand = async () => {
    if (!asset) return;
    setLoading(true);
    try {
      const res = await webSyncApi.vectorOp(asset.id, {
        action: 'command',
        collection: collection.trim() || undefined,
        topK,
        commandText
      });
      if (res.error) {
        message.error(res.error);
      } else {
        setColumns(res.columns || []);
        setRows(res.rows || []);
        message.success(`返回 ${res.rowCount ?? (res.rows?.length || 0)} 条向量结果`);
      }
    } catch (err) {
      message.error(err instanceof Error ? err.message : '执行向量命令失败');
    } finally {
      setLoading(false);
    }
  };

  if (!asset) return <Empty description="请先选择向量数据库数据源 (Milvus / Qdrant / Chroma / Weaviate)" />;

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%', padding: 10, gap: 10 }}>
      <Space wrap>
        <Tag color="purple">向量数据库工作台</Tag>
        <Input size="small" style={{ width: 180 }} placeholder="Collection 名称" value={collection} onChange={(e) => setCollection(e.target.value)} />
        <span>TopK:</span>
        <InputNumber size="small" min={1} max={200} value={topK} onChange={(v) => setTopK(Number(v) || 10)} style={{ width: 72 }} />
        <Button size="small" icon={<ThunderboltOutlined />} onClick={() => void loadTemplates()}>加载方言模板</Button>
        {templates.length > 0 && (
          <Select
            size="small"
            placeholder="套用模板"
            style={{ width: 220 }}
            options={templates.map((t, i) => ({ value: i, label: `${t.label}${t.writes ? ' (写)' : ''}` }))}
            onChange={(idx) => {
              const tpl = templates[idx];
              if (tpl) setCommandText(JSON.stringify(tpl.command, null, 2));
            }}
          />
        )}
        <Button size="small" type="primary" icon={<SearchOutlined />} loading={loading} onClick={() => void runVectorCommand()}>
          执行检索 / 命令
        </Button>
      </Space>

      <div style={{ height: 190 }}>
        <CodeMirrorEditor value={commandText} onChange={setCommandText} language="json" />
      </div>

      <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
        {columns.length === 0 ? (
          <Empty description="执行向量检索或 Collection 管理命令后在此展示命中与相似度分数" />
        ) : (
          <Table
            size="small"
            rowKey={(_, idx) => String(idx)}
            dataSource={rows.map((r, i) => ({ __key: i, ...Object.fromEntries(columns.map((c, ci) => [c, r[ci]])) }))}
            columns={columns.map((c) => ({
              title: c,
              dataIndex: c,
              ellipsis: true,
              render: (v: unknown) => (
                <span className="qs-mono" style={{ fontSize: 11.5 }}>
                  {v === null || v === undefined ? 'NULL' : typeof v === 'object' ? JSON.stringify(v) : String(v)}
                </span>
              )
            }))}
            pagination={{ pageSize: 20, size: 'small' }}
          />
        )}
      </div>
    </div>
  );
};
