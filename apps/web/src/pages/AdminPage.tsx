import React, { useEffect, useState } from 'react';
import { useLocation, useNavigate } from 'react-router-dom';
import {
  Button,
  Card,
  Checkbox,
  Form,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Select,
  Space,
  Switch,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import { ApiOutlined, EditOutlined, ImportOutlined, PlusOutlined, SaveOutlined } from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type {
  AssetItem,
  EnvPolicyItem,
  ProjectItem,
  RoleItem,
  RolePermissionMatrix,
  SshCmdRule,
  UserItem
} from '../types/api';
import { EnvBadge } from '../components/EnvBadge';

const ALL_MENUS = [
  { label: 'SQL 工作台', value: 'workbench' },
  { label: '工单中心', value: 'tickets' },
  { label: '审批流编排', value: 'workflows' },
  { label: '健康巡检与慢 SQL', value: 'diagnostics' },
  { label: 'SSH / SFTP / 运维', value: 'ops' },
  { label: '审计与录屏回放', value: 'audit' },
  { label: '治理后台', value: 'admin' }
];

export const AdminPage: React.FC = () => {
  const location = useLocation();
  const navigate = useNavigate();
  const {
    assets: appAssets,
    projects: appProjects,
    refreshAssets,
    refreshProjects,
    refreshEnvPolicies,
    setImportModalOpen
  } = useApp();
  const { t } = useI18n();

  const [activeTab, setActiveTab] = useState<string>('users');
  const [users, setUsers] = useState<UserItem[]>([]);
  const [roles, setRoles] = useState<RoleItem[]>([]);
  const [projects, setProjects] = useState<ProjectItem[]>([]);
  const [assets, setAssets] = useState<AssetItem[]>([]);
  const [envPolicies, setEnvPolicies] = useState<EnvPolicyItem[]>([]);
  const [sshRules, setSshRules] = useState<SshCmdRule[]>([]);

  // Modals
  const [userModalOpen, setUserModalOpen] = useState(false);
  const [userForm] = Form.useForm();
  const [editingRole, setEditingRole] = useState<RoleItem | null>(null);
  const [projModalOpen, setProjModalOpen] = useState(false);
  const [projForm] = Form.useForm();
  const [assetModalOpen, setAssetModalOpen] = useState(false);
  const [editingAsset, setEditingAsset] = useState<AssetItem | null>(null);
  const [assetForm] = Form.useForm();
  const [ruleModalOpen, setRuleModalOpen] = useState(false);
  const [ruleForm] = Form.useForm();

  const loadAll = async () => {
    const [u, r, p, a, ep, sr] = await Promise.all([
      api.listUsers(),
      api.listRoles(),
      api.listProjects(),
      api.listAssets(),
      api.listEnvPolicies(),
      api.listSshCmdRules()
    ]);
    setUsers(u.items);
    setRoles(r.items);
    setProjects(p.items);
    setAssets(a.items);
    setEnvPolicies(ep.items);
    setSshRules(sr.items);
  };

  useEffect(() => {
    void loadAll();
  }, []);

  // Keep AdminPage lists synced when assets/projects change via ImportQuesailModal
  useEffect(() => {
    if (appAssets.length > 0) setAssets(appAssets);
  }, [appAssets]);

  useEffect(() => {
    if (appProjects.length > 0) setProjects(appProjects);
  }, [appProjects]);

  const openCreateAssetModal = () => {
    setEditingAsset(null);
    assetForm.resetFields();
    assetForm.setFieldsValue({
      projectId: projects[0]?.id,
      assetKind: 'database',
      driverKey: 'postgresql',
      envTier: 'test',
      port: 5432,
      recEnabled: -1
    });
    setAssetModalOpen(true);
  };

  const openEditAssetModal = (asset: AssetItem) => {
    setEditingAsset(asset);
    assetForm.resetFields();
    assetForm.setFieldsValue({
      projectId: asset.projectId,
      assetName: asset.assetName,
      assetKind: asset.assetKind,
      driverKey: asset.driverKey,
      envTier: asset.envTier,
      host: asset.host,
      port: asset.port,
      dbName: asset.dbName,
      username: asset.username,
      readOnly: asset.readOnly,
      recEnabled: asset.recEnabled
    });
    setAssetModalOpen(true);
  };

  // Support navigation state from QuickEntryBar or CatalogTreePane
  useEffect(() => {
    const state = location.state as { tab?: string; openCreateAsset?: boolean; editAssetId?: string } | null;
    if (!state) return;
    if (state.tab) {
      setActiveTab(state.tab);
    }
    if (state.openCreateAsset) {
      setActiveTab('assets');
      openCreateAssetModal();
      navigate('.', { replace: true, state: null });
    } else if (state.editAssetId) {
      const target = assets.find((a) => a.id === state.editAssetId) || appAssets.find((a) => a.id === state.editAssetId);
      if (target) {
        setActiveTab('assets');
        openEditAssetModal(target);
        navigate('.', { replace: true, state: null });
      }
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [location.state, assets, appAssets]);

  const saveRoleMatrix = async () => {
    if (!editingRole) return;
    await api.updateRole(editingRole.id, { roleName: editingRole.roleName, perms: editingRole.perms });
    message.success('四层 RBAC 权限矩阵已保存');
    setEditingRole(null);
    await loadAll();
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
      <Card size="small">
        <Typography.Title level={5} style={{ margin: 0 }}>
          {t('admin.title')}
        </Typography.Title>
      </Card>

      <Tabs
        activeKey={activeTab}
        onChange={setActiveTab}
        items={[
          {
            key: 'users',
            label: t('admin.tabUsers'),
            children: (
              <Card
                size="small"
                extra={
                  <Button type="primary" size="small" icon={<PlusOutlined />} onClick={() => setUserModalOpen(true)}>
                    新建用户
                  </Button>
                }
              >
                <Table
                  rowKey="id"
                  size="small"
                  dataSource={users}
                  columns={[
                    { title: '用户名', dataIndex: 'username' },
                    { title: '显示名称', dataIndex: 'displayName' },
                    { title: '认证源', dataIndex: 'authSource', render: (s: string) => <Tag>{s.toUpperCase()}</Tag> },
                    {
                      title: '角色',
                      dataIndex: 'roleNames',
                      render: (names?: string[]) => (names || []).map((n) => <Tag key={n} color="blue">{n}</Tag>)
                    },
                    {
                      title: '启用',
                      dataIndex: 'isActive',
                      render: (active: boolean, u) => (
                        <Switch
                          size="small"
                          checked={active}
                          onChange={async (checked) => {
                            await api.updateUser(u.id, { isActive: checked });
                            await loadAll();
                          }}
                        />
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'roles',
            label: t('admin.tabRoles'),
            children: (
              <Card
                size="small"
                extra={
                  <Button
                    type="primary"
                    size="small"
                    icon={<PlusOutlined />}
                    onClick={async () => {
                      const created = await api.createRole({
                        roleCode: `custom_${Date.now().toString().slice(-4)}`,
                        roleName: '自定义业务角色'
                      });
                      await loadAll();
                      setEditingRole(created);
                    }}
                  >
                    新建自定义角色
                  </Button>
                }
              >
                <Table
                  rowKey="id"
                  size="small"
                  dataSource={roles}
                  columns={[
                    { title: '角色标识', dataIndex: 'roleCode', render: (c: string) => <span className="qs-mono">{c}</span> },
                    { title: '角色名称', dataIndex: 'roleName' },
                    {
                      title: '类型',
                      dataIndex: 'isBuiltin',
                      render: (b: boolean) => <Tag color={b ? 'gold' : 'green'}>{b ? '内置' : '自定义'}</Tag>
                    },
                    {
                      title: '可访问菜单',
                      render: (_, r) => r.perms.menus.map((m) => <Tag key={m}>{m}</Tag>)
                    },
                    {
                      title: t('common.actions'),
                      render: (_, r) => (
                        <Button size="small" onClick={() => setEditingRole(JSON.parse(JSON.stringify(r)) as RoleItem)}>
                          配置四层权限矩阵
                        </Button>
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'projects',
            label: t('admin.tabProjects'),
            children: (
              <Card
                size="small"
                extra={
                  <Button type="primary" size="small" icon={<PlusOutlined />} onClick={() => setProjModalOpen(true)}>
                    新建项目空间
                  </Button>
                }
              >
                <Table
                  rowKey="id"
                  size="small"
                  dataSource={projects}
                  columns={[
                    { title: '项目代码', dataIndex: 'projCode', render: (c: string) => <span className="qs-mono">{c}</span> },
                    { title: '项目名称', dataIndex: 'projName' },
                    { title: '说明', dataIndex: 'remark' },
                    { title: '成员数', dataIndex: 'memberCount' }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'assets',
            label: t('admin.tabAssets'),
            children: (
              <Card
                size="small"
                extra={
                  <Space size={8}>
                    <Button size="small" icon={<ImportOutlined />} onClick={() => setImportModalOpen(true)}>
                      导入 Quesail 连接
                    </Button>
                    <Button type="primary" size="small" icon={<PlusOutlined />} onClick={openCreateAssetModal}>
                      新增资产
                    </Button>
                  </Space>
                }
              >
                <Table
                  rowKey="id"
                  size="small"
                  dataSource={assets}
                  columns={[
                    { title: '资产名称', dataIndex: 'assetName' },
                    { title: '类别 / 驱动', render: (_, a) => `${a.assetKind} / ${a.driverKey}` },
                    { title: '环境分级', dataIndex: 'envTier', render: (e) => <EnvBadge env={e} /> },
                    { title: '地址', render: (_, a) => <span className="qs-mono">{a.host}:{a.port}</span> },
                    {
                      title: 'SSH 录屏开关',
                      dataIndex: 'recEnabled',
                      render: (rec: -1 | 0 | 1, a) =>
                        a.assetKind === 'ssh' ? (
                          <Select
                            size="small"
                            style={{ width: 120 }}
                            value={rec}
                            onChange={async (val) => {
                              await api.updateAsset(a.id, { recEnabled: val });
                              await Promise.all([loadAll(), refreshAssets()]);
                              message.success('录屏策略已更新');
                            }}
                            options={[
                              { value: -1, label: '跟随环境策略' },
                              { value: 1, label: '强制开启' },
                              { value: 0, label: '关闭' }
                            ]}
                          />
                        ) : (
                          '-'
                        )
                    },
                    {
                      title: t('common.actions'),
                      render: (_, a) => (
                        <Space>
                          <Button
                            size="small"
                            icon={<EditOutlined />}
                            onClick={() => openEditAssetModal(a)}
                          >
                            {t('common.edit')}
                          </Button>
                          <Button
                            size="small"
                            icon={<ApiOutlined />}
                            onClick={async () => {
                              const res = await api.testAsset(a.id);
                              if (res.ok) {
                                message.success(`${a.assetName}: ${res.message}${res.latencyMs ? ` (${res.latencyMs}ms)` : ''}`);
                              } else {
                                message.warning(`${a.assetName}: ${res.message}`);
                              }
                            }}
                          >
                            {t('common.test')}
                          </Button>
                          <Popconfirm
                            title="确认删除该资产？"
                            onConfirm={async () => {
                              await api.deleteAsset(a.id);
                              await Promise.all([loadAll(), refreshAssets()]);
                            }}
                          >
                            <Button size="small" danger>
                              {t('common.delete')}
                            </Button>
                          </Popconfirm>
                        </Space>
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'env-policies',
            label: t('admin.tabEnvPolicies'),
            children: (
              <Card size="small">
                <Table
                  rowKey="envTier"
                  size="small"
                  pagination={false}
                  dataSource={envPolicies}
                  columns={[
                    { title: '环境分级', dataIndex: 'envTier', render: (e) => <EnvBadge env={e} /> },
                    {
                      title: '全局防呆水印',
                      dataIndex: 'watermarkOn',
                      render: (v: boolean, p) => (
                        <Switch
                          size="small"
                          checked={v}
                          onChange={(checked) =>
                            setEnvPolicies((prev) =>
                              prev.map((x) => (x.envTier === p.envTier ? { ...x, watermarkOn: checked } : x))
                            )
                          }
                        />
                      )
                    },
                    {
                      title: '强制工单变更',
                      dataIndex: 'requireTicket',
                      render: (v: boolean, p) => (
                        <Switch
                          size="small"
                          checked={v}
                          onChange={(checked) =>
                            setEnvPolicies((prev) =>
                              prev.map((x) => (x.envTier === p.envTier ? { ...x, requireTicket: checked } : x))
                            )
                          }
                        />
                      )
                    },
                    {
                      title: '允许直接 DDL',
                      dataIndex: 'allowDirectDdl',
                      render: (v: boolean, p) => (
                        <Switch
                          size="small"
                          checked={v}
                          onChange={(checked) =>
                            setEnvPolicies((prev) =>
                              prev.map((x) => (x.envTier === p.envTier ? { ...x, allowDirectDdl: checked } : x))
                            )
                          }
                        />
                      )
                    },
                    {
                      title: 'SSH 默认录屏',
                      dataIndex: 'sshRecDefault',
                      render: (v: boolean, p) => (
                        <Switch
                          size="small"
                          checked={v}
                          onChange={(checked) =>
                            setEnvPolicies((prev) =>
                              prev.map((x) => (x.envTier === p.envTier ? { ...x, sshRecDefault: checked } : x))
                            )
                          }
                        />
                      )
                    },
                    {
                      title: '直接导出上限',
                      dataIndex: 'exportRowCap',
                      render: (v: number, p) => (
                        <InputNumber
                          size="small"
                          value={v}
                          onChange={(val) =>
                            setEnvPolicies((prev) =>
                              prev.map((x) => (x.envTier === p.envTier ? { ...x, exportRowCap: val || 1000 } : x))
                            )
                          }
                        />
                      )
                    },
                    {
                      title: t('common.actions'),
                      render: (_, p) => (
                        <Button
                          size="small"
                          type="primary"
                          icon={<SaveOutlined />}
                          onClick={async () => {
                            await api.updateEnvPolicy(p);
                            await refreshEnvPolicies();
                            message.success(`${p.envTier.toUpperCase()} 环境策略已保存`);
                          }}
                        >
                          {t('common.save')}
                        </Button>
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'ssh-rules',
            label: t('admin.tabSshRules'),
            children: (
              <Card
                size="small"
                extra={
                  <Button type="primary" size="small" icon={<PlusOutlined />} onClick={() => setRuleModalOpen(true)}>
                    新增 SSH 高危拦截规则
                  </Button>
                }
              >
                <Table
                  rowKey="id"
                  size="small"
                  dataSource={sshRules}
                  columns={[
                    { title: '规则名称', dataIndex: 'ruleName' },
                    { title: 'RE2 正则表达式', dataIndex: 'pattern', render: (p: string) => <span className="qs-mono">{p}</span> },
                    { title: '适用环境', dataIndex: 'envTier', render: (e: string) => <Tag>{e}</Tag> },
                    {
                      title: '动作',
                      dataIndex: 'actionMode',
                      render: (m: string) => <Tag color={m === 'block' ? 'red' : m === 'confirm' ? 'orange' : 'blue'}>{m.toUpperCase()}</Tag>
                    },
                    {
                      title: '启用',
                      dataIndex: 'isEnabled',
                      render: (v: boolean, r) => (
                        <Switch
                          size="small"
                          checked={v}
                          onChange={async (checked) => {
                            await api.saveSshCmdRule({ ...r, isEnabled: checked });
                            await loadAll();
                          }}
                        />
                      )
                    }
                  ]}
                />
              </Card>
            )
          }
        ]}
      />

      {/* 4-Layer RBAC Matrix Builder Modal */}
      <Modal
        title={editingRole ? `四层 RBAC 权限矩阵配置 · ${editingRole.roleName}` : ''}
        width={760}
        open={Boolean(editingRole)}
        onCancel={() => setEditingRole(null)}
        onOk={saveRoleMatrix}
      >
        {editingRole && (
          <Space direction="vertical" style={{ width: '100%' }} size={14}>
            <Card size="small" title="第 1 层：菜单与管理权">
              <Checkbox.Group
                options={ALL_MENUS}
                value={editingRole.perms.menus}
                onChange={(vals) =>
                  setEditingRole({
                    ...editingRole,
                    perms: { ...editingRole.perms, menus: vals as string[] }
                  })
                }
              />
            </Card>

            <Card size="small" title="第 2 层：资产范围通配规则 (Project / Asset / DB / Table)">
              {editingRole.perms.assetScopes.map((sc, idx) => (
                <Space key={idx} style={{ marginBottom: 6 }}>
                  <Input
                    addonBefore="Project"
                    size="small"
                    value={sc.projectId}
                    onChange={(e) => {
                      const next = [...editingRole.perms.assetScopes];
                      next[idx] = { ...sc, projectId: e.target.value };
                      setEditingRole({ ...editingRole, perms: { ...editingRole.perms, assetScopes: next } });
                    }}
                  />
                  <Input
                    addonBefore="Asset"
                    size="small"
                    value={sc.assetPattern}
                    onChange={(e) => {
                      const next = [...editingRole.perms.assetScopes];
                      next[idx] = { ...sc, assetPattern: e.target.value };
                      setEditingRole({ ...editingRole, perms: { ...editingRole.perms, assetScopes: next } });
                    }}
                  />
                  <Input
                    addonBefore="Table"
                    size="small"
                    value={sc.tablePattern}
                    onChange={(e) => {
                      const next = [...editingRole.perms.assetScopes];
                      next[idx] = { ...sc, tablePattern: e.target.value };
                      setEditingRole({ ...editingRole, perms: { ...editingRole.perms, assetScopes: next } });
                    }}
                  />
                </Space>
              ))}
            </Card>

            <Card size="small" title="第 3 层：操作能力权">
              <Space wrap size={16}>
                {(
                  [
                    ['canQuery', '只读查询'],
                    ['canExport', '结果导出'],
                    ['canSubmitTicket', '提交工单'],
                    ['canExecuteTicket', '执行工单'],
                    ['canUseSsh', 'Web SSH 终端'],
                    ['canSftpRead', 'SFTP 下载'],
                    ['canSftpWrite', 'SFTP 上传/修改'],
                    ['canServerOps', '服务器运维探测'],
                    ['canKillSession', '终止阻塞会话']
                  ] as Array<[keyof RolePermissionMatrix['capabilities'], string]>
                ).map(([capKey, label]) => (
                  <Checkbox
                    key={capKey}
                    checked={Boolean(editingRole.perms.capabilities[capKey])}
                    onChange={(e) =>
                      setEditingRole({
                        ...editingRole,
                        perms: {
                          ...editingRole.perms,
                          capabilities: {
                            ...editingRole.perms.capabilities,
                            [capKey]: e.target.checked
                          }
                        }
                      })
                    }
                  >
                    {label}
                  </Checkbox>
                ))}
              </Space>
            </Card>

            <Card size="small" title="第 4 层：动态数据脱敏规则">
              <Space direction="vertical" style={{ width: '100%' }}>
                {editingRole.perms.maskingRules.map((mr, i) => (
                  <Space key={i}>
                    <Input
                      size="small"
                      addonBefore="列通配"
                      value={mr.fieldPattern}
                      onChange={(e) => {
                        const next = [...editingRole.perms.maskingRules];
                        next[i] = { ...mr, fieldPattern: e.target.value };
                        setEditingRole({ ...editingRole, perms: { ...editingRole.perms, maskingRules: next } });
                      }}
                    />
                    <Select
                      size="small"
                      value={mr.strategy}
                      style={{ width: 150 }}
                      onChange={(val) => {
                        const next = [...editingRole.perms.maskingRules];
                        next[i] = { ...mr, strategy: val };
                        setEditingRole({ ...editingRole, perms: { ...editingRole.perms, maskingRules: next } });
                      }}
                      options={[
                        { value: 'phone', label: '手机号掩码' },
                        { value: 'id_card', label: '身份证掩码' },
                        { value: 'email', label: '邮箱掩码' },
                        { value: 'bank_card', label: '银行卡掩码' },
                        { value: 'secret', label: '密钥隐藏' },
                        { value: 'full_mask', label: '全掩码' }
                      ]}
                    />
                  </Space>
                ))}
                <Button
                  size="small"
                  icon={<PlusOutlined />}
                  onClick={() =>
                    setEditingRole({
                      ...editingRole,
                      perms: {
                        ...editingRole.perms,
                        maskingRules: [
                          ...editingRole.perms.maskingRules,
                          { fieldPattern: '*secret*', strategy: 'secret' }
                        ]
                      }
                    })
                  }
                >
                  添加脱敏规则
                </Button>
              </Space>
            </Card>
          </Space>
        )}
      </Modal>

      {/* Create User Modal */}
      <Modal
        title="新建平台用户"
        open={userModalOpen}
        onCancel={() => setUserModalOpen(false)}
        onOk={async () => {
          const vals = await userForm.validateFields();
          await api.createUser(vals);
          userForm.resetFields();
          setUserModalOpen(false);
          await loadAll();
        }}
      >
        <Form form={userForm} layout="vertical">
          <Form.Item name="username" label="用户名" rules={[{ required: true }]}>
            <Input />
          </Form.Item>
          <Form.Item name="displayName" label="显示名称" rules={[{ required: true }]}>
            <Input />
          </Form.Item>
          <Form.Item name="authSource" label="认证方式" initialValue="local">
            <Select options={[{ value: 'local', label: 'Local' }, { value: 'ldap', label: 'LDAP' }, { value: 'oidc', label: 'OIDC' }]} />
          </Form.Item>
          <Form.Item name="password" label="初始密码">
            <Input.Password />
          </Form.Item>
        </Form>
      </Modal>

      {/* Create Project Modal */}
      <Modal
        title="新建项目空间"
        open={projModalOpen}
        onCancel={() => setProjModalOpen(false)}
        onOk={async () => {
          const vals = await projForm.validateFields();
          await api.createProject(vals);
          projForm.resetFields();
          setProjModalOpen(false);
          await Promise.all([loadAll(), refreshProjects()]);
        }}
      >
        <Form form={projForm} layout="vertical">
          <Form.Item name="projCode" label="项目标识" rules={[{ required: true }]}>
            <Input placeholder="payments-core" />
          </Form.Item>
          <Form.Item name="projName" label="项目名称" rules={[{ required: true }]}>
            <Input />
          </Form.Item>
          <Form.Item name="remark" label="备注说明">
            <Input.TextArea rows={2} />
          </Form.Item>
        </Form>
      </Modal>

      {/* Create / Edit Asset Modal */}
      <Modal
        title={
          editingAsset
            ? `编辑连接 / 填写密码 · ${editingAsset.assetName}`
            : '新增资产（凭据将由 AES-256-GCM 加密落盘）'
        }
        open={assetModalOpen}
        onCancel={() => {
          setAssetModalOpen(false);
          setEditingAsset(null);
        }}
        onOk={async () => {
          const vals = await assetForm.validateFields();
          if (editingAsset) {
            await api.updateAsset(editingAsset.id, vals);
            message.success(`已更新资产 ${vals.assetName || editingAsset.assetName}`);
          } else {
            await api.createAsset(vals);
            message.success(`已新增资产 ${vals.assetName}`);
          }
          assetForm.resetFields();
          setAssetModalOpen(false);
          setEditingAsset(null);
          await Promise.all([loadAll(), refreshAssets()]);
        }}
      >
        <Form
          form={assetForm}
          layout="vertical"
          initialValues={{ assetKind: 'database', driverKey: 'postgresql', envTier: 'test', port: 5432, recEnabled: -1 }}
        >
          <Form.Item name="projectId" label="所属项目分组">
            <Select
              allowClear
              placeholder="选择项目分组"
              options={projects.map((p) => ({ value: p.id, label: p.projName }))}
            />
          </Form.Item>
          <Form.Item name="assetName" label="资产名称" rules={[{ required: true }]}>
            <Input />
          </Form.Item>
          <Space style={{ width: '100%' }}>
            <Form.Item name="assetKind" label="类别" style={{ width: 150 }}>
              <Select options={[{ value: 'database', label: 'Database' }, { value: 'ssh', label: 'SSH Host' }]} />
            </Form.Item>
            <Form.Item name="driverKey" label="驱动类型" style={{ width: 150 }}>
              <Select
                options={[
                  { value: 'postgresql', label: 'PostgreSQL' },
                  { value: 'mysql', label: 'MySQL' },
                  { value: 'oracle', label: 'Oracle' },
                  { value: 'sqlite', label: 'SQLite' },
                  { value: 'ssh', label: 'SSH' }
                ]}
              />
            </Form.Item>
            <Form.Item name="envTier" label="环境分级" style={{ width: 140 }}>
              <Select
                options={[
                  { value: 'dev', label: '开发 (Dev)' },
                  { value: 'test', label: '测试 (Test)' },
                  { value: 'staging', label: '预发 (Staging)' },
                  { value: 'prod', label: '生产 (Prod)' }
                ]}
              />
            </Form.Item>
          </Space>
          <Space style={{ width: '100%' }}>
            <Form.Item name="host" label="主机地址" rules={[{ required: true }]} style={{ width: 280 }}>
              <Input />
            </Form.Item>
            <Form.Item name="port" label="端口" style={{ width: 140 }}>
              <InputNumber style={{ width: '100%' }} />
            </Form.Item>
          </Space>
          <Space style={{ width: '100%' }}>
            <Form.Item name="dbName" label="默认数据库 / 文件路径" style={{ width: 210 }}>
              <Input placeholder="postgres / app.db" />
            </Form.Item>
            <Form.Item name="username" label="用户名" style={{ width: 210 }}>
              <Input />
            </Form.Item>
          </Space>
          <Form.Item
            name="password"
            label={editingAsset ? '新密码（留空则保持原密码不变）' : '密码（AES-256-GCM 加密存储）'}
          >
            <Input.Password placeholder={editingAsset ? '留空不修改' : '输入连接密码'} />
          </Form.Item>
          <Form.Item name="recEnabled" label="SSH 录屏覆盖设置">
            <Select
              options={[
                { value: -1, label: '跟随环境策略默认值' },
                { value: 1, label: '强制开启录屏' },
                { value: 0, label: '关闭录屏' }
              ]}
            />
          </Form.Item>
        </Form>
      </Modal>

      {/* Create SSH Rule Modal */}
      <Modal
        title="新增 SSH 高危命令拦截规则"
        open={ruleModalOpen}
        onCancel={() => setRuleModalOpen(false)}
        onOk={async () => {
          const vals = await ruleForm.validateFields();
          await api.saveSshCmdRule({ ...vals, isEnabled: true });
          ruleForm.resetFields();
          setRuleModalOpen(false);
          await loadAll();
        }}
      >
        <Form form={ruleForm} layout="vertical" initialValues={{ envTier: 'prod', actionMode: 'confirm' }}>
          <Form.Item name="ruleName" label="规则名称" rules={[{ required: true }]}>
            <Input />
          </Form.Item>
          <Form.Item name="pattern" label="RE2 正则表达式" rules={[{ required: true }]}>
            <Input className="qs-mono" placeholder="iptables\s+-F" />
          </Form.Item>
          <Space>
            <Form.Item name="envTier" label="适用环境" style={{ width: 180 }}>
              <Select
                options={[
                  { value: '*', label: '全部环境 (*)' },
                  { value: 'prod', label: '生产 (prod)' },
                  { value: 'test', label: '测试 (test)' },
                  { value: 'dev', label: '开发 (dev)' }
                ]}
              />
            </Form.Item>
            <Form.Item name="actionMode" label="触发动作" style={{ width: 180 }}>
              <Select
                options={[
                  { value: 'block', label: '强制阻断 (block)' },
                  { value: 'confirm', label: '二次确认 (confirm)' },
                  { value: 'warn', label: '仅警告 (warn)' }
                ]}
              />
            </Form.Item>
          </Space>
          <Form.Item name="remark" label="提示说明">
            <Input />
          </Form.Item>
        </Form>
      </Modal>
    </div>
  );
};
