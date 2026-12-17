import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  AutoComplete,
  Button,
  Card,
  Descriptions,
  Input,
  Modal,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { CheckOutlined, CloseOutlined, DeleteOutlined, PlusOutlined, ReloadOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { realtimeEvents } from '../../api/realtime';
import type { AssetItem, DBAccessRequest } from '../../types/api';
import { DbDriverIcon } from '../DbDriverIcon';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';


interface GrantRowDraft {
  key: string;
  assetId: string;
  databaseName: string;
  schemaName: string;
  accessMode: 'read' | 'write' | 'ddl';
  expireHours: number;
}

interface AccessRequestsPanelProps {
  assets: AssetItem[];
  onPendingCountChange?: () => void;
}

export const AccessRequestsPanel: React.FC<AccessRequestsPanelProps> = ({ assets, onPendingCountChange }) => {
  const [items, setItems] = useState<DBAccessRequest[]>([]);
  const [loading, setLoading] = useState(false);
  const [stateFilter, setStateFilter] = useState<string>('pending');

  const [reviewTarget, setReviewTarget] = useState<DBAccessRequest | null>(null);
  const [reviewRemark, setReviewRemark] = useState('');
  const [grantRows, setGrantRows] = useState<GrantRowDraft[]>([]);
  const [schemaByAsset, setSchemaByAsset] = useState<Record<string, { dbs: string[]; schemas: string[] }>>({});
  const [submitting, setSubmitting] = useState(false);

  const loadRequests = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listAccessRequests({ state: stateFilter || undefined });
      setItems(res.items);
    } catch (err) {
      showErrorModal({ key: 'access-requests-load', title: '加载库权限申请列表失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [stateFilter]);

  useEffect(() => {
    void loadRequests();
  }, [loadRequests]);

  useEffect(() => {
    const unsub = realtimeEvents.on('access_request.updated', () => {
      void loadRequests();
    });
    return unsub;
  }, [loadRequests]);

  const preloadAssetSchema = async (assetId: string) => {
    if (!assetId || schemaByAsset[assetId]) return;
    const asset = assets.find((a) => a.id === assetId);
    if (!asset || asset.assetKind !== 'database') return;
    try {
      const res = await api.getWorkbenchSchema(assetId, asset.dbName);
      const dbs = Array.from(new Set([asset.dbName || '', ...(res.databases || [])].filter(Boolean)));
      const schemas = Array.from(
        new Set([...(res.schemas || []), ...(res.tables || []).map((t) => t.schema)].filter(Boolean))
      );
      setSchemaByAsset((prev) => ({ ...prev, [assetId]: { dbs, schemas } }));
    } catch {
      setSchemaByAsset((prev) => ({
        ...prev,
        [assetId]: { dbs: asset.dbName ? [asset.dbName] : [], schemas: [] }
      }));
    }
  };

  const openReviewModal = (req: DBAccessRequest) => {
    setReviewTarget(req);
    setReviewRemark('');
    const defaultAsset =
      req.accessMode === 'ddl'
        ? assets.find((a) => a.envTier === 'dev') || assets[0]
        : assets[0];
    const defaultMode: GrantRowDraft['accessMode'] =
      req.accessMode === 'ddl'
        ? defaultAsset?.envTier === 'dev'
          ? 'ddl'
          : 'write'
        : req.accessMode === 'write'
        ? 'write'
        : 'read';
    setGrantRows([
      {
        key: `${Date.now()}-0`,
        assetId: defaultAsset?.id || '',
        databaseName: '*',
        schemaName: '*',
        accessMode: defaultMode,
        expireHours: req.expireHours || 0
      }
    ]);
    if (defaultAsset?.id) {
      void preloadAssetSchema(defaultAsset.id);
    }
  };

  const handleDecision = async (decision: 'approve' | 'reject') => {
    if (!reviewTarget) return;
    if (decision === 'approve') {
      const validRows = grantRows.filter((g) => Boolean(g.assetId));
      if (validRows.length === 0) {
        message.warning('批准申请时请至少选择并分配一条资产 / 数据库 / Schema 权限');
        return;
      }
    }
    setSubmitting(true);
    try {
      await api.reviewAccessRequest(reviewTarget.id, {
        decision,
        remark: reviewRemark.trim() || undefined,
        grants:
          decision === 'approve'
            ? grantRows
                .filter((g) => Boolean(g.assetId))
                .map((g) => ({
                  assetId: g.assetId,
                  databaseName: g.databaseName.trim() || '*',
                  schemaName: g.schemaName.trim() || '*',
                  accessMode: g.accessMode,
                  expireHours: g.expireHours
                }))
            : undefined
      });
      message.success(decision === 'approve' ? '已批准申请并完成数据库 / Schema 权限分配' : '已驳回该库权限申请');
      setReviewTarget(null);
      await loadRequests();
      onPendingCountChange?.();
    } catch (err) {
      showErrorModal({ key: `access-request-review:${reviewTarget.id}`, title: '库权限审批操作失败', error: err });
    } finally {
      setSubmitting(false);
    }
  };

  return (
    <Card
      size="small"
      title="用户库权限申请与审批分配"
      extra={
        <Space size={8}>
          <Select
            size="small"
            allowClear
            style={{ width: 130 }}
            placeholder="全部状态"
            value={stateFilter || undefined}
            onChange={(v) => setStateFilter(v || '')}
            options={[
              { value: 'pending', label: '待审批' },
              { value: 'approved', label: '已批准分配' },
              { value: 'rejected', label: '已驳回' },
              { value: 'cancelled', label: '已撤回' }
            ]}
          />
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadRequests()}>
            刷新
          </Button>
        </Space>
      }
    >
      <Table<DBAccessRequest>
        rowKey="id"
        size="small"
        loading={loading}
        dataSource={items}
        scroll={{ x: 'max-content' }}
        columns={[
          { title: '申请单号', dataIndex: 'requestNo', width: 160, render: (v: string) => <span className="qs-mono">{v}</span> },
          {
            title: '申请人',
            width: 180,
            render: (_, r) => (
              <div>
                <div>{r.applicantName}</div>
                {r.applicantEmail && (
                  <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                    {r.applicantEmail}
                  </Typography.Text>
                )}
              </div>
            )
          },
          { title: '申请库 / Schema 说明', dataIndex: 'requestedScope', width: 260, ellipsis: true },
          {
            title: '权限 / 期限',
            width: 170,
            render: (_, r) => (
              <Space size={4}>
                <Tag color={r.accessMode === 'ddl' ? 'purple' : r.accessMode === 'write' ? 'orange' : 'green'}>
                  {r.accessMode === 'ddl' ? 'DDL（仅开发）' : r.accessMode === 'write' ? '读写' : '只读'}
                </Tag>
                <Tag>{r.expireHours > 0 ? `${r.expireHours}h` : '长期'}</Tag>
              </Space>
            )
          },
          { title: '业务依据', dataIndex: 'reason', width: 220, ellipsis: true },
          {
            title: '状态',
            dataIndex: 'reqState',
            width: 100,
            render: (st: string) => {
              if (st === 'pending') return <Tag color="processing">待审批</Tag>;
              if (st === 'approved') return <Tag color="success">已批准</Tag>;
              if (st === 'rejected') return <Tag color="error">已驳回</Tag>;
              return <Tag>已撤回</Tag>;
            }
          },
          {
            title: '审批结果 / 分配范围',
            width: 240,
            render: (_, r) => {
              if (r.reqState === 'approved' && Array.isArray(r.granted) && r.granted.length > 0) {
                return (
                  <Space wrap size={4}>
                    {r.granted.map((g) => (
                      <Tag key={g.id} color="blue" style={{ margin: 0 }}>
                        {g.assetName || g.assetId}: {g.databaseName}.{g.schemaName}
                      </Tag>
                    ))}
                  </Space>
                );
              }
              return r.reviewRemark || <Typography.Text type="secondary">-</Typography.Text>;
            }
          },
          {
            title: '操作',
            width: 120,
            render: (_, r) =>
              r.reqState === 'pending' ? (
                <Button size="small" type="primary" onClick={() => openReviewModal(r)}>
                  审批并分配
                </Button>
              ) : (
                <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                  已处理
                </Typography.Text>
              )
          }
        ]}
      />

      <Modal
        title={reviewTarget ? `审批库权限申请 · ${reviewTarget.requestNo}` : ''}
        open={Boolean(reviewTarget)}
        width={820}
        onCancel={() => setReviewTarget(null)}
        footer={[
          <Button key="cancel" onClick={() => setReviewTarget(null)}>
            取消
          </Button>,
          <Button
            key="reject"
            danger
            icon={<CloseOutlined />}
            loading={submitting}
            onClick={() => void handleDecision('reject')}
          >
            驳回申请
          </Button>,
          <Button
            key="approve"
            type="primary"
            icon={<CheckOutlined />}
            loading={submitting}
            onClick={() => void handleDecision('approve')}
          >
            批准并分配权限
          </Button>
        ]}
      >
        {reviewTarget && (
          <Space direction="vertical" style={{ width: '100%' }} size={12}>
            <Descriptions size="small" bordered column={2}>
              <Descriptions.Item label="申请人">
                {reviewTarget.applicantName} {reviewTarget.applicantEmail ? `(${reviewTarget.applicantEmail})` : ''}
              </Descriptions.Item>
              <Descriptions.Item label="申请权限 / 期限">
                {reviewTarget.accessMode === 'ddl'
                  ? '结构变更 DDL（仅开发环境）'
                  : reviewTarget.accessMode === 'write'
                  ? '读写变更'
                  : '只读查询'}{' '}
                ·{' '}
                {reviewTarget.expireHours > 0 ? `${reviewTarget.expireHours} 小时` : '长期有效'}
              </Descriptions.Item>
              <Descriptions.Item label="申请库 / Schema 说明" span={2}>
                {reviewTarget.requestedScope}
              </Descriptions.Item>
              <Descriptions.Item label="业务依据" span={2}>
                {reviewTarget.reason}
              </Descriptions.Item>
            </Descriptions>

            <Alert
              type="info"
              showIcon
              message="为该用户分配具体的连接、数据库与 Schema 范围"
              description="仅批准后分配的范围会对该用户可见，用户无法自行新增或删除。"
            />

            {grantRows.map((row, idx) => {
              const meta = schemaByAsset[row.assetId];
              const rowAsset = assets.find((a) => a.id === row.assetId);
              const isRowDev = rowAsset?.envTier === 'dev';
              return (
                <Card
                  key={row.key}
                  size="small"
                  title={`授权项 #${idx + 1}`}
                  extra={
                    grantRows.length > 1 ? (
                      <Button
                        size="small"
                        type="text"
                        danger
                        icon={<DeleteOutlined />}
                        onClick={() => setGrantRows((prev) => prev.filter((x) => x.key !== row.key))}
                      />
                    ) : null
                  }
                >
                  <Space wrap size={10} style={{ width: '100%' }}>
                    <Select
                      showSearch
                      optionFilterProp="label"
                      placeholder="选择数据源 / 主机资产"
                      style={{ width: 250 }}
                      value={row.assetId || undefined}
                      onChange={(val) => {
                        const pickedAsset = assets.find((a) => a.id === val);
                        let downgraded = false;
                        setGrantRows((prev) =>
                          prev.map((x) => {
                            if (x.key !== row.key) return x;
                            if (x.accessMode === 'ddl' && pickedAsset && pickedAsset.envTier !== 'dev') {
                              downgraded = true;
                              return { ...x, assetId: val, accessMode: 'write' };
                            }
                            return { ...x, assetId: val };
                          })
                        );
                        if (downgraded) {
                          message.info('非开发环境不可授予 DDL 权限，已自动切换为读写');
                        }
                        void preloadAssetSchema(val);
                      }}
                      options={assets.map((a) => ({
                        value: a.id,
                        label: `[${a.envTier.toUpperCase()}] ${a.assetName} (${a.driverKey})`,
                        node: (
                          <Space size={6}>
                            <DbDriverIcon driverKey={a.driverKey} assetKind={a.assetKind} size={14} />
                            <EnvBadge env={a.envTier} />
                            <span>{a.assetName}</span>
                          </Space>
                        )
                      }))}
                    />

                    <AutoComplete
                      style={{ width: 150 }}
                      placeholder="数据库 (*)"
                      value={row.databaseName}
                      onChange={(val) =>
                        setGrantRows((prev) =>
                          prev.map((x) => (x.key === row.key ? { ...x, databaseName: val } : x))
                        )
                      }
                      options={[
                        { value: '*', label: '*（全部库）' },
                        ...(meta?.dbs || []).map((d) => ({ value: d, label: d }))
                      ]}
                    />

                    <AutoComplete
                      style={{ width: 140 }}
                      placeholder="Schema (*)"
                      value={row.schemaName}
                      onChange={(val) =>
                        setGrantRows((prev) =>
                          prev.map((x) => (x.key === row.key ? { ...x, schemaName: val } : x))
                        )
                      }
                      options={[
                        { value: '*', label: '*（全部 Schema）' },
                        ...(meta?.schemas || []).map((s) => ({ value: s, label: s }))
                      ]}
                    />

                    <Select
                      style={{ width: 135 }}
                      value={row.accessMode}
                      onChange={(val) =>
                        setGrantRows((prev) =>
                          prev.map((x) => (x.key === row.key ? { ...x, accessMode: val } : x))
                        )
                      }
                      options={[
                        { value: 'read', label: '只读' },
                        { value: 'write', label: '读写' },
                        { value: 'ddl', label: 'DDL (仅开发)', disabled: Boolean(rowAsset && !isRowDev) }
                      ]}
                    />

                    <Select
                      style={{ width: 110 }}
                      value={row.expireHours}
                      onChange={(val) =>
                        setGrantRows((prev) =>
                          prev.map((x) => (x.key === row.key ? { ...x, expireHours: val } : x))
                        )
                      }
                      options={[
                        { value: 0, label: '长期' },
                        { value: 24, label: '24h' },
                        { value: 72, label: '3天' },
                        { value: 168, label: '7天' },
                        { value: 720, label: '30天' }
                      ]}
                    />
                  </Space>
                </Card>
              );
            })}

            <Button
              size="small"
              icon={<PlusOutlined />}
              onClick={() => {
                const defaultAsset =
                  reviewTarget.accessMode === 'ddl'
                    ? assets.find((a) => a.envTier === 'dev') || assets[0]
                    : assets[0];
                const defaultMode: GrantRowDraft['accessMode'] =
                  reviewTarget.accessMode === 'ddl'
                    ? defaultAsset?.envTier === 'dev'
                      ? 'ddl'
                      : 'write'
                    : reviewTarget.accessMode === 'write'
                    ? 'write'
                    : 'read';
                setGrantRows((prev) => [
                  ...prev,
                  {
                    key: `${Date.now()}-${prev.length}`,
                    assetId: defaultAsset?.id || '',
                    databaseName: '*',
                    schemaName: '*',
                    accessMode: defaultMode,
                    expireHours: reviewTarget.expireHours || 0
                  }
                ]);
              }}
            >
              添加一条数据库 / Schema 授权
            </Button>

            <Input.TextArea
              rows={2}
              value={reviewRemark}
              onChange={(e) => setReviewRemark(e.target.value)}
              placeholder="审批意见（可选）"
            />
          </Space>
        )}
      </Modal>
    </Card>
  );
};
