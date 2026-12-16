import React, { useEffect, useMemo, useState } from 'react';
import { useLocation } from 'react-router-dom';
import {
  Alert,
  Button,
  Card,
  Checkbox,
  Descriptions,
  Drawer,
  Form,
  Input,
  InputNumber,
  Modal,
  Select,
  Space,
  Table,
  Tag,
  Timeline,
  Typography,
  message
} from 'antd';
import {
  CheckOutlined,
  CloseOutlined,
  EyeOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  RollbackOutlined,
  SafetyCertificateOutlined
} from '@ant-design/icons';
import { api, getOfflineMode } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type { PolicyCheckResponse, TicketItem, TicketKind, TicketState } from '../types/api';
import { EnvBadge } from '../components/EnvBadge';
import { CodeMirrorEditor } from '../components/CodeMirrorEditor';
import { WorkflowGraphCanvas, type RuntimeNodeStatus } from '../components/WorkflowGraphCanvas';

const STATE_COLOR: Record<TicketState, string> = {
  pending: 'processing',
  approved: 'cyan',
  rejected: 'error',
  executing: 'warning',
  succeeded: 'success',
  failed: 'error',
  rolled_back: 'purple',
  cancelled: 'default'
};

export const TicketsPage: React.FC = () => {
  const location = useLocation();
  const { assets } = useApp();
  const { t } = useI18n();

  const [tickets, setTickets] = useState<TicketItem[]>([]);
  const [loading, setLoading] = useState(false);
  const [filterState, setFilterState] = useState<string>('');
  const [filterKind, setFilterKind] = useState<string>('');
  const [pendingMe, setPendingMe] = useState(false);

  const [detailTicket, setDetailTicket] = useState<TicketItem | null>(null);
  const [approveRemark, setApproveRemark] = useState('');
  const [sseLogs, setSseLogs] = useState<string[]>([]);

  const [createOpen, setCreateOpen] = useState(false);
  const [createKind, setCreateKind] = useState<TicketKind>('sql_change');
  const [createAssetId, setCreateAssetId] = useState<string>('');
  const [createTitle, setCreateTitle] = useState('');
  const [createSql, setCreateSql] = useState('');
  const [createReason, setCreateReason] = useState('');
  const [createExportCap, setCreateExportCap] = useState(5000);
  const [createExpireHours, setCreateExpireHours] = useState(24);
  const [policyPreview, setPolicyPreview] = useState<PolicyCheckResponse | null>(null);

  const loadTickets = async () => {
    setLoading(true);
    try {
      const res = await api.listTickets({
        state: filterState || undefined,
        kind: filterKind || undefined,
        pendingMe: pendingMe || undefined
      });
      setTickets(res.items);
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void loadTickets();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [filterState, filterKind, pendingMe]);

  useEffect(() => {
    const st = location.state as
      | { prefillSql?: string; rollbackSql?: string; assetId?: string; kind?: TicketKind; title?: string }
      | null;
    if (st?.prefillSql || st?.kind) {
      setCreateKind(st.kind || 'sql_change');
      setCreateAssetId(st.assetId || assets[0]?.id || '');
      setCreateSql(st.prefillSql || '');
      setCreateTitle(st.title || (st.kind === 'data_export' ? '数据导出审批申请' : 'SQL 变更工单'));
      setCreateOpen(true);
    } else if (!createAssetId && assets.length > 0) {
      setCreateAssetId(assets[0].id);
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [location.state, assets]);

  const runPreSubmitPolicy = async () => {
    if (!createAssetId || !createSql.trim()) {
      message.warning('请先选择资产并输入 SQL');
      return;
    }
    const res = await api.policyCheck(createAssetId, { sql: createSql });
    setPolicyPreview(res);
  };

  const handleCreateSubmit = async () => {
    if (!createTitle.trim() || !createAssetId) {
      message.warning('请填写工单标题与目标资产');
      return;
    }
    if (createKind !== 'perm_grant' && !policyPreview) {
      const autoCheck = await api.policyCheck(createAssetId, { sql: createSql });
      setPolicyPreview(autoCheck);
      if (!autoCheck.allowed) {
        message.error('SQL 策略预检阻断，请先修正高危语句');
        return;
      }
    }
    const created = await api.createTicket({
      ticketKind: createKind,
      assetId: createAssetId,
      title: createTitle.trim(),
      payloadJson: {
        sql: createSql,
        exportFormat: createKind === 'data_export' ? 'csv' : undefined,
        exportRowCap: createKind === 'data_export' ? createExportCap : undefined,
        expireHours: createKind === 'perm_grant' ? createExpireHours : undefined,
        requestedCapabilities: createKind === 'perm_grant' ? ['canQuery', 'canExport'] : undefined,
        reason: createReason
      },
      rollbackSql: policyPreview?.rollbackPlan?.rollbackSql
    });
    message.success(`工单 ${created.ticketNo} 已提交并锁定当前审批流快照`);
    setCreateOpen(false);
    setPolicyPreview(null);
    await loadTickets();
    setDetailTicket(created);
  };

  const handleApprove = async (decision: 'approve' | 'reject') => {
    if (!detailTicket) return;
    const updated = await api.approveTicket(detailTicket.id, { decision, remark: approveRemark });
    setDetailTicket(updated);
    setApproveRemark('');
    message.success(decision === 'approve' ? '已审批通过' : '已驳回工单');
    await loadTickets();
  };

  const handleExecute = async () => {
    if (!detailTicket) return;
    setSseLogs([`[${new Date().toLocaleTimeString()}] 开始通过 C++ Worker 独立短连接执行工单 ${detailTicket.ticketNo}...`]);

    if (!getOfflineMode()) {
      try {
        const es = new EventSource(`/api/v1/tickets/${detailTicket.id}/events`);
        es.onmessage = (ev) => {
          setSseLogs((prev) => [...prev, ev.data]);
        };
        es.onerror = () => es.close();
      } catch {
        // fallback below
      }
    }

    const updated = await api.executeTicket(detailTicket.id);
    setSseLogs((prev) => [
      ...prev,
      ...(updated.execLogJson || []).map(
        (l) => `[#${l.statementIndex + 1}] ${l.status.toUpperCase()} (${l.elapsedMs}ms, rows=${l.affectedRows}): ${l.message || l.sqlPreview}`
      )
    ]);
    setDetailTicket(updated);
    message.success('工单执行完成');
    await loadTickets();
  };

  const handleCreateRollback = async () => {
    if (!detailTicket) return;
    const rb = await api.createRollbackTicket(detailTicket.id);
    message.success(`已生成回滚工单 ${rb.ticketNo}`);
    setDetailTicket(rb);
    await loadTickets();
  };

  const runtimeStatusMap = useMemo<Record<string, RuntimeNodeStatus>>(() => {
    if (!detailTicket?.workflowGraph) return {};
    const map: Record<string, RuntimeNodeStatus> = {};
    const nodes = detailTicket.workflowGraph.nodes;
    let reachedCurrent = false;
    for (const n of nodes) {
      if (n.id === detailTicket.curNodeId) {
        reachedCurrent = true;
        if (detailTicket.ticketState === 'rejected' || detailTicket.ticketState === 'failed') {
          map[n.id] = 'rejected';
        } else if (detailTicket.ticketState === 'succeeded') {
          map[n.id] = 'completed';
        } else {
          map[n.id] = 'active';
        }
      } else if (!reachedCurrent) {
        map[n.id] = 'completed';
      } else {
        map[n.id] = 'pending';
      }
    }
    return map;
  }, [detailTicket]);

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
      <Card size="small">
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 10 }}>
          <Space wrap>
            <Typography.Title level={5} style={{ margin: 0 }}>
              {t('tickets.title')}
            </Typography.Title>
            <Select
              allowClear
              placeholder="工单状态"
              style={{ width: 130 }}
              value={filterState || undefined}
              onChange={(v) => setFilterState(v || '')}
              options={[
                { value: 'pending', label: t('tickets.state.pending') },
                { value: 'approved', label: t('tickets.state.approved') },
                { value: 'succeeded', label: t('tickets.state.succeeded') },
                { value: 'rejected', label: t('tickets.state.rejected') }
              ]}
            />
            <Select
              allowClear
              placeholder="工单类型"
              style={{ width: 140 }}
              value={filterKind || undefined}
              onChange={(v) => setFilterKind(v || '')}
              options={[
                { value: 'sql_change', label: t('tickets.kind.sql_change') },
                { value: 'data_export', label: t('tickets.kind.data_export') },
                { value: 'perm_grant', label: t('tickets.kind.perm_grant') }
              ]}
            />
            <Checkbox checked={pendingMe} onChange={(e) => setPendingMe(e.target.checked)}>
              仅看我的待审批
            </Checkbox>
          </Space>

          <Button type="primary" icon={<PlusOutlined />} onClick={() => setCreateOpen(true)}>
            {t('tickets.create')}
          </Button>
        </div>
      </Card>

      <Card size="small">
        <Table
          rowKey="id"
          loading={loading}
          dataSource={tickets}
          size="middle"
          columns={[
            { title: '工单编号', dataIndex: 'ticketNo', width: 165, render: (v: string) => <span className="qs-mono">{v}</span> },
            { title: '标题', dataIndex: 'title', ellipsis: true },
            {
              title: '类型',
              dataIndex: 'ticketKind',
              width: 120,
              render: (k: TicketKind) => <Tag>{t(`tickets.kind.${k}` as never)}</Tag>
            },
            {
              title: '环境 / 资产',
              width: 210,
              render: (_, r) => (
                <Space size={6}>
                  <EnvBadge env={r.envTier} />
                  <span>{r.assetName || r.assetId}</span>
                </Space>
              )
            },
            {
              title: '风险',
              dataIndex: 'riskLevel',
              width: 90,
              render: (lv: string) => (
                <Tag color={lv === 'high' ? 'red' : lv === 'medium' ? 'orange' : 'green'}>
                  {lv.toUpperCase()}
                </Tag>
              )
            },
            {
              title: '状态',
              dataIndex: 'ticketState',
              width: 110,
              render: (st: TicketState) => <Tag color={STATE_COLOR[st]}>{t(`tickets.state.${st}` as never)}</Tag>
            },
            { title: '申请人', dataIndex: 'applicantName', width: 140 },
            {
              title: t('common.actions'),
              width: 110,
              render: (_, record) => (
                <Button
                  size="small"
                  icon={<EyeOutlined />}
                  onClick={async () => {
                    const detail = await api.getTicket(record.id);
                    setSseLogs([]);
                    setDetailTicket(detail);
                  }}
                >
                  详情
                </Button>
              )
            }
          ]}
        />
      </Card>

      {/* Ticket Detail Drawer */}
      <Drawer
        title={detailTicket ? `${detailTicket.ticketNo} · ${detailTicket.title}` : ''}
        width={960}
        open={Boolean(detailTicket)}
        onClose={() => setDetailTicket(null)}
      >
        {detailTicket && (
          <Space direction="vertical" style={{ width: '100%' }} size={16}>
            <Descriptions bordered size="small" column={3}>
              <Descriptions.Item label="类型">{t(`tickets.kind.${detailTicket.ticketKind}` as never)}</Descriptions.Item>
              <Descriptions.Item label="环境">
                <EnvBadge env={detailTicket.envTier} />
              </Descriptions.Item>
              <Descriptions.Item label="状态">
                <Tag color={STATE_COLOR[detailTicket.ticketState]}>
                  {t(`tickets.state.${detailTicket.ticketState}` as never)}
                </Tag>
              </Descriptions.Item>
              <Descriptions.Item label="目标资产">{detailTicket.assetName || detailTicket.assetId}</Descriptions.Item>
              <Descriptions.Item label="绑定快照版本">
                <span className="qs-mono">{detailTicket.workflowVerId}</span>
              </Descriptions.Item>
              <Descriptions.Item label="申请人">{detailTicket.applicantName || detailTicket.applicantId}</Descriptions.Item>
            </Descriptions>

            {/* Read-Only Runtime Flow Graph */}
            {detailTicket.workflowGraph && (
              <div>
                <Typography.Text strong>审批流运行态视图（不可变快照）</Typography.Text>
                <div style={{ height: 260, marginTop: 8 }}>
                  <WorkflowGraphCanvas
                    nodes={detailTicket.workflowGraph.nodes}
                    edges={detailTicket.workflowGraph.edges}
                    readOnly
                    runtimeStatusMap={runtimeStatusMap}
                  />
                </div>
              </div>
            )}

            {detailTicket.payloadJson.sql && (
              <div>
                <Typography.Text strong>工单 SQL 内容</Typography.Text>
                <div style={{ height: 150, marginTop: 6 }}>
                  <CodeMirrorEditor value={detailTicket.payloadJson.sql} language="sql" readOnly />
                </div>
              </div>
            )}

            {detailTicket.rollbackSql && (
              <div>
                <Typography.Text strong>{t('tickets.rollbackPreview')}</Typography.Text>
                <div style={{ height: 120, marginTop: 6 }}>
                  <CodeMirrorEditor value={detailTicket.rollbackSql} language="sql" readOnly />
                </div>
              </div>
            )}

            {/* Approval Actions */}
            {detailTicket.ticketState === 'pending' && (
              <Card size="small" title="审批操作">
                <Space direction="vertical" style={{ width: '100%' }}>
                  <Input.TextArea
                    rows={2}
                    placeholder="填写审批意见（可选）"
                    value={approveRemark}
                    onChange={(e) => setApproveRemark(e.target.value)}
                  />
                  <Space>
                    <Button type="primary" icon={<CheckOutlined />} onClick={() => handleApprove('approve')}>
                      {t('tickets.approve')}
                    </Button>
                    <Button danger icon={<CloseOutlined />} onClick={() => handleApprove('reject')}>
                      {t('tickets.reject')}
                    </Button>
                  </Space>
                </Space>
              </Card>
            )}

            {/* Execute & Rollback Actions */}
            <Space>
              {detailTicket.ticketState === 'approved' && (
                <Button type="primary" icon={<PlayCircleOutlined />} onClick={handleExecute}>
                  {t('tickets.execute')}
                </Button>
              )}
              {(detailTicket.ticketState === 'succeeded' || detailTicket.ticketState === 'failed') &&
                detailTicket.rollbackSql && (
                  <Button icon={<RollbackOutlined />} onClick={handleCreateRollback}>
                    {t('tickets.createRollback')}
                  </Button>
                )}
            </Space>

            {sseLogs.length > 0 && (
              <Card size="small" title={t('tickets.liveExecLog')}>
                <pre className="qs-mono" style={{ margin: 0, fontSize: 12, whiteSpace: 'pre-wrap' }}>
                  {sseLogs.join('\n')}
                </pre>
              </Card>
            )}

            <div>
              <Typography.Text strong>审批流转记录</Typography.Text>
              <Timeline
                style={{ marginTop: 10 }}
                items={(detailTicket.approvals || []).map((ap) => ({
                  color: ap.decision === 'reject' ? 'red' : 'green',
                  children: (
                    <div>
                      <Typography.Text strong>{ap.approverName || ap.approverId}</Typography.Text>{' '}
                      <Tag>{ap.decision.toUpperCase()}</Tag>
                      <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                        {new Date(ap.decidedMs).toLocaleString()}
                      </Typography.Text>
                      {ap.remark && <div style={{ marginTop: 2 }}>{ap.remark}</div>}
                    </div>
                  )
                }))}
              />
            </div>
          </Space>
        )}
      </Drawer>

      {/* Create Ticket Modal */}
      <Modal
        title={t('tickets.create')}
        open={createOpen}
        onCancel={() => setCreateOpen(false)}
        width={780}
        onOk={handleCreateSubmit}
        okText={t('common.submit')}
      >
        <Form layout="vertical">
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item label="工单类型" style={{ width: 200 }}>
              <Select
                value={createKind}
                onChange={(v) => setCreateKind(v)}
                options={[
                  { value: 'sql_change', label: t('tickets.kind.sql_change') },
                  { value: 'data_export', label: t('tickets.kind.data_export') },
                  { value: 'perm_grant', label: t('tickets.kind.perm_grant') }
                ]}
              />
            </Form.Item>
            <Form.Item label="目标资产" style={{ width: 320 }}>
              <Select
                value={createAssetId}
                onChange={setCreateAssetId}
                options={assets.map((a) => ({
                  value: a.id,
                  label: `[${a.envTier.toUpperCase()}] ${a.assetName} (${a.driverKey})`
                }))}
              />
            </Form.Item>
          </Space>

          <Form.Item label="工单标题" required>
            <Input value={createTitle} onChange={(e) => setCreateTitle(e.target.value)} placeholder="简述变更目的" />
          </Form.Item>

          {createKind !== 'perm_grant' ? (
            <>
              <Form.Item
                label={
                  <Space>
                    <span>SQL 脚本</span>
                    <Button size="small" icon={<SafetyCertificateOutlined />} onClick={runPreSubmitPolicy}>
                      提交前策略预检与回滚预览
                    </Button>
                  </Space>
                }
              >
                <div style={{ height: 170 }}>
                  <CodeMirrorEditor value={createSql} onChange={setCreateSql} language="sql" />
                </div>
              </Form.Item>
              {createKind === 'data_export' && (
                <Form.Item label="申请导出行数上限">
                  <InputNumber min={100} max={500000} value={createExportCap} onChange={(v) => setCreateExportCap(v || 5000)} />
                </Form.Item>
              )}
            </>
          ) : (
            <Form.Item label="临时授权有效期（小时，支持 1h–720h 自动回收）">
              <InputNumber min={1} max={720} value={createExpireHours} onChange={(v) => setCreateExpireHours(v || 24)} />
            </Form.Item>
          )}

          <Form.Item label="变更说明 / 业务依据">
            <Input.TextArea rows={2} value={createReason} onChange={(e) => setCreateReason(e.target.value)} />
          </Form.Item>

          {policyPreview && (
            <Alert
              type={policyPreview.allowed ? (policyPreview.violations.length > 0 ? 'warning' : 'success') : 'error'}
              showIcon
              message={`策略预检：${policyPreview.summary}`}
              description={
                policyPreview.rollbackPlan && (
                  <pre className="qs-mono" style={{ margin: '6px 0 0', fontSize: 12, whiteSpace: 'pre-wrap' }}>
                    {policyPreview.rollbackPlan.rollbackSql}
                  </pre>
                )
              }
            />
          )}
        </Form>
      </Modal>
    </div>
  );
};
