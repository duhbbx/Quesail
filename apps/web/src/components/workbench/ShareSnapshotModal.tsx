import React, { useCallback, useEffect, useState } from 'react';
import { Button, Checkbox, Form, Input, Modal, Select, Space, Table, Tag, Typography, message } from 'antd';
import { CopyOutlined, DeleteOutlined, LinkOutlined, ShareAltOutlined } from '@ant-design/icons';
import { queryPortalApi, type ReadOnlyShareRecord } from '../../api/queryPortalClient';
import { showErrorModal } from '../ErrorDialog';

interface ShareSnapshotModalProps {
  open: boolean;
  onClose: () => void;
  defaultTitle: string;
  assetName?: string;
  envTier?: string;
  kind?: ReadOnlyShareRecord['kind'];
  payload: unknown;
}

export const ShareSnapshotModal: React.FC<ShareSnapshotModalProps> = ({
  open,
  onClose,
  defaultTitle,
  assetName,
  envTier,
  kind = 'query_result',
  payload
}) => {
  const [title, setTitle] = useState(defaultTitle);
  const [ttlHours, setTtlHours] = useState(24);
  const [withWatermark, setWithWatermark] = useState(true);
  const [creating, setCreating] = useState(false);
  const [createdUrl, setCreatedUrl] = useState('');
  const [shares, setShares] = useState<ReadOnlyShareRecord[]>([]);

  const loadShares = useCallback(async () => {
    try {
      const res = await queryPortalApi.listShares();
      setShares(res.items || []);
    } catch {
      // ignore
    }
  }, []);

  useEffect(() => {
    if (!open) return;
    setTitle(defaultTitle);
    setCreatedUrl('');
    void loadShares();
  }, [open, defaultTitle, loadShares]);

  const handleCreate = async () => {
    setCreating(true);
    try {
      const res = await queryPortalApi.createShare({
        kind,
        title: title.trim() || defaultTitle,
        assetName,
        envTier,
        watermarkText: withWatermark ? `${assetName || 'Quesail'} · 只读快照` : '',
        ttlHours,
        payload
      });
      const url = `${window.location.origin}${res.sharePath}`;
      setCreatedUrl(url);
      try {
        await navigator.clipboard.writeText(url);
        message.success('已生成受控分享链接并复制到剪贴板');
      } catch {
        message.success('已生成受控分享链接');
      }
      void loadShares();
    } catch (err) {
      showErrorModal({ key: 'share-create-err', title: '生成分享链接失败', error: err });
    } finally {
      setCreating(false);
    }
  };

  const handleRevoke = async (id: string) => {
    try {
      await queryPortalApi.revokeShare(id);
      message.success('已撤销该分享链接');
      void loadShares();
    } catch (err) {
      showErrorModal({ key: 'share-revoke-err', title: '撤销分享链接失败', error: err });
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      footer={null}
      width={720}
      title={
        <Space size={6}>
          <ShareAltOutlined />
          <span>创建受控只读分享快照</span>
        </Space>
      }
      destroyOnHidden
    >
      <Form layout="vertical" size="small">
        <Form.Item label="快照标题">
          <Input value={title} onChange={(e) => setTitle(e.target.value)} maxLength={120} />
        </Form.Item>
        <Space size={16} wrap>
          <Form.Item label="有效期">
            <Select
              style={{ width: 140 }}
              value={ttlHours}
              onChange={setTtlHours}
              options={[
                { value: 1, label: '1 小时' },
                { value: 24, label: '24 小时' },
                { value: 72, label: '3 天' },
                { value: 168, label: '7 天' }
              ]}
            />
          </Form.Item>
          <Form.Item label="安全水印">
            <Checkbox checked={withWatermark} onChange={(e) => setWithWatermark(e.target.checked)}>
              强制显示浏览者身份水印
            </Checkbox>
          </Form.Item>
        </Space>
        <Space>
          <Button type="primary" icon={<LinkOutlined />} loading={creating} onClick={() => void handleCreate()}>
            生成受控分享链接
          </Button>
        </Space>
      </Form>

      {createdUrl && (
        <div style={{ marginTop: 12 }}>
          <Input
            readOnly
            value={createdUrl}
            addonAfter={
              <CopyOutlined
                style={{ cursor: 'pointer' }}
                onClick={() => {
                  void navigator.clipboard.writeText(createdUrl);
                  message.success('链接已复制');
                }}
              />
            }
          />
        </div>
      )}

      <div style={{ marginTop: 16 }}>
        <Typography.Text strong style={{ fontSize: 12.5, display: 'block', marginBottom: 6 }}>
          我的分享记录 ({shares.length})
        </Typography.Text>
        <Table
          size="small"
          rowKey="id"
          pagination={{ pageSize: 5, size: 'small' }}
          dataSource={shares}
          columns={[
            { title: '标题', dataIndex: 'title', ellipsis: true },
            {
              title: '状态',
              width: 90,
              render: (_v, rec) => {
                if (rec.revoked) return <Tag color="red" style={{ margin: 0 }}>已撤销</Tag>;
                if (Date.now() >= rec.expiresMs) return <Tag style={{ margin: 0 }}>已过期</Tag>;
                return <Tag color="green" style={{ margin: 0 }}>有效</Tag>;
              }
            },
            {
              title: '过期时间',
              dataIndex: 'expiresMs',
              width: 155,
              render: (ms: number) => new Date(ms).toLocaleString()
            },
            {
              title: '操作',
              width: 120,
              render: (_v, rec) => (
                <Space size={4}>
                  <Button
                    size="small"
                    type="link"
                    disabled={rec.revoked || Date.now() >= rec.expiresMs}
                    onClick={() => {
                      const url = `${window.location.origin}/share/${rec.id}`;
                      void navigator.clipboard.writeText(url);
                      message.success('已复制分享链接');
                    }}
                    style={{ padding: 0 }}
                  >
                    复制
                  </Button>
                  {!rec.revoked && (
                    <Button
                      size="small"
                      type="link"
                      danger
                      icon={<DeleteOutlined />}
                      onClick={() => void handleRevoke(rec.id)}
                      style={{ padding: 0 }}
                    >
                      撤销
                    </Button>
                  )}
                </Space>
              )
            }
          ]}
        />
      </div>
    </Modal>
  );
};
