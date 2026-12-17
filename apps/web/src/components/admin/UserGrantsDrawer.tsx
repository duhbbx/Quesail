import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  AutoComplete,
  Button,
  Card,
  Drawer,
  Form,
  Input,
  Popconfirm,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { DeleteOutlined, PlusOutlined, ReloadOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, EnvTier, UserAssetGrant, UserItem } from '../../types/api';
import { DbDriverIcon } from '../DbDriverIcon';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';

interface UserGrantsDrawerProps {
  user: UserItem | null;
  assets: AssetItem[];
  onClose: () => void;
}

export const UserGrantsDrawer: React.FC<UserGrantsDrawerProps> = ({ user, assets, onClose }) => {
  const { themeSpec } = useApp();
  const [grants, setGrants] = useState<UserAssetGrant[]>([]);
  const [loading, setLoading] = useState(false);
  const [saving, setSaving] = useState(false);
  const [schemaLoading, setSchemaLoading] = useState(false);
  const [dbChoices, setDbChoices] = useState<string[]>([]);
  const [schemaChoices, setSchemaChoices] = useState<string[]>([]);
  const [form] = Form.useForm<{
    assetId: string;
    databaseName: string;
    schemaName: string;
    accessMode: 'read' | 'write' | 'ddl';
    expireHours: number;
    remark?: string;
  }>();

  const selectedAssetId = Form.useWatch('assetId', form);
  const selectedDbName = Form.useWatch('databaseName', form);
  const selectedAccessMode = Form.useWatch('accessMode', form);
  const selectedAssetObj = assets.find((a) => a.id === selectedAssetId);
  const isDevSelectedAsset = selectedAssetObj?.envTier === 'dev';

  const loadGrants = useCallback(async () => {
    if (!user) return;
    setLoading(true);
    try {
      const res = await api.listUserGrants(user.id);
      setGrants(res.items);
    } catch (err) {
      showErrorModal({ key: `user-grants-load:${user.id}`, title: '加载用户数据库授权失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [user]);

  useEffect(() => {
    if (user) {
      form.resetFields();
      form.setFieldsValue({
        databaseName: '*',
        schemaName: '*',
        accessMode: 'read',
        expireHours: 0
      });
      setDbChoices([]);
      setSchemaChoices([]);
      void loadGrants();
    } else {
      setGrants([]);
    }
  }, [user, form, loadGrants]);

  useEffect(() => {
    if (selectedAssetObj && selectedAssetObj.envTier !== 'dev' && selectedAccessMode === 'ddl') {
      form.setFieldsValue({ accessMode: 'write' });
      message.info('非开发环境资产不可授予 DDL 权限，已自动切换为读写变更');
    }
  }, [selectedAssetObj, selectedAccessMode, form]);

  useEffect(() => {
    if (!selectedAssetId) {
      setDbChoices([]);
      setSchemaChoices([]);
      return;
    }
    const asset = assets.find((a) => a.id === selectedAssetId);
    if (!asset || asset.assetKind !== 'database') {
      setDbChoices([]);
      setSchemaChoices([]);
      return;
    }
    let cancelled = false;
    setSchemaLoading(true);
    const dbParam = selectedDbName && selectedDbName !== '*' ? selectedDbName : asset.dbName;
    void api
      .getWorkbenchSchema(selectedAssetId, dbParam)
      .then((res) => {
        if (cancelled) return;
        const dbs = new Set<string>(res.databases || []);
        if (asset.dbName) dbs.add(asset.dbName);
        setDbChoices(Array.from(dbs).filter(Boolean));
        const schs = new Set<string>(res.schemas || []);
        (res.tables || []).forEach((t) => {
          if (t.schema) schs.add(t.schema);
        });
        setSchemaChoices(Array.from(schs).filter(Boolean));
      })
      .catch(() => {
        if (!cancelled) {
          setDbChoices(asset.dbName ? [asset.dbName] : []);
          setSchemaChoices([]);
        }
      })
      .finally(() => {
        if (!cancelled) setSchemaLoading(false);
      });
    return () => {
      cancelled = true;
    };
  }, [selectedAssetId, selectedDbName, assets]);

  const handleAddGrant = async () => {
    if (!user) return;
    let vals: {
      assetId: string;
      databaseName: string;
      schemaName: string;
      accessMode: 'read' | 'write' | 'ddl';
      expireHours: number;
      remark?: string;
    };
    try {
      vals = await form.validateFields();
    } catch {
      return;
    }
    setSaving(true);
    try {
      await api.createUserGrant(user.id, {
        assetId: vals.assetId,
        databaseName: vals.databaseName?.trim() || '*',
        schemaName: vals.schemaName?.trim() || '*',
        accessMode: vals.accessMode,
        expireHours: vals.expireHours || 0,
        remark: vals.remark?.trim() || undefined
      });
      message.success('已分配数据库 / Schema 访问权限');
      form.setFieldsValue({ remark: '' });
      await loadGrants();
    } catch (err) {
      showErrorModal({ key: `user-grant-save:${user.id}`, title: '分配数据库 / Schema 权限失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  return (
    <Drawer
      title={
        <Space size={8}>
          <SafetyCertificateOutlined style={{ color: themeSpec.colors.accentText }} />
          <span>
            分配数据库 / Schema 权限 · {user?.displayName || user?.username || ''}
          </span>
        </Space>
      }
      open={Boolean(user)}
      width={860}
      onClose={onClose}
      extra={
        <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadGrants()}>
          刷新
        </Button>
      }
    >
      <Space direction="vertical" style={{ width: '100%' }} size={14}>
        <Alert
          type="info"
          showIcon
          message="细粒度库与 Schema 授权隔离"
          description="用户仅可在工作台和导航树中看到管理员显式分配的连接、数据库（Database）与 Schema；普通用户无法自行添加、查看全量资产或删除已分配权限。"
        />

        <Card size="small" title="新增数据库 / Schema 授权">
          <Form form={form} layout="vertical">
            <Space style={{ width: '100%' }} size={12} wrap align="start">
              <Form.Item
                name="assetId"
                label="目标资产"
                rules={[{ required: true, message: '请选择数据源或主机资产' }]}
                style={{ width: 260 }}
              >
                <Select
                  showSearch
                  optionFilterProp="label"
                  placeholder="选择连接资产"
                  options={assets.map((a) => ({
                    value: a.id,
                    label: `[${a.envTier.toUpperCase()}] ${a.assetName} (${a.driverKey})`
                  }))}
                />
              </Form.Item>

              <Form.Item
                name="databaseName"
                label="数据库 (Database)"
                extra="* 表示该连接下全部库"
                style={{ width: 180 }}
              >
                <AutoComplete
                  placeholder="* 或输入库名"
                  options={[
                    { value: '*', label: '*（全部数据库）' },
                    ...dbChoices.map((d) => ({ value: d, label: d }))
                  ]}
                />
              </Form.Item>

              <Form.Item
                name="schemaName"
                label="Schema"
                extra="* 表示全部 Schema"
                style={{ width: 180 }}
              >
                <AutoComplete
                  placeholder="* 或输入 Schema"
                  options={[
                    { value: '*', label: '*（全部 Schema）' },
                    ...schemaChoices.map((s) => ({ value: s, label: s }))
                  ]}
                />
              </Form.Item>

              <Form.Item name="accessMode" label="权限级别" style={{ width: 185 }}>
                <Select
                  options={[
                    { value: 'read', label: '只读查询' },
                    { value: 'write', label: '读写变更' },
                    {
                      value: 'ddl',
                      label: '结构变更 DDL (仅开发)',
                      disabled: Boolean(selectedAssetObj && !isDevSelectedAsset)
                    }
                  ]}
                />
              </Form.Item>

              <Form.Item name="expireHours" label="有效期" style={{ width: 140 }}>
                <Select
                  options={[
                    { value: 0, label: '长期有效' },
                    { value: 24, label: '24 小时' },
                    { value: 72, label: '3 天' },
                    { value: 168, label: '7 天' },
                    { value: 720, label: '30 天' }
                  ]}
                />
              </Form.Item>

              <Form.Item name="remark" label="备注说明" style={{ width: 220 }}>
                <Input placeholder="可选备注（如审批依据）" />
              </Form.Item>

              <Form.Item label=" ">
                <Button
                  type="primary"
                  icon={<PlusOutlined />}
                  loading={saving || schemaLoading}
                  onClick={() => void handleAddGrant()}
                >
                  分配权限
                </Button>
              </Form.Item>
            </Space>
          </Form>
        </Card>

        <Card size="small" title={`已分配授权列表（${grants.length}）`}>
          <Table<UserAssetGrant>
            rowKey="id"
            size="small"
            loading={loading}
            dataSource={grants}
            pagination={{ pageSize: 10 }}
            scroll={{ x: 'max-content' }}
            columns={[
              {
                title: '数据源 / 主机',
                render: (_, g) => (
                  <Space size={6}>
                    <DbDriverIcon driverKey={g.driverKey} size={14} />
                    <span>{g.assetName || g.assetId}</span>
                    {g.envTier && <EnvBadge env={g.envTier as EnvTier} />}
                  </Space>
                )
              },
              {
                title: '数据库 (Database)',
                dataIndex: 'databaseName',
                render: (v: string) =>
                  v === '*' ? <Tag color="blue">全部 (*)</Tag> : <span className="qs-mono">{v}</span>
              },
              {
                title: 'Schema',
                dataIndex: 'schemaName',
                render: (v: string) =>
                  v === '*' ? <Tag color="blue">全部 (*)</Tag> : <span className="qs-mono">{v}</span>
              },
              {
                title: '权限',
                dataIndex: 'accessMode',
                render: (m: string) =>
                  m === 'ddl' ? (
                    <Tag color="purple">结构变更 DDL</Tag>
                  ) : m === 'write' ? (
                    <Tag color="orange">读写</Tag>
                  ) : (
                    <Tag color="green">只读</Tag>
                  )
              },
              {
                title: '有效期',
                dataIndex: 'expireMs',
                render: (ms: number) => {
                  if (!ms || ms === 0) return <Tag>长期有效</Tag>;
                  const expired = ms <= Date.now();
                  return (
                    <Tag color={expired ? 'red' : 'cyan'}>
                      {expired ? '已过期 · ' : ''}
                      {new Date(ms).toLocaleString()}
                    </Tag>
                  );
                }
              },
              {
                title: '备注',
                dataIndex: 'remark',
                ellipsis: true,
                render: (r?: string) => r || <Typography.Text type="secondary">-</Typography.Text>
              },
              {
                title: '操作',
                width: 90,
                render: (_, g) => (
                  <Popconfirm
                    title="确认收回该用户对此数据库 / Schema 的访问权限？"
                    okText="收回"
                    cancelText="取消"
                    onConfirm={async () => {
                      if (!user) return;
                      await api.deleteUserGrant(user.id, g.id);
                      message.success('已收回该条库权限');
                      await loadGrants();
                    }}
                  >
                    <Button size="small" danger icon={<DeleteOutlined />}>
                      收回
                    </Button>
                  </Popconfirm>
                )
              }
            ]}
          />
        </Card>
      </Space>
    </Drawer>
  );
};
