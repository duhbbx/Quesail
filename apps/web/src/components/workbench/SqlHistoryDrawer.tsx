import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { Button, Drawer, Empty, Input, Space, Spin, Tag, Typography, message } from 'antd';
import {
  CopyOutlined,
  HistoryOutlined,
  PlusOutlined,
  ReloadOutlined,
  SearchOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { QueryHistoryItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface SqlHistoryDrawerProps {
  open: boolean;
  assetId: string | null;
  onClose: () => void;
  onInsertSql: (sql: string) => void;
  onOpenInNewTab: (sql: string) => void;
}

export const SqlHistoryDrawer: React.FC<SqlHistoryDrawerProps> = ({
  open,
  assetId,
  onClose,
  onInsertSql,
  onOpenInNewTab
}) => {
  const { themeSpec } = useApp();
  const [loading, setLoading] = useState(false);
  const [items, setItems] = useState<QueryHistoryItem[]>([]);
  const [search, setSearch] = useState('');

  const loadHistory = useCallback(async () => {
    if (!assetId) return;
    setLoading(true);
    try {
      const res = await api.listQueryHistory(assetId);
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: `sql-history:${assetId}`, title: '加载 SQL 执行历史失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [assetId]);

  useEffect(() => {
    if (open && assetId) {
      void loadHistory();
    }
  }, [open, assetId, loadHistory]);

  const filtered = useMemo(() => {
    const q = search.trim().toLowerCase();
    if (!q) return items;
    return items.filter(
      (i) => i.sql.toLowerCase().includes(q) || (i.database || '').toLowerCase().includes(q)
    );
  }, [items, search]);

  return (
    <Drawer
      title={
        <Space>
          <HistoryOutlined />
          <span>SQL 执行历史</span>
        </Space>
      }
      width={540}
      open={open}
      onClose={onClose}
      extra={
        <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadHistory()}>
          刷新
        </Button>
      }
    >
      <Space direction="vertical" style={{ width: '100%' }} size={10}>
        <Input
          size="small"
          prefix={<SearchOutlined style={{ color: themeSpec.colors.textMuted }} />}
          placeholder="搜索历史 SQL 语句或库名"
          value={search}
          onChange={(e) => setSearch(e.target.value)}
          allowClear
        />

        {loading && items.length === 0 ? (
          <div style={{ padding: 36, textAlign: 'center' }}>
            <Spin />
          </div>
        ) : filtered.length === 0 ? (
          <Empty description="暂无历史执行记录" />
        ) : (
          filtered.map((item) => (
            <div
              key={item.id}
              style={{
                padding: 10,
                borderRadius: 6,
                border: `1px solid ${themeSpec.colors.borderSubtle}`,
                background: themeSpec.colors.bgSubtle
              }}
            >
              <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 6 }}>
                <Space size={6}>
                  <Tag color={item.status === 'succeeded' ? 'success' : item.status === 'failed' ? 'error' : 'default'}>
                    {item.status.toUpperCase()}
                  </Tag>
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
                    onOpenInNewTab(item.sql);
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
          ))
        )}
      </Space>
    </Drawer>
  );
};
