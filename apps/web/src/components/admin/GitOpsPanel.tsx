import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Form,
  Input,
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
  BranchesOutlined,
  CopyOutlined,
  DeleteOutlined,
  ExperimentOutlined,
  PlusOutlined,
  ReloadOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { showErrorModal } from '../ErrorDialog';
import type { AssetItem, GitOpsRepo, GitOpsRun } from '../../types/api';

interface GitOpsPanelProps {
  assets: AssetItem[];
  onOpenTicket?: (ticketId: string) => void;
}

export const GitOpsPanel: React.FC<GitOpsPanelProps> = ({ assets, onOpenTicket }) => {
  const [repos, setRepos] = useState<GitOpsRepo[]>([]);
  const [runs, setRuns] = useState<GitOpsRun[]>([]);
  const [loading, setLoading] = useState(false);

  const [repoModalOpen, setRepoModalOpen] = useState(false);
  const [editingRepo, setEditingRepo] = useState<GitOpsRepo | null>(null);
  const [repoForm] = Form.useForm();
  const [savingRepo, setSavingRepo] = useState(false);

  const [simModalOpen, setSimModalOpen] = useState(false);
  const [simRepo, setSimRepo] = useState<GitOpsRepo | null>(null);
  const [simEventType, setSimEventType] = useState<'pull_request' | 'merge'>('pull_request');
  const [simBranch, setSimBranch] = useState('feat/migration');
  const [simPrNumber, setSimPrNumber] = useState('#101');
  const [simFilePath, setSimFilePath] = useState('migrations/V2026_01__alter_orders.sql');
  const [simSql, setSimSql] = useState('ALTER TABLE orders ADD COLUMN remark VARCHAR(120);');
  const [simAutoTicket, setSimAutoTicket] = useState(false);
  const [simRunning, setSimRunning] = useState(false);

  const loadData = useCallback(async () => {
    setLoading(true);
    try {
      const [repoRes, runRes] = await Promise.all([api.listGitOpsRepos(), api.listGitOpsRuns(undefined, 50)]);
      setRepos(repoRes.items || []);
      setRuns(runRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'gitops-load', title: '加载 GitOps 流水线数据失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  const sqlAssets = assets.filter((a) => a.assetKind === 'database');

  const openCreateModal = () => {
    setEditingRepo(null);
    repoForm.setFieldsValue({
      repoName: '',
      provider: 'github',
      repoUrl: '',
      targetBranch: 'main',
      sqlPathGlob: '*.sql',
      assetId: sqlAssets[0]?.id || '',
      databaseName: '',
      schemaName: '',
      webhookSecret: '',
      commentApiToken: '',
      autoCreateTicket: true,
      enabled: true
    });
    setRepoModalOpen(true);
  };

  const openEditModal = (r: GitOpsRepo) => {
    setEditingRepo(r);
    repoForm.setFieldsValue({
      repoName: r.repoName,
      provider: r.provider,
      repoUrl: r.repoUrl || '',
      targetBranch: r.targetBranch,
      sqlPathGlob: r.sqlPathGlob,
      assetId: r.assetId,
      databaseName: r.databaseName || '',
      schemaName: r.schemaName || '',
      webhookSecret: '',
      commentApiToken: '',
      autoCreateTicket: r.autoCreateTicket,
      enabled: r.enabled
    });
    setRepoModalOpen(true);
  };

  const handleSaveRepo = async () => {
    try {
      const vals = await repoForm.validateFields();
      setSavingRepo(true);
      await api.saveGitOpsRepo({
        id: editingRepo?.id,
        ...vals
      });
      message.success('已保存 GitOps 仓库绑定');
      setRepoModalOpen(false);
      await loadData();
    } catch (err) {
      if (err && typeof err === 'object' && 'errorFields' in err) return;
      showErrorModal({ key: 'gitops-save', title: '保存 GitOps 仓库绑定失败', error: err });
    } finally {
      setSavingRepo(false);
    }
  };

  const handleDeleteRepo = async (repoId: string) => {
    try {
      await api.deleteGitOpsRepo(repoId);
      message.success('已删除 GitOps 绑定');
      await loadData();
    } catch (err) {
      showErrorModal({ key: 'gitops-del', title: '删除 GitOps 仓库失败', error: err });
    }
  };

  const copyWebhookUrl = async (repoId: string) => {
    const url = `${window.location.origin}/api/v1/callbacks/gitops/${repoId}`;
    try {
      await navigator.clipboard.writeText(url);
      message.success('已复制 Webhook 回调地址');
    } catch {
      message.info(url);
    }
  };

  const handleSimulate = async () => {
    if (!simRepo) return;
    setSimRunning(true);
    try {
      const res = await api.simulateGitOpsRepo(simRepo.id, {
        eventType: simEventType,
        branch: simBranch.trim() || simRepo.targetBranch,
        prNumber: simPrNumber.trim(),
        files: [{ path: simFilePath.trim() || 'migration.sql', sql: simSql }],
        autoCreateTicket: simAutoTicket
      });
      message.success(
        res.item.ticketNo
          ? `流水线执行完成（${res.item.policyStatus}），已生成工单 ${res.item.ticketNo}`
          : `流水线检查完成：${res.item.policyStatus}`
      );
      setSimModalOpen(false);
      await loadData();
    } catch (err) {
      showErrorModal({ key: 'gitops-sim', title: '模拟 GitOps 流水线失败', error: err });
    } finally {
      setSimRunning(false);
    }
  };

  const statusTag = (st: string) => {
    if (st === 'passed') return <Tag color="green">通过</Tag>;
    if (st === 'warning') return <Tag color="orange">告警</Tag>;
    if (st === 'blocked') return <Tag color="red">阻断</Tag>;
    return <Tag>{st}</Tag>;
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Alert
        type="info"
        showIcon
        message="GitOps SQL PR 检查与合并自动发单流水线"
        description="绑定 GitHub / GitLab SQL 仓库并配置 Webhook 回调后，每次 Pull Request 自动执行 SQL 规范预检与对象 Diff 分析，合并至目标分支时可自动发起待审批变更工单。"
      />

      <Card
        size="small"
        title={
          <Space size={6}>
            <BranchesOutlined />
            <span>已绑定 GitOps 仓库 ({repos.length})</span>
          </Space>
        }
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadData()}>
              刷新
            </Button>
            <Button size="small" type="primary" icon={<PlusOutlined />} onClick={openCreateModal}>
              绑定仓库
            </Button>
          </Space>
        }
      >
        <Table<GitOpsRepo>
          rowKey="id"
          size="small"
          loading={loading}
          pagination={false}
          scroll={{ x: 'max-content' }}
          dataSource={repos}
          columns={[
            {
              title: '仓库',
              dataIndex: 'repoName',
              render: (v: string, r) => (
                <Space size={6}>
                  <Tag color={r.provider === 'gitlab' ? 'orange' : 'geekblue'}>{r.provider}</Tag>
                  <span className="qs-mono">{v}</span>
                </Space>
              )
            },
            { title: '目标数据源', render: (_, r) => r.assetName || r.assetId },
            {
              title: '分支 / SQL Glob',
              render: (_, r) => (
                <span className="qs-mono">
                  {r.targetBranch} · {r.sqlPathGlob}
                </span>
              )
            },
            {
              title: '合并自动发单',
              dataIndex: 'autoCreateTicket',
              render: (on: boolean) => <Tag color={on ? 'blue' : 'default'}>{on ? '开启' : '仅检查'}</Tag>
            },
            {
              title: '密钥配置',
              render: (_, r) => (
                <Space size={4}>
                  <Tag color={r.webhookSecretSet ? 'green' : 'default'}>
                    {r.webhookSecretSet ? 'Webhook 已加签' : '未设验签密钥'}
                  </Tag>
                  {r.commentTokenSet && <Tag color="cyan">PR 回写已配置</Tag>}
                </Space>
              )
            },
            {
              title: '操作',
              width: 260,
              render: (_, r) => (
                <Space size={4}>
                  <Button size="small" icon={<CopyOutlined />} onClick={() => void copyWebhookUrl(r.id)}>
                    Webhook
                  </Button>
                  <Button
                    size="small"
                    icon={<ExperimentOutlined />}
                    onClick={() => {
                      setSimRepo(r);
                      setSimBranch(r.targetBranch);
                      setSimAutoTicket(r.autoCreateTicket);
                      setSimModalOpen(true);
                    }}
                  >
                    模拟触发
                  </Button>
                  <Button size="small" onClick={() => openEditModal(r)}>
                    编辑
                  </Button>
                  <Popconfirm title="确认删除该 GitOps 绑定?" onConfirm={() => void handleDeleteRepo(r.id)}>
                    <Button size="small" danger icon={<DeleteOutlined />} />
                  </Popconfirm>
                </Space>
              )
            }
          ]}
        />
      </Card>

      <Card size="small" title={`最近 GitOps 流水线执行记录 (${runs.length})`}>
        <Table<GitOpsRun>
          rowKey="id"
          size="small"
          loading={loading}
          pagination={{ pageSize: 10 }}
          scroll={{ x: 'max-content' }}
          dataSource={runs}
          columns={[
            {
              title: '时间',
              dataIndex: 'createdMs',
              width: 165,
              render: (ms: number) => new Date(ms).toLocaleString()
            },
            { title: '仓库', dataIndex: 'repoName', width: 170 },
            {
              title: '事件 / 分支',
              width: 180,
              render: (_, r) => (
                <Space size={4}>
                  <Tag>{r.eventType}</Tag>
                  <span className="qs-mono">{r.branch || '-'}</span>
                  {r.prNumber && <Tag color="purple">{r.prNumber}</Tag>}
                </Space>
              )
            },
            { title: '策略结论', dataIndex: 'policyStatus', width: 95, render: statusTag },
            { title: '文件数', dataIndex: 'filesCount', width: 75 },
            { title: '摘要', dataIndex: 'summary', ellipsis: true },
            {
              title: '关联工单',
              width: 150,
              render: (_, r) =>
                r.ticketId ? (
                  <Button
                    type="link"
                    size="small"
                    style={{ padding: 0 }}
                    onClick={() => onOpenTicket?.(r.ticketId!)}
                  >
                    {r.ticketNo || r.ticketId}
                  </Button>
                ) : (
                  <Typography.Text type="secondary">-</Typography.Text>
                )
            }
          ]}
        />
      </Card>

      <Modal
        title={editingRepo ? `编辑 GitOps 绑定 · ${editingRepo.repoName}` : '新增 GitOps 仓库绑定'}
        open={repoModalOpen}
        onCancel={() => setRepoModalOpen(false)}
        onOk={() => void handleSaveRepo()}
        confirmLoading={savingRepo}
        width={620}
      >
        <Form form={repoForm} layout="vertical">
          <Form.Item label="仓库名称（owner/repo）" name="repoName" rules={[{ required: true, message: '请输入仓库名称' }]}>
            <Input placeholder="acme/db-migrations" />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item label="Git 平台" name="provider" style={{ width: 160 }}>
              <Select
                options={[
                  { value: 'github', label: 'GitHub' },
                  { value: 'gitlab', label: 'GitLab' }
                ]}
              />
            </Form.Item>
            <Form.Item label="目标分支" name="targetBranch" style={{ width: 160 }}>
              <Input placeholder="main" />
            </Form.Item>
            <Form.Item label="SQL 路径通配符" name="sqlPathGlob" style={{ flex: 1 }}>
              <Input placeholder="*.sql,migrations/*.sql" />
            </Form.Item>
          </Space>
          <Form.Item label="绑定目标数据源" name="assetId" rules={[{ required: true, message: '请选择目标数据源' }]}>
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
            <Form.Item label="目标库名（可选）" name="databaseName" style={{ flex: 1 }}>
              <Input placeholder="appdb" />
            </Form.Item>
            <Form.Item label="目标 Schema（可选）" name="schemaName" style={{ flex: 1 }}>
              <Input placeholder="public" />
            </Form.Item>
          </Space>
          <Form.Item
            label="Webhook 签名密钥（留空保留原值）"
            name="webhookSecret"
          >
            <Input.Password placeholder="用于校验 X-Hub-Signature-256 或 X-Gitlab-Token" />
          </Form.Item>
          <Form.Item
            label="PR 评论回写 Token（可选，留空保留原值）"
            name="commentApiToken"
          >
            <Input.Password placeholder="GitHub PAT 或 GitLab Private Token" />
          </Form.Item>
          <Space size={24}>
            <Form.Item label="合并目标分支自动发工单" name="autoCreateTicket" valuePropName="checked">
              <Switch />
            </Form.Item>
            <Form.Item label="启用" name="enabled" valuePropName="checked">
              <Switch />
            </Form.Item>
          </Space>
        </Form>
      </Modal>

      <Modal
        title={simRepo ? `模拟 GitOps 触发 · ${simRepo.repoName}` : '模拟 GitOps 触发'}
        open={simModalOpen}
        onCancel={() => setSimModalOpen(false)}
        onOk={() => void handleSimulate()}
        confirmLoading={simRunning}
        okText="执行流水线"
        width={640}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          <Space style={{ width: '100%' }} wrap>
            <Select
              value={simEventType}
              onChange={setSimEventType}
              style={{ width: 150 }}
              options={[
                { value: 'pull_request', label: 'PR 预检' },
                { value: 'merge', label: '合并触发发单' }
              ]}
            />
            <Input value={simBranch} onChange={(e) => setSimBranch(e.target.value)} style={{ width: 160 }} placeholder="分支名" />
            <Input value={simPrNumber} onChange={(e) => setSimPrNumber(e.target.value)} style={{ width: 100 }} placeholder="#PR" />
            <Space size={6}>
              <Switch checked={simAutoTicket} onChange={setSimAutoTicket} />
              <Typography.Text>自动提交审批工单</Typography.Text>
            </Space>
          </Space>
          <Input
            value={simFilePath}
            onChange={(e) => setSimFilePath(e.target.value)}
            placeholder="变更 SQL 文件路径"
          />
          <Input.TextArea
            rows={6}
            value={simSql}
            onChange={(e) => setSimSql(e.target.value)}
            placeholder="粘贴待检查 SQL 内容"
          />
        </Space>
      </Modal>
    </Space>
  );
};
