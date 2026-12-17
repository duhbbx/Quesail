import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { Button, Drawer, Empty, Input, Segmented, Select, Space, Spin, Tag, Typography, message } from 'antd';
import {
  CopyOutlined,
  HistoryOutlined,
  PlusOutlined,
  ReloadOutlined,
  SearchOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, QueryHistoryItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface SqlHistoryDrawerProps {
  open: boolean;
  assetId: string | null;
  dbAssets?: AssetItem[];
  onClose: () => void;
  onInsertSql: (sql: string) => void;
  onOpenInNewTab: (sql: string, assetId?: string) => void;
}

export const SqlHistoryDrawer: React.FC<SqlHistoryDrawerProps> = ({
  open,
  assetId,
  dbAssets = [],
  onClose,
  onInsertSql,
  onOpenInNewTab
}) => {
  const { themeSpec } = useApp();
  const [loading, setLoading] = useState(false);
  const [items, setItems] = useState<QueryHistoryItem[]>([]);
  const [scope, setScope] = useState<'current' | 'all'>(assetId ? 'current' : 'all');
  const [search, setSearch] = useState('');
  const [statusFilter, setStatusFilter] = useState<'all' | 'succeeded' | 'failed'>('all');
  const [minMsFilter, setMinMsFilter] = useState<number>(0);

  const assetNameById = useMemo(() => {
    const map = new Map<string, string>();
    dbAssets.forEach((a) => map.set(a.id, a.assetName));
    return map;
  }, [dbAssets]);

  const effectiveAssetId = scope === 'current' && assetId ? assetId : null;

  const loadHistory = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listQueryHistory(effectiveAssetId, 150);
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({
        key: `sql-history:${effectiveAssetId || 'global'}`,
        title: '加载 SQL 执行历史失败',
        error: err
      });
    } finally {
      setLoading(false);
    }
  }, [effectiveAssetId]);

  useEffect(() => {
    if (open) {
      void loadHistory();
    }
  }, [open, loadHistory]);

  const filtered = useMemo(() => {
    const q = search.trim().toLowerCase();
    return items.filter((i) => {
      if (statusFilter !== 'all' && i.status !== statusFilter) return false;
      if (minMsFilter > 0 && (i.elapsedMs || 0) < minMsFilter) return false;
      if (!q) return true;
      const aName = (assetNameById.get(i.assetId) || '').toLowerCase();
      return (
        i.sql.toLowerCase().includes(q) ||
        (i.database || '').toLowerCase().includes(q) ||
        (i.error || '').toLowerCase().includes(q) ||
        aName.includes(q)
      );
    });
  }, [items, search, statusFilter, minMsFilter, assetNameById]);

  return (
    <Drawer
      title={
        <Space>
          <HistoryOutlined />
          <span>SQL 执行历史</span>
        </Space>
      }
      width={600}
      open={open}
      onClose={onClose}
      extra={
        <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadHistory()}>
          刷新
        </Button>
      }
    >
      <Space direction="vertical" style={{ width: '100%' }} size={10}>
        <div style={{ display: 'flex', flexWrap: 'wrap', gap: 8, alignItems: 'center' }}>
          {assetId && (
            <Segmented
              size="small"
              value={scope}
              onChange={(v) => setScope(v as 'current' | 'all')}
              options={[
                { value: 'current', label: '当前连接' },
                { value: 'all', label: '全部连接' }
              ]}
            />
          )}
          <Select<'all' | 'succeeded' | 'failed'>
            size="small"
            value={statusFilter}
            onChange={setStatusFilter}
            style={{ width: 105 }}
            options={[
              { value: 'all', label: '全部状态' },
              { value: 'succeeded', label: '仅成功' },
              { value: 'failed', label: '仅失败' }
            ]}
          />
          <Select<number>
            size="small"
            value={minMsFilter}
            onChange={setMinMsFilter}
            style={{ width: 120 }}
            options={[
              { value: 0, label: '全部耗时' },
              { value: 500, label: '>= 500 ms' },
              { value: 2000, label: '>= 2000 ms' }
            ]}
          />
          <Input
            size="small"
            prefix={<SearchOutlined style={{ color: themeSpec.colors.textMuted }} />}
            placeholder="搜索历史 SQL、连接名、库名或错误"
            value={search}
            onChange={(e) => setSearch(e.target.value)}
            allowClear
            style={{ flex: 1, minWidth: 180 }}
          />
        </div>

        {loading && items.length === 0 ? (
          <div style={{ padding: 36, textAlign: 'center' }}>
            <Spin />
          </div>
        ) : filtered.length === 0 ? (
          <Empty description="暂无匹配的历史执行记录" />
        ) : (
          filtered.map((item) => {
            const aName = assetNameById.get(item.assetId);
            return (
              <div
                key={item.id}
                style={{
                  padding: 10,
                  borderRadius: 6,
                  border: `1px solid ${themeSpec.colors.borderSubtle}`,
                  background: themeSpec.colors.bgSubtle
                }}
              >
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 6, gap: 6, flexWrap: 'wrap' }}>
                  <Space size={6} wrap>
                    <Tag color={item.status === 'succeeded' ? 'success' : item.status === 'failed' ? 'error' : 'default'}>
                      {item.status.toUpperCase()}
                    </Tag>
                    {aName && <Tag color="geekblue">{aName}</Tag>}
                    <Tag>{item.elapsedMs} ms</Tag>
                    {item.rowCount !== undefined && <Tag>{item.rowCount} 行</Tag>}
                    {item.database && <Tag color="blue">{item.database}</Tag>}
                  </Space>
                  <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                    {new Date(item.executedMs).toLocaleString()}
                  </Typography.Text>
                </div>

                <pre
                  className="qs-mono"
                  style={{
                    margin: '4px 0 8px',
                    padding: 8,
                    borderRadius: 4,
                    background: themeSpec.editor.background,
                    color: themeSpec.editor.foreground,
                    border: `1px solid ${themeSpec.colors.borderSubtle}`,
                    fontSize: 12,
                    whiteSpace: 'pre-wrap',
                    wordBreak: 'break-word',
                    maxHeight: 130,
                    overflow: 'auto'
                  }}
                >
                  {item.sql}
                </pre>

                {item.error && (
                  <Typography.Text type="danger" style={{ fontSize: 12, display: 'block', marginBottom: 6 }}>
                    {item.error}
                  </Typography.Text>
                )}

                <Space size={6}>
                  <Button
                    size="small"
                    type="primary"
                    onClick={() => {
                      onInsertSql(item.sql);
                      onClose();
                    }}
                  >
                    插入当前编辑器
                  </Button>
                  <Button
                    size="small"
                    icon={<PlusOutlined />}
                    onClick={() => {
                      onOpenInNewTab(item.sql, item.assetId);
                      onClose();
                    }}
                  >
                    新标签页打开
                  </Button>
                  <Button
                    size="small"
                    icon={<CopyOutlined />}
                    onClick={() => {
                      navigator.clipboard?.writeText(item.sql);
                      message.success('已复制 SQL');
                    }}
                  >
                    复制
                  </Button>
                </Space>
              </div>
            );
          })
        )}
      </Space>
    </Drawer>
  );
};
