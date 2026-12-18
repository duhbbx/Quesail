import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Form,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Select,
  Space,
  Switch,
  Table,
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
import { api } from '../../api/client';
import type { AssetItem, BackupDrillPlan, BackupDrillRun } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface BackupDrillPanelProps {
  assets: AssetItem[];
}

export const BackupDrillPanel: React.FC<BackupDrillPanelProps> = ({ assets }) => {
  const [plans, setPlans] = useState<BackupDrillPlan[]>([]);
  const [runs, setRuns] = useState<BackupDrillRun[]>([]);
  const [loading, setLoading] = useState(false);
  const [runningId, setRunningId] = useState('');

  const [modalOpen, setModalOpen] = useState(false);
  const [editingPlan, setEditingPlan] = useState<BackupDrillPlan | null>(null);
  const [saving, setSaving] = useState(false);
  const [form] = Form.useForm();

  const sqlAssets = assets.filter((a) => a.assetKind === 'database');

  const loadData = useCallback(async () => {
    setLoading(true);
    try {
      const [pRes, rRes] = await Promise.all([api.listBackupDrillPlans(), api.listBackupDrillRuns(undefined, 50)]);
      setPlans(pRes.items || []);
      setRuns(rRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'drill-load', title: '加载备份恢复演练计划失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  const openCreateModal = () => {
    setEditingPlan(null);
    form.setFieldsValue({
      planName: '',
      sourceAssetId: sqlAssets[0]?.id || '',
      sourceDb: sqlAssets[0]?.dbName || '',
      sourceSchema: '',
      verifySql: '',
      minExpectedRows: 0,
      intervalHours: 24,
      enabled: true
    });
    setModalOpen(true);
  };

  const openEditModal = (p: BackupDrillPlan) => {
    setEditingPlan(p);
    form.setFieldsValue({
      planName: p.planName,
      sourceAssetId: p.sourceAssetId,
      sourceDb: p.sourceDb || '',
      sourceSchema: p.sourceSchema || '',
      verifySql: p.verifySql || '',
      minExpectedRows: p.minExpectedRows,
      intervalHours: p.intervalHours,
      enabled: p.enabled
    });
    setModalOpen(true);
  };

  const handleSave = async () => {
    try {
      const vals = await form.validateFields();
      setSaving(true);
      await api.saveBackupDrillPlan({
        id: editingPlan?.id,
        ...vals
      });
      message.success('已保存备份恢复演练计划');
      setModalOpen(false);
      await loadData();
    } catch (err) {
      if (err && typeof err === 'object' && 'errorFields' in err) return;
      showErrorModal({ key: 'drill-save', title: '保存备份演练计划失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handleRunNow = async (planId: string) => {
    setRunningId(planId);
    try {
      const res = await api.runBackupDrillNow(planId);
      if (res.run.runState === 'passed') {
        message.success(res.run.summary || `演练通过 (RTO ${res.run.rtoMs} ms)`);
      } else {
        message.error(res.run.summary || '演练未通过验收阈值');
      }
      await loadData();
    } catch (err) {
      showErrorModal({ key: `drill-run:${planId}`, title: '执行恢复演练失败', error: err });
    } finally {
      setRunningId('');
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Alert
        type="info"
        showIcon
        message="定期备份自动恢复演练与 RTO 可用性证明"
        description="演练器定期从源库抽取物理表结构与样本快照，在完全隔离的沙箱实例重建恢复并执行校验 SQL（如 SELECT COUNT(*)），自动记录 Restore 耗时、Verify 耗时与总 RTO 并沉淀不可变合规演练证明。"
      />

      <Card
        size="small"
        title={
          <Space size={6}>
            <SafetyCertificateOutlined />
            <span>自动化恢复演练计划 ({plans.length})</span>
          </Space>
        }
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadData()}>
              刷新
            </Button>
            <Button size="small" type="primary" icon={<PlusOutlined />} onClick={openCreateModal}>
              新建演练计划
            </Button>
          </Space>
        }
      >
        <Table<BackupDrillPlan>
          rowKey="id"
          size="small"
          loading={loading}
          pagination={false}
          scroll={{ x: 'max-content' }}
          dataSource={plans}
          columns={[
            { title: '演练计划名称', dataIndex: 'planName' },
            { title: '源资产', render: (_, p) => p.sourceAssetName || p.sourceAssetId },
            { title: '周期', render: (_, p) => `每 ${p.intervalHours} 小时` },
            { title: '最小验收行数', dataIndex: 'minExpectedRows' },
            {
              title: '最近演练结论 / RTO',
              render: (_, p) =>
                p.lastState ? (
                  <Space size={4}>
                    <Tag color={p.lastState === 'passed' ? 'green' : 'red'}>
                      {p.lastState === 'passed' ? '通过' : '失败'}
                    </Tag>
                    <span className="qs-mono">{`${p.lastRtoMs} ms`}</span>
                  </Space>
                ) : (
                  <Typography.Text type="secondary">尚未演练</Typography.Text>
                )
            },
            {
              title: '操作',
              width: 240,
              render: (_, p) => (
                <Space size={4}>
                  <Button
                    size="small"
                    type="primary"
                    icon={<PlayCircleOutlined />}
                    loading={runningId === p.id}
                    onClick={() => void handleRunNow(p.id)}
                  >
                    立即演练
                  </Button>
                  <Button size="small" onClick={() => openEditModal(p)}>
                    编辑
                  </Button>
                  <Popconfirm
                    title="确认删除该演练计划?"
                    onConfirm={async () => {
                      await api.deleteBackupDrillPlan(p.id);
                      message.success('已删除演练计划');
                      await loadData();
                    }}
                  >
                    <Button size="small" danger icon={<DeleteOutlined />} />
                  </Popconfirm>
                </Space>
              )
            }
          ]}
        />
      </Card>

      <Card size="small" title={`可审计恢复演练历史记录 (${runs.length})`}>
        <Table<BackupDrillRun>
          rowKey="id"
          size="small"
          loading={loading}
          pagination={{ pageSize: 10 }}
          scroll={{ x: 'max-content' }}
          dataSource={runs}
          columns={[
            {
              title: '执行时间',
              dataIndex: 'startedMs',
              width: 165,
              render: (ms: number) => new Date(ms).toLocaleString()
            },
            { title: '计划名称', dataIndex: 'planName', width: 170 },
            {
              title: '结果',
              dataIndex: 'runState',
              width: 85,
              render: (st: string) => <Tag color={st === 'passed' ? 'green' : 'red'}>{st}</Tag>
            },
            {
              title: '恢复表 / 校验行',
              width: 135,
              render: (_, r) => `${r.tablesRestored} 表 / ${r.rowsVerified} 行`
            },
            {
              title: 'RTO (ms)',
              dataIndex: 'rtoMs',
              width: 100,
              render: (v: number) => <span className="qs-mono">{v}</span>
            },
            { title: '摘要', dataIndex: 'summary', ellipsis: true },
            { title: '触发方', dataIndex: 'triggeredBy', width: 120 }
          ]}
        />
      </Card>

      <Modal
        title={editingPlan ? `编辑恢复演练 · ${editingPlan.planName}` : '新增备份自动恢复演练计划'}
        open={modalOpen}
        onCancel={() => setModalOpen(false)}
        onOk={() => void handleSave()}
        confirmLoading={saving}
        width={580}
      >
        <Form form={form} layout="vertical">
          <Form.Item label="计划名称" name="planName" rules={[{ required: true, message: '请输入计划名称' }]}>
            <Input placeholder="生产核心库每日沙箱恢复验收" />
          </Form.Item>
          <Form.Item label="源数据库资产" name="sourceAssetId" rules={[{ required: true, message: '请选择源库' }]}>
            <Select
              showSearch
              optionFilterProp="label"
              options={sqlAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey} / ${a.envTier})`
              }))}
            />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item label="指定库名（可选）" name="sourceDb" style={{ flex: 1 }}>
              <Input placeholder="appdb" />
            </Form.Item>
            <Form.Item label="指定 Schema（可选）" name="sourceSchema" style={{ flex: 1 }}>
              <Input placeholder="public" />
            </Form.Item>
          </Space>
          <Form.Item label="自定义沙箱验收 SQL（留空则自动统计所有已恢复表行数）" name="verifySql">
            <Input className="qs-mono" placeholder="SELECT COUNT(*) FROM orders;" />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item label="最小预期恢复行数阈值" name="minExpectedRows" style={{ flex: 1 }}>
              <InputNumber min={0} style={{ width: '100%' }} />
            </Form.Item>
            <Form.Item label="自动演练间隔（小时）" name="intervalHours" style={{ flex: 1 }}>
              <InputNumber min={1} max={720} style={{ width: '100%' }} />
            </Form.Item>
            <Form.Item label="启用定期演练" name="enabled" valuePropName="checked">
              <Switch />
            </Form.Item>
          </Space>
        </Form>
      </Modal>
    </Space>
  );
};
