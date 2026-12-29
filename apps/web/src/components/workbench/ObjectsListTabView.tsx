import React, { useMemo, useState } from 'react';
import { Button, Input, Select, Space, Table, Tag, Typography, message } from 'antd';
import {
  CodeOutlined,
  SearchOutlined,
  SendOutlined,
  TableOutlined,
  ToolOutlined
} from '@ant-design/icons';
import { useApp } from '../../contexts/AppContext';
import { webSyncApi } from '../../api/webSyncClient';
import type { CatalogNode } from '../../types/api';

interface ObjectsListTabViewProps {
  assetId?: string;
  title: string;
  objects: CatalogNode[];
  onOpenTableData: (node: CatalogNode) => void;
  onOpenTableDesign: (node: CatalogNode) => void;
  onOpenObjectSource: (node: CatalogNode) => void;
  onSubmitTicket: (sql: string, title?: string) => void;
}

export const ObjectsListTabView: React.FC<ObjectsListTabViewProps> = ({
  assetId,
  title,
  objects,
  onOpenTableData,
  onOpenTableDesign,
  onOpenObjectSource,
  onSubmitTicket
}) => {
  const { themeSpec } = useApp();
  const [keyword, setKeyword] = useState('');
  const [kindFilter, setKindFilter] = useState<string>('all');
  const [selectedRowKeys, setSelectedRowKeys] = useState<React.Key[]>([]);
  const [batchBusy, setBatchBusy] = useState(false);

  const runBatchSql = async (action: 'truncate' | 'drop') => {
    const picked = filtered.filter((o) => selectedRowKeys.includes(o.id));
    if (picked.length === 0) return;
    const names = picked.map((o) => o.name);
    const schema = picked[0].schema;
    const objectKind = picked[0].kind || 'table';
    setBatchBusy(true);
    try {
      let sql = '';
      if (assetId) {
        const res = await webSyncApi.batchObjectSql(assetId, { schema, objectKind, action, names });
        sql = res.combinedSql;
      } else {
        sql = picked
          .map((o) => {
            const fq = o.schema ? `${o.schema}.${o.name}` : o.name;
            return action === 'truncate' ? `TRUNCATE TABLE ${fq};` : `DROP ${o.kind.toUpperCase()} ${fq};`;
          })
          .join('\n');
      }
      onSubmitTicket(sql, `批量 ${action.toUpperCase()} (${picked.length} 个对象)`);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '生成批量 SQL 失败');
    } finally {
      setBatchBusy(false);
    }
  };

  const kinds = useMemo(() => {
    const s = new Set<string>();
    objects.forEach((o) => s.add(o.kind));
    return Array.from(s);
  }, [objects]);

  const filtered = useMemo(() => {
    const q = keyword.trim().toLowerCase();
    return objects.filter((o) => {
      if (kindFilter !== 'all' && o.kind !== kindFilter) return false;
      if (!q) return true;
      return (
        o.name.toLowerCase().includes(q) ||
        (o.comment || '').toLowerCase().includes(q) ||
        (o.schema || '').toLowerCase().includes(q)
      );
    });
  }, [objects, keyword, kindFilter]);

  return (
    <div
      className="qs-flat-pane"
      style={{
        padding: 8,
        gap: 8
      }}
    >
      <div style={{ display: 'flex', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8, alignItems: 'center' }}>
        <Space>
          <Typography.Text strong>{title}</Typography.Text>
          <Tag>{filtered.length} 个对象</Tag>
          {selectedRowKeys.length > 0 && (
            <>
              <Button size="small" loading={batchBusy} onClick={() => void runBatchSql('truncate')}>
                批量 TRUNCATE SQL ({selectedRowKeys.length})
              </Button>
              <Button size="small" danger loading={batchBusy} onClick={() => void runBatchSql('drop')}>
                批量 DROP SQL ({selectedRowKeys.length})
              </Button>
            </>
          )}
        </Space>

        <Space size={6}>
          <Select
            size="small"
            value={kindFilter}
            style={{ width: 150 }}
            onChange={setKindFilter}
            options={[
              { value: 'all', label: '全部对象类型' },
              ...kinds.map((k) => ({ value: k, label: k.toUpperCase() }))
            ]}
          />
          <Input
            size="small"
            prefix={<SearchOutlined style={{ color: themeSpec.colors.textMuted }} />}
            placeholder="搜索对象名或备注"
            value={keyword}
            onChange={(e) => setKeyword(e.target.value)}
            allowClear
            style={{ width: 230 }}
          />
        </Space>
      </div>

      <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
        <Table<CatalogNode>
          size="small"
          rowKey="id"
          dataSource={filtered}
          rowSelection={{ selectedRowKeys, onChange: setSelectedRowKeys }}
          pagination={{ pageSize: 20, showSizeChanger: false }}
          columns={[
            {
              title: '对象名称',
              dataIndex: 'name',
              render: (name: string, rec) => (
                <Space size={6}>
                  <span className="qs-mono" style={{ fontWeight: 600 }}>{name}</span>
                  {rec.health === 'invalid' && <Tag color="error">失效</Tag>}
                  {rec.health === 'warning' && <Tag color="warning">告警</Tag>}
                </Space>
              )
            },
            {
              title: '类型',
              dataIndex: 'kind',
              width: 140,
              render: (k: string) => <Tag color="blue">{k.toUpperCase()}</Tag>
            },
            {
              title: 'Schema',
              dataIndex: 'schema',
              width: 120,
              render: (s?: string) => <span className="qs-mono">{s || '-'}</span>
            },
            {
              title: '签名 / 备注',
              render: (_, rec) => rec.comment || rec.typeInfo || '-'
            },
            {
              title: '快捷操作',
              width: 310,
              render: (_, rec) => {
                const isData = rec.kind === 'table' || rec.kind === 'view' || rec.kind === 'materialized_view';
                const fullName = rec.schema ? `${rec.schema}.${rec.name}` : rec.name;
                return (
                  <Space size={4}>
                    {isData && (
                      <Button size="small" icon={<TableOutlined />} onClick={() => onOpenTableData(rec)}>
                        打开数据
                      </Button>
                    )}
                    {rec.kind === 'table' && (
                      <Button size="small" icon={<ToolOutlined />} onClick={() => onOpenTableDesign(rec)}>
                        结构
                      </Button>
                    )}
                    <Button size="small" icon={<CodeOutlined />} onClick={() => onOpenObjectSource(rec)}>
                      源码/DDL
                    </Button>
                    <Button
                      size="small"
                      icon={<SendOutlined />}
                      onClick={() => onSubmitTicket(`-- 对象变更: ${fullName}`, `变更 ${fullName}`)}
                    >
                      工单
                    </Button>
                  </Space>
                );
              }
            }
          ]}
        />
      </div>
    </div>
  );
};
