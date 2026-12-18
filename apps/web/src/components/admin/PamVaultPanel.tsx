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
  KeyOutlined,
  PlusOutlined,
  ReloadOutlined,
  SyncOutlined
} from '@ant-design/icons';
import { ApiError, api } from '../../api/client';
import { showErrorModal } from '../ErrorDialog';
import { MfaStepUpModal } from '../MfaStepUpModal';
import type { AssetItem, PamRotationLog, PamRotationPolicy } from '../../types/api';

interface PamVaultPanelProps {
  assets: AssetItem[];
}

export const PamVaultPanel: React.FC<PamVaultPanelProps> = ({ assets }) => {
  const [policies, setPolicies] = useState<PamRotationPolicy[]>([]);
  const [logs, setLogs] = useState<PamRotationLog[]>([]);
  const [loading, setLoading] = useState(false);
  const [rotatingId, setRotatingId] = useState<string>('');

  const [modalOpen, setModalOpen] = useState(false);
  const [editingPolicy, setEditingPolicy] = useState<PamRotationPolicy | null>(null);
  const [saving, setSaving] = useState(false);
  const [form] = Form.useForm();

  const [mfaModalState, setMfaModalState] = useState<{
    open: boolean;
    policyId?: string;
  }>({ open: false });

  const loadData = useCallback(async () => {
    setLoading(true);
    try {
      const [polRes, logRes] = await Promise.all([api.listPamPolicies(), api.listPamLogs(undefined, 50)]);
      setPolicies(polRes.items || []);
      setLogs(logRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'pam-load', title: '加载 PAM 凭据轮换策略失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  const openCreateModal = () => {
    setEditingPolicy(null);
    const first = assets[0];
    form.setFieldsValue({
      assetId: first?.id || '',
      accountName: first?.username || '',
      rotationDays: 30,
      passwordLength: 20,
      kickSessions: true,
      enabled: true
    });
    setModalOpen(true);
  };

  const openEditModal = (p: PamRotationPolicy) => {
    setEditingPolicy(p);
    form.setFieldsValue({
      assetId: p.assetId,
      accountName: p.accountName,
      rotationDays: p.rotationDays,
      passwordLength: p.passwordLength,
      kickSessions: p.kickSessions,
      enabled: p.enabled
    });
    setModalOpen(true);
  };

  const handleSave = async () => {
    try {
      const vals = await form.validateFields();
      setSaving(true);
      await api.savePamPolicy({
        id: editingPolicy?.id,
        ...vals
      });
      message.success('已保存 PAM 改密轮换策略');
      setModalOpen(false);
      await loadData();
    } catch (err) {
      if (err && typeof err === 'object' && 'errorFields' in err) return;
      showErrorModal({ key: 'pam-save', title: '保存 PAM 策略失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handleDelete = async (policyId: string) => {
    try {
      await api.deletePamPolicy(policyId);
      message.success('已删除 PAM 策略');
      await loadData();
    } catch (err) {
      showErrorModal({ key: 'pam-del', title: '删除 PAM 策略失败', error: err });
    }
  };

  const handleRotateNow = async (policyId: string) => {
    setRotatingId(policyId);
    try {
      const res = await api.rotatePamPolicyNow(policyId);
      message.success(
        `已完成改密并验证可用（强断旧 SSH 会话 ${res.log?.kickedSessions ?? 0} 个），平台密文已加密更新`
      );
      await loadData();
    } catch (err) {
      if (err instanceof ApiError && err.status === 403 && err.code === 'mfa_required') {
        setMfaModalState({ open: true, policyId });
        return;
      }
      showErrorModal({ key: `pam-rotate:${policyId}`, title: 'PAM 密码轮换失败', error: err });
      await loadData();
    } finally {
      setRotatingId('');
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Alert
        type="info"
        showIcon
        message="PAM 特权账号托管与自动改密轮换"
        description="轮换时使用加密随机数生成新密码，先在目标数据库/主机改密并通过新凭据连通性验证，再加密写入托管库；若验证失败则保留原凭据不覆盖。所有审计与日志均不记录明文密码。"
      />

      <Card
        size="small"
        title={
          <Space size={6}>
            <KeyOutlined />
            <span>特权账号轮换策略 ({policies.length})</span>
          </Space>
        }
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadData()}>
              刷新
            </Button>
            <Button size="small" type="primary" icon={<PlusOutlined />} onClick={openCreateModal}>
              新建轮换策略
            </Button>
          </Space>
        }
      >
        <Table<PamRotationPolicy>
          rowKey="id"
          size="small"
          loading={loading}
          pagination={false}
          scroll={{ x: 'max-content' }}
          dataSource={policies}
          columns={[
            {
              title: '目标资产',
              render: (_, p) => (
                <Space size={6}>
                  <span>{p.assetName || p.assetId}</span>
                  {p.driverKey && <Tag>{p.driverKey}</Tag>}
                  {p.envTier && <Tag color={p.envTier === 'prod' ? 'red' : 'blue'}>{p.envTier}</Tag>}
                </Space>
              )
            },
            { title: '轮换账号', dataIndex: 'accountName', render: (v: string) => <span className="qs-mono">{v}</span> },
            {
              title: '周期 / 强度',
              render: (_, p) => `${p.rotationDays} 天 · ${p.passwordLength} 位`
            },
            {
              title: '强断旧会话',
              dataIndex: 'kickSessions',
              render: (v: boolean) => <Tag color={v ? 'orange' : 'default'}>{v ? '踢出旧会话' : '保留'}</Tag>
            },
            {
              title: '上次结果',
              render: (_, p) =>
                p.lastStatus ? (
                  <Space size={4}>
                    <Tag color={p.lastStatus === 'succeeded' ? 'green' : 'red'}>
                      {p.lastStatus === 'succeeded' ? '成功' : '失败'}
                    </Tag>
                    {p.lastRotatedMs > 0 && (
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                        {new Date(p.lastRotatedMs).toLocaleString()}
                      </Typography.Text>
                    )}
                  </Space>
                ) : (
                  <Typography.Text type="secondary">尚未轮换</Typography.Text>
                )
            },
            {
              title: '下次到期',
              dataIndex: 'nextDueMs',
              render: (ms: number) => (ms > 0 ? new Date(ms).toLocaleDateString() : '-')
            },
            {
              title: '操作',
              width: 240,
              render: (_, p) => (
                <Space size={4}>
                  <Button
                    size="small"
                    type="primary"
                    icon={<SyncOutlined spin={rotatingId === p.id} />}
                    loading={rotatingId === p.id}
                    onClick={() => void handleRotateNow(p.id)}
                  >
                    立即轮换
                  </Button>
                  <Button size="small" onClick={() => openEditModal(p)}>
                    编辑
                  </Button>
                  <Popconfirm title="确认删除该轮换策略?" onConfirm={() => void handleDelete(p.id)}>
                    <Button size="small" danger icon={<DeleteOutlined />} />
                  </Popconfirm>
                </Space>
              )
            }
          ]}
        />
      </Card>

      <Card size="small" title={`PAM 改密轮换不可变审计历史 (${logs.length})`}>
        <Table<PamRotationLog>
          rowKey="id"
          size="small"
          loading={loading}
          pagination={{ pageSize: 10 }}
          scroll={{ x: 'max-content' }}
          dataSource={logs}
          columns={[
            {
              title: '时间',
              dataIndex: 'rotatedMs',
              width: 165,
              render: (ms: number) => new Date(ms).toLocaleString()
            },
            { title: '资产', render: (_, l) => l.assetName || l.assetId, width: 170 },
            { title: '账号', dataIndex: 'accountName', width: 130, render: (v: string) => <span className="qs-mono">{v}</span> },
            {
              title: '结果',
              dataIndex: 'status',
              width: 85,
              render: (st: string) => <Tag color={st === 'succeeded' ? 'green' : 'red'}>{st}</Tag>
            },
            {
              title: '新密验活',
              dataIndex: 'verified',
              width: 90,
              render: (ok: boolean) => <Tag color={ok ? 'green' : 'default'}>{ok ? '已验活' : '未通过'}</Tag>
            },
            { title: '踢出会话', dataIndex: 'kickedSessions', width: 85 },
            { title: '触发人', dataIndex: 'triggeredBy', width: 120 },
            { title: '摘要', dataIndex: 'message', ellipsis: true }
          ]}
        />
      </Card>

      <Modal
        title={editingPolicy ? '编辑 PAM 轮换策略' : '新增 PAM 自动改密策略'}
        open={modalOpen}
        onCancel={() => setModalOpen(false)}
        onOk={() => void handleSave()}
        confirmLoading={saving}
        width={540}
      >
        <Form form={form} layout="vertical">
          <Form.Item label="托管资产" name="assetId" rules={[{ required: true, message: '请选择目标资产' }]}>
            <Select
              showSearch
              optionFilterProp="label"
              onChange={(aid) => {
                const found = assets.find((a) => a.id === aid);
                if (found?.username && !editingPolicy) {
                  form.setFieldValue('accountName', found.username);
                }
              }}
              options={assets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey} / ${a.envTier})`
              }))}
            />
          </Form.Item>
          <Form.Item label="目标账号名称" name="accountName" rules={[{ required: true, message: '请输入待轮换账号' }]}>
            <Input placeholder="postgres / root / app_rw" />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item label="轮换周期（天）" name="rotationDays" style={{ flex: 1 }}>
              <InputNumber min={1} max={365} style={{ width: '100%' }} />
            </Form.Item>
            <Form.Item label="密码长度" name="passwordLength" style={{ flex: 1 }}>
              <InputNumber min={16} max={64} style={{ width: '100%' }} />
            </Form.Item>
          </Space>
          <Space size={24}>
            <Form.Item label="轮换后强断旧 SSH 会话" name="kickSessions" valuePropName="checked">
              <Switch />
            </Form.Item>
            <Form.Item label="启用自动调度轮换" name="enabled" valuePropName="checked">
              <Switch />
            </Form.Item>
          </Space>
        </Form>
      </Modal>

      <MfaStepUpModal
        open={mfaModalState.open}
        opLabel="PAM 特权账号改密轮换"
        onCancel={() => setMfaModalState({ open: false })}
        onSuccess={() => {
          const targetId = mfaModalState.policyId;
          setMfaModalState({ open: false });
          if (targetId) {
            void handleRotateNow(targetId);
          }
        }}
      />
    </Space>
  );
};
