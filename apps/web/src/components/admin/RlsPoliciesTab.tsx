import React, { useEffect, useState } from 'react';
import { Alert, Button, Card, Input, Space, Switch, Table, Tag, Typography, message } from 'antd';
import { DeleteOutlined, PlayCircleOutlined, PlusOutlined, SaveOutlined } from '@ant-design/icons';
import { enterpriseApi, type RLSPolicy } from '../../api/enterpriseSuiteClient';
import { showErrorModal } from '../ErrorDialog';

export const RlsPoliciesTab: React.FC = () => {
  const [items, setItems] = useState<RLSPolicy[]>([]);
  const [canEdit, setCanEdit] = useState(false);
  const [saving, setSaving] = useState(false);
  const [sampleSql, setSampleSql] = useState('SELECT id, amount FROM orders WHERE status = \'PAID\';');
  const [preview, setPreview] = useState<{ rewrittenSql: string; appliedRules?: string[] } | null>(null);

  useEffect(() => {
    void enterpriseApi.getRLSPolicies().then((res) => {
      setItems(res.items || []);
      setCanEdit(Boolean(res.canEdit));
    });
  }, []);

  const addRule = () => {
    setItems((prev) => [
      ...prev,
      {
        id: `rls-${Date.now()}`,
        name: '租户隔离示例',
        enabled: true,
        tableName: 'orders',
        roles: ['analyst'],
        predicate: 'tenant_id = {{user.id}}'
      }
    ]);
  };

  const handleSave = async () => {
    setSaving(true);
    try {
      const res = await enterpriseApi.saveRLSPolicies(items);
      setItems(res.items || []);
      message.success('行级权限策略 (RLS) 已保存并即时生效');
    } catch (err) {
      showErrorModal({ key: 'rls-save', title: '保存 RLS 策略失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handlePreview = async () => {
    try {
      const res = await enterpriseApi.previewRLSRewrite({ sql: sampleSql, policies: items, asRole: 'analyst' });
      setPreview(res);
    } catch (err) {
      showErrorModal({ key: 'rls-prev', title: '预览改写失败', error: err });
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Alert
        type="info"
        showIcon
        message="行级权限控制 (RLS) 会在 SQL 入口自动为非超级管理员的 SELECT/WITH 查询注入过滤谓词，支持变量 {{user.id}} / {{user.username}} / {{user.email}}。"
      />
      <Card
        size="small"
        title="RLS 隔离规则列表"
        extra={
          canEdit && (
            <Space size={6}>
              <Button size="small" icon={<PlusOutlined />} onClick={addRule}>新增规则</Button>
              <Button size="small" type="primary" icon={<SaveOutlined />} loading={saving} onClick={() => void handleSave()}>
                保存策略
              </Button>
            </Space>
          )
        }
      >
        <Table<RLSPolicy>
          size="small"
          rowKey="id"
          pagination={false}
          dataSource={items}
          columns={[
            {
              title: '启用',
              width: 64,
              render: (_, r) => (
                <Switch
                  size="small"
                  checked={r.enabled}
                  disabled={!canEdit}
                  onChange={(v) => setItems((p) => p.map((x) => (x.id === r.id ? { ...x, enabled: v } : x)))}
                />
              )
            },
            {
              title: '规则名',
              render: (_, r) => (
                <Input size="small" value={r.name} disabled={!canEdit} onChange={(e) => setItems((p) => p.map((x) => (x.id === r.id ? { ...x, name: e.target.value } : x)))} />
              )
            },
            {
              title: '目标表',
              width: 140,
              render: (_, r) => (
                <Input size="small" className="qs-mono" value={r.tableName} disabled={!canEdit} onChange={(e) => setItems((p) => p.map((x) => (x.id === r.id ? { ...x, tableName: e.target.value } : x)))} />
              )
            },
            {
              title: '过滤谓词 (WHERE)',
              render: (_, r) => (
                <Input size="small" className="qs-mono" value={r.predicate} disabled={!canEdit} onChange={(e) => setItems((p) => p.map((x) => (x.id === r.id ? { ...x, predicate: e.target.value } : x)))} />
              )
            },
            {
              title: '操作',
              width: 60,
              render: (_, r) =>
                canEdit ? (
                  <Button size="small" type="text" danger icon={<DeleteOutlined />} onClick={() => setItems((p) => p.filter((x) => x.id !== r.id))} />
                ) : null
            }
          ]}
        />
      </Card>
      <Card
        size="small"
        title="SQL 注入改写预览沙箱"
        extra={
          <Button size="small" type="primary" icon={<PlayCircleOutlined />} onClick={() => void handlePreview()}>
            模拟改写
          </Button>
        }
      >
        <Space direction="vertical" size={8} style={{ width: '100%' }}>
          <Input.TextArea rows={2} className="qs-mono" value={sampleSql} onChange={(e) => setSampleSql(e.target.value)} />
          {preview && (
            <Space direction="vertical" size={4} style={{ width: '100%' }}>
              <Space wrap>
                <Typography.Text type="secondary" style={{ fontSize: 12 }}>命中规则：</Typography.Text>
                {(preview.appliedRules || []).length > 0
                  ? preview.appliedRules!.map((name) => <Tag key={name} color="green">{name}</Tag>)
                  : <Tag>未命中</Tag>}
              </Space>
              <pre className="qs-mono" style={{ margin: 0, padding: 8, borderRadius: 6, background: 'var(--qs-bgSubtle)', fontSize: 12, whiteSpace: 'pre-wrap' }}>
                {preview.rewrittenSql}
              </pre>
            </Space>
          )}
        </Space>
      </Card>
    </Space>
  );
};
