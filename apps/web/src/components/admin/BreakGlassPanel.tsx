import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Drawer,
  Empty,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Row,
  Select,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  AuditOutlined,
  CheckCircleOutlined,
  FireOutlined,
  ReloadOutlined,
  SaveOutlined,
  StopOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { enterpriseNextApi, type JITRevocationLogItem } from '../../api/enterpriseNextClient';
import { showErrorModal } from '../ErrorDialog';
import type { AuditLogItem, BreakGlassPolicy, BreakGlassSession, RoleItem } from '../../types/api';

interface Props {
  roles: RoleItem[];
}

export const BreakGlassPanel: React.FC<Props> = ({ roles }) => {
  const [policy, setPolicy] = useState<BreakGlassPolicy>({
    enabled: true,
    maxDurationMinutes: 120,
    defaultDurationMinutes: 30,
    allowedRoleCodes: ['super_admin', 'dba', 'project_owner', 'developer'],
    requireMfaIfEnabled: true,
    allowProdWrite: true,
    allowProdDdl: false,
    allowUnmask: true
  });
  const [savingPolicy, setSavingPolicy] = useState(false);

  const [sessions, setSessions] = useState<BreakGlassSession[]>([]);
  const [loading, setLoading] = useState(false);
  const [filterState, setFilterState] = useState<string>('');
  const [filterReview, setFilterReview] = useState<string>('');
  const [jitLogs, setJitLogs] = useState<JITRevocationLogItem[]>([]);
  const [reaping, setReaping] = useState(false);
  const [nowMs, setNowMs] = useState(() => Date.now());

  const [auditDrawerOpen, setAuditDrawerOpen] = useState(false);
  const [auditSession, setAuditSession] = useState<BreakGlassSession | null>(null);
  const [auditLogs, setAuditLogs] = useState<AuditLogItem[]>([]);
  const [auditLoading, setAuditLoading] = useState(false);

  const [reviewModalOpen, setReviewModalOpen] = useState(false);
  const [reviewTarget, setReviewTarget] = useState<BreakGlassSession | null>(null);
  const [reviewNote, setReviewNote] = useState('');
  const [reviewing, setReviewing] = useState(false);

  useEffect(() => {
    const timer = window.setInterval(() => setNowMs(Date.now()), 5000);
    return () => window.clearInterval(timer);
  }, []);

  const loadAll = useCallback(async () => {
    setLoading(true);
    try {
      const [pol, sessRes, revRes] = await Promise.all([
        api.getBreakGlassPolicy(),
        api.listBreakGlassSessions({
          state: filterState || undefined,
          reviewState: filterReview || undefined
        }),
        enterpriseNextApi.listJITRevocations().catch(() => ({ items: [] as JITRevocationLogItem[] }))
      ]);
      setJitLogs(revRes.items || []);
      setPolicy(pol);
      setSessions(sessRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'bg-load', title: '加载紧急通道数据失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [filterState, filterReview]);

  useEffect(() => {
    void loadAll();
  }, [loadAll]);

  const handleSavePolicy = async () => {
    setSavingPolicy(true);
    try {
      const saved = await api.saveBreakGlassPolicy(policy);
      setPolicy(saved);
      message.success('已保存紧急通道策略');
    } catch (err) {
      showErrorModal({ key: 'bg-save-pol', title: '保存策略失败', error: err });
    } finally {
      setSavingPolicy(false);
    }
  };

  const handleOpenAudit = async (sess: BreakGlassSession) => {
    setAuditSession(sess);
    setAuditDrawerOpen(true);
    setAuditLoading(true);
    try {
      const res = await api.getBreakGlassAudit(sess.id);
      setAuditLogs(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'bg-audit', title: '加载应急操作审计失败', error: err });
    } finally {
      setAuditLoading(false);
    }
  };

  const handleSubmitReview = async () => {
    if (!reviewTarget) return;
    setReviewing(true);
    try {
      await api.reviewBreakGlass(reviewTarget.id, reviewNote.trim() || '已核查期间操作记录，合规');
      message.success(`已完成 ${reviewTarget.sessionNo} 事后复核`);
      setReviewModalOpen(false);
      await loadAll();
    } catch (err) {
      showErrorModal({ key: 'bg-review', title: '提交事后复核失败', error: err });
    } finally {
      setReviewing(false);
    }
  };

  const renderRemaining = (sess: BreakGlassSession) => {
    if (sess.sessionState !== 'active') return '-';
    const sec = Math.max(0, Math.floor((sess.expireMs - nowMs) / 1000));
    const m = Math.floor(sec / 60);
    const s = sec % 60;
    return <Tag color="red">{`${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')} 后回收`}</Tag>;
  };

  return (
    <Space orientation="vertical" size={14} style={{ width: '100%' }}>
      <Alert
        type="warning"
        showIcon
        icon={<FireOutlined />}
        title="JIT 临时提权与值班紧急通道 (Break-Glass)"
        description="遇到线上故障需要绕过工单审批进行应急订正或临时查看明文敏感字段时，授权角色可校验 MFA 后开启短时效紧急会话。期间所有 SQL 与变更会以 critical 高危级别审计并向 IM 群推送告警，超时由后台自动回收且须事后独立复核。"
      />

      <Card
        size="small"
        title="紧急通道全局护栏策略"
        extra={
          <Button type="primary" icon={<SaveOutlined />} loading={savingPolicy} onClick={handleSavePolicy}>
            保存策略
          </Button>
        }
      >
        <Row gutter={[16, 12]} align="middle">
          <Col xs={24} md={6}>
            <Space>
              <Switch checked={policy.enabled} onChange={(v) => setPolicy((p) => ({ ...p, enabled: v }))} />
              <span>启用紧急通道</span>
            </Space>
          </Col>
          <Col xs={24} md={6}>
            <Space>
              <Switch
                checked={policy.requireMfaIfEnabled}
                onChange={(v) => setPolicy((p) => ({ ...p, requireMfaIfEnabled: v }))}
              />
              <span>强制校验已启用 MFA</span>
            </Space>
          </Col>
          <Col xs={24} md={6}>
            <Space>
              <Switch checked={policy.allowProdWrite} onChange={(v) => setPolicy((p) => ({ ...p, allowProdWrite: v }))} />
              <span>允许生产应急 DML 写入</span>
            </Space>
          </Col>
          <Col xs={24} md={6}>
            <Space>
              <Switch checked={policy.allowUnmask} onChange={(v) => setPolicy((p) => ({ ...p, allowUnmask: v }))} />
              <span>允许临时查看敏感明文</span>
            </Space>
          </Col>
          <Col xs={24} md={6}>
            <Space>
              <Switch checked={policy.allowProdDdl} onChange={(v) => setPolicy((p) => ({ ...p, allowProdDdl: v }))} />
              <span>允许生产应急 DDL</span>
            </Space>
          </Col>
          <Col xs={12} md={6}>
            <InputNumber
              addonBefore="默认时长(分)"
              min={5}
              max={policy.maxDurationMinutes}
              value={policy.defaultDurationMinutes}
              onChange={(v) => setPolicy((p) => ({ ...p, defaultDurationMinutes: v || 30 }))}
              style={{ width: '100%' }}
            />
          </Col>
          <Col xs={12} md={6}>
            <InputNumber
              addonBefore="最长上限(分)"
              min={15}
              max={1440}
              value={policy.maxDurationMinutes}
              onChange={(v) => setPolicy((p) => ({ ...p, maxDurationMinutes: v || 120 }))}
              style={{ width: '100%' }}
            />
          </Col>
          <Col xs={24} md={12}>
            <Select
              mode="multiple"
              style={{ width: '100%' }}
              placeholder="允许开启紧急通道的角色"
              value={policy.allowedRoleCodes}
              onChange={(vals) => setPolicy((p) => ({ ...p, allowedRoleCodes: vals }))}
              options={roles.map((r) => ({ value: r.roleCode, label: `${r.roleName} (${r.roleCode})` }))}
            />
          </Col>
        </Row>
      </Card>

      <Card
        size="small"
        title="紧急通道会话与事后复核台账"
        extra={
          <Space wrap size={8}>
            <Select
              allowClear
              style={{ width: 130 }}
              placeholder="会话状态"
              value={filterState || undefined}
              onChange={(v) => setFilterState(v || '')}
              options={[
                { value: 'active', label: '生效中' },
                { value: 'revoked', label: '已主动终止' },
                { value: 'expired', label: '已自动过期' }
              ]}
            />
            <Select
              allowClear
              style={{ width: 130 }}
              placeholder="复核状态"
              value={filterReview || undefined}
              onChange={(v) => setFilterReview(v || '')}
              options={[
                { value: 'pending', label: '待事后复核' },
                { value: 'reviewed', label: '已复核归档' }
              ]}
            />
            <Button
              icon={<StopOutlined />}
              loading={reaping}
              onClick={async () => {
                setReaping(true);
                try {
                  const res = await enterpriseNextApi.reapExpiredJIT();
                  message.success(`已自动回收 ${res.reaped} 个过期 JIT 提权窗口并强断关联活跃会话`);
                  await loadAll();
                } finally {
                  setReaping(false);
                }
              }}
            >
              回收过期 JIT 并强断会话
            </Button>
            <Button icon={<ReloadOutlined />} onClick={() => void loadAll()} loading={loading}>
              刷新
            </Button>
          </Space>
        }
      >
        <Table
          rowKey="id"
          size="small"
          loading={loading}
          scroll={{ x: 'max-content' }}
          locale={{ emptyText: <Empty description="暂无紧急通道激活记录" /> }}
          dataSource={sessions}
          columns={[
            {
              title: '会话编号 / 操作人',
              key: 'who',
              width: 170,
              render: (_, r) => (
                <div>
                  <div className="qs-mono" style={{ fontWeight: 600 }}>
                    {r.sessionNo}
                  </div>
                  <div style={{ fontSize: 12, color: 'var(--qs-text-secondary)' }}>
                    {r.username} {r.mfaVerified ? '· MFA 已验' : ''}
                  </div>
                </div>
              )
            },
            {
              title: '目标数据源 / 范围',
              key: 'asset',
              width: 220,
              render: (_, r) => (
                <div>
                  <div>
                    {r.assetName || r.assetId}{' '}
                    {r.envTier && <Tag color={r.envTier === 'prod' ? 'red' : 'blue'}>{r.envTier}</Tag>}
                  </div>
                  <div style={{ fontSize: 12, color: 'var(--qs-text-secondary)' }}>
                    {r.databaseName} / {r.accessScope}
                  </div>
                </div>
              )
            },
            {
              title: '故障单 / 原因',
              key: 'reason',
              width: 240,
              render: (_, r) => (
                <div>
                  <Tag>{r.incidentRef}</Tag>
                  <Typography.Text style={{ fontSize: 12 }}>{r.reason}</Typography.Text>
                </div>
              )
            },
            {
              title: '会话状态',
              key: 'state',
              width: 140,
              render: (_, r) => (
                <Space orientation="vertical" size={2}>
                  <Tag color={r.sessionState === 'active' ? 'red' : r.sessionState === 'revoked' ? 'orange' : 'default'}>
                    {r.sessionState === 'active' ? '生效中' : r.sessionState === 'revoked' ? '已终止' : '已过期'}
                  </Tag>
                  {renderRemaining(r)}
                </Space>
              )
            },
            {
              title: '事后复核',
              key: 'review',
              width: 170,
              render: (_, r) =>
                r.reviewState === 'reviewed' ? (
                  <div>
                    <Tag color="green">已复核</Tag>
                    <div style={{ fontSize: 11, color: 'var(--qs-text-secondary)' }}>
                      {r.reviewerName}：{r.reviewNote}
                    </div>
                  </div>
                ) : (
                  <Tag color="gold">待独立复核</Tag>
                )
            },
            {
              title: '操作',
              key: 'ops',
              width: 220,
              render: (_, r) => (
                <Space size={4}>
                  <Button size="small" icon={<AuditOutlined />} onClick={() => void handleOpenAudit(r)}>
                    窗口审计
                  </Button>
                  {r.sessionState === 'active' && (
                    <Popconfirm
                      title={`确认立即终止 ${r.sessionNo} 紧急权限？`}
                      onConfirm={async () => {
                        await api.revokeBreakGlass(r.id);
                        message.success('已终止该紧急会话');
                        await loadAll();
                      }}
                    >
                      <Button size="small" danger icon={<StopOutlined />}>
                        终止
                      </Button>
                    </Popconfirm>
                  )}
                  {r.reviewState !== 'reviewed' && (
                    <Button
                      size="small"
                      type="primary"
                      ghost
                      icon={<CheckCircleOutlined />}
                      onClick={() => {
                        setReviewTarget(r);
                        setReviewNote('');
                        setReviewModalOpen(true);
                      }}
                    >
                      复核
                    </Button>
                  )}
                </Space>
              )
            }
          ]}
        />
      </Card>

      {jitLogs.length > 0 && (
        <Card size="small" title={`JIT 自动到期回收与强断会话记录 (${jitLogs.length})`}>
          <Table
            rowKey="id"
            size="small"
            pagination={{ pageSize: 5 }}
            dataSource={jitLogs}
            columns={[
              { title: '提权编号', dataIndex: 'sessionNo', width: 120 },
              { title: '操作人', dataIndex: 'username', width: 110 },
              { title: '资产', dataIndex: 'assetName', width: 150 },
              { title: '强断活跃 DB 会话数', dataIndex: 'killedSessions', width: 150 },
              { title: '会话 ID', dataIndex: 'killDetails', className: 'qs-mono' },
              { title: '回收执行者', dataIndex: 'revokedBy', width: 110 },
              { title: '回收时间', dataIndex: 'revokedMs', width: 165, render: (v: number) => new Date(v).toLocaleString() }
            ]}
          />
        </Card>
      )}

      <Drawer
        open={auditDrawerOpen}
        onClose={() => setAuditDrawerOpen(false)}
        title={`紧急通道期间操作审计 (${auditSession?.sessionNo || ''})`}
        size="large"
      >
        <Table
          rowKey="id"
          size="small"
          loading={auditLoading}
          dataSource={auditLogs}
          locale={{ emptyText: <Empty description="该应急时间窗口内暂无操作审计记录" /> }}
          columns={[
            {
              title: '时间',
              dataIndex: 'createdMs',
              width: 150,
              render: (v: number) => new Date(v).toLocaleString()
            },
            { title: '模块 / 动作', key: 'op', width: 170, render: (_, r) => `${r.opKind} / ${r.opAction}` },
            {
              title: '风险',
              dataIndex: 'riskLevel',
              width: 90,
              render: (v: string) => <Tag color={v === 'critical' || v === 'high' ? 'red' : 'blue'}>{v}</Tag>
            },
            {
              title: '详情',
              dataIndex: 'detailJson',
              render: (v: unknown) => <span className="qs-mono" style={{ fontSize: 12 }}>{JSON.stringify(v)}</span>
            }
          ]}
        />
      </Drawer>

      <Modal
        open={reviewModalOpen}
        title={`事后审计复核 (${reviewTarget?.sessionNo || ''})`}
        onCancel={() => setReviewModalOpen(false)}
        onOk={handleSubmitReview}
        confirmLoading={reviewing}
      >
        <Space orientation="vertical" size={10} style={{ width: '100%' }}>
          <Typography.Text type="secondary">
            请确认已在「窗口审计」中核验操作人 {reviewTarget?.username} 于应急窗口期内执行的全部 SQL 与脱敏访问记录。
          </Typography.Text>
          <Input.TextArea
            rows={3}
            value={reviewNote}
            onChange={(e) => setReviewNote(e.target.value)}
            placeholder="填写复核意见（例如：已核对故障单，仅订正 1 条异常状态数据）"
          />
        </Space>
      </Modal>
    </Space>
  );
};
