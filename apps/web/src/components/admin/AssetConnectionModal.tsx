import React, { useEffect, useMemo, useRef, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Checkbox,
  Form,
  Input,
  InputNumber,
  Modal,
  Segmented,
  Select,
  Space,
  Switch,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ApiOutlined,
  CheckCircleOutlined,
  CloseCircleOutlined,
  SearchOutlined,
  SwapOutlined,
  UploadOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetDiagnosticResult, AssetItem, ProjectItem } from '../../types/api';
import {
  CONNECTION_CATEGORIES,
  CONNECTION_DRIVERS,
  getConnectionDriverSpec,
  type ConnectionCategoryKey,
  type ConnectionDriverSpec
} from '../../utils/connectionCatalog';
import { DbDriverIcon } from '../DbDriverIcon';
import { ExpiredPasswordModal } from '../workbench/ExpiredPasswordModal';
import { showErrorModal } from '../ErrorDialog';

export interface AssetConnectionModalProps {
  open: boolean;
  editingAsset: AssetItem | null;
  projects: ProjectItem[];
  onClose: () => void;
  onSaved: () => Promise<void> | void;
}

const OPTION_FIELD_KEYS = [
  'sslMode',
  'connectTimeout',
  'readTimeout',
  'mongoAuthDatabase',
  'kafkaSasl',
  'cassandraConsistency',
  'jdbcConnectionUrl',
  'jdbcDriverClass',
  'extraOptions',
  'notes'
] as const;

export const AssetConnectionModal: React.FC<AssetConnectionModalProps> = ({
  open,
  editingAsset,
  projects,
  onClose,
  onSaved
}) => {
  const { themeSpec } = useApp();
  const [form] = Form.useForm();

  const [selectedDriverKey, setSelectedDriverKey] = useState<string>('postgresql');
  const [category, setCategory] = useState<ConnectionCategoryKey>('all');
  const [driverSearch, setDriverSearch] = useState('');
  const [pickerExpanded, setPickerExpanded] = useState(true);
  const [activeTab, setActiveTab] = useState<'general' | 'advanced' | 'governance'>('general');

  const [sshAuthMode, setSshAuthMode] = useState<'password' | 'private_key' | 'both'>('password');
  const [sshKeyFileName, setSshKeyFileName] = useState('');
  const sshKeyFileInputRef = useRef<HTMLInputElement | null>(null);

  const [saving, setSaving] = useState(false);
  const [testing, setTesting] = useState(false);
  const [testResult, setTestResult] = useState<AssetDiagnosticResult | null>(null);
  const [expiredPwdOpen, setExpiredPwdOpen] = useState(false);

  const spec = useMemo(
    () =>
      getConnectionDriverSpec(
        selectedDriverKey,
        editingAsset?.assetKind === 'rdp' || selectedDriverKey === 'rdp'
          ? 'rdp'
          : editingAsset?.assetKind === 'vnc' || selectedDriverKey === 'vnc'
          ? 'vnc'
          : editingAsset?.assetKind === 'ssh' || selectedDriverKey === 'ssh'
          ? 'ssh'
          : 'database'
      ),
    [selectedDriverKey, editingAsset?.assetKind]
  );

  useEffect(() => {
    if (!open) return;
    setTestResult(null);
    setDriverSearch('');
    setActiveTab('general');
    setSshKeyFileName('');
    form.resetFields();

    if (editingAsset) {
      const initSpec = getConnectionDriverSpec(editingAsset.driverKey, editingAsset.assetKind);
      setSelectedDriverKey(initSpec.key);
      setCategory('all');
      setPickerExpanded(false);
      setSshAuthMode('password');
      form.setFieldsValue({
        projectId: editingAsset.projectId,
        assetName: editingAsset.assetName,
        assetKind: editingAsset.assetKind,
        driverKey: editingAsset.driverKey,
        envTier: editingAsset.envTier,
        host: initSpec.mode === 'file' ? 'local' : editingAsset.host,
        port: initSpec.mode === 'file' ? 0 : editingAsset.port || initSpec.defaultPort,
        dbName: initSpec.mode === 'ssh' ? undefined : editingAsset.dbName,
        username: editingAsset.username,
        readOnly: Boolean(editingAsset.readOnly),
        recEnabled: editingAsset.recEnabled ?? -1,
        hideEndpoint: Boolean(editingAsset.hideEndpoint ?? editingAsset.endpointHidden),
        networkZoneId: editingAsset.networkZoneId || '',
        jumpProfileId: editingAsset.jumpProfileId || ''
      });
    } else {
      const defSpec = getConnectionDriverSpec('postgresql', 'database');
      setSelectedDriverKey(defSpec.key);
      setCategory('all');
      setPickerExpanded(true);
      setSshAuthMode('password');
      form.setFieldsValue({
        projectId: projects[0]?.id,
        assetKind: defSpec.assetKind,
        driverKey: defSpec.key,
        envTier: 'test',
        host: '127.0.0.1',
        port: defSpec.defaultPort,
        readOnly: false,
        recEnabled: -1,
        hideEndpoint: false
      });
    }
  }, [open, editingAsset, form, projects]);

  const categoryCounts = useMemo(() => {
    const counts: Record<ConnectionCategoryKey, number> = {
      all: CONNECTION_DRIVERS.length,
      relational: 0,
      domestic: 0,
      analytics: 0,
      lightweight: 0,
      document: 0,
      graph: 0,
      timeseries: 0,
      messaging: 0,
      configuration: 0,
      remote: 0
    };
    for (const d of CONNECTION_DRIVERS) {
      counts[d.category] += 1;
    }
    return counts;
  }, []);

  const filteredDrivers = useMemo(() => {
    const kw = driverSearch.trim().toLowerCase();
    return CONNECTION_DRIVERS.filter((d) => {
      if (category !== 'all' && d.category !== category) return false;
      if (!kw) return true;
      const haystack = `${d.label} ${d.key} ${d.badge} ${d.defaultPort || ''} ${d.keywords.join(' ')}`.toLowerCase();
      return haystack.includes(kw);
    });
  }, [category, driverSearch]);

  const handleSelectDriver = (nextSpec: ConnectionDriverSpec) => {
    const prevSpec = spec;
    const curPort = form.getFieldValue('port') as number | undefined;
    const curHost = String(form.getFieldValue('host') || '').trim();

    setSelectedDriverKey(nextSpec.key);

    const patch: Record<string, unknown> = {
      driverKey: nextSpec.key,
      assetKind: nextSpec.assetKind
    };
    if (nextSpec.mode === 'file') {
      patch.host = 'local';
      patch.port = 0;
    } else {
      if (prevSpec.mode === 'file' && (curHost === '' || curHost === 'local')) {
        patch.host = '127.0.0.1';
      } else if (!curHost) {
        patch.host = '127.0.0.1';
      }
      if (!curPort || curPort === 0 || curPort === prevSpec.defaultPort) {
        patch.port = nextSpec.defaultPort;
      }
    }
    if (nextSpec.mode === 'ssh') {
      patch.dbName = undefined;
    }
    form.setFieldsValue(patch);
  };

  const readSshKeyFile = async (file: File) => {
    if (file.size > 256 * 1024) {
      showErrorModal({
        key: 'ssh-key-too-large',
        title: '私钥文件过大',
        error: '请选择大小不超过 256 KB 的 OpenSSH / PEM 私钥文件'
      });
      return;
    }
    try {
      const content = await file.text();
      form.setFieldValue('privateKey', content);
      setSshKeyFileName(file.name);
      message.success(`已读取私钥文件 ${file.name}`);
    } catch (err) {
      showErrorModal({
        key: 'ssh-key-read-failed',
        title: '读取本地私钥文件失败',
        error: err
      });
    }
  };

  const handleSshKeyFileSelected = async (e: React.ChangeEvent<HTMLInputElement>) => {
    const file = e.target.files?.[0];
    e.target.value = '';
    if (!file) return;
    await readSshKeyFile(file);
  };

  const handleSave = async () => {
    try {
      await form.validateFields();
    } catch {
      setActiveTab('general');
      return;
    }

    const raw = form.getFieldsValue(true) as Record<string, unknown>;
    const payload: Record<string, unknown> = { ...raw };
    const options: Record<string, string> = {};

    for (const k of OPTION_FIELD_KEYS) {
      const formKey = `opt_${k}`;
      const val = payload[formKey];
      delete payload[formKey];
      if (val !== undefined && val !== null) {
        const strVal = String(val).trim();
        if (strVal !== '') {
          options[k] = strVal;
        }
      }
    }

    payload.driverKey = spec.key;
    payload.assetKind = spec.assetKind;
    if (spec.mode === 'file') {
      payload.host = 'local';
      payload.port = 0;
    } else if (spec.mode === 'ssh') {
      delete payload.dbName;
      if (!payload.port || Number(payload.port) <= 0) {
        payload.port = 22;
      }
    }
    if (Object.keys(options).length > 0) {
      payload.options = options;
    }

    setSaving(true);
    try {
      if (editingAsset) {
        await api.updateAsset(editingAsset.id, payload);
        message.success(`已更新连接 ${String(payload.assetName || editingAsset.assetName)}`);
      } else {
        await api.createAsset(payload);
        message.success(`已新增连接 ${String(payload.assetName || '')}`);
      }
      form.resetFields();
      setSshKeyFileName('');
      onClose();
      await onSaved();
    } catch (err) {
      showErrorModal({
        key: `admin-save-asset:${editingAsset?.id || 'create'}`,
        title: editingAsset ? '更新连接配置失败' : '新增连接失败',
        error: err,
        asset: editingAsset
      });
    } finally {
      setSaving(false);
    }
  };

  const handleTestExisting = async () => {
    if (!editingAsset) return;
    setTesting(true);
    setTestResult(null);
    try {
      const res = await api.testAsset(editingAsset.id);
      setTestResult(res);
      if (res.ok) {
        message.success(`连接测试通过 (${res.latencyMs ?? res.connLatencyMs ?? 0}ms)`);
      } else {
        message.warning(res.message || '连接测试未通过');
      }
    } catch (err) {
      showErrorModal({
        key: `admin-test-asset:${editingAsset.id}`,
        title: `测试连接失败 · ${editingAsset.assetName}`,
        error: err,
        asset: editingAsset
      });
    } finally {
      setTesting(false);
    }
  };

  const sectionCardStyle: React.CSSProperties = {
    borderColor: themeSpec.colors.borderSubtle,
    background: themeSpec.colors.bgSurface,
    marginBottom: 12
  };

  const tabItems = [
    {
      key: 'general',
      label: '常规连接',
      forceRender: true,
      children: (
        <div>
          <Card size="small" title="基础信息" style={sectionCardStyle}>
            <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: '0 12px' }}>
              <Form.Item name="assetName" label="连接名称" rules={[{ required: true, message: '请输入连接名称' }]}>
                <Input placeholder={`如 prod-${spec.key}`} />
              </Form.Item>
              <Form.Item name="projectId" label="所属项目分组">
                <Select
                  allowClear
                  placeholder="选择项目分组"
                  options={projects.map((p) => ({ value: p.id, label: p.projName }))}
                />
              </Form.Item>
            </div>
            <Form.Item name="envTier" label="环境分级" style={{ marginBottom: 0 }}>
              <Segmented
                block
                options={[
                  { value: 'dev', label: '开发 (Dev)' },
                  { value: 'test', label: '测试 (Test)' },
                  { value: 'staging', label: '预发 (Staging)' },
                  { value: 'prod', label: '生产 (Prod)' }
                ]}
              />
            </Form.Item>
          </Card>

          <Card size="small" title="连接目标" style={sectionCardStyle}>
            {spec.mode === 'file' ? (
              <>
                <Form.Item
                  name="dbName"
                  label={spec.dbLabel || '数据库文件路径'}
                  rules={[{ required: true, message: '请输入数据库文件路径' }]}
                  extra="本地文件型引擎无需主机与端口，路径基于服务端运行环境解析。"
                  style={{ marginBottom: 0 }}
                >
                  <Input placeholder={spec.dbPlaceholder} className="qs-mono" />
                </Form.Item>
                <Form.Item name="host" hidden>
                  <Input />
                </Form.Item>
                <Form.Item name="port" hidden>
                  <InputNumber />
                </Form.Item>
              </>
            ) : (
              <>
                <div style={{ display: 'grid', gridTemplateColumns: '1fr 140px', gap: '0 12px' }}>
                  <Form.Item name="host" label="主机地址" rules={[{ required: true, message: '请输入主机名或 IP' }]}>
                    <Input placeholder="127.0.0.1 / db.internal" className="qs-mono" />
                  </Form.Item>
                  <Form.Item name="port" label="端口">
                    <InputNumber min={1} max={65535} style={{ width: '100%' }} />
                  </Form.Item>
                </div>
                {spec.mode !== 'ssh' && spec.dbLabel && (
                  <Form.Item
                    name="dbName"
                    label={spec.dbLabel}
                    rules={spec.dbRequired ? [{ required: true, message: `请填写${spec.dbLabel}` }] : undefined}
                    style={{ marginBottom: 0 }}
                  >
                    <Input placeholder={spec.dbPlaceholder} />
                  </Form.Item>
                )}
              </>
            )}
          </Card>

          <Card size="small" title="身份认证" style={{ ...sectionCardStyle, marginBottom: 0 }}>
            {spec.mode === 'ssh' ? (
              <>
                <Form.Item name="username" label="用户名">
                  <Input placeholder={spec.usernamePlaceholder || 'root'} />
                </Form.Item>
                <Form.Item label="认证方式">
                  <Segmented
                    block
                    value={sshAuthMode}
                    onChange={(v) => setSshAuthMode(v as 'password' | 'private_key' | 'both')}
                    options={[
                      { label: '密码认证', value: 'password' },
                      { label: '私钥认证', value: 'private_key' },
                      { label: '密码 + 私钥', value: 'both' }
                    ]}
                  />
                </Form.Item>
                {editingAsset?.hasSecret && (
                  <Space direction="vertical" size={6} style={{ width: '100%', marginBottom: 12 }}>
                    <Alert
                      type="info"
                      showIcon
                      message="当前主机已保存加密凭据：留空密码或私钥将保留原有配置不变"
                    />
                    <Space size={16}>
                      <Form.Item name="clearPassword" valuePropName="checked" noStyle>
                        <Checkbox>清除已保存密码</Checkbox>
                      </Form.Item>
                      <Form.Item name="clearPrivateKey" valuePropName="checked" noStyle>
                        <Checkbox>清除已保存私钥</Checkbox>
                      </Form.Item>
                    </Space>
                  </Space>
                )}
                {(sshAuthMode === 'password' || sshAuthMode === 'both') && (
                  <Form.Item
                    name="password"
                    label={editingAsset ? '新密码（留空保持原密码）' : 'SSH 密码（AES-256-GCM 加密）'}
                  >
                    <Input.Password placeholder={editingAsset ? '留空不修改' : '输入 SSH 登录密码'} />
                  </Form.Item>
                )}
                {(sshAuthMode === 'private_key' || sshAuthMode === 'both') && (
                  <>
                    <Space wrap style={{ marginBottom: 8 }}>
                      <Button
                        size="small"
                        icon={<UploadOutlined />}
                        onClick={() => sshKeyFileInputRef.current?.click()}
                      >
                        选择本地私钥文件
                      </Button>
                      <Button
                        size="small"
                        onClick={() => {
                          form.setFieldValue('privateKey', '');
                          setSshKeyFileName('');
                        }}
                      >
                        清空私钥
                      </Button>
                      {sshKeyFileName && <Tag color="blue">{sshKeyFileName}</Tag>}
                    </Space>
                    <Form.Item
                      name="privateKey"
                      label="SSH 私钥（OpenSSH / PEM 格式）"
                      extra="支持 id_ed25519 / id_rsa / .pem 导入、拖拽文件或直接粘贴；macOS 文件框默认隐藏 .ssh，可按 ⌘+Shift+. 显示隐藏目录（或按 ⌘+Shift+G 输入 ~/.ssh），或在终端运行 pbcopy < ~/.ssh/id_ed25519 后粘贴。"
                    >
                      <Input.TextArea
                        rows={4}
                        className="qs-mono"
                        placeholder="粘贴 OpenSSH / PEM 私钥内容、将私钥文件拖拽至此，或点击上方「选择本地私钥文件」导入"
                        onDragOver={(e) => e.preventDefault()}
                        onDrop={(e) => {
                          e.preventDefault();
                          const f = e.dataTransfer?.files?.[0];
                          if (f) void readSshKeyFile(f);
                        }}
                      />
                    </Form.Item>
                    <Form.Item name="passphrase" label="私钥口令（Passphrase，未加密留空）" style={{ marginBottom: 0 }}>
                      <Input.Password placeholder="若私钥设置了口令请填写" />
                    </Form.Item>
                  </>
                )}
              </>
            ) : (
              <>
                {editingAsset?.hasSecret && (
                  <Space direction="vertical" size={6} style={{ width: '100%', marginBottom: 12 }}>
                    <Alert
                      type="info"
                      showIcon
                      message="当前连接已保存加密凭据，留空密码或 Token 将保留原有配置不变"
                    />
                    <Form.Item name="clearPassword" valuePropName="checked" noStyle>
                      <Checkbox>清除已保存密码（切换为无密码模式）</Checkbox>
                    </Form.Item>
                  </Space>
                )}
                {spec.showUsername === false && spec.showPassword === false && !spec.showToken ? (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    当前引擎默认使用本地文件或免密方式访问。
                  </Typography.Text>
                ) : (
                  <div
                    style={{
                      display: 'grid',
                      gridTemplateColumns:
                        spec.showUsername !== false && spec.showPassword !== false ? '1fr 1fr' : '1fr',
                      gap: '0 12px'
                    }}
                  >
                    {spec.showUsername !== false && (
                      <Form.Item name="username" label="用户名">
                        <Input placeholder={spec.usernamePlaceholder || '输入连接用户名'} />
                      </Form.Item>
                    )}
                    {spec.showPassword !== false && (
                      <Form.Item name="password" label={editingAsset ? '新密码（留空不改）' : '密码'}>
                        <Input.Password placeholder={editingAsset ? '留空保持原密码' : '输入连接密码'} />
                      </Form.Item>
                    )}
                  </div>
                )}
                {spec.showToken && (
                  <Form.Item name="token" label={spec.tokenLabel || 'Access Token'}>
                    <Input.Password placeholder={editingAsset ? '留空保持原 Token' : '输入访问令牌'} />
                  </Form.Item>
                )}
                {spec.supportsAuthSource && (
                  <Form.Item name="opt_mongoAuthDatabase" label="认证数据库 (authSource)" style={{ marginBottom: 0 }}>
                    <Input placeholder="admin（留空按默认数据库认证）" />
                  </Form.Item>
                )}
              </>
            )}
          </Card>
        </div>
      )
    },
    {
      key: 'advanced',
      label: '安全与高级',
      forceRender: true,
      children: (
        <div>
          {spec.mode === 'ssh' ? (
            <Card size="small" title="SSH 会话选项" style={sectionCardStyle}>
              <Form.Item name="recEnabled" label="SSH 录屏覆盖设置">
                <Select
                  options={[
                    { value: -1, label: '跟随环境策略默认值' },
                    { value: 1, label: '强制开启录屏' },
                    { value: 0, label: '关闭录屏' }
                  ]}
                />
              </Form.Item>
              <Form.Item name="opt_notes" label="主机备注" style={{ marginBottom: 0 }}>
                <Input.TextArea rows={3} placeholder="记录主机用途、负责人或注意事项" />
              </Form.Item>
            </Card>
          ) : (
            <>
              {(spec.supportsTls || spec.mode !== 'file') && (
                <Card size="small" title="传输安全与超时" style={sectionCardStyle}>
                  {spec.supportsTls && (
                    <Form.Item name="opt_sslMode" label="SSL / TLS 加密模式">
                      <Select
                        allowClear
                        placeholder="默认（由驱动决定）"
                        options={[
                          { value: 'disable', label: '禁用 (disable)' },
                          { value: 'prefer', label: '优先加密 (prefer)' },
                          { value: 'require', label: '强制加密 (require)' },
                          { value: 'verify-ca', label: '校验 CA 证书 (verify-ca)' },
                          { value: 'verify-full', label: '校验证书与主机名 (verify-full)' }
                        ]}
                      />
                    </Form.Item>
                  )}
                  <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: '0 12px' }}>
                    <Form.Item name="opt_connectTimeout" label="连接超时 (秒)" style={{ marginBottom: 0 }}>
                      <InputNumber min={1} max={600} style={{ width: '100%' }} placeholder="10" />
                    </Form.Item>
                    <Form.Item name="opt_readTimeout" label="查询读取超时 (秒)" style={{ marginBottom: 0 }}>
                      <InputNumber min={0} max={86400} style={{ width: '100%' }} placeholder="60" />
                    </Form.Item>
                  </div>
                </Card>
              )}

              {(spec.supportsKafkaSasl || spec.supportsCassandraConsistency || spec.supportsJdbcOverride) && (
                <Card size="small" title="驱动专有参数" style={sectionCardStyle}>
                  {spec.supportsKafkaSasl && (
                    <Form.Item name="opt_kafkaSasl" label="Kafka SASL 认证机制">
                      <Select
                        allowClear
                        placeholder="不使用 SASL"
                        options={[
                          { value: 'PLAIN', label: 'PLAIN' },
                          { value: 'SCRAM-SHA-256', label: 'SCRAM-SHA-256' },
                          { value: 'SCRAM-SHA-512', label: 'SCRAM-SHA-512' }
                        ]}
                      />
                    </Form.Item>
                  )}
                  {spec.supportsCassandraConsistency && (
                    <Form.Item name="opt_cassandraConsistency" label="Cassandra 一致性级别">
                      <Select
                        allowClear
                        placeholder="默认 (LOCAL_ONE)"
                        options={[
                          { value: 'ONE', label: 'ONE' },
                          { value: 'LOCAL_ONE', label: 'LOCAL_ONE' },
                          { value: 'QUORUM', label: 'QUORUM' },
                          { value: 'LOCAL_QUORUM', label: 'LOCAL_QUORUM' },
                          { value: 'ALL', label: 'ALL' }
                        ]}
                      />
                    </Form.Item>
                  )}
                  {spec.supportsJdbcOverride && (
                    <>
                      <Form.Item name="opt_jdbcConnectionUrl" label="自定义 JDBC URL 覆盖（可选）">
                        <Input placeholder="留空按主机与端口自动拼接" className="qs-mono" />
                      </Form.Item>
                      <Form.Item name="opt_jdbcDriverClass" label="自定义 JDBC 驱动类（可选）" style={{ marginBottom: 0 }}>
                        <Input placeholder="如 dm.jdbc.driver.DmDriver" className="qs-mono" />
                      </Form.Item>
                    </>
                  )}
                </Card>
              )}

              <Card size="small" title="附加选项与备注" style={{ ...sectionCardStyle, marginBottom: 0 }}>
                <Form.Item name="opt_extraOptions" label="附加连接参数（可选）">
                  <Input placeholder="如 key1=val1&key2=val2" className="qs-mono" />
                </Form.Item>
                <Form.Item name="opt_notes" label="连接备注" style={{ marginBottom: 0 }}>
                  <Input.TextArea rows={2} placeholder="记录集群角色、负责人或维护窗口说明" />
                </Form.Item>
              </Card>
            </>
          )}
        </div>
      )
    },
    {
      key: 'governance',
      label: '权限与治理',
      forceRender: true,
      children: (
        <Card size="small" title="访问控制与网络拓扑" style={{ ...sectionCardStyle, marginBottom: 0 }}>
          <Form.Item
            name="readOnly"
            label="只读保护模式"
            valuePropName="checked"
            extra="开启后仅允许只读查询，数据修改必须通过变更工单审批执行。"
          >
            <Switch />
          </Form.Item>
          <Form.Item
            name="hideEndpoint"
            label="对普通用户隐藏连接地址 Host / Port / 用户名"
            valuePropName="checked"
            extra="非管理员用户在工作台及资产列表中仅可见连接名称，看不到真实服务端点。"
          >
            <Switch />
          </Form.Item>
          <Form.Item name="networkZoneId" label="网络分区 ID（可选）">
            <Input placeholder="如 corp-vpc-a，留空直连" />
          </Form.Item>
          <Form.Item name="jumpProfileId" label="跳板配置 ID（可选）" style={{ marginBottom: 0 }}>
            <Input placeholder="可选关联跳板配置 ID" />
          </Form.Item>
        </Card>
      )
    }
  ];

  const showPicker = !editingAsset || pickerExpanded;

  return (
    <Modal
      width={showPicker ? 940 : 720}
      open={open}
      title={
        editingAsset
          ? `编辑连接 · ${editingAsset.assetName}`
          : '新建数据库连接 / 主机资产（凭据采用 AES-256-GCM 加密存储）'
      }
      onCancel={() => {
        if (saving) return;
        onClose();
      }}
      footer={
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 12 }}>
          <div>
            {editingAsset && (
              <Button icon={<ApiOutlined />} loading={testing} onClick={() => void handleTestExisting()}>
                测试连接
              </Button>
            )}
          </div>
          <Space>
            <Button disabled={saving} onClick={onClose}>
              取消
            </Button>
            <Button type="primary" loading={saving} onClick={() => void handleSave()}>
              {editingAsset ? '保存修改' : '创建连接'}
            </Button>
          </Space>
        </div>
      }
    >
      <input
        ref={sshKeyFileInputRef}
        type="file"
        style={{ display: 'none' }}
        onChange={(e) => void handleSshKeyFileSelected(e)}
      />

      <div style={{ display: 'flex', gap: 16, alignItems: 'flex-start' }}>
        {showPicker && (
          <div
            style={{
              width: 280,
              flexShrink: 0,
              border: `1px solid ${themeSpec.colors.borderSubtle}`,
              borderRadius: 8,
              background: themeSpec.colors.bgSubtle,
              padding: 10
            }}
          >
            <Input
              size="small"
              allowClear
              prefix={<SearchOutlined />}
              placeholder="搜索数据库、协议或别名"
              value={driverSearch}
              onChange={(e) => setDriverSearch(e.target.value)}
              style={{ marginBottom: 8 }}
            />
            <div style={{ display: 'flex', flexWrap: 'wrap', gap: 4, marginBottom: 8 }}>
              {CONNECTION_CATEGORIES.map((cat) => {
                const active = category === cat.key;
                return (
                  <Button
                    key={cat.key}
                    size="small"
                    type={active ? 'primary' : 'default'}
                    ghost={active}
                    style={{ fontSize: 11, height: 22, padding: '0 7px' }}
                    onClick={() => setCategory(cat.key)}
                  >
                    {cat.label} ({categoryCounts[cat.key]})
                  </Button>
                );
              })}
            </div>
            <div
              style={{
                maxHeight: 430,
                overflowY: 'auto',
                display: 'flex',
                flexDirection: 'column',
                gap: 4
              }}
            >
              {filteredDrivers.map((d) => {
                const active = d.key === spec.key;
                return (
                  <button
                    key={d.key}
                    type="button"
                    onClick={() => handleSelectDriver(d)}
                    style={{
                      display: 'flex',
                      alignItems: 'center',
                      gap: 8,
                      width: '100%',
                      textAlign: 'left',
                      padding: '6px 8px',
                      borderRadius: 6,
                      cursor: 'pointer',
                      border: `1px solid ${active ? themeSpec.colors.accentBorder : 'transparent'}`,
                      background: active ? themeSpec.colors.accentSoft : themeSpec.colors.bgSurface,
                      color: active ? themeSpec.colors.accentText : themeSpec.colors.textPrimary
                    }}
                  >
                    <DbDriverIcon driverKey={d.key} assetKind={d.assetKind} size={18} />
                    <div style={{ flex: 1, minWidth: 0 }}>
                      <div
                        style={{
                          fontSize: 12.5,
                          fontWeight: active ? 600 : 500,
                          overflow: 'hidden',
                          textOverflow: 'ellipsis',
                          whiteSpace: 'nowrap'
                        }}
                      >
                        {d.label}
                      </div>
                      <div style={{ fontSize: 11, color: themeSpec.colors.textMuted }}>
                        {d.badge} · {d.mode === 'file' ? '本地文件' : `端口 ${d.defaultPort}`}
                      </div>
                    </div>
                  </button>
                );
              })}
              {filteredDrivers.length === 0 && (
                <div style={{ padding: '24px 8px', textAlign: 'center', color: themeSpec.colors.textMuted, fontSize: 12 }}>
                  未找到匹配的驱动类型
                </div>
              )}
            </div>
          </div>
        )}

        <div style={{ flex: 1, minWidth: 0 }}>
          <div
            style={{
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'space-between',
              gap: 10,
              padding: '8px 12px',
              marginBottom: 8,
              borderRadius: 8,
              border: `1px solid ${themeSpec.colors.borderSubtle}`,
              background: themeSpec.colors.bgSubtle
            }}
          >
            <Space size={10} style={{ minWidth: 0 }}>
              <DbDriverIcon driverKey={spec.key} assetKind={spec.assetKind} size={22} />
              <div style={{ minWidth: 0 }}>
                <Space size={6}>
                  <Typography.Text strong>{spec.label}</Typography.Text>
                  <Tag style={{ margin: 0, fontSize: 11 }}>{spec.badge}</Tag>
                  <Tag style={{ margin: 0, fontSize: 11 }}>
                    {spec.mode === 'file' ? '文件引擎' : `默认端口 ${spec.defaultPort}`}
                  </Tag>
                </Space>
                {spec.hint && (
                  <div style={{ fontSize: 11.5, color: themeSpec.colors.textSecondary, marginTop: 2 }}>
                    {spec.hint}
                  </div>
                )}
              </div>
            </Space>
            {editingAsset && (
              <Space size={6}>
                {editingAsset.assetKind === 'database' && (
                  <Button size="small" onClick={() => setExpiredPwdOpen(true)}>修改过期密码</Button>
                )}
                <Button size="small" icon={<SwapOutlined />} onClick={() => setPickerExpanded((v) => !v)}>
                  {pickerExpanded ? '收起列表' : '切换驱动类型'}
                </Button>
              </Space>
            )}
          </div>

          {testResult && (
            <Alert
              style={{ marginBottom: 10 }}
              type={testResult.ok ? 'success' : 'error'}
              showIcon
              icon={testResult.ok ? <CheckCircleOutlined /> : <CloseCircleOutlined />}
              message={
                testResult.ok
                  ? `连接正常 · 耗时 ${testResult.latencyMs ?? testResult.connLatencyMs ?? 0}ms${
                      testResult.serverVersion ? ` · 版本 ${testResult.serverVersion}` : ''
                    }`
                  : `连接检测异常：${testResult.message || testResult.connMessage || testResult.pingError || testResult.dnsError || '未知错误'}`
              }
              closable
              onClose={() => setTestResult(null)}
            />
          )}

          <Form
            form={form}
            layout="vertical"
            initialValues={{ assetKind: 'database', driverKey: 'postgresql', envTier: 'test', port: 5432, recEnabled: -1 }}
          >
            <Form.Item name="assetKind" hidden>
              <Input />
            </Form.Item>
            <Form.Item name="driverKey" hidden>
              <Input />
            </Form.Item>
            <Tabs
              activeKey={activeTab}
              onChange={(k) => setActiveTab(k as 'general' | 'advanced' | 'governance')}
              items={tabItems}
            />
          </Form>
        </div>
      </div>
      {editingAsset && (
        <ExpiredPasswordModal
          open={expiredPwdOpen}
          assetId={editingAsset.id}
          assetName={editingAsset.assetName}
          onClose={() => setExpiredPwdOpen(false)}
        />
      )}
    </Modal>
  );
};
