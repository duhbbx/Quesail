import React, { useMemo, useState } from 'react';
import { Button, Checkbox, Drawer, Space, Tag, Typography, message } from 'antd';
import { CheckOutlined, DeleteOutlined, EyeOutlined, SendOutlined } from '@ant-design/icons';

export interface StagedSqlStatement {
  id: string;
  op: 'INSERT' | 'UPDATE' | 'DELETE';
  label: string;
  sql: string;
}

interface StagedChangesBarProps {
  statements: StagedSqlStatement[];
  readOnlyOrTicketRequired?: boolean;
  onUndoOne?: (id: string) => void;
  onCommitSelected: (sqls: string[]) => void;
  onSubmitTicket: (combinedSql: string) => void;
  onDiscardAll?: () => void;
}

const OP_COLOR: Record<StagedSqlStatement['op'], string> = {
  INSERT: 'green',
  UPDATE: 'blue',
  DELETE: 'red'
};

export const StagedChangesBar: React.FC<StagedChangesBarProps> = ({
  statements,
  readOnlyOrTicketRequired,
  onUndoOne,
  onCommitSelected,
  onSubmitTicket,
  onDiscardAll
}) => {
  const [drawerOpen, setDrawerOpen] = useState(false);
  const [disabledIds, setDisabledIds] = useState<string[]>([]);

  const enabledStatements = useMemo(
    () => statements.filter((s) => !disabledIds.includes(s.id)),
    [statements, disabledIds]
  );

  if (statements.length === 0) return null;

  const combinedSql = enabledStatements.map((s) => (s.sql.trim().endsWith(';') ? s.sql.trim() : `${s.sql.trim()};`)).join('\n');

  const toggle = (id: string) => {
    setDisabledIds((prev) => (prev.includes(id) ? prev.filter((x) => x !== id) : [...prev, id]));
  };

  return (
    <>
      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          padding: '4px 10px',
          background: 'var(--qs-bgPanelHeader)',
          borderTop: '1px solid var(--qs-borderSubtle)',
          fontSize: 12,
          gap: 8,
          flexWrap: 'wrap'
        }}
      >
        <Space size={6}>
          <Tag color="gold" style={{ margin: 0 }}>暂存变更 {enabledStatements.length}/{statements.length}</Tag>
          <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
            TablePlus 式审核栏：先预览 SQL，再提交或转工单
          </Typography.Text>
        </Space>
        <Space size={6}>
          <Button size="small" icon={<EyeOutlined />} onClick={() => setDrawerOpen(true)}>
            审阅 SQL
          </Button>
          {onDiscardAll && (
            <Button size="small" icon={<DeleteOutlined />} onClick={onDiscardAll}>
              全部撤销
            </Button>
          )}
          {readOnlyOrTicketRequired ? (
            <Button
              size="small"
              type="primary"
              icon={<SendOutlined />}
              disabled={enabledStatements.length === 0}
              onClick={() => onSubmitTicket(combinedSql)}
            >
              转变更工单
            </Button>
          ) : (
            <Button
              size="small"
              type="primary"
              icon={<CheckOutlined />}
              disabled={enabledStatements.length === 0}
              onClick={() => onCommitSelected(enabledStatements.map((s) => s.sql))}
            >
              提交选中 ({enabledStatements.length})
            </Button>
          )}
        </Space>
      </div>

      <Drawer
        open={drawerOpen}
        onClose={() => setDrawerOpen(false)}
        width={680}
        title={`暂存 SQL 审核队列 (${enabledStatements.length}/${statements.length})`}
        extra={
          <Space size={6}>
            <Button
              size="small"
              onClick={() => {
                void navigator.clipboard?.writeText(combinedSql);
                message.success('已复制暂存 SQL');
              }}
            >
              复制 SQL
            </Button>
            {readOnlyOrTicketRequired ? (
              <Button size="small" type="primary" disabled={!combinedSql} onClick={() => { setDrawerOpen(false); onSubmitTicket(combinedSql); }}>
                转工单
              </Button>
            ) : (
              <Button size="small" type="primary" disabled={enabledStatements.length === 0} onClick={() => { setDrawerOpen(false); onCommitSelected(enabledStatements.map((s) => s.sql)); }}>
                提交选中
              </Button>
            )}
          </Space>
        }
      >
        <Space direction="vertical" style={{ width: '100%' }} size={8}>
          {statements.map((st) => {
            const checked = !disabledIds.includes(st.id);
            return (
              <div
                key={st.id}
                style={{
                  padding: 8,
                  borderRadius: 6,
                  border: '1px solid var(--qs-borderSubtle)',
                  background: checked ? 'var(--qs-bgSurface)' : 'var(--qs-bgSubtle)',
                  opacity: checked ? 1 : 0.65
                }}
              >
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 4 }}>
                  <Checkbox checked={checked} onChange={() => toggle(st.id)}>
                    <Space size={6}>
                      <Tag color={OP_COLOR[st.op]} style={{ margin: 0 }}>{st.op}</Tag>
                      <Typography.Text style={{ fontSize: 12 }}>{st.label}</Typography.Text>
                    </Space>
                  </Checkbox>
                  {onUndoOne && (
                    <Button size="small" type="link" danger onClick={() => onUndoOne(st.id)}>
                      撤销
                    </Button>
                  )}
                </div>
                <pre className="qs-mono" style={{ margin: 0, fontSize: 11.5, whiteSpace: 'pre-wrap' }}>{st.sql}</pre>
              </div>
            );
          })}
        </Space>
      </Drawer>
    </>
  );
};
