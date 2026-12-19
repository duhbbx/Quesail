import React, { useCallback, useEffect, useState } from 'react';
import {
  Button,
  Card,
  Col,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Row,
  Select,
  Space,
  Statistic,
  Switch,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  DeleteOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  SafetyCertificateOutlined
} from '@ant-design/icons';
import { catalogQualityApi, type DQCRule, type DQCRunRecord } from '../../api/catalogQualityClient';
import { useI18n } from '../../i18n';
import type { AssetItem } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';

const RULE_TYPE_LABEL: Record<DQCRule['ruleType'], string> = {
  not_null: '非空率',
  unique: '主键唯一',
  row_count_drift: '行数环比波动 ±%',
  range: '数值边界',
  freshness: 'T-1 准时性',
  custom_sql: '自定义 SQL'
};

export const DataQualityTabView: React.FC<{ dbAssets: AssetItem[]; defaultAssetId?: string }> = ({
  dbAssets,
  defaultAssetId
}) => {
  const { t } = useI18n();
  const [rules, setRules] = useState<DQCRule[]>([]);
  const [runs, setRuns] = useState<DQCRunRecord[]>([]);
  const [summary, setSummary] = useState({ total: 0, pass: 0, fail: 0 });
  const [runningId, setRunningId] = useState<string | null>(null);
  const [editOpen, setEditOpen] = useState(false);
  const [draft, setDraft] = useState<Partial<DQCRule>>({
    enabled: true,
    ruleType: 'not_null',
    threshold: 0,
    severity: 'error',
    cronExpr: '0 2 * * *'
  });

  const load = useCallback(async () => {
    try {
      const [rl, rn] = await Promise.all([catalogQualityApi.listDQCRules(), catalogQualityApi.listDQCRuns()]);
      setRules(rl.items || []);
      setSummary(rl.summary || { total: 0, pass: 0, fail: 0 });
      setRuns(rn.items || []);
    } catch (err) {
      showErrorModal({ key: 'dqc-load', title: '加载数据质量规则失败', error: err });
    }
  }, []);

  useEffect(() => {
    void load();
  }, [load]);

  const handleSave = async () => {
    if (!draft.name?.trim() || !draft.assetId || !draft.tableName?.trim()) {
      message.warning('请填写规则名称、数据源和表名');
      return;
    }
    try {
      await catalogQualityApi.saveDQCRule(draft);
      message.success('数据质量规则已保存');
      setEditOpen(false);
      void load();
    } catch (err) {
      showErrorModal({ key: 'dqc-save', title: '保存质量规则失败', error: err });
    }
  };

  const handleRun = async (ruleId: string) => {
    setRunningId(ruleId);
    try {
      const res = await catalogQualityApi.runDQCRule(ruleId);
      if (res.run.status === 'pass') message.success(res.run.message);
      else message.warning(res.run.message);
      void load();
    } catch (err) {
      showErrorModal({ key: 'dqc-run', title: '执行质量校验失败', error: err });
    } finally {
      setRunningId(null);
    }
  };

  const passRate = summary.pass + summary.fail > 0 ? Math.round((summary.pass / (summary.pass + summary.fail)) * 100) : 100;

  return (
    <div style={{ height: '100%', display: 'flex', flexDirection: 'column', gap: 12, padding: 12, overflow: 'auto' }}>
      <Row gutter={12}>
        <Col span={6}><Card size="small"><Statistic title="质量规则总数" value={summary.total} /></Card></Col>
        <Col span={6}><Card size="small"><Statistic title="最新通过率" value={passRate} suffix="%" /></Card></Col>
        <Col span={6}><Card size="small"><Statistic title="当前告警失败" value={summary.fail} /></Card></Col>
        <Col span={6}><Card size="small"><Statistic title="累计校验记录" value={runs.length} /></Card></Col>
      </Row>

      <Card
        size="small"
        title={
          <Space size={8}>
            <SafetyCertificateOutlined />
            <span>{t('tool.data_quality')}</span>
          </Space>
        }
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined />} onClick={() => void load()}>刷新</Button>
            <Button
              size="small"
              type="primary"
              icon={<PlusOutlined />}
              onClick={() => {
                setDraft({
                  assetId: defaultAssetId || dbAssets[0]?.id || '',
                  enabled: true,
                  ruleType: 'not_null',
                  threshold: 0,
                  severity: 'error',
                  cronExpr: '0 2 * * *'
                });
                setEditOpen(true);
              }}
            >
              新建规则
            </Button>
          </Space>
        }
      >
        <Tabs
          size="small"
          items={[
            {
              key: 'rules',
              label: `断言规则 (${rules.length})`,
              children: (
                <Table<DQCRule>
                  size="small"
                  rowKey="id"
                  pagination={{ pageSize: 8, hideOnSinglePage: true }}
                  dataSource={rules}
                  columns={[
                    { title: '规则名', dataIndex: 'name', width: 170 },
                    {
                      title: '目标表列',
                      render: (_, r) => (
                        <Typography.Text className="qs-mono" style={{ fontSize: 12 }}>
                          {[r.schema, r.tableName, r.columnName].filter(Boolean).join('.')}
                        </Typography.Text>
                      )
                    },
                    {
                      title: '类型',
                      dataIndex: 'ruleType',
                      width: 120,
                      render: (tp: DQCRule['ruleType']) => <Tag color="blue">{RULE_TYPE_LABEL[tp] || tp}</Tag>
                    },
                    { title: '阈值', dataIndex: 'threshold', width: 70 },
                    { title: '周期', dataIndex: 'cronExpr', width: 100, render: (v?: string) => <span className="qs-mono">{v || '-'}</span> },
                    {
                      title: '最新状态',
                      dataIndex: 'lastStatus',
                      width: 90,
                      render: (st?: string) =>
                        st === 'pass' ? <Tag color="green">通过</Tag> : st === 'fail' ? <Tag color="red">失败</Tag> : st === 'error' ? <Tag color="orange">异常</Tag> : <Tag>未执行</Tag>
                    },
                    {
                      title: '操作',
                      width: 150,
                      render: (_, r) => (
                        <Space size={4}>
                          <Button size="small" type="link" icon={<PlayCircleOutlined />} loading={runningId === r.id} onClick={() => void handleRun(r.id)}>
                            立即校验
                          </Button>
                          <Popconfirm title="删除该规则？" onConfirm={async () => { await catalogQualityApi.deleteDQCRule(r.id); void load(); }}>
                            <Button size="small" type="link" danger icon={<DeleteOutlined />} />
                          </Popconfirm>
                        </Space>
                      )
                    }
                  ]}
                />
              )
            },
            {
              key: 'runs',
              label: `执行历史 (${runs.length})`,
              children: (
                <Table<DQCRunRecord>
                  size="small"
                  rowKey="id"
                  pagination={{ pageSize: 10, hideOnSinglePage: true }}
                  dataSource={runs}
                  columns={[
                    { title: '时间', dataIndex: 'createdMs', width: 165, render: (ms: number) => new Date(ms).toLocaleString() },
                    { title: '规则', dataIndex: 'ruleName', width: 160 },
                    { title: '表', dataIndex: 'tableName', width: 130 },
                    {
                      title: '结果',
                      dataIndex: 'status',
                      width: 80,
                      render: (s: string) => <Tag color={s === 'pass' ? 'green' : s === 'fail' ? 'red' : 'orange'}>{s}</Tag>
                    },
                    { title: '说明', dataIndex: 'message', ellipsis: true },
                    { title: '耗时', dataIndex: 'durationMs', width: 78, render: (ms: number) => `${ms} ms` }
                  ]}
                />
              )
            }
          ]}
        />
      </Card>

      <Modal open={editOpen} onCancel={() => setEditOpen(false)} title="新建数据质量断言规则" onOk={() => void handleSave()} width={580}>
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          <Input addonBefore="规则名称" value={draft.name} onChange={(e) => setDraft((p) => ({ ...p, name: e.target.value }))} />
          <AssetSelect assets={dbAssets} value={draft.assetId} onChange={(v) => setDraft((p) => ({ ...p, assetId: v }))} placeholder="选择数据源" />
          <Space wrap>
            <Input addonBefore="Schema" style={{ width: 150 }} value={draft.schema} onChange={(e) => setDraft((p) => ({ ...p, schema: e.target.value }))} />
            <Input addonBefore="表名" style={{ width: 170 }} value={draft.tableName} onChange={(e) => setDraft((p) => ({ ...p, tableName: e.target.value }))} />
            <Input addonBefore="列名" style={{ width: 170 }} value={draft.columnName} onChange={(e) => setDraft((p) => ({ ...p, columnName: e.target.value }))} />
          </Space>
          <Space wrap>
            <Select
              style={{ width: 170 }}
              value={draft.ruleType}
              onChange={(v: DQCRule['ruleType']) => setDraft((p) => ({ ...p, ruleType: v }))}
              options={Object.entries(RULE_TYPE_LABEL).map(([k, label]) => ({ value: k, label }))}
            />
            <InputNumber addonBefore="阈值" value={draft.threshold} onChange={(v) => setDraft((p) => ({ ...p, threshold: v ?? 0 }))} />
            <Input addonBefore="Cron" style={{ width: 150 }} value={draft.cronExpr} onChange={(e) => setDraft((p) => ({ ...p, cronExpr: e.target.value }))} />
            <Switch checked={draft.enabled} onChange={(v) => setDraft((p) => ({ ...p, enabled: v }))} />
          </Space>
          {draft.ruleType === 'custom_sql' && (
            <Input.TextArea rows={3} className="qs-mono" placeholder="返回单个异常计数的只读 SELECT SQL" value={draft.customSql} onChange={(e) => setDraft((p) => ({ ...p, customSql: e.target.value }))} />
          )}
        </Space>
      </Modal>
    </div>
  );
};
