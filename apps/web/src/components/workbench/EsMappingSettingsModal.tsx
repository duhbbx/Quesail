import React, { useState } from 'react';
import { Alert, Button, Checkbox, Modal, Space, Tabs, Tag, Typography, message } from 'antd';
import { webSyncApi } from '../../api/webSyncClient';

interface EsMappingSettingsModalProps {
  open: boolean;
  assetId: string;
  indexName: string;
  envTier?: string;
  mappingJson?: string;
  settingsJson?: string;
  onClose: () => void;
  onCleared?: () => void;
}

export const EsMappingSettingsModal: React.FC<EsMappingSettingsModalProps> = ({
  open,
  assetId,
  indexName,
  envTier,
  mappingJson,
  settingsJson,
  onClose,
  onCleared
}) => {
  const [confirmClear, setConfirmClear] = useState(false);
  const [clearing, setClearing] = useState(false);
  const isProd = (envTier || '').toLowerCase() === 'prod';

  const handleClear = async () => {
    if (!confirmClear) {
      message.warning('请先勾选确认清空该索引');
      return;
    }
    setClearing(true);
    try {
      await webSyncApi.esClearIndex(assetId, { index: indexName, confirmed: true });
      message.success(`索引 ${indexName} 已清空`);
      setConfirmClear(false);
      onCleared?.();
      onClose();
    } catch (err) {
      message.error(err instanceof Error ? err.message : '清空索引失败');
    } finally {
      setClearing(false);
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      width={760}
      title={
        <Space>
          <span>索引 Mapping / Settings · {indexName}</span>
          {isProd && <Tag color="error">PROD 受保护</Tag>}
        </Space>
      }
      footer={<Button type="primary" onClick={onClose}>关闭</Button>}
    >
      <Tabs
        items={[
          {
            key: 'mapping',
            label: 'Mapping',
            children: (
              <pre className="qs-mono" style={{ maxHeight: 380, overflow: 'auto', padding: 10, background: 'var(--qs-bgSubtle)', borderRadius: 6, fontSize: 12 }}>
                {mappingJson || '暂无 Mapping 数据'}
              </pre>
            )
          },
          {
            key: 'settings',
            label: 'Settings',
            children: (
              <pre className="qs-mono" style={{ maxHeight: 380, overflow: 'auto', padding: 10, background: 'var(--qs-bgSubtle)', borderRadius: 6, fontSize: 12 }}>
                {settingsJson || '暂无 Settings 数据'}
              </pre>
            )
          },
          {
            key: 'danger',
            label: '清空索引文档',
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                <Alert
                  type={isProd ? 'error' : 'warning'}
                  showIcon
                  message={isProd ? '生产环境受变更工单保护' : '高危操作：将执行 _delete_by_query 清空全部文档'}
                  description={isProd ? '生产或只读集群禁止直接清空索引，请前往工单中心提交审批。' : '索引 Mapping 与 Settings 将保留，但文档数据不可恢复。'}
                />
                {!isProd && (
                  <>
                    <Checkbox checked={confirmClear} onChange={(e) => setConfirmClear(e.target.checked)}>
                      <Typography.Text type="danger">我确认清空索引 {indexName} 内的所有文档</Typography.Text>
                    </Checkbox>
                    <Button danger type="primary" disabled={!confirmClear} loading={clearing} onClick={() => void handleClear()}>
                      确认清空索引
                    </Button>
                  </>
                )}
              </Space>
            )
          }
        ]}
      />
    </Modal>
  );
};
