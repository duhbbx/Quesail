import React, { useMemo, useState } from 'react';
import { Button, Empty, Modal, Space, Tag, Typography } from 'antd';
import { HistoryOutlined, RollbackOutlined } from '@ant-design/icons';
import type { QueryRevisionRecord } from '../../api/queryPortalClient';
import { useApp } from '../../contexts/AppContext';
import { SqlDiffPreview } from './AiMessageRenderer';

interface QueryVersionHistoryModalProps {
  open: boolean;
  onClose: () => void;
  title: string;
  currentSql: string;
  revisions: QueryRevisionRecord[];
  onRestoreVersion: (sql: string, version: number) => void;
}

export const QueryVersionHistoryModal: React.FC<QueryVersionHistoryModalProps> = ({
  open,
  onClose,
  title,
  currentSql,
  revisions,
  onRestoreVersion
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const sorted = useMemo(() => [...revisions].sort((a, b) => b.version - a.version), [revisions]);
  const [selectedVer, setSelectedVer] = useState<number | null>(null);
  const active = sorted.find((r) => r.version === selectedVer) || sorted[0] || null;

  return (
    <Modal
      open={open}
      onCancel={onClose}
      footer={null}
      width={880}
      title={
        <Space size={6}>
          <HistoryOutlined />
          <span>SQL 版本历史 · {title}</span>
        </Space>
      }
      destroyOnHidden
    >
      {sorted.length === 0 ? (
        <Empty description="暂无保存的历史版本（保存查询后自动记录版本快照）" />
      ) : (
        <div style={{ display: 'flex', gap: 12, minHeight: 340 }}>
          <div
            style={{
              width: 240,
              flexShrink: 0,
              borderRight: `1px solid ${c.borderSubtle}`,
              paddingRight: 8,
              maxHeight: 420,
              overflowY: 'auto'
            }}
          >
            {sorted.map((rev) => {
              const isSelected = active?.version === rev.version;
              return (
                <div
                  key={rev.version}
                  onClick={() => setSelectedVer(rev.version)}
                  style={{
                    padding: '8px 10px',
                    borderRadius: 6,
                    cursor: 'pointer',
                    marginBottom: 4,
                    background: isSelected ? c.accentSoft : 'transparent',
                    border: `1px solid ${isSelected ? c.accentBorder : 'transparent'}`
                  }}
                >
                  <Space size={6} style={{ justifyContent: 'space-between', width: '100%' }}>
                    <Tag color={isSelected ? 'blue' : 'default'} style={{ margin: 0 }}>
                      v{rev.version}
                    </Tag>
                    <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                      {rev.updatedBy}
                    </Typography.Text>
                  </Space>
                  <div style={{ fontSize: 11, color: c.textMuted, marginTop: 4 }}>
                    {new Date(rev.updatedMs).toLocaleString()}
                  </div>
                  {rev.note && (
                    <div style={{ fontSize: 11.5, color: c.textSecondary, marginTop: 2 }}>
                      {rev.note}
                    </div>
                  )}
                </div>
              );
            })}
          </div>
          <div style={{ flex: 1, minWidth: 0, display: 'flex', flexDirection: 'column', gap: 8 }}>
            {active && (
              <>
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
                  <Typography.Text strong style={{ fontSize: 12.5 }}>
                    历史版本 v{active.version} 与当前编辑器对比
                  </Typography.Text>
                  <Button
                    size="small"
                    type="primary"
                    icon={<RollbackOutlined />}
                    onClick={() => {
                      onRestoreVersion(active.sql, active.version);
                      onClose();
                    }}
                  >
                    回滚到 v{active.version}
                  </Button>
                </div>
                <SqlDiffPreview originalSql={currentSql} suggestedSql={active.sql} />
              </>
            )}
          </div>
        </div>
      )}
    </Modal>
  );
};
