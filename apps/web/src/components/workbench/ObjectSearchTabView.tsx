import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { Button, Empty, Input, Segmented, Select, Space, Table, Tag } from 'antd';
import { CodeOutlined, ReloadOutlined, SearchOutlined, TableOutlined, ToolOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, CatalogNode } from '../../types/api';
import { discoverAssetTableDetails } from './tableMetadataHelper';
import { showErrorModal } from '../ErrorDialog';

type SearchScope = 'all' | 'table' | 'column' | 'object';

interface SearchEntry {
  key: string;
  scope: Exclude<SearchScope, 'all'>;
  name: string;
  schema: string;
  parentTable?: string;
  detail: string;
  comment?: string;
  node: CatalogNode;
}

interface ObjectSearchTabViewProps {
  asset: AssetItem | null;
  dbAssets: AssetItem[];
  catalogObjects: CatalogNode[];
  onOpenTableData: (node: CatalogNode, assetOverride?: AssetItem) => void;
  onOpenTableDesign: (node: CatalogNode, assetOverride?: AssetItem) => void;
  onOpenObjectSource: (node: CatalogNode, assetOverride?: AssetItem) => void;
}

export const ObjectSearchTabView: React.FC<ObjectSearchTabViewProps> = ({
  asset,
  dbAssets,
  catalogObjects,
  onOpenTableData,
  onOpenTableDesign,
  onOpenObjectSource
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(asset?.id || dbAssets[0]?.id || '');
  const targetAsset = useMemo(
    () => dbAssets.find((a) => a.id === selectedAssetId) || asset || dbAssets[0] || null,
    [dbAssets, selectedAssetId, asset]
  );

  const [keyword, setKeyword] = useState('');
  const [scope, setScope] = useState<SearchScope>('all');
  const [loading, setLoading] = useState(false);
  const [entries, setEntries] = useState<SearchEntry[]>([]);

  const rebuildIndex = useCallback(async () => {
    if (!targetAsset) return;
    setLoading(true);
    try {
      const list: SearchEntry[] = [];
      const { details } = await discoverAssetTableDetails(targetAsset, targetAsset.dbName, 30);
      for (const tbl of details) {
        const node: CatalogNode = {
          id: `search:${tbl.schema}.${tbl.table}`,
          name: tbl.table,
          kind: 'table',
          database: tbl.database || targetAsset.dbName,
          schema: tbl.schema,
          table: tbl.table,
          comment: tbl.comment
        };
        list.push({
          key: `tbl:${tbl.schema}.${tbl.table}`,
          scope: 'table',
          name: tbl.table,
          schema: tbl.schema,
          detail: `${tbl.columns.length} 列`,
          comment: tbl.comment,
          node
        });
        for (const col of tbl.columns) {
          list.push({
            key: `col:${tbl.schema}.${tbl.table}.${col.name}`,
            scope: 'column',
            name: col.name,
            schema: tbl.schema,
            parentTable: tbl.table,
            detail: `${col.type}${col.primaryKey ? ' · PK' : ''}`,
            comment: col.comment,
            node
          });
        }
      }

      // Also include cached/root catalog views/functions/procedures/triggers
      const extraObjects = [...catalogObjects];
      if (extraObjects.length === 0) {
        try {
          const root = await api.getWorkbenchCatalog(targetAsset.id, undefined);
          extraObjects.push(...(root.nodes || []));
        } catch {
          // ignore
        }
      }
      for (const obj of extraObjects) {
        if (obj.kind === 'view' || obj.kind === 'materialized_view' || obj.kind === 'function' || obj.kind === 'procedure' || obj.kind === 'trigger' || obj.kind === 'package') {
          const objKey = `obj:${obj.kind}:${obj.schema || ''}.${obj.name}`;
          if (!list.some((e) => e.key === objKey)) {
            list.push({
              key: objKey,
              scope: 'object',
              name: obj.name,
              schema: obj.schema || 'public',
              detail: obj.kind.toUpperCase(),
              comment: obj.comment,
              node: obj
            });
          }
        }
      }
      setEntries(list);
    } catch (err) {
      showErrorModal({
        key: `obj-search-index:${targetAsset.id}`,
        title: `${targetAsset.assetName} 构建对象检索索引失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  }, [targetAsset, catalogObjects]);

  useEffect(() => {
    void rebuildIndex();
  }, [rebuildIndex]);

  const filtered = useMemo(() => {
    const q = keyword.trim().toLowerCase();
    return entries.filter((e) => {
      if (scope !== 'all' && e.scope !== scope) return false;
      if (!q) return true;
      return (
        e.name.toLowerCase().includes(q) ||
        e.schema.toLowerCase().includes(q) ||
        (e.parentTable || '').toLowerCase().includes(q) ||
        (e.comment || '').toLowerCase().includes(q) ||
        e.detail.toLowerCase().includes(q)
      );
    });
  }, [entries, keyword, scope]);

  return (
    <div className="qs-flat-pane">
      <div
        style={{
          padding: '6px 10px',
          background: c.bgPanelHeader,
          borderBottom: `1px solid ${c.borderSubtle}`,
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 8,
          flexShrink: 0
        }}
      >
        <Space wrap size={8}>
          <Select
            size="small"
            style={{ width: 210 }}
            value={targetAsset?.id}
            onChange={setSelectedAssetId}
            options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.driverKey})` }))}
          />
          <Input
            size="small"
            autoFocus
            prefix={<SearchOutlined style={{ color: c.textMuted }} />}
            placeholder="全局模糊查找表名、列名、注释、视图或过程..."
            value={keyword}
            onChange={(e) => setKeyword(e.target.value)}
            style={{ width: 280 }}
            allowClear
          />
          <Segmented
            size="small"
            value={scope}
            onChange={(v) => setScope(v as SearchScope)}
            options={[
              { value: 'all', label: `全部 (${entries.length})` },
              { value: 'table', label: '表' },
              { value: 'column', label: '字段' },
              { value: 'object', label: '视图/例程' }
            ]}
          />
        </Space>

        <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void rebuildIndex()}>
          重建索引
        </Button>
      </div>

      <div style={{ flex: 1, minHeight: 0, overflow: 'auto', padding: 8 }}>
        {filtered.length === 0 ? (
          <Empty style={{ marginTop: 40 }} description="未匹配到相关数据库对象" />
        ) : (
          <Table
            size="small"
            rowKey="key"
            pagination={{ pageSize: 30, size: 'small' }}
            dataSource={filtered}
            columns={[
              {
                title: '分类',
                dataIndex: 'scope',
                width: 90,
                render: (s: SearchEntry['scope']) =>
                  s === 'table' ? (
                    <Tag color="blue">表</Tag>
                  ) : s === 'column' ? (
                    <Tag color="cyan">字段</Tag>
                  ) : (
                    <Tag color="purple">对象</Tag>
                  )
              },
              {
                title: '名称',
                dataIndex: 'name',
                render: (n: string, row) => (
                  <span className="qs-mono" style={{ fontWeight: 600 }}>
                    {row.parentTable ? `${row.parentTable}.${n}` : n}
                  </span>
                )
              },
              { title: 'Schema', dataIndex: 'schema', width: 120, render: (v: string) => <span className="qs-mono">{v}</span> },
              { title: '类型 / 摘要', dataIndex: 'detail', width: 160, render: (v: string) => <span className="qs-mono">{v}</span> },
              { title: '注释', dataIndex: 'comment', ellipsis: true },
              {
                title: '快捷跳转',
                width: 190,
                render: (_, row) =>
                  row.scope === 'object' ? (
                    <Button
                      size="small"
                      icon={<CodeOutlined />}
                      onClick={() => onOpenObjectSource(row.node, targetAsset || undefined)}
                    >
                      查看源码
                    </Button>
                  ) : (
                    <Space size={4}>
                      <Button
                        size="small"
                        icon={<TableOutlined />}
                        onClick={() => onOpenTableData(row.node, targetAsset || undefined)}
                      >
                        数据
                      </Button>
                      <Button
                        size="small"
                        icon={<ToolOutlined />}
                        onClick={() => onOpenTableDesign(row.node, targetAsset || undefined)}
                      >
                        结构
                      </Button>
                    </Space>
                  )
              }
            ]}
          />
        )}
      </div>
    </div>
  );
};
