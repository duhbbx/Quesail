import React, { useEffect, useMemo, useState } from 'react';
import { Button, Drawer, Empty, List, Space, Tag, Typography, message } from 'antd';
import { HistoryOutlined, PlusOutlined, RollbackOutlined } from '@ant-design/icons';
import {
  appendSqlLocalHistory,
  computeSimpleLineDiff,
  loadSqlLocalHistory,
  type SqlHistorySnapshot
} from '../../utils/sqlLocalHistory';

interface SqlLocalHistoryDrawerProps {
  open: boolean;
  tabKey: string;
  currentSql: string;
  onClose: () => void;
  onRestore: (sql: string) => void;
}

const TRIGGER_META: Record<SqlHistorySnapshot['trigger'], { label: string; color: string }> = {
  run: { label: '执行', color: 'blue' },
  format: { label: '格式化', color: 'cyan' },
  save: { label: '保存', color: 'green' },
  manual: { label: '手动快照', color: 'purple' }
};

export const SqlLocalHistoryDrawer: React.FC<SqlLocalHistoryDrawerProps> = ({
  open,
  tabKey,
  currentSql,
  onClose,
  onRestore
}) => {
  const [items, setItems] = useState<SqlHistorySnapshot[]>([]);
  const [selectedId, setSelectedId] = useState<string | null>(null);

  useEffect(() => {
    if (!open || !tabKey) return;
    void loadSqlLocalHistory(tabKey).then((list) => {
      setItems(list);
      setSelectedId((prev) => (prev && list.some((i) => i.id === prev) ? prev : list[0]?.id || null));
    });
  }, [open, tabKey]);

  const active = useMemo(() => items.find((i) => i.id === selectedId) || null, [items, selectedId]);
  const diffRows = useMemo(
    () => (active ? computeSimpleLineDiff(active.sql, currentSql) : []),
    [active, currentSql]
  );

  const handleManualSnapshot = async () => {
    if (!currentSql.trim()) {
      message.info('当前 SQL 为空，无需保存快照');
      return;
    }
    const next = await appendSqlLocalHistory(tabKey, currentSql, 'manual');
    setItems(next);
    setSelectedId(next[0]?.id || null);
    message.success('已保存本地 SQL 快照');
  };

  return (
    <Drawer
      open={open}
      onClose={onClose}
      width={780}
      title={
        <Space>
          <HistoryOutlined />
          <span>SQL 本地历史 (Local History)</span>
          <Tag color="blue">{items.length} 条快照</Tag>
        </Space>
      }
      extra={
        <Button size="small" type="primary" icon={<PlusOutlined />} onClick={() => void handleManualSnapshot()}>
          新建快照
        </Button>
      }
    >
      {items.length === 0 ? (
        <Empty description="暂无本地快照。每次运行、格式化或点击「新建快照」后自动留存（存储在浏览器 IndexedDB）。" />
      ) : (
        <div style={{ display: 'flex', gap: 12, height: 'calc(100vh - 140px)', minHeight: 360 }}>
          <div style={{ width: 250, overflow: 'auto', borderRight: '1px solid var(--qs-borderSubtle)', paddingRight: 8 }}>
            <List
              size="small"
              dataSource={items}
              renderItem={(item) => {
                const meta = TRIGGER_META[item.trigger];
                const isSel = item.id === active?.id;
                return (
                  <List.Item
                    onClick={() => setSelectedId(item.id)}
                    style={{
                      cursor: 'pointer',
                      borderRadius: 6,
                      padding: '8px 8px',
                      marginBottom: 4,
                      background: isSel ? 'var(--qs-accentSoft)' : undefined
                    }}
                  >
                    <Space direction="vertical" size={2} style={{ width: '100%' }}>
                      <Space size={4}>
                        <Tag color={meta.color} style={{ margin: 0, fontSize: 10 }}>{meta.label}</Tag>
                        <Typography.Text style={{ fontSize: 11.5 }}>
                          {new Date(item.timestamp).toLocaleTimeString()}
                        </Typography.Text>
                      </Space>
                      <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                        {item.lineCount} 行 · {item.charCount} 字符
                      </Typography.Text>
                    </Space>
                  </List.Item>
                );
              }}
            />
          </div>

          <div style={{ flex: 1, minWidth: 0, display: 'flex', flexDirection: 'column', gap: 8 }}>
            {active && (
              <>
                <Space style={{ justifyContent: 'space-between', width: '100%' }}>
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    对比方向：快照 ({new Date(active.timestamp).toLocaleString()}) → 当前编辑器
                  </Typography.Text>
                  <Button
                    size="small"
                    type="primary"
                    icon={<RollbackOutlined />}
                    onClick={() => {
                      onRestore(active.sql);
                      onClose();
                      message.success('已恢复到所选 SQL 快照');
                    }}
                  >
                    恢复此版本
                  </Button>
                </Space>
                <div style={{ flex: 1, minHeight: 0, overflow: 'auto', border: '1px solid var(--qs-borderSubtle)', borderRadius: 6, padding: 8, fontFamily: 'var(--qs-font-mono)', fontSize: 12 }}>
                  {diffRows.map((row, idx) => (
                    <div
                      key={`${row.lineNo}-${row.kind}-${idx}`}
                      style={{
                        display: 'flex',
                        gap: 8,
                        padding: '1px 6px',
                        whiteSpace: 'pre-wrap',
                        background:
                          row.kind === 'added'
                            ? 'var(--qs-successSoft, rgba(16,185,129,0.12))'
                            : row.kind === 'removed'
                            ? 'var(--qs-dangerSoft, rgba(239,68,68,0.12))'
                            : undefined
                      }}
                    >
                      <span style={{ width: 28, textAlign: 'right', opacity: 0.55 }}>{row.lineNo}</span>
                      <span style={{ width: 12 }}>{row.kind === 'added' ? '+' : row.kind === 'removed' ? '-' : ' '}</span>
                      <span>{row.text}</span>
                    </div>
                  ))}
                </div>
              </>
            )}
          </div>
        </div>
      )}
    </Drawer>
  );
};
