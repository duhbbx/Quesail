import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Form,
  Input,
  Modal,
  Popconfirm,
  Select,
  Space,
  Steps,
  Tag,
  Typography,
  message
} from 'antd';
import {
  DeleteOutlined,
  PlusOutlined,
  ReloadOutlined,
  RocketOutlined,
  SafetyCertificateOutlined,
  StopOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { sqlKernelApi } from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';
import type { ReleasePipeline, ReleaseStage } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';

interface ReleasePipelinePanelProps {
  onOpenTicket?: (ticketId: string) => void;
}

const RELEASE_STATE_MAP: Record<string, { label: string; color: string }> = {
  running: { label: '推进中', color: 'processing' },
  completed: { label: '已完成全阶段发布', color: 'success' },
  failed: { label: '阶段失败已阻断', color: 'error' },
  aborted: { label: '已中止', color: 'default' }
};

export const ReleasePipelinePanel: React.FC<ReleasePipelinePanelProps> = ({ onOpenTicket }) => {
  const { assets } = useApp();
  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);

  const [items, setItems] = useState<ReleasePipeline[]>([]);
  const [loading, setLoading] = useState(false);
  const [createOpen, setCreateOpen] = useState(false);
  const [submitting, setSubmitting] = useState(false);
  const [advancingId, setAdvancingId] = useState<string | null>(null);
  const [gateCheckingId, setGateCheckingId] = useState<string | null>(null);
  const [gateResults, setGateResults] = useState<Record<string, { ok: boolean; errors: number; warnings: number; engine: string; targetEnv: string }>>({});

  const handlePreAdvanceGateCheck = async (rp: ReleasePipeline) => {
    const nextStage = rp.stages[Math.min(rp.curStage, rp.stages.length - 1)];
    if (!nextStage) return;
    setGateCheckingId(rp.id);
    try {
      const lint = await sqlKernelApi.lint({
        dialect: 'postgresql',
        sql: rp.sqlScript,
        envTier: nextStage.envTier || 'prod'
      });
      setGateResults((prev) => ({
        ...prev,
        [rp.id]: {
          ok: !lint.blocked && lint.errorCount === 0,
          errors: lint.errorCount,
          warnings: lint.warningCount,
          engine: lint.engine,
          targetEnv: nextStage.envTier || 'prod'
        }
      }));
      if (lint.blocked || lint.errorCount > 0) {
        message.warning(`门禁预检发现 ${lint.errorCount} 条阻断级问题，请复核后再推进`);
      } else {
        message.success(`推进前门禁预检通过（告警 ${lint.warningCount} 条）`);
      }
    } catch (err) {
      showErrorModal({ key: 'release-gate-err', title: '执行推进前门禁预检失败', error: err });
    } finally {
      setGateCheckingId(null);
    }
  };

  const [title, setTitle] = useState('');
  const [description, setDescription] = useState('');
  const [ticketKind, setTicketKind] = useState<'ddl_change' | 'dml_change' | 'sql_change'>('ddl_change');
  const [sqlScript, setSqlScript] = useState('ALTER TABLE public.orders ADD COLUMN remark VARCHAR(128);');
  const [draftStages, setDraftStages] = useState<
    Array<{ stageName: string; assetId: string; database: string; schema: string }>
  >([]);

  const loadReleases = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listReleases();
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'release-list-err', title: '加载多环境发布单失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadReleases();
  }, [loadReleases]);

  const openCreateModal = () => {
    const dev = dbAssets.find((a) => a.envTier === 'dev');
    const test = dbAssets.find((a) => a.envTier === 'test');
    const prod = dbAssets.find((a) => a.envTier === 'prod');
    const initialStages = [dev, test, prod]
      .filter((a): a is NonNullable<typeof a> => Boolean(a))
      .map((a) => ({
        stageName: `${a.envTier.toUpperCase()} · ${a.assetName}`,
        assetId: a.id,
        database: a.dbName || '',
        schema: 'public'
      }));
    if (initialStages.length === 0 && dbAssets[0]) {
      initialStages.push({
        stageName: `${dbAssets[0].envTier.toUpperCase()} · ${dbAssets[0].assetName}`,
        assetId: dbAssets[0].id,
        database: dbAssets[0].dbName || '',
        schema: 'public'
      });
    }
    setTitle('');
    setDescription('');
    setDraftStages(initialStages);
    setCreateOpen(true);
  };

  const handleCreate = async () => {
    if (!title.trim() || !sqlScript.trim() || draftStages.length === 0) {
      message.warning('请填写发布单标题、SQL 脚本并配置至少一个环境阶段');
      return;
    }
    if (draftStages.some((s) => !s.assetId)) {
      message.warning('每个发布阶段均需选择目标资产');
      return;
    }
    setSubmitting(true);
    try {
      await api.createRelease({
        title: title.trim(),
        description: description.trim(),
        ticketKind,
        sqlScript,
        stages: draftStages
      });
      message.success('已创建多环境发布单并自动发起第 1 阶段变更工单');
      setCreateOpen(false);
      await loadReleases();
    } catch (err) {
      showErrorModal({ key: 'release-create-err', title: '创建多环境发布单失败', error: err });
    } finally {
      setSubmitting(false);
    }
  };

  const handleAdvance = async (releaseId: string) => {
    setAdvancingId(releaseId);
    try {
      const updated = await api.advanceRelease(releaseId);
      setItems((prev) => prev.map((it) => (it.id === releaseId ? updated : it)));
      message.success(
        updated.releaseState === 'completed'
          ? `发布单 ${updated.releaseNo} 已完成全部阶段发布`
          : `已推进到第 ${updated.curStage + 1} 阶段并生成下一阶段工单`
      );
    } catch (err) {
      showErrorModal({ key: `release-adv:${releaseId}`, title: '推进发布阶段失败', error: err });
    } finally {
      setAdvancingId(null);
    }
  };

  const handleAbort = async (releaseId: string) => {
    try {
      const updated = await api.abortRelease(releaseId);
      setItems((prev) => prev.map((it) => (it.id === releaseId ? updated : it)));
      message.info(`已中止发布单 ${updated.releaseNo}`);
    } catch (err) {
      showErrorModal({ key: `release-abort:${releaseId}`, title: '中止发布单失败', error: err });
    }
  };

  const stageStepStatus = (st: ReleaseStage): 'wait' | 'process' | 'finish' | 'error' => {
    if (st.stageState === 'succeeded') return 'finish';
    if (st.stageState === 'failed') return 'error';
    if (st.stageState === 'active') return 'process';
    return 'wait';
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Card size="small">
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
          <div>
            <Typography.Text strong style={{ fontSize: 13.5 }}>
              多环境变更发布流水线（Dev → Test → Prod）
            </Typography.Text>
            <div>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                将同一份 DDL/DML 变更按阶段串联多个环境或分片库，上一阶段审批并执行成功后方可推进下一阶段。
              </Typography.Text>
            </div>
          </div>
          <Space size={8}>
            <Button icon={<ReloadOutlined spin={loading} />} onClick={() => void loadReleases()}>
              刷新
            </Button>
            <Button type="primary" icon={<PlusOutlined />} onClick={openCreateModal}>
              新建多环境发布单
            </Button>
          </Space>
        </div>
      </Card>

      {items.length === 0 ? (
        <Card size="small">
          <Empty description="暂无多环境发布单" />
        </Card>
      ) : (
        items.map((rp) => {
          const stMeta = RELEASE_STATE_MAP[rp.releaseState] || { label: rp.releaseState, color: 'default' };
          const curStageObj = rp.stages[rp.curStage];
          const canAdvance = rp.releaseState === 'running' && curStageObj?.stageState === 'succeeded';
          const isLastStage = rp.curStage >= rp.stages.length - 1;
          return (
            <Card
              key={rp.id}
              size="small"
              title={
                <Space wrap size={8}>
                  <span className="qs-mono">{rp.releaseNo}</span>
                  <span>{rp.title}</span>
                  <Tag color={stMeta.color}>{stMeta.label}</Tag>
                  <Tag>{rp.ticketKind === 'ddl_change' ? 'DDL 结构变更' : rp.ticketKind === 'dml_change' ? 'DML 数据变更' : 'SQL 变更'}</Tag>
                </Space>
              }
              extra={
                <Space size={6}>
                  {rp.releaseState === 'running' && (
                    <>
                      <Button
                        size="small"
                        icon={<SafetyCertificateOutlined />}
                        loading={gateCheckingId === rp.id}
                        onClick={() => void handlePreAdvanceGateCheck(rp)}
                      >
                        门禁预检
                      </Button>
                      <Button
                        size="small"
                        type="primary"
                        icon={<RocketOutlined />}
                        loading={advancingId === rp.id}
                        disabled={!canAdvance}
                        onClick={() => void handleAdvance(rp.id)}
                      >
                        {isLastStage ? '完成发布' : '推进到下一阶段'}
                      </Button>
                      <Popconfirm title="确认中止该发布单？" onConfirm={() => void handleAbort(rp.id)}>
                        <Button size="small" danger icon={<StopOutlined />}>
                          中止
                        </Button>
                      </Popconfirm>
                    </>
                  )}
                </Space>
              }
            >
              <Space direction="vertical" style={{ width: '100%' }} size={10}>
                {rp.description && (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    {rp.description}
                  </Typography.Text>
                )}
                {gateResults[rp.id] && (
                  <Alert
                    type={gateResults[rp.id].ok ? 'success' : 'warning'}
                    showIcon
                    message={`推进前门禁（${gateResults[rp.id].targetEnv.toUpperCase()} · ${gateResults[rp.id].engine === 'quesail_sql_c' ? 'C++ 内核' : 'Go 规则'}）：阻断 ${gateResults[rp.id].errors} · 告警 ${gateResults[rp.id].warnings}`}
                  />
                )}
                <Steps
                  size="small"
                  current={rp.curStage}
                  items={rp.stages.map((st) => ({
                    title: (
                      <Space size={4}>
                        <EnvBadge env={st.envTier as 'dev' | 'test' | 'staging' | 'prod'} style={{ fontSize: 10 }} />
                        <span>{st.stageName}</span>
                      </Space>
                    ),
                    status: stageStepStatus(st),
                    description: st.ticketNo ? (
                      <Button
                        size="small"
                        type="link"
                        style={{ padding: 0, height: 'auto', fontSize: 11.5 }}
                        onClick={() => st.ticketId && onOpenTicket?.(st.ticketId)}
                      >
                        工单 {st.ticketNo} ({st.stageState})
                      </Button>
                    ) : (
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                        待触发
                      </Typography.Text>
                    )
                  }))}
                />
              </Space>
            </Card>
          );
        })
      )}

      <Modal
        title="新建多环境发布流水线"
        open={createOpen}
        width={820}
        confirmLoading={submitting}
        okText="发起发布单"
        onCancel={() => setCreateOpen(false)}
        onOk={() => void handleCreate()}
      >
        <Form layout="vertical">
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="发布标题" style={{ width: 320 }} required>
              <Input
                placeholder="例如：orders 表新增索引与备注字段"
                value={title}
                onChange={(e) => setTitle(e.target.value)}
              />
            </Form.Item>
            <Form.Item label="变更类型" style={{ width: 180 }}>
              <Select
                value={ticketKind}
                onChange={setTicketKind}
                options={[
                  { value: 'ddl_change', label: 'DDL 结构变更' },
                  { value: 'dml_change', label: 'DML 数据变更' },
                  { value: 'sql_change', label: 'SQL 变更' }
                ]}
              />
            </Form.Item>
            <Form.Item label="发布说明" style={{ width: 250 }}>
              <Input
                placeholder="可选"
                value={description}
                onChange={(e) => setDescription(e.target.value)}
              />
            </Form.Item>
          </Space>

          <Form.Item label="环境推进阶段配置（按顺序执行，前序成功后推进下一阶段）" required>
            <Space direction="vertical" style={{ width: '100%' }} size={6}>
              {draftStages.map((st, idx) => (
                <Space key={idx} wrap size={6}>
                  <Tag color="blue">阶段 {idx + 1}</Tag>
                  <Input
                    size="small"
                    placeholder="阶段名称"
                    style={{ width: 160 }}
                    value={st.stageName}
                    onChange={(e) =>
                      setDraftStages((prev) =>
                        prev.map((item, i) => (i === idx ? { ...item, stageName: e.target.value } : item))
                      )
                    }
                  />
                  <AssetSelect
                    assets={dbAssets}
                    showEnvBadge
                    size="small"
                    style={{ width: 240 }}
                    value={st.assetId}
                    onChange={(assetId) => {
                      const a = dbAssets.find((x) => x.id === assetId);
                      setDraftStages((prev) =>
                        prev.map((item, i) =>
                          i === idx
                            ? {
                                ...item,
                                assetId,
                                stageName: a ? `${a.envTier.toUpperCase()} · ${a.assetName}` : item.stageName,
                                database: a?.dbName || item.database
                              }
                            : item
                        )
                      );
                    }}
                  />
                  <Input
                    size="small"
                    placeholder="Database"
                    style={{ width: 120 }}
                    value={st.database}
                    onChange={(e) =>
                      setDraftStages((prev) =>
                        prev.map((item, i) => (i === idx ? { ...item, database: e.target.value } : item))
                      )
                    }
                  />
                  <Input
                    size="small"
                    placeholder="Schema"
                    style={{ width: 110 }}
                    value={st.schema}
                    onChange={(e) =>
                      setDraftStages((prev) =>
                        prev.map((item, i) => (i === idx ? { ...item, schema: e.target.value } : item))
                      )
                    }
                  />
                  <Button
                    size="small"
                    danger
                    icon={<DeleteOutlined />}
                    disabled={draftStages.length <= 1}
                    onClick={() => setDraftStages((prev) => prev.filter((_, i) => i !== idx))}
                  />
                </Space>
              ))}
              <Button
                size="small"
                icon={<PlusOutlined />}
                onClick={() =>
                  setDraftStages((prev) => [
                    ...prev,
                    {
                      stageName: `阶段 ${prev.length + 1}`,
                      assetId: dbAssets[0]?.id || '',
                      database: dbAssets[0]?.dbName || '',
                      schema: 'public'
                    }
                  ])
                }
              >
                添加环境阶段
              </Button>
            </Space>
          </Form.Item>

          <Form.Item label="发布 SQL 脚本（各阶段复用同一变更脚本）" required>
            <div style={{ height: 180, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
              <CodeMirrorEditor value={sqlScript} onChange={setSqlScript} language="sql" height="180px" />
            </div>
          </Form.Item>
          <Alert
            type="info"
            showIcon
            message="提交后将自动为第 1 阶段发起审批工单；第 1 阶段审批并执行成功后，可点击「推进到下一阶段」继续上线。"
          />
        </Form>
      </Modal>
    </Space>
  );
};
