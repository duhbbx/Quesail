import React, { useState } from 'react';
import { Alert, Button, Checkbox, Input, Modal, Space, Table, Tabs, Tag, Typography, message } from 'antd';
import { BarChartOutlined, DeleteOutlined, SearchOutlined, WarningOutlined } from '@ant-design/icons';
import { request } from '../../api/client';
import type { AssetItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';
import { RedisPubSubTab, RedisSlowlogTab } from './RedisOpsExtraTabs';

interface PrefixAnalyzeResp {
  db: number;
  scannedKeys: number;
  totalBytes: number;
  truncated: boolean;
  typeBreakdown: Record<string, number>;
  prefixBreakdown: Array<{ prefix: string; count: number; bytes: number }>;
  bigKeys: Array<{ key: string; type: string; ttl: number; bytes: number; size: number }>;
}

interface PrefixDeleteResp {
  dryRun: boolean;
  pattern: string;
  matched?: number;
  sampleKeys?: string[];
  scanned?: number;
  deleted?: number;
  truncated: boolean;
}

interface RedisToolsModalProps {
  open: boolean;
  onClose: () => void;
  asset: AssetItem | null;
  dbIndex: number;
  onJumpToKey: (key: string) => void;
  onDeleted?: () => void;
  onSubmitTicket?: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

function fmtBytes(n: number): string {
  if (!n || n <= 0) return '0 B';
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

export const RedisToolsModal: React.FC<RedisToolsModalProps> = ({
  open,
  onClose,
  asset,
  dbIndex,
  onJumpToKey,
  onDeleted,
  onSubmitTicket
}) => {
  const [pattern, setPattern] = useState('*');
  const [analyzing, setAnalyzing] = useState(false);
  const [analysis, setAnalysis] = useState<PrefixAnalyzeResp | null>(null);

  const [delPrefix, setDelPrefix] = useState('');
  const [previewLoading, setPreviewLoading] = useState(false);
  const [preview, setPreview] = useState<PrefixDeleteResp | null>(null);
  const [confirmed, setConfirmed] = useState(false);
  const [deleting, setDeleting] = useState(false);

  const isProdOrReadOnly = Boolean(asset && (asset.envTier === 'prod' || asset.readOnly));

  const handleAnalyze = async () => {
    if (!asset) return;
    setAnalyzing(true);
    try {
      const res = await request<PrefixAnalyzeResp>(
        `/multimodal/${encodeURIComponent(asset.id)}/redis/prefix-analyze`,
        {
          method: 'POST',
          body: JSON.stringify({ db: dbIndex, pattern: pattern.trim() || '*', maxKeys: 200 })
        }
      );
      setAnalysis(res);
    } catch (err) {
      showErrorModal({ key: 'redis-analyze-err', title: 'Redis 空间与 BigKey 分析失败', error: err, asset });
    } finally {
      setAnalyzing(false);
    }
  };

  const handlePreviewDelete = async () => {
    if (!asset || !delPrefix.trim()) return;
    setPreviewLoading(true);
    setConfirmed(false);
    try {
      const res = await request<PrefixDeleteResp>(
        `/multimodal/${encodeURIComponent(asset.id)}/redis/prefix-delete`,
        {
          method: 'POST',
          body: JSON.stringify({ db: dbIndex, prefix: delPrefix.trim(), dryRun: true, maxDelete: 200 })
        }
      );
      setPreview(res);
    } catch (err) {
      showErrorModal({ key: 'redis-del-preview-err', title: '预览待清理 Redis 键失败', error: err, asset });
    } finally {
      setPreviewLoading(false);
    }
  };

  const handleExecuteDelete = async () => {
    if (!asset || !preview || !confirmed) return;
    setDeleting(true);
    try {
      const res = await request<PrefixDeleteResp>(
        `/multimodal/${encodeURIComponent(asset.id)}/redis/prefix-delete`,
        {
          method: 'POST',
          body: JSON.stringify({
            db: dbIndex,
            prefix: delPrefix.trim(),
            dryRun: false,
            confirm: true,
            maxDelete: 200,
            batchSize: 50
          })
        }
      );
      message.success(`已安全 UNLINK 清理 ${res.deleted ?? 0} 个键`);
      setPreview(null);
      setConfirmed(false);
      onDeleted?.();
    } catch (err) {
      showErrorModal({ key: 'redis-del-exec-err', title: '批量清理 Redis 键失败', error: err, asset });
    } finally {
      setDeleting(false);
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      footer={null}
      width={860}
      title={`Redis 空间分析与批量治理（锁定 db${dbIndex}）`}
      destroyOnHidden
    >
      <Tabs
        size="small"
        items={[
          {
            key: 'analyze',
            label: (
              <Space size={4}>
                <BarChartOutlined />
                <span>BigKey 与前缀分布</span>
              </Space>
            ),
            children: (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
                <Space size={8} wrap>
                  <Input
                    size="small"
                    style={{ width: 220 }}
                    prefix={<SearchOutlined />}
                    placeholder="扫描匹配模式，默认 *"
                    value={pattern}
                    onChange={(e) => setPattern(e.target.value)}
                  />
                  <Button size="small" type="primary" loading={analyzing} onClick={() => void handleAnalyze()}>
                    开始采样分析 (最多 200 键)
                  </Button>
                  {analysis && (
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      已采样 {analysis.scannedKeys} 键 · 估算总内存 {fmtBytes(analysis.totalBytes)}
                      {analysis.truncated ? '（仅采样部分）' : ''}
                    </Typography.Text>
                  )}
                </Space>

                {analysis && (
                  <>
                    <Space size={6} wrap>
                      {Object.entries(analysis.typeBreakdown || {}).map(([typ, cnt]) => (
                        <Tag key={typ} color="blue" style={{ margin: 0 }}>
                          {typ}: {cnt}
                        </Tag>
                      ))}
                    </Space>
                    <Typography.Text strong style={{ fontSize: 12.5 }}>
                      Top 前缀分布
                    </Typography.Text>
                    <Table
                      size="small"
                      rowKey="prefix"
                      pagination={false}
                      scroll={{ y: 160 }}
                      dataSource={analysis.prefixBreakdown || []}
                      columns={[
                        { title: '前缀桶', dataIndex: 'prefix', render: (v: string) => <span className="qs-mono">{v}</span> },
                        { title: '键数量', dataIndex: 'count', width: 90 },
                        { title: '估算内存 / 大小', dataIndex: 'bytes', width: 140, render: (v: number) => fmtBytes(v) },
                        {
                          title: '占比',
                          width: 90,
                          render: (_v, rec) =>
                            analysis.totalBytes > 0 ? `${Math.round((rec.bytes / analysis.totalBytes) * 100)}%` : '-'
                        }
                      ]}
                    />
                    <Typography.Text strong style={{ fontSize: 12.5 }}>
                      Top 20 BigKey（点击键名直接查看详情）
                    </Typography.Text>
                    <Table
                      size="small"
                      rowKey="key"
                      pagination={false}
                      scroll={{ y: 200 }}
                      dataSource={analysis.bigKeys || []}
                      columns={[
                        {
                          title: 'Key',
                          dataIndex: 'key',
                          ellipsis: true,
                          render: (k: string) => (
                            <Button
                              type="link"
                              size="small"
                              className="qs-mono"
                              style={{ padding: 0, height: 'auto' }}
                              onClick={() => {
                                onJumpToKey(k);
                                onClose();
                              }}
                            >
                              {k}
                            </Button>
                          )
                        },
                        { title: '类型', dataIndex: 'type', width: 80, render: (t: string) => <Tag style={{ margin: 0 }}>{t}</Tag> },
                        { title: 'TTL', dataIndex: 'ttl', width: 80, render: (v: number) => (v < 0 ? '永不过期' : `${v}s`) },
                        { title: '估算大小', dataIndex: 'bytes', width: 110, render: (v: number) => fmtBytes(v) }
                      ]}
                    />
                  </>
                )}
              </div>
            )
          },
          {
            key: 'delete',
            label: (
              <Space size={4}>
                <DeleteOutlined />
                <span>前缀安全批量清理</span>
              </Space>
            ),
            children: (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
                {isProdOrReadOnly && (
                  <Alert
                    type="warning"
                    showIcon
                    icon={<WarningOutlined />}
                    message="生产环境或只读连接禁止直接批量清理 Redis 键"
                    description="仍可预览待匹配键数量与样本，如需执行清理请转变更工单审批。"
                  />
                )}
                <Space size={8} wrap>
                  <Input
                    size="small"
                    style={{ width: 280 }}
                    placeholder="输入具体前缀，例如 cache:session:"
                    value={delPrefix}
                    onChange={(e) => {
                      setDelPrefix(e.target.value);
                      setPreview(null);
                      setConfirmed(false);
                    }}
                  />
                  <Button
                    size="small"
                    loading={previewLoading}
                    disabled={!delPrefix.trim()}
                    onClick={() => void handlePreviewDelete()}
                  >
                    扫描预览
                  </Button>
                  {isProdOrReadOnly && onSubmitTicket && delPrefix.trim() && (
                    <Button
                      size="small"
                      type="primary"
                      onClick={() => {
                        onSubmitTicket(
                          `-- Redis 批量清理申请 (db${dbIndex})\n-- 目标前缀: ${delPrefix.trim()}*\n-- 预估匹配: ${preview?.matched ?? '待确认'} 键\n-- 建议分批 UNLINK 限速清理`,
                          `Redis 前缀清理: ${delPrefix.trim()}*`,
                          asset?.id,
                          `db${dbIndex}`
                        );
                        onClose();
                      }}
                    >
                      转变更工单
                    </Button>
                  )}
                </Space>

                {preview && (
                  <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
                    <Alert
                      type={preview.matched ? 'info' : 'success'}
                      showIcon
                      message={`模式 ${preview.pattern} 在 db${dbIndex} 命中 ${preview.matched ?? 0} 个键${preview.truncated ? '（达到单次 200 键安全上限）' : ''}`}
                    />
                    {(preview.sampleKeys || []).length > 0 && (
                      <div
                        style={{
                          maxHeight: 180,
                          overflowY: 'auto',
                          padding: 8,
                          borderRadius: 6,
                          border: '1px solid var(--qs-borderSubtle)',
                          background: 'var(--qs-bgSubtle)'
                        }}
                      >
                        {(preview.sampleKeys || []).map((k) => (
                          <div key={k} className="qs-mono" style={{ fontSize: 12, lineHeight: '20px' }}>
                            {k}
                          </div>
                        ))}
                      </div>
                    )}
                    {!isProdOrReadOnly && (preview.matched ?? 0) > 0 && (
                      <Space size={12} wrap>
                        <Checkbox checked={confirmed} onChange={(e) => setConfirmed(e.target.checked)}>
                          我已核对样本键名，确认分批执行 UNLINK 删除
                        </Checkbox>
                        <Button
                          danger
                          type="primary"
                          size="small"
                          loading={deleting}
                          disabled={!confirmed}
                          onClick={() => void handleExecuteDelete()}
                        >
                          执行 UNLINK 清理
                        </Button>
                      </Space>
                    )}
                  </div>
                )}
              </div>
            )
          },
          {
            key: 'slowlog',
            label: '慢日志 (Slowlog)',
            children: <RedisSlowlogTab asset={asset} />
          },
          {
            key: 'pubsub',
            label: 'Pub/Sub 监听',
            children: <RedisPubSubTab asset={asset} />
          }
        ]}
      />
    </Modal>
  );
};
