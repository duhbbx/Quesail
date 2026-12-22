import React, { useEffect, useState } from 'react';
import { Alert, Button, Checkbox, Modal, Space, Tag, Typography, message } from 'antd';
import { CopyOutlined, DeleteOutlined, FileTextOutlined, SendOutlined } from '@ant-design/icons';
import { sqlDslApi } from '../../api/sqlDslClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';

interface TableChildBatchModalProps {
  open: boolean;
  asset: AssetItem;
  database?: string;
  schema?: string;
  tableName: string;
  kind: 'index' | 'foreignKey';
  itemNames: string[];
  onClose: () => void;
  onDropped?: (removed: string[]) => void;
  onOpenTicket?: (sql: string) => void;
}

export const TableChildBatchModal: React.FC<TableChildBatchModalProps> = ({
  open,
  asset,
  database,
  schema,
  tableName,
  kind,
  itemNames,
  onClose,
  onDropped,
  onOpenTicket
}) => {
  const { themeSpec } = useApp();
  const [selected, setSelected] = useState<string[]>([]);
  const [loading, setLoading] = useState(false);
  const [previewSql, setPreviewSql] = useState('');
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    if (open) {
      setSelected(itemNames.filter(Boolean));
      setPreviewSql('');
      setError(null);
    }
  }, [open, itemNames]);

  const kindLabel = kind === 'index' ? '索引' : '外键';
  const canDirectDrop = !asset.readOnly && asset.envTier !== 'prod';

  const runAction = async (action: 'ddl_create' | 'ddl_drop' | 'drop') => {
    if (selected.length === 0) {
      message.warning(`请至少选择一个${kindLabel}`);
      return;
    }
    setLoading(true);
    setError(null);
    try {
      const res = await sqlDslApi.tableChildBatch(asset.id, {
        database: database || asset.dbName,
        schema,
        table: tableName,
        kind,
        names: selected,
        action
      });
      if (!res.ok) {
        setError(res.error || '批量操作失败');
        return;
      }
      if (action === 'drop') {
        message.success(`已批量删除 ${res.removed?.length || 0} 个${kindLabel}`);
        onDropped?.(res.removed || selected);
        onClose();
      } else {
        setPreviewSql(res.sql || '');
        message.success(`已生成 ${res.count || selected.length} 个${kindLabel}的批量 DDL`);
      }
    } catch (err) {
      setError(err instanceof Error ? err.message : '批量操作失败');
    } finally {
      setLoading(false);
    }
  };

  return (
    <Modal
      open={open}
      width={680}
      title={`批量管理${kindLabel} · ${tableName}`}
      onCancel={onClose}
      footer={<Button onClick={onClose}>关闭</Button>}
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Space wrap>
          <Button size="small" onClick={() => setSelected(itemNames.filter(Boolean))}>全选</Button>
          <Button size="small" onClick={() => setSelected([])}>清空</Button>
          <Tag color="blue">{`已选 ${selected.length} / ${itemNames.length}`}</Tag>
        </Space>

        <div
          style={{
            maxHeight: 160,
            overflowY: 'auto',
            padding: 8,
            borderRadius: 6,
            border: `1px solid ${themeSpec.colors.borderSubtle}`,
            background: themeSpec.colors.bgSubtle
          }}
        >
          <Checkbox.Group
            value={selected}
            onChange={(vals) => setSelected(vals.map(String))}
            style={{ display: 'flex', flexDirection: 'column', gap: 6 }}
          >
            {itemNames.filter(Boolean).map((n) => (
              <Checkbox key={n} value={n} className="qs-mono">
                {n}
              </Checkbox>
            ))}
          </Checkbox.Group>
        </div>

        <Space wrap>
          <Button size="small" icon={<FileTextOutlined />} loading={loading} onClick={() => void runAction('ddl_create')}>
            生成 CREATE DDL
          </Button>
          <Button size="small" icon={<FileTextOutlined />} loading={loading} onClick={() => void runAction('ddl_drop')}>
            生成 DROP DDL
          </Button>
          {onOpenTicket && previewSql && (
            <Button size="small" type="primary" ghost icon={<SendOutlined />} onClick={() => onOpenTicket(previewSql)}>
              转 DDL 工单审批
            </Button>
          )}
          {canDirectDrop && (
            <Button
              size="small"
              danger
              icon={<DeleteOutlined />}
              loading={loading}
              onClick={() =>
                Modal.confirm({
                  title: `确认批量删除 ${selected.length} 个${kindLabel}?`,
                  content: '支持事务的引擎将自动原子回滚；此操作将直接变更目标库结构。',
                  okText: '确认删除',
                  okButtonProps: { danger: true },
                  onOk: () => runAction('drop')
                })
              }
            >
              直接批量删除
            </Button>
          )}
        </Space>

        {error && <Alert type="error" showIcon message={error} />}

        {previewSql && (
          <div>
            <Space style={{ marginBottom: 4, width: '100%', justifyContent: 'space-between' }}>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>批量 DDL 预览</Typography.Text>
              <Button
                size="small"
                icon={<CopyOutlined />}
                onClick={async () => {
                  await navigator.clipboard?.writeText(previewSql);
                  message.success('已复制 DDL 到剪贴板');
                }}
              >
                复制 DDL
              </Button>
            </Space>
            <pre
              className="qs-mono"
              style={{
                margin: 0,
                padding: 10,
                borderRadius: 6,
                maxHeight: 240,
                overflow: 'auto',
                fontSize: 12,
                border: `1px solid ${themeSpec.colors.borderSubtle}`,
                background: themeSpec.colors.bgSubtle
              }}
            >
              {previewSql}
            </pre>
          </div>
        )}
      </Space>
    </Modal>
  );
};
