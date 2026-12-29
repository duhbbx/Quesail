import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { Button, Empty, Input, Segmented, Space, Spin, Table, Tag, Typography } from 'antd';
import { CodeOutlined, ReloadOutlined, SearchOutlined, TableOutlined, ToolOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, CatalogNode, GlobalSearchItem } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { FullTextDataSearchPane } from './FullTextDataSearchPane';

type SearchScope = 'all' | 'table' | 'column' | 'object';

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

  const [selectedAssetId, setSelectedAssetId] = useState<string>('__ALL__');
  const [keyword, setKeyword] = useState('');
  const [scope, setScope] = useState<SearchScope>('all');
  const [searchMode, setSearchMode] = useState<'objects' | 'fulltext'>('objects');
  const [loading, setLoading] = useState(false);
  const [serverItems, setServerItems] = useState<GlobalSearchItem[]>([]);
  const [scannedAssets, setScannedAssets] = useState(0);
  const [truncated, setTruncated] = useState(false);
  const reqSeqRef = useRef(0);

  const runServerSearch = useCallback(
    async (refresh = false) => {
      const seq = ++reqSeqRef.current;
      setLoading(true);
      try {
        const res = await api.globalSearchObjects({
          q: keyword.trim(),
          assetId: selectedAssetId === '__ALL__' ? undefined : selectedAssetId,
          scope,
          limit: 180,
          refresh
        });
        if (seq !== reqSeqRef.current) return;
        setServerItems(res.items || []);
        setScannedAssets(res.scannedAssets || 0);
        setTruncated(Boolean(res.truncated));
      } catch (err) {
        if (seq !== reqSeqRef.current) return;
        const targetAsset = selectedAssetId !== '__ALL__' ? dbAssets.find((a) => a.id === selectedAssetId) : asset;
        showErrorModal({
          key: `global-search-err:${selectedAssetId}`,
          title: '服务端全局对象检索失败',
          error: err,
          asset: targetAsset || undefined
        });
      } finally {
        if (seq === reqSeqRef.current) {
          setLoading(false);
        }
      }
    },
    [asset, dbAssets, keyword, scope, selectedAssetId]
  );

  useEffect(() => {
    const timer = window.setTimeout(() => {
      void runServerSearch(false);
    }, 240);
    return () => window.clearTimeout(timer);
  }, [runServerSearch]);

  // Include loaded catalog routines (functions/procedures/triggers/packages) when keyword matches
  const mergedItems = useMemo(() => {
    const q = keyword.trim().toLowerCase();
    const list = [...serverItems];
    if (scope === 'all' || scope === 'object') {
      const seen = new Set(list.map((i) => i.key));
      for (const obj of catalogObjects) {
        if (
          obj.kind !== 'view' &&
          obj.kind !== 'materialized_view' &&
          obj.kind !== 'function' &&
          obj.kind !== 'procedure' &&
          obj.kind !== 'trigger' &&
          obj.kind !== 'package'
        ) {
          continue;
        }
        const hay = `${obj.name} ${obj.schema || ''} ${obj.comment || ''}`.toLowerCase();
        if (q && !hay.includes(q)) continue;
        const objKey = `cat:${obj.kind}:${obj.schema || ''}.${obj.name}`;
        if (!seen.has(objKey)) {
          seen.add(objKey);
          list.push({
            key: objKey,
            scope: 'object',
            assetId: asset?.id || dbAssets[0]?.id || '',
            assetName: asset?.assetName || dbAssets[0]?.assetName || '当前连接',
            driverKey: asset?.driverKey || '',
            envTier: asset?.envTier || 'dev',
            database: obj.database || asset?.dbName || '',
            schema: obj.schema || 'public',
            name: obj.name,
            detail: obj.kind.toUpperCase(),
            comment: obj.comment,
            kind: obj.kind
          });
        }
      }
    }
    return list;
  }, [asset, catalogObjects, dbAssets, keyword, scope, serverItems]);

  const toCatalogNodeAndAsset = (row: GlobalSearchItem): { node: CatalogNode; targetAsset?: AssetItem } => {
    const targetAsset = dbAssets.find((a) => a.id === row.assetId) || asset || undefined;
    const tblName = row.parentTable || row.name;
    const node: CatalogNode = {
      id: `gsearch:${row.key}`,
      name: row.scope === 'object' ? row.name : tblName,
      kind: row.kind === 'column' ? 'table' : (row.kind as CatalogNode['kind']),
      database: row.database || targetAsset?.dbName,
      schema: row.schema || 'public',
      table: tblName,
      comment: row.comment
    };
    return { node, targetAsset };
  };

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
          <AssetSelect
            assets={dbAssets}
            showEnv={false}
            size="small"
            style={{ width: 220 }}
            value={selectedAssetId}
            onChange={setSelectedAssetId}
            extraOptions={[
              {
                value: '__ALL__',
                label: `全部已授权连接 (${dbAssets.length})`,
                searchText: '全部已授权连接 all'
              }
            ]}
          />
          <Input
            size="small"
            autoFocus
            prefix={<SearchOutlined style={{ color: c.textMuted }} />}
            placeholder="跨库跨连接模糊搜索表名、字段名、类型或注释"
            value={keyword}
            onChange={(e) => setKeyword(e.target.value)}
            style={{ width: 300 }}
            allowClear
          />
          <Segmented
            size="small"
            value={searchMode}
            onChange={(v) => setSearchMode(v as 'objects' | 'fulltext')}
            options={[
              { value: 'objects', label: '对象搜索' },
              { value: 'fulltext', label: '全库数据全文搜索' }
            ]}
          />
          {searchMode === 'objects' && (
            <Segmented
              size="small"
              value={scope}
              onChange={(v) => setScope(v as SearchScope)}
              options={[
                { value: 'all', label: `全部 (${mergedItems.length})` },
                { value: 'table', label: '表' },
                { value: 'column', label: '字段' },
                { value: 'object', label: '视图/例程' }
              ]}
            />
          )}
        </Space>

        <Space size={8}>
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            已扫描 {scannedAssets} 个连接{truncated ? '（已截断前 180 条）' : ''}
          </Typography.Text>
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void runServerSearch(true)}>
            刷新元数据索引
          </Button>
        </Space>
      </div>

      <div style={{ flex: 1, minHeight: 0, overflow: 'auto', padding: 8 }}>
        {searchMode === 'fulltext' ? (
          (selectedAssetId !== '__ALL__' ? selectedAssetId : asset?.id || dbAssets[0]?.id) ? (
            <FullTextDataSearchPane
              assetId={selectedAssetId !== '__ALL__' ? selectedAssetId : asset?.id || dbAssets[0]!.id}
              database={asset?.dbName}
            />
          ) : (
            <Empty description="请先选择目标数据源以执行全库数据全文搜索" />
          )
        ) : loading && mergedItems.length === 0 ? (
          <div style={{ padding: 48, textAlign: 'center' }}>
            <Spin />
          </div>
        ) : mergedItems.length === 0 ? (
          <Empty style={{ marginTop: 40 }} description="未匹配到相关数据库对象" />
        ) : (
          <Table<GlobalSearchItem>
            size="small"
            rowKey="key"
            loading={loading}
            pagination={{ pageSize: 30, size: 'small' }}
            dataSource={mergedItems}
            columns={[
              {
                title: '连接 / 环境',
                width: 200,
                render: (_, row) => (
                  <Space size={4}>
                    <EnvBadge env={row.envTier} style={{ fontSize: 10, lineHeight: '14px', padding: '0 4px' }} />
                    <span style={{ fontSize: 12 }}>{row.assetName}</span>
                  </Space>
                )
              },
              {
                title: '分类',
                dataIndex: 'scope',
                width: 78,
                render: (s: GlobalSearchItem['scope']) =>
                  s === 'table' ? (
                    <Tag color="blue">表</Tag>
                  ) : s === 'column' ? (
                    <Tag color="cyan">字段</Tag>
                  ) : (
                    <Tag color="purple">对象</Tag>
                  )
              },
              {
                title: '库 / Schema',
                width: 150,
                render: (_, row) => (
                  <span className="qs-mono" style={{ fontSize: 12 }}>
                    {row.database && row.schema ? `${row.database}.${row.schema}` : row.schema || row.database || '-'}
                  </span>
                )
              },
              {
                title: '对象 / 字段名',
                dataIndex: 'name',
                render: (n: string, row) => (
                  <span className="qs-mono" style={{ fontWeight: 600 }}>
                    {row.parentTable ? `${row.parentTable}.${n}` : n}
                  </span>
                )
              },
              { title: '类型 / 摘要', dataIndex: 'detail', width: 150, render: (v: string) => <span className="qs-mono">{v}</span> },
              { title: '注释', dataIndex: 'comment', ellipsis: true },
              {
                title: '快捷跳转',
                width: 168,
                render: (_, row) => {
                  const { node, targetAsset } = toCatalogNodeAndAsset(row);
                  return row.scope === 'object' ? (
                    <Button
                      size="small"
                      icon={<CodeOutlined />}
                      onClick={() => onOpenObjectSource(node, targetAsset)}
                    >
                      查看源码
                    </Button>
                  ) : (
                    <Space size={4}>
                      <Button
                        size="small"
                        icon={<TableOutlined />}
                        onClick={() => onOpenTableData(node, targetAsset)}
                      >
                        数据
                      </Button>
                      <Button
                        size="small"
                        icon={<ToolOutlined />}
                        onClick={() => onOpenTableDesign(node, targetAsset)}
                      >
                        结构
                      </Button>
                    </Space>
                  );
                }
              }
            ]}
          />
        )}
      </div>
    </div>
  );
};
