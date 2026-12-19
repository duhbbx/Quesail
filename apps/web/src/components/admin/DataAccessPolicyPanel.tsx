import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Form,
  Input,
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
import { DeleteOutlined, EditOutlined, LockOutlined, PlusOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import type { AssetItem, DataAccessPolicy, RoleItem, UserItem } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';
import { RlsPoliciesTab } from './RlsPoliciesTab';

interface DataAccessPolicyPanelProps {
  assets?: AssetItem[];
  roles?: RoleItem[];
  users?: UserItem[];
}

export const DataAccessPolicyPanel: React.FC<DataAccessPolicyPanelProps> = ({
  assets = [],
  roles = [],
  users = []
}) => {
  const [items, setItems] = useState<DataAccessPolicy[]>([]);
  const [loading, setLoading] = useState(false);
  const [modalOpen, setModalOpen] = useState(false);
  const [saving, setSaving] = useState(false);

  const [editingId, setEditingId] = useState<string | undefined>(undefined);
  const [name, setName] = useState('');
  const [assetId, setAssetId] = useState<string>('');
  const [databaseName, setDatabaseName] = useState('');
  const [schemaName, setSchemaName] = useState('');
  const [tableName, setTableName] = useState('');
  const [subjectType, setSubjectType] = useState<'role' | 'user'>('role');
  const [subjectId, setSubjectId] = useState('');
  const [deniedColumns, setDeniedColumns] = useState<string[]>([]);
  const [rowFilterExpr, setRowFilterExpr] = useState('');
  const [enabled, setEnabled] = useState(true);

  const loadPolicies = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listDataAccessPolicies();
      setItems(res.items);
    } catch (err) {
      showErrorModal({ key: 'dap-load', title: '加载行列级访问控制策略失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadPolicies();
  }, [loadPolicies]);

  const openCreate = () => {
    setEditingId(undefined);
    setName('');
    setAssetId('');
    setDatabaseName('');
    setSchemaName('');
    setTableName('');
    setSubjectType('role');
    setSubjectId(roles[0]?.roleCode || '');
    setDeniedColumns([]);
    setRowFilterExpr('');
    setEnabled(true);
    setModalOpen(true);
  };

  const openEdit = (row: DataAccessPolicy) => {
    setEditingId(row.id);
    setName(row.name);
    setAssetId(row.assetId || '');
    setDatabaseName(row.databaseName || '');
    setSchemaName(row.schemaName || '');
    setTableName(row.tableName || '');
    setSubjectType(row.subjectType === 'user' ? 'user' : 'role');
    setSubjectId(row.subjectId);
    setDeniedColumns(Array.isArray(row.deniedColumns) ? row.deniedColumns : []);
    setRowFilterExpr(row.rowFilterExpr || '');
    setEnabled(row.enabled);
    setModalOpen(true);
  };

  const handleSave = async () => {
    if (!name.trim() || !subjectId.trim()) {
      message.error('请填写策略名称并选择授权主体');
      return;
    }
    setSaving(true);
    try {
      await api.saveDataAccessPolicy({
        id: editingId,
        name: name.trim(),
        assetId: assetId || undefined,
        databaseName: databaseName.trim() || undefined,
        schemaName: schemaName.trim() || undefined,
        tableName: tableName.trim() || undefined,
        subjectType,
        subjectId: subjectId.trim(),
        deniedColumns,
        rowFilterExpr: rowFilterExpr.trim() || undefined,
        enabled
      });
      setModalOpen(false);
      message.success('行列级访问控制策略已保存');
      await loadPolicies();
    } catch (err) {
      showErrorModal({ key: 'dap-save', title: '保存行列级策略失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const dbAssets = assets.filter((a) => a.assetKind === 'database');
  const assetMap = new Map(dbAssets.map((a) => [a.id, a]));

  return (
    <Card
      size="small"
      title={
        <Space size={8}>
          <LockOutlined />
          <span>行级与列级细粒度访问控制 (RLS / CLS)</span>
        </Space>
      }
      extra={
        <Button type="primary" icon={<PlusOutlined />} onClick={openCreate}>
          新建访问策略
        </Button>
      }
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Alert
          type="info"
          showIcon
          message="列级控制 (CLS) 会在查询和表浏览结果中自动拦截禁止访问列（替换为 [DENIED]）；行级过滤 (RLS) 会在表数据浏览时自动下推 WHERE 谓词，支持 {{username}} / {{userId}} / {{email}} 动态变量。"
        />

        <Table
          rowKey="id"
          size="small"
          loading={loading}
          dataSource={items}
          pagination={{ pageSize: 10 }}
          columns={[
            { title: '策略名称', dataIndex: 'name', width: 170 },
            {
              title: '作用主体',
              width: 150,
              render: (_, r) => (
                <Space size={4}>
                  <Tag color={r.subjectType === 'user' ? 'blue' : 'purple'}>
                    {r.subjectType === 'user' ? '用户' : '角色'}
                  </Tag>
                  <span className="qs-mono">{r.subjectId}</span>
                </Space>
              )
            },
            {
              title: '作用域 (资产/库/Schema/表)',
              render: (_, r) => {
                const aName = r.assetId ? assetMap.get(r.assetId)?.assetName || r.assetId : '全部资产';
                const scope = [r.databaseName || '*', r.schemaName || '*', r.tableName || '*'].join('.');
                return (
                  <Space size={4} wrap>
                    <Tag>{aName}</Tag>
                    <span className="qs-mono" style={{ fontSize: 12 }}>
                      {scope}
                    </span>
                  </Space>
                );
              }
            },
            {
              title: '禁访列 (CLS)',
              dataIndex: 'deniedColumns',
              render: (cols: string[]) =>
                Array.isArray(cols) && cols.length > 0 ? (
                  <Space wrap size={4}>
                    {cols.map((c) => (
                      <Tag color="red" key={c}>
                        {c}
                      </Tag>
                    ))}
                  </Space>
                ) : (
                  <Typography.Text type="secondary">-</Typography.Text>
                )
            },
            {
              title: '行级过滤条件 (RLS)',
              dataIndex: 'rowFilterExpr',
              render: (expr?: string) =>
                expr ? <Tag color="gold" className="qs-mono">{expr}</Tag> : <Typography.Text type="secondary">-</Typography.Text>
            },
            {
              title: '状态',
              dataIndex: 'enabled',
              width: 80,
              render: (v: boolean) => <Tag color={v ? 'green' : 'default'}>{v ? '启用' : '停用'}</Tag>
            },
            {
              title: '操作',
              width: 140,
              render: (_, r) => (
                <Space size={4}>
                  <Button size="small" icon={<EditOutlined />} onClick={() => openEdit(r)}>
                    编辑
                  </Button>
                  <Popconfirm
                    title="确认删除该访问控制策略？"
                    onConfirm={async () => {
                      await api.deleteDataAccessPolicy(r.id);
                      message.success('已删除策略');
                      await loadPolicies();
                    }}
                  >
                    <Button size="small" danger icon={<DeleteOutlined />} />
                  </Popconfirm>
                </Space>
              )
            }
          ]}
        />
      </Space>

      <Modal
        title={editingId ? '编辑行列级访问策略' : '新建行列级访问策略'}
        width={640}
        open={modalOpen}
        confirmLoading={saving}
        onCancel={() => setModalOpen(false)}
        onOk={() => void handleSave()}
        okText="保存策略"
      >
        <Form layout="vertical" size="small">
          <Row gutter={12}>
            <Col span={14}>
              <Form.Item label="策略名称" required>
                <Input placeholder="例如：研发只读隐藏薪资列" value={name} onChange={(e) => setName(e.target.value)} />
              </Form.Item>
            </Col>
            <Col span={10}>
              <Form.Item label="启用状态">
                <Switch checked={enabled} onChange={setEnabled} />
              </Form.Item>
            </Col>
          </Row>

          <Row gutter={12}>
            <Col span={8}>
              <Form.Item label="主体类型" required>
                <Select
                  value={subjectType}
                  onChange={(v) => {
                    setSubjectType(v);
                    setSubjectId('');
                  }}
                  options={[
                    { value: 'role', label: '角色 (Role)' },
                    { value: 'user', label: '用户 (User)' }
                  ]}
                />
              </Form.Item>
            </Col>
            <Col span={16}>
              <Form.Item label={subjectType === 'role' ? '目标角色' : '目标用户'} required>
                {subjectType === 'role' && roles.length > 0 ? (
                  <Select
                    showSearch
                    placeholder="选择角色"
                    value={subjectId || undefined}
                    onChange={setSubjectId}
                    options={roles.map((r) => ({ value: r.roleCode, label: `${r.roleName} (${r.roleCode})` }))}
                  />
                ) : subjectType === 'user' && users.length > 0 ? (
                  <Select
                    showSearch
                    placeholder="选择用户"
                    value={subjectId || undefined}
                    onChange={setSubjectId}
                    options={users.map((u) => ({ value: u.username, label: `${u.displayName} (${u.username})` }))}
                  />
                ) : (
                  <Input placeholder="输入角色 Code 或用户名" value={subjectId} onChange={(e) => setSubjectId(e.target.value)} />
                )}
              </Form.Item>
            </Col>
          </Row>

          <Row gutter={12}>
            <Col span={12}>
              <Form.Item label="目标数据库资产 (留空表示全部)">
                <AssetSelect
                  assets={dbAssets}
                  allowClear
                  showEnv={false}
                  placeholder="全部资产"
                  value={assetId || undefined}
                  onChange={(v) => setAssetId(v || '')}
                />
              </Form.Item>
            </Col>
            <Col span={12}>
              <Form.Item label="数据库名 (可选)">
                <Input placeholder="如 hrdb" value={databaseName} onChange={(e) => setDatabaseName(e.target.value)} />
              </Form.Item>
            </Col>
          </Row>

          <Row gutter={12}>
            <Col span={12}>
              <Form.Item label="Schema (可选)">
                <Input placeholder="如 public" value={schemaName} onChange={(e) => setSchemaName(e.target.value)} />
              </Form.Item>
            </Col>
            <Col span={12}>
              <Form.Item label="表名 (可选)">
                <Input placeholder="如 employees" value={tableName} onChange={(e) => setTableName(e.target.value)} />
              </Form.Item>
            </Col>
          </Row>

          <Form.Item label="禁止访问的敏感列名 (CLS，回车添加多个)">
            <Select
              mode="tags"
              tokenSeparators={[',', ' ']}
              placeholder="例如：salary, id_card, phone"
              value={deniedColumns}
              onChange={setDeniedColumns}
            />
          </Form.Item>

          <Form.Item
            label={
              <Space size={6}>
                <span>行级过滤 WHERE 条件 (RLS)</span>
                {['{{username}}', '{{userId}}', '{{email}}'].map((v) => (
                  <Tag
                    key={v}
                    style={{ cursor: 'pointer' }}
                    onClick={() => setRowFilterExpr((prev) => `${prev}${prev ? ' ' : ''}${v}`)}
                  >
                    + {v}
                  </Tag>
                ))}
              </Space>
            }
          >
            <Input
              className="qs-mono"
              placeholder="例如：owner_user = '{{username}}'"
              value={rowFilterExpr}
              onChange={(e) => setRowFilterExpr(e.target.value)}
            />
          </Form.Item>
        </Form>
      </Modal>
      <div style={{ marginTop: 16 }}>
        <RlsPoliciesTab />
      </div>
    </Card>
  );
};
