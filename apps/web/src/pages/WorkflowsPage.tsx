import React, { useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Checkbox,
  Drawer,
  Form,
  Input,
  Modal,
  Radio,
  Segmented,
  Select,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  AppstoreOutlined,
  CheckCircleOutlined,
  DeleteOutlined,
  FileTextOutlined,
  HistoryOutlined,
  PlusOutlined,
  RocketOutlined,
  SaveOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import { showErrorModal } from '../components/ErrorDialog';
import type {
  EnvTier,
  RiskLevel,
  TicketKind,
  WorkflowGraphEdge,
  WorkflowGraphNode,
  WorkflowNodeKind,
  WorkflowPresetComplexity,
  WorkflowPresetItem,
  WorkflowTemplate,
  WorkflowValidationResponse
} from '../types/api';
import { WorkflowGraphCanvas } from '../components/WorkflowGraphCanvas';
import { getTicketKindColor } from '../utils/ticketKinds';

const PALETTE_ITEMS: Array<{ kind: WorkflowNodeKind; labelKey: string; desc: string }> = [
  { kind: 'start', labelKey: 'workflows.node.start', desc: '流程唯一入口' },
  { kind: 'policy_check', labelKey: 'workflows.node.policy_check', desc: '自动调用 sql_policy_guard' },
  { kind: 'condition', labelKey: 'workflows.node.condition', desc: '排他条件分支（含默认兜底）' },
  { kind: 'approval', labelKey: 'workflows.node.approval', desc: '单签 / 会签 / 或签' },
  { kind: 'cc_notify', labelKey: 'workflows.node.cc_notify', desc: 'Webhook / 邮件抄送' },
  { kind: 'execute', labelKey: 'workflows.node.execute', desc: '人工 / 自动 / 定时窗口执行' },
  { kind: 'end', labelKey: 'workflows.node.end', desc: '流程结束归档' }
];

export const WorkflowsPage: React.FC = () => {
  const { themeSpec } = useApp();
  const { t } = useI18n();

  const [workflows, setWorkflows] = useState<WorkflowTemplate[]>([]);
  const [presets, setPresets] = useState<WorkflowPresetItem[]>([]);
  const [presetsModalOpen, setPresetsModalOpen] = useState(false);
  const [presetFilter, setPresetFilter] = useState<'all' | WorkflowPresetComplexity>('all');
  const [applyingPresetKey, setApplyingPresetKey] = useState<string | null>(null);
  const [selectedWfId, setSelectedWfId] = useState<string | null>(null);
  const [nodes, setNodes] = useState<WorkflowGraphNode[]>([]);
  const [edges, setEdges] = useState<WorkflowGraphEdge[]>([]);
  const [selectedNodeId, setSelectedNodeId] = useState<string | null>(null);
  const [selectedEdgeId, setSelectedEdgeId] = useState<string | null>(null);
  const [validation, setValidation] = useState<WorkflowValidationResponse | null>(null);
  const [versionsDrawerOpen, setVersionsDrawerOpen] = useState(false);
  const [draftsDrawerOpen, setDraftsDrawerOpen] = useState(false);
  const [newTplModalOpen, setNewTplModalOpen] = useState(false);
  const [newTplName, setNewTplName] = useState('');
  const [newTplInitMode, setNewTplInitMode] = useState<'blank' | 'starter' | 'clone' | 'preset'>('blank');
  const [newTplPresetKey, setNewTplPresetKey] = useState<string>('');
  const [wfEnabled, setWfEnabled] = useState<boolean>(true);
  const [matchEnvTiers, setMatchEnvTiers] = useState<EnvTier[]>([]);
  const [matchTicketKinds, setMatchTicketKinds] = useState<TicketKind[]>([]);

  const buildStarterGraph = (): WorkflowTemplate['draftGraph'] => ({
    nodes: [
      { id: 'n-start', type: 'quesailNode', position: { x: 80, y: 150 }, data: { kind: 'start', label: '开始触发' } },
      {
        id: 'n-approve',
        type: 'quesailNode',
        position: { x: 340, y: 150 },
        data: { kind: 'approval', label: 'DBA 审批', approvalMode: 'single', approverType: 'role', approverRoles: ['dba'] }
      },
      { id: 'n-end', type: 'quesailNode', position: { x: 600, y: 150 }, data: { kind: 'end', label: '归档结束' } }
    ],
    edges: [
      { id: 'e-1', source: 'n-start', target: 'n-approve' },
      { id: 'e-2', source: 'n-approve', target: 'n-end' }
    ]
  });

  const loadWorkflows = async (preferredId?: string) => {
    const [res, presetRes] = await Promise.all([
      api.listWorkflows(),
      api.listWorkflowPresets().catch(() => ({ items: [] as WorkflowPresetItem[] }))
    ]);
    setWorkflows(res.items);
    setPresets(presetRes.items);
    if (!newTplPresetKey && presetRes.items.length > 0) {
      setNewTplPresetKey(presetRes.items[0].key);
    }
    if (res.items.length > 0) {
      const targetId = preferredId ?? selectedWfId;
      const target = res.items.find((w) => w.id === targetId) || res.items[0];
      setSelectedWfId(target.id);
      setNodes(target.draftGraph?.nodes || []);
      setEdges(target.draftGraph?.edges || []);
      setWfEnabled(target.isEnabled);
      setMatchEnvTiers(target.matchJson?.envTiers || []);
      setMatchTicketKinds(target.matchJson?.ticketKinds || []);
      if (preferredId && preferredId !== selectedWfId) {
        setSelectedNodeId(null);
        setSelectedEdgeId(null);
        setValidation(null);
      }
    }
  };

  useEffect(() => {
    void loadWorkflows();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const currentWf = useMemo(
    () => workflows.find((w) => w.id === selectedWfId) || null,
    [workflows, selectedWfId]
  );

  const selectedNode = useMemo(
    () => nodes.find((n) => n.id === selectedNodeId) || null,
    [nodes, selectedNodeId]
  );

  const selectedEdge = useMemo(
    () => edges.find((e) => e.id === selectedEdgeId) || null,
    [edges, selectedEdgeId]
  );

  const handleSelectWorkflow = (id: string) => {
    setSelectedWfId(id);
    const wf = workflows.find((w) => w.id === id);
    if (wf) {
      setNodes(wf.draftGraph?.nodes || []);
      setEdges(wf.draftGraph?.edges || []);
      setWfEnabled(wf.isEnabled);
      setMatchEnvTiers(wf.matchJson?.envTiers || []);
      setMatchTicketKinds(wf.matchJson?.ticketKinds || []);
      setSelectedNodeId(null);
      setSelectedEdgeId(null);
      setValidation(null);
    }
  };

  const handleDropKind = (kind: WorkflowNodeKind, pos: { x: number; y: number }) => {
    const id = `n-${Date.now()}-${Math.random().toString(36).slice(2, 5)}`;
    const labelMap: Record<WorkflowNodeKind, string> = {
      start: t('workflows.node.start'),
      policy_check: t('workflows.node.policy_check'),
      condition: t('workflows.node.condition'),
      approval: t('workflows.node.approval'),
      cc_notify: t('workflows.node.cc_notify'),
      execute: t('workflows.node.execute'),
      end: t('workflows.node.end')
    };
    const nextNode: WorkflowGraphNode = {
      id,
      type: 'quesailNode',
      position: pos,
      data: {
        kind,
        label: labelMap[kind],
        approvalMode: kind === 'approval' ? 'single' : undefined,
        approverType: kind === 'approval' ? 'role' : undefined,
        approverRoles: kind === 'approval' ? ['dba'] : undefined,
        execMode: kind === 'execute' ? 'manual' : undefined,
        ccChannel: kind === 'cc_notify' ? 'webhook' : undefined
      }
    };
    setNodes((prev) => [...prev, nextNode]);
    setSelectedNodeId(id);
    message.success(`已添加节点: ${labelMap[kind]}`);
  };

  const handleSaveDraft = async () => {
    if (!currentWf) {
      setNewTplModalOpen(true);
      message.info('当前无选中模板，请先命名以保存为新审批流模板');
      return;
    }
    await api.saveWorkflowDraft({
      ...currentWf,
      isEnabled: wfEnabled,
      matchJson: {
        ...currentWf.matchJson,
        envTiers: matchEnvTiers,
        ticketKinds: matchTicketKinds
      },
      draftGraph: { nodes, edges }
    });
    message.success('草稿已保存（可在「模板与草稿箱」随时查看与继续编辑）');
    await loadWorkflows(currentWf.id);
  };

  const handleValidate = async () => {
    const wfId = currentWf?.id || 'draft-temp';
    const res = await api.validateWorkflow(wfId, { nodes, edges });
    setValidation(res);
    if (res.valid) {
      message.success('DAG 校验通过（无环、全连通、条件分支含兜底出口）');
    } else {
      showErrorModal({
        key: 'wf-dag-validate',
        title: `DAG 校验失败（发现 ${res.errors.length} 项错误）`,
        error: res.errors.join('\n') || 'DAG 结构校验未通过'
      });
    }
  };

  const handlePublish = async () => {
    if (!currentWf) {
      setNewTplModalOpen(true);
      message.info('请先新建审批流模板再发布版本');
      return;
    }
    const val = await api.validateWorkflow(currentWf.id, { nodes, edges });
    setValidation(val);
    if (!val.valid) {
      showErrorModal({
        key: 'wf-dag-publish-invalid',
        title: '无法发布版本：DAG 校验未通过',
        error: val.errors.join('\n') || '请先修复 DAG 校验错误再发布版本'
      });
      return;
    }
    await api.saveWorkflowDraft({
      ...currentWf,
      isEnabled: wfEnabled,
      matchJson: {
        ...currentWf.matchJson,
        envTiers: matchEnvTiers,
        ticketKinds: matchTicketKinds
      },
      draftGraph: { nodes, edges }
    });
    const ver = await api.publishWorkflow(currentWf.id, { nodes, edges });
    message.success(`已发布不可变版本 v${ver.verNum} (${ver.id})`);
    await loadWorkflows(currentWf.id);
  };

  const handleApplySinglePreset = async (preset: WorkflowPresetItem, publish: boolean) => {
    setApplyingPresetKey(preset.key);
    try {
      const res = await api.applyWorkflowPreset({ presetKey: preset.key, publish });
      message.success(
        publish
          ? `已创建并发布模板「${res.template?.tplName || preset.name}」`
          : `已导入模板草稿「${res.template?.tplName || preset.name}」`
      );
      setPresetsModalOpen(false);
      await loadWorkflows(res.template?.id);
    } catch (err) {
      showErrorModal({
        key: 'wf-apply-preset',
        title: '导入预设审批模板失败',
        error: err
      });
    } finally {
      setApplyingPresetKey(null);
    }
  };

  const handleApplyAllPresets = async () => {
    setApplyingPresetKey('__all__');
    try {
      const res = await api.applyWorkflowPreset({ applyAll: true });
      const createdCount = res.created?.length || 0;
      const skippedCount = res.skipped?.length || 0;
      message.success(`已导入 ${createdCount} 套未安装预设模板（跳过 ${skippedCount} 套已存在模板）`);
      await loadWorkflows(res.created?.[0]?.id);
    } catch (err) {
      showErrorModal({
        key: 'wf-apply-all-presets',
        title: '批量导入预设模板失败',
        error: err
      });
    } finally {
      setApplyingPresetKey(null);
    }
  };

  const draftCount = useMemo(
    () => workflows.filter((w) => !w.activeVerId || w.hasDraft).length,
    [workflows]
  );

  const workflowStatusTag = (w: WorkflowTemplate) => {
    if (!w.activeVerId) return <Tag color="orange">未发布草稿</Tag>;
    if (w.hasDraft) return <Tag color="gold">已发布 · 有新草稿</Tag>;
    return <Tag color="green">已发布</Tag>;
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 10, flex: 1, minHeight: 0, height: '100%' }}>
      {/* Top Toolbar */}
      <Card size="small">
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 10 }}>
          <Space wrap>
            <Typography.Title level={5} style={{ margin: 0 }}>
              {t('workflows.title')}
            </Typography.Title>
            <Select
              style={{ width: 290 }}
              value={selectedWfId || undefined}
              onChange={handleSelectWorkflow}
              options={workflows.map((w) => ({
                value: w.id,
                label: `${w.tplName} (${!w.activeVerId ? '未发布草稿' : w.hasDraft ? '已发布 · 有新草稿' : '已发布'})`
              }))}
            />
            {currentWf && workflowStatusTag(currentWf)}
            <Button icon={<FileTextOutlined />} onClick={() => setDraftsDrawerOpen(true)}>
              模板与草稿箱 ({workflows.length}{draftCount > 0 ? ` · ${draftCount}草稿` : ''})
            </Button>
            <Button
              icon={<AppstoreOutlined />}
              onClick={() => setPresetsModalOpen(true)}
            >
              预设模板库 ({presets.length})
            </Button>
            <Button
              icon={<PlusOutlined />}
              onClick={() => {
                setNewTplInitMode('blank');
                setNewTplModalOpen(true);
              }}
            >
              新建模板
            </Button>
          </Space>

          <Space wrap>
            <Button icon={<SaveOutlined />} onClick={handleSaveDraft}>
              {t('workflows.saveDraft')}
            </Button>
            <Button icon={<CheckCircleOutlined />} onClick={handleValidate}>
              {t('workflows.validate')}
            </Button>
            <Button type="primary" icon={<RocketOutlined />} onClick={handlePublish}>
              {t('workflows.publish')}
            </Button>
            <Button icon={<HistoryOutlined />} onClick={() => setVersionsDrawerOpen(true)}>
              {t('workflows.versions')} ({currentWf?.versions?.length || 0})
            </Button>
          </Space>
        </div>
      </Card>

      {validation && (!validation.valid || validation.warnings.length > 0) && (
        <Alert
          type={validation.valid ? 'warning' : 'error'}
          showIcon
          closable
          onClose={() => setValidation(null)}
          message={validation.valid ? 'DAG 存在提醒项' : 'DAG 拓扑校验未通过'}
          description={
            <ul style={{ margin: 0, paddingLeft: 18 }}>
              {validation.errors.map((e, i) => (
                <li key={`err-${i}`}>{e}</li>
              ))}
              {validation.warnings.map((w, i) => (
                <li key={`warn-${i}`}>{w}</li>
              ))}
            </ul>
          }
        />
      )}

      {/* Designer Workspace */}
      <div style={{ display: 'flex', gap: 10, flex: 1, minHeight: 460 }}>
        {/* Left Palette */}
        <Card size="small" title={t('workflows.palette')} style={{ width: 230, flexShrink: 0, overflow: 'auto' }}>
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              拖拽节点到右侧画布，或点击快速追加
            </Typography.Text>
            {PALETTE_ITEMS.map((item) => (
              <div
                key={item.kind}
                draggable
                onDragStart={(e) => {
                  e.dataTransfer.setData('application/quesail-node-kind', item.kind);
                  e.dataTransfer.setData('text/plain', item.kind);
                  e.dataTransfer.effectAllowed = 'move';
                }}
                onClick={() => handleDropKind(item.kind, { x: 240 + (nodes.length % 5) * 40, y: 120 + Math.floor(nodes.length / 5) * 60 })}
                style={{
                  padding: '8px 10px',
                  borderRadius: 6,
                  border: `1px dashed ${themeSpec.colors.border}`,
                  background: themeSpec.colors.bgSubtle,
                  cursor: 'grab',
                  userSelect: 'none'
                }}
              >
                <div style={{ fontWeight: 600, fontSize: 13 }}>{t(item.labelKey as never)}</div>
                <div style={{ fontSize: 11, color: themeSpec.colors.textMuted }}>{item.desc}</div>
              </div>
            ))}
          </Space>
        </Card>

        {/* Center React Flow Canvas */}
        <div style={{ flex: 1, minWidth: 0, minHeight: 0, display: 'flex', flexDirection: 'column' }}>
          <WorkflowGraphCanvas
            key={selectedWfId || 'new-workflow-draft'}
            nodes={nodes}
            edges={edges}
            onChange={(nextNodes, nextEdges) => {
              setNodes(nextNodes);
              setEdges(nextEdges);
            }}
            onSelectNode={setSelectedNodeId}
            onSelectEdge={setSelectedEdgeId}
            onDropKind={handleDropKind}
          />
        </div>

        {/* Right Property Inspector */}
        <Card size="small" title={t('workflows.nodeProps')} style={{ width: 300, flexShrink: 0, overflow: 'auto' }}>
          {selectedNode ? (
            <Form layout="vertical" size="small">
              <Form.Item label="节点类型">
                <Tag color="blue">{selectedNode.data.kind}</Tag>
              </Form.Item>
              <Form.Item label="节点名称">
                <Input
                  value={selectedNode.data.label}
                  onChange={(e) =>
                    setNodes((prev) =>
                      prev.map((n) =>
                        n.id === selectedNode.id ? { ...n, data: { ...n.data, label: e.target.value } } : n
                      )
                    )
                  }
                />
              </Form.Item>

              {selectedNode.data.kind === 'approval' && (
                <>
                  <Form.Item label="审批模式">
                    <Select
                      value={selectedNode.data.approvalMode || selectedNode.data.mode || 'single'}
                      onChange={(val) =>
                        setNodes((prev) =>
                          prev.map((n) =>
                            n.id === selectedNode.id
                              ? { ...n, data: { ...n.data, approvalMode: val, mode: val } }
                              : n
                          )
                        )
                      }
                      options={[
                        { value: 'single', label: '单签 (Single)' },
                        { value: 'all', label: '会签 - 全部通过 (All)' },
                        { value: 'any', label: '或签 - 任一通过 (Any)' }
                      ]}
                    />
                  </Form.Item>
                  <Form.Item label="审批角色">
                    <Select
                      mode="multiple"
                      value={selectedNode.data.approverRoles || selectedNode.data.assigneeRoles || ['dba']}
                      onChange={(val) =>
                        setNodes((prev) =>
                          prev.map((n) =>
                            n.id === selectedNode.id
                              ? { ...n, data: { ...n.data, approverRoles: val, assigneeRoles: val } }
                              : n
                          )
                        )
                      }
                      options={[
                        { value: 'dba', label: 'DBA' },
                        { value: 'reviewer', label: 'Reviewer' },
                        { value: 'super_admin', label: 'SuperAdmin' }
                      ]}
                    />
                  </Form.Item>
                </>
              )}

              {selectedNode.data.kind === 'condition' && (
                <Form.Item label="分支判断表达式">
                  <Input.TextArea
                    rows={3}
                    className="qs-mono"
                    value={selectedNode.data.conditionExpr || ''}
                    placeholder='riskLevel == "high" || hasDDL'
                    onChange={(e) =>
                      setNodes((prev) =>
                        prev.map((n) =>
                          n.id === selectedNode.id ? { ...n, data: { ...n.data, conditionExpr: e.target.value } } : n
                        )
                      )
                    }
                  />
                </Form.Item>
              )}

              {selectedNode.data.kind === 'cc_notify' && (
                <>
                  <Form.Item label="通知渠道">
                    <Select
                      value={selectedNode.data.ccChannel || 'webhook'}
                      onChange={(val) =>
                        setNodes((prev) =>
                          prev.map((n) =>
                            n.id === selectedNode.id ? { ...n, data: { ...n.data, ccChannel: val } } : n
                          )
                        )
                      }
                      options={[
                        { value: 'webhook', label: 'Webhook (飞书/钉钉/企微/Slack)' },
                        { value: 'email', label: '邮件通知' }
                      ]}
                    />
                  </Form.Item>
                  <Form.Item label="目标地址">
                    <Input
                      value={selectedNode.data.ccTarget || ''}
                      onChange={(e) =>
                        setNodes((prev) =>
                          prev.map((n) =>
                            n.id === selectedNode.id ? { ...n, data: { ...n.data, ccTarget: e.target.value } } : n
                          )
                        )
                      }
                    />
                  </Form.Item>
                </>
              )}

              {selectedNode.data.kind === 'execute' && (
                <Form.Item label="执行方式">
                  <Select
                    value={selectedNode.data.execMode || 'manual'}
                    onChange={(val) =>
                      setNodes((prev) =>
                        prev.map((n) =>
                          n.id === selectedNode.id ? { ...n, data: { ...n.data, execMode: val } } : n
                        )
                      )
                    }
                    options={[
                      { value: 'manual', label: '审批后人工触发执行' },
                      { value: 'auto', label: '审批通过立即自动执行' },
                      { value: 'scheduled', label: '预约定时窗口执行' }
                    ]}
                  />
                </Form.Item>
              )}

              <Button
                danger
                icon={<DeleteOutlined />}
                block
                onClick={() => {
                  setNodes((prev) => prev.filter((n) => n.id !== selectedNode.id));
                  setEdges((prev) =>
                    prev.filter((e) => e.source !== selectedNode.id && e.target !== selectedNode.id)
                  );
                  setSelectedNodeId(null);
                }}
              >
                删除该节点
              </Button>
            </Form>
          ) : selectedEdge ? (
            <Form layout="vertical" size="small">
              <Form.Item label="连线标签">
                <Input
                  value={selectedEdge.label || ''}
                  onChange={(e) =>
                    setEdges((prev) =>
                      prev.map((ed) =>
                        ed.id === selectedEdge.id
                          ? { ...ed, label: e.target.value, data: { ...ed.data, conditionLabel: e.target.value } }
                          : ed
                      )
                    )
                  }
                />
              </Form.Item>
              <Form.Item label="设为条件网关默认/兜底分支">
                <Space>
                  <Switch
                    checked={Boolean(selectedEdge.data?.isDefault)}
                    onChange={(checked) =>
                      setEdges((prev) =>
                        prev.map((ed) =>
                          ed.id === selectedEdge.id
                            ? {
                                ...ed,
                                label: checked ? '默认/兜底分支' : ed.label,
                                data: { ...ed.data, isDefault: checked }
                              }
                            : ed
                        )
                      )
                    }
                  />
                  <Checkbox checked={Boolean(selectedEdge.data?.isDefault)} disabled>
                    兜底分支
                  </Checkbox>
                </Space>
              </Form.Item>
              {!selectedEdge.data?.isDefault && (
                <>
                  <Form.Item label="匹配环境">
                    <Select
                      mode="multiple"
                      allowClear
                      placeholder="留空匹配全部环境"
                      value={selectedEdge.data?.envTiers || []}
                      onChange={(val) =>
                        setEdges((prev) =>
                          prev.map((ed) =>
                            ed.id === selectedEdge.id
                              ? { ...ed, data: { ...ed.data, envTiers: val } }
                              : ed
                          )
                        )
                      }
                      options={[
                        { value: 'prod', label: '生产 (prod)' },
                        { value: 'test', label: '测试 (test)' },
                        { value: 'dev', label: '开发 (dev)' }
                      ]}
                    />
                  </Form.Item>
                  <Form.Item label="匹配工单类型">
                    <Select
                      mode="multiple"
                      allowClear
                      placeholder="留空匹配全部工单类型"
                      value={selectedEdge.data?.ticketKinds || []}
                      onChange={(val) =>
                        setEdges((prev) =>
                          prev.map((ed) =>
                            ed.id === selectedEdge.id
                              ? { ...ed, data: { ...ed.data, ticketKinds: val } }
                              : ed
                          )
                        )
                      }
                      options={[
                        { value: 'ddl_change', label: t('tickets.kind.ddl_change') },
                        { value: 'dml_change', label: t('tickets.kind.dml_change') },
                        { value: 'data_export', label: t('tickets.kind.data_export') },
                        { value: 'perm_grant', label: t('tickets.kind.perm_grant') }
                      ]}
                    />
                  </Form.Item>
                  <Form.Item label="匹配风险等级">
                    <Select
                      mode="multiple"
                      allowClear
                      placeholder="留空匹配全部风险等级"
                      value={selectedEdge.data?.riskLevels || []}
                      onChange={(val: RiskLevel[]) =>
                        setEdges((prev) =>
                          prev.map((ed) =>
                            ed.id === selectedEdge.id
                              ? { ...ed, data: { ...ed.data, riskLevels: val } }
                              : ed
                          )
                        )
                      }
                      options={[
                        { value: 'high', label: '高风险 (high)' },
                        { value: 'medium', label: '中风险 (medium)' },
                        { value: 'low', label: '低风险 (low)' }
                      ]}
                    />
                  </Form.Item>
                </>
              )}
              <Button
                danger
                icon={<DeleteOutlined />}
                block
                onClick={() => {
                  setEdges((prev) => prev.filter((ed) => ed.id !== selectedEdge.id));
                  setSelectedEdgeId(null);
                }}
              >
                删除连线
              </Button>
            </Form>
          ) : currentWf ? (
            <Form layout="vertical" size="small">
              <Typography.Text strong style={{ display: 'block', marginBottom: 8 }}>
                审批流模板匹配规则
              </Typography.Text>
              <Form.Item label="启用状态（是否参与工单自动匹配）">
                <Space>
                  <Switch
                    checked={wfEnabled}
                    onChange={(checked) => setWfEnabled(checked)}
                  />
                  <Tag color={wfEnabled ? 'green' : 'default'}>
                    {wfEnabled ? '已启用' : '已停用'}
                  </Tag>
                </Space>
              </Form.Item>
              <Form.Item label="适用环境">
                <Select
                  mode="multiple"
                  allowClear
                  placeholder="留空匹配全部环境"
                  value={matchEnvTiers}
                  onChange={(val) => setMatchEnvTiers(val)}
                  options={[
                    { value: 'prod', label: '生产 (prod)' },
                    { value: 'test', label: '测试 (test)' },
                    { value: 'dev', label: '开发 (dev)' }
                  ]}
                />
              </Form.Item>
              <Form.Item label="适用工单类型">
                <Select
                  mode="multiple"
                  allowClear
                  placeholder="留空匹配全部类型"
                  value={matchTicketKinds}
                  onChange={(val) => setMatchTicketKinds(val)}
                  options={[
                    { value: 'ddl_change', label: t('tickets.kind.ddl_change') },
                    { value: 'dml_change', label: t('tickets.kind.dml_change') },
                    { value: 'data_export', label: t('tickets.kind.data_export') },
                    { value: 'perm_grant', label: t('tickets.kind.perm_grant') }
                  ]}
                />
              </Form.Item>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                留空表示匹配全部；提交工单时系统按最高匹配度自动绑定流程。点击节点或连线可继续配置细节。
              </Typography.Text>
            </Form>
          ) : (
            <Typography.Text type="secondary">
              点击画布中的节点或连线以配置审批模式、条件表达式或默认兜底分支。
            </Typography.Text>
          )}
        </Card>
      </div>

      {/* Immutable Versions Drawer */}
      <Drawer
        title={t('workflows.versions')}
        width={520}
        open={versionsDrawerOpen}
        onClose={() => setVersionsDrawerOpen(false)}
      >
        <Alert
          type="info"
          showIcon
          style={{ marginBottom: 12 }}
          message="每张工单提交时绑定发布版本的不可变快照（workflow_ver），后续编辑模板不影响在途工单。"
        />
        <Table
          rowKey="id"
          size="small"
          dataSource={currentWf?.versions || []}
          pagination={false}
          columns={[
            { title: '版本号', dataIndex: 'verNum', render: (v: number) => <Tag color="blue">v{v}</Tag> },
            { title: '版本 ID', dataIndex: 'id', ellipsis: true },
            { title: '发布人', dataIndex: 'createdBy' },
            {
              title: '发布时间',
              dataIndex: 'createdMs',
              render: (ms: number) => new Date(ms).toLocaleString()
            }
          ]}
        />
      </Drawer>

      {/* Drafts & Templates Drawer */}
      <Drawer
        title="审批流模板与草稿箱"
        width={620}
        open={draftsDrawerOpen}
        onClose={() => setDraftsDrawerOpen(false)}
      >
        <Alert
          type="info"
          showIcon
          style={{ marginBottom: 12 }}
          message="点击「保存草稿」后会保存当前画布为草稿版本（ver=0），不会影响已发布并正在运行的工单；切换后点击「打开编辑」即可继续修改。"
        />
        <Table
          rowKey="id"
          size="small"
          dataSource={workflows}
          pagination={false}
          columns={[
            { title: '模板名称', dataIndex: 'tplName', ellipsis: true },
            {
              title: '适用类型',
              render: (_: unknown, w: WorkflowTemplate) => {
                const kinds = w.matchJson?.ticketKinds || [];
                if (kinds.length === 0) {
                  return <Tag>全部类型</Tag>;
                }
                return (
                  <Space size={4} wrap>
                    {kinds.map((k) => (
                      <Tag key={k} color={getTicketKindColor(k)} style={{ margin: 0 }}>
                        {t(`tickets.kind.${k}` as never)}
                      </Tag>
                    ))}
                  </Space>
                );
              }
            },
            {
              title: '启用',
              width: 80,
              render: (_: unknown, w: WorkflowTemplate) => (
                <Switch
                  size="small"
                  checked={w.isEnabled}
                  onChange={async (checked) => {
                    await api.saveWorkflowDraft({
                      ...w,
                      isEnabled: checked
                    });
                    message.success(checked ? `已启用「${w.tplName}」` : `已停用「${w.tplName}」`);
                    await loadWorkflows(w.id);
                  }}
                />
              )
            },
            {
              title: '当前状态',
              render: (_: unknown, w: WorkflowTemplate) => workflowStatusTag(w)
            },
            {
              title: '节点数',
              render: (_: unknown, w: WorkflowTemplate) => w.draftGraph?.nodes?.length || 0
            },
            {
              title: '最近更新',
              dataIndex: 'updatedMs',
              render: (ms: number) => (ms ? new Date(ms).toLocaleString() : '-')
            },
            {
              title: '操作',
              render: (_: unknown, w: WorkflowTemplate) => (
                <Button
                  size="small"
                  type={w.id === selectedWfId ? 'primary' : 'default'}
                  onClick={() => {
                    handleSelectWorkflow(w.id);
                    setDraftsDrawerOpen(false);
                  }}
                >
                  {w.id === selectedWfId ? '编辑中' : '打开编辑'}
                </Button>
              )
            }
          ]}
        />
      </Drawer>

      <Modal
        title="新建审批流模板"
        open={newTplModalOpen}
        onCancel={() => setNewTplModalOpen(false)}
        onOk={async () => {
          if (!newTplName.trim()) {
            message.warning('请输入审批流模板名称');
            return;
          }
          const selectedPreset = presets.find((p) => p.key === newTplPresetKey);
          const initialGraph =
            newTplInitMode === 'starter'
              ? buildStarterGraph()
              : newTplInitMode === 'preset' && selectedPreset
              ? JSON.parse(JSON.stringify(selectedPreset.graph))
              : newTplInitMode === 'clone' && nodes.length > 0
              ? { nodes: JSON.parse(JSON.stringify(nodes)), edges: JSON.parse(JSON.stringify(edges)) }
              : { nodes: [], edges: [] };
          const created = await api.saveWorkflowDraft({
            tplName: newTplName.trim(),
            matchJson:
              newTplInitMode === 'preset' && selectedPreset ? selectedPreset.match : undefined,
            draftGraph: initialGraph
          });
          setNewTplName('');
          setNewTplInitMode('blank');
          setNewTplModalOpen(false);
          await loadWorkflows(created.id);
          message.success(`已创建模板「${created.tplName}」并切换到编辑画布`);
        }}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <div>
            <Typography.Text strong style={{ display: 'block', marginBottom: 6 }}>
              模板名称
            </Typography.Text>
            <Input
              placeholder="例如：核心库高危导出审批流"
              value={newTplName}
              onChange={(e) => setNewTplName(e.target.value)}
            />
          </div>
          <div>
            <Typography.Text strong style={{ display: 'block', marginBottom: 6 }}>
              初始画布内容
            </Typography.Text>
            <Radio.Group
              value={newTplInitMode}
              onChange={(e) => setNewTplInitMode(e.target.value)}
            >
              <Space direction="vertical">
                <Radio value="blank">空白画布（从零编排节点）</Radio>
                <Radio value="starter">最小骨架（开始 -&gt; DBA 审批 -&gt; 结束）</Radio>
                <Radio value="preset" disabled={presets.length === 0}>
                  基于内置预设模板初始化
                </Radio>
                <Radio value="clone" disabled={nodes.length === 0}>
                  复制当前画布流程 ({nodes.length} 个节点)
                </Radio>
              </Space>
            </Radio.Group>
            {newTplInitMode === 'preset' && presets.length > 0 && (
              <Select
                style={{ width: '100%', marginTop: 8 }}
                value={newTplPresetKey || undefined}
                onChange={(v) => setNewTplPresetKey(v)}
                options={presets.map((p) => ({
                  value: p.key,
                  label: `${p.name} (${p.nodeCount} 节点)`
                }))}
              />
            )}
          </div>
        </Space>
      </Modal>

      {/* Preset Workflow Gallery Modal */}
      <Modal
        title="开箱即用审批流预设模板库（从简单到复杂）"
        open={presetsModalOpen}
        onCancel={() => setPresetsModalOpen(false)}
        footer={null}
        width={940}
      >
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 14, flexWrap: 'wrap', gap: 10 }}>
          <Segmented
            value={presetFilter}
            onChange={(val) => setPresetFilter(val as 'all' | WorkflowPresetComplexity)}
            options={[
              { value: 'all', label: `全部 (${presets.length})` },
              { value: 'simple', label: `简单 (${presets.filter((p) => p.complexity === 'simple').length})` },
              { value: 'standard', label: `中等 (${presets.filter((p) => p.complexity === 'standard').length})` },
              { value: 'advanced', label: `复杂 (${presets.filter((p) => p.complexity === 'advanced').length})` }
            ]}
          />
          <Button
            type="primary"
            icon={<RocketOutlined />}
            loading={applyingPresetKey === '__all__'}
            onClick={() => void handleApplyAllPresets()}
          >
            一键导入全部未安装预设
          </Button>
        </div>

        <div style={{ display: 'grid', gridTemplateColumns: 'repeat(auto-fill, minmax(420px, 1fr))', gap: 12 }}>
          {presets
            .filter((p) => presetFilter === 'all' || p.complexity === presetFilter)
            .map((p) => {
              const complexityColor =
                p.complexity === 'simple' ? 'green' : p.complexity === 'standard' ? 'blue' : 'purple';
              const stepChain = (p.graph?.nodes || []).map((n) => n.data?.label || n.id).join(' → ');
              return (
                <Card
                  key={p.key}
                  size="small"
                  style={{
                    borderColor: themeSpec.colors.border,
                    background: themeSpec.colors.bgSubtle
                  }}
                >
                  <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'flex-start', gap: 8, marginBottom: 6 }}>
                    <Typography.Text strong style={{ fontSize: 14 }}>
                      {p.name}
                    </Typography.Text>
                    <Space size={4}>
                      <Tag color={complexityColor} style={{ margin: 0 }}>
                        {p.complexityLabel}
                      </Tag>
                      {p.installed && (
                        <Tag color="success" style={{ margin: 0 }}>
                          已内置
                        </Tag>
                      )}
                    </Space>
                  </div>
                  <Typography.Paragraph type="secondary" style={{ fontSize: 12, marginBottom: 8 }}>
                    {p.summary}
                  </Typography.Paragraph>
                  <Space size={[4, 4]} wrap style={{ marginBottom: 8 }}>
                    <Tag style={{ margin: 0 }}>{p.nodeCount} 个节点</Tag>
                    {(p.match?.envTiers || []).map((env) => (
                      <Tag key={env} color="orange" style={{ margin: 0 }}>
                        环境: {env}
                      </Tag>
                    ))}
                    {(p.match?.ticketKinds || []).map((tk) => (
                      <Tag key={tk} color={getTicketKindColor(tk)} style={{ margin: 0 }}>
                        {t(`tickets.kind.${tk}` as never)}
                      </Tag>
                    ))}
                    {p.tags.map((tg) => (
                      <Tag key={tg} style={{ margin: 0 }}>
                        {tg}
                      </Tag>
                    ))}
                  </Space>
                  <div
                    style={{
                      fontSize: 11.5,
                      color: themeSpec.colors.textMuted,
                      padding: '6px 8px',
                      borderRadius: 4,
                      background: themeSpec.colors.bgSurface,
                      border: `1px solid ${themeSpec.colors.border}`,
                      marginBottom: 10
                    }}
                  >
                    {stepChain}
                  </div>
                  <Space size={8}>
                    <Button
                      size="small"
                      loading={applyingPresetKey === p.key}
                      onClick={() => void handleApplySinglePreset(p, false)}
                    >
                      导入为草稿
                    </Button>
                    <Button
                      size="small"
                      type="primary"
                      loading={applyingPresetKey === p.key}
                      onClick={() => void handleApplySinglePreset(p, true)}
                    >
                      一键启用并发布
                    </Button>
                  </Space>
                </Card>
              );
            })}
        </div>
      </Modal>
    </div>
  );
};
