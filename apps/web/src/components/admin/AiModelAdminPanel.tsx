import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  AutoComplete,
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
import {
  ApiOutlined,
  CheckCircleOutlined,
  DeleteOutlined,
  EditOutlined,
  PlusOutlined,
  ReloadOutlined,
  SaveOutlined,
  SearchOutlined,
  StarFilled,
  StarOutlined
} from '@ant-design/icons';
import {
  aiMcpApi,
  type AIAPIStyle,
  type AIAssistantPolicy,
  type AIModelProfileItem,
  type AIProviderPreset
} from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import type { RoleItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';
import { AiAuditStatsTab } from './AiAuditStatsTab';
import { AiGlossaryTab } from './AiGlossaryTab';

interface AiModelAdminPanelProps {
  roles: RoleItem[];
}

const API_STYLE_OPTIONS: Array<{ value: AIAPIStyle; label: string }> = [
  { value: 'chat_completions', label: 'OpenAI Chat Completions' },
  { value: 'openai_responses', label: 'OpenAI Responses API' },
  { value: 'anthropic_messages', label: 'Anthropic Messages API' }
];

const ENV_TIER_OPTIONS = [
  { value: 'dev', label: '开发 (dev)' },
  { value: 'test', label: '测试 (test)' },
  { value: 'staging', label: '预发 (staging)' },
  { value: 'prod', label: '生产 (prod)' }
];

const DEFAULT_POLICY: AIAssistantPolicy = {
  enabled: true,
  globalSystemPrompt: '',
  allowSchemaAutoEnrich: true,
  allowExplainAutoEnrich: true,
  maskPiiInContext: true,
  allowedEnvTiers: ['dev', 'test', 'staging', 'prod'],
  fallbackModelId: ''
};

function parseCustomHeadersText(raw?: string): Record<string, string> {
  const out: Record<string, string> = {};
  (raw || '')
    .split('\n')
    .map((l) => l.trim())
    .filter(Boolean)
    .forEach((line) => {
      const idx = line.indexOf(':');
      if (idx <= 0) return;
      const k = line.slice(0, idx).trim();
      const v = line.slice(idx + 1).trim();
      if (k && v) out[k] = v;
    });
  return out;
}

export const AiModelAdminPanel: React.FC<AiModelAdminPanelProps> = ({ roles }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [loading, setLoading] = useState(false);
  const [models, setModels] = useState<AIModelProfileItem[]>([]);
  const [presets, setPresets] = useState<AIProviderPreset[]>([]);
  const [policy, setPolicy] = useState<AIAssistantPolicy>(DEFAULT_POLICY);
  const [savingPolicy, setSavingPolicy] = useState(false);

  const [modalOpen, setModalOpen] = useState(false);
  const [editing, setEditing] = useState<AIModelProfileItem | null>(null);
  const [savingModel, setSavingModel] = useState(false);
  const [testingModel, setTestingModel] = useState(false);
  const [discovering, setDiscovering] = useState(false);
  const [discoveredModels, setDiscoveredModels] = useState<string[]>([]);
  const [testResult, setTestResult] = useState<{ ok: boolean; text: string } | null>(null);
  const [form] = Form.useForm();

  const loadAll = useCallback(async () => {
    setLoading(true);
    try {
      const res = await aiMcpApi.listModels();
      setModels(res.models || []);
      setPresets(res.presets || []);
      setPolicy(res.policy || DEFAULT_POLICY);
    } catch (err) {
      showErrorModal({ key: 'ai-admin-load', title: '加载 AI 模型配置失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadAll();
  }, [loadAll]);

  const openCreateModal = () => {
    setEditing(null);
    setDiscoveredModels([]);
    setTestResult(null);
    form.resetFields();
    form.setFieldsValue({
      providerPreset: 'deepseek',
      apiStyle: 'chat_completions',
      baseUrl: 'https://api.deepseek.com/chat/completions',
      model: 'deepseek-chat',
      sendApiKey: true,
      temperature: 0.2,
      contextTokens: 0,
      outputTokens: 0,
      maxRetries: 2,
      enabled: true,
      isDefault: models.length === 0,
      allowedRoles: [],
      clearApiKey: false,
      customHeadersText: '',
      clearCustomHeaders: false
    });
    setModalOpen(true);
  };

  const openEditModal = (item: AIModelProfileItem) => {
    setEditing(item);
    setDiscoveredModels([]);
    setTestResult(null);
    form.resetFields();
    form.setFieldsValue({
      name: item.name,
      providerPreset: item.providerPreset || 'openai-compatible',
      apiStyle: item.apiStyle || 'chat_completions',
      baseUrl: item.baseUrl || '',
      model: item.model,
      apiKey: '',
      clearApiKey: false,
      customHeadersText: '',
      clearCustomHeaders: false,
      sendApiKey: item.sendApiKey ?? true,
      temperature: item.temperature ?? 0.2,
      contextTokens: item.contextTokens ?? 0,
      outputTokens: item.outputTokens ?? 0,
      maxRetries: item.maxRetries ?? 2,
      proxyUrl: item.proxyUrl || '',
      enabled: item.enabled,
      isDefault: item.isDefault,
      allowedRoles: item.allowedRoles || [],
      description: item.description || ''
    });
    setModalOpen(true);
  };

  const handlePresetChange = (presetId: string) => {
    const preset = presets.find((p) => p.id === presetId);
    if (!preset) return;
    form.setFieldsValue({
      apiStyle: preset.apiStyle,
      baseUrl: preset.baseUrl || form.getFieldValue('baseUrl'),
      sendApiKey: preset.needsKey
    });
  };

  const handleDiscoverModels = async () => {
    const vals = form.getFieldsValue();
    setDiscovering(true);
    try {
      const res = await aiMcpApi.discoverModels({
        modelId: editing?.id,
        apiStyle: vals.apiStyle,
        baseUrl: vals.baseUrl,
        apiKey: vals.apiKey || undefined,
        customHeaders: parseCustomHeadersText(vals.customHeadersText),
        proxyUrl: vals.proxyUrl || undefined
      });
      if (res.ok && res.models.length > 0) {
        setDiscoveredModels(res.models);
        message.success(`已拉取 ${res.models.length} 个可用模型`);
      } else {
        message.warning(res.error || '远端未返回可用模型列表');
      }
    } catch (err) {
      showErrorModal({ key: 'ai-discover', title: '拉取远端模型列表失败', error: err });
    } finally {
      setDiscovering(false);
    }
  };

  const handleTestConnectivity = async () => {
    const vals = form.getFieldsValue();
    setTestingModel(true);
    setTestResult(null);
    try {
      const res = await aiMcpApi.testModel({
        modelId: editing?.id,
        apiStyle: vals.apiStyle,
        baseUrl: vals.baseUrl,
        model: vals.model,
        apiKey: vals.apiKey || undefined,
        customHeaders: parseCustomHeadersText(vals.customHeadersText),
        sendApiKey: vals.sendApiKey,
        proxyUrl: vals.proxyUrl || undefined,
        temperature: vals.temperature
      });
      if (res.ok) {
        setTestResult({ ok: true, text: `连通成功 (${res.latencyMs} ms)${res.replyPreview ? ` · 响应: ${res.replyPreview}` : ''}` });
      } else {
        setTestResult({ ok: false, text: res.error || '连通性测试失败' });
      }
    } catch (err) {
      setTestResult({ ok: false, text: err instanceof Error ? err.message : String(err) });
    } finally {
      setTestingModel(false);
    }
  };

  const handleSaveModel = async () => {
    const vals = await form.validateFields();
    setSavingModel(true);
    try {
      await aiMcpApi.saveModel({
        id: editing?.id,
        name: vals.name || vals.model,
        providerPreset: vals.providerPreset,
        apiStyle: vals.apiStyle,
        baseUrl: vals.baseUrl,
        model: vals.model,
        apiKey: vals.apiKey || undefined,
        clearApiKey: Boolean(vals.clearApiKey),
        customHeaders: parseCustomHeadersText(vals.customHeadersText),
        clearCustomHeaders: Boolean(vals.clearCustomHeaders),
        sendApiKey: Boolean(vals.sendApiKey),
        temperature: Number(vals.temperature ?? 0.2),
        contextTokens: Number(vals.contextTokens ?? 0),
        outputTokens: Number(vals.outputTokens ?? 0),
        maxRetries: Number(vals.maxRetries ?? 2),
        proxyUrl: vals.proxyUrl || '',
        isDefault: Boolean(vals.isDefault),
        enabled: Boolean(vals.enabled),
        allowedRoles: vals.allowedRoles || [],
        description: vals.description || ''
      });
      message.success('AI 模型配置已加密保存');
      setModalOpen(false);
      await loadAll();
    } catch (err) {
      showErrorModal({ key: 'ai-model-save', title: '保存 AI 模型失败', error: err });
    } finally {
      setSavingModel(false);
    }
  };

  const handleSavePolicy = async () => {
    setSavingPolicy(true);
    try {
      const saved = await aiMcpApi.savePolicy(policy);
      setPolicy(saved);
      message.success('全局 AI 权限与安全策略已保存');
    } catch (err) {
      showErrorModal({ key: 'ai-policy-save', title: '保存全局 AI 策略失败', error: err });
    } finally {
      setSavingPolicy(false);
    }
  };

  return (
    <Tabs
      size="small"
      items={[
        {
          key: 'models',
          label: '模型与安全策略',
          children: (
            <Space direction="vertical" style={{ width: '100%' }} size={14}>
      <Card
        size="small"
        title="AI 模型配置"
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadAll()}>
              刷新
            </Button>
            <Button size="small" type="primary" icon={<PlusOutlined />} onClick={openCreateModal}>
              添加模型
            </Button>
          </Space>
        }
      >
        <Typography.Paragraph type="secondary" style={{ fontSize: 12.5, marginBottom: 10 }}>
          集中管理平台级大模型接口地址、模型名称与加密 API Key（由服务端 Vault 存储，绝不回传前端），支持 OpenAI / Anthropic / Gemini / DeepSeek / 通义千问 / 智谱 / 本地 Ollama 及角色级可见授权。
        </Typography.Paragraph>

        <Table
          rowKey="id"
          size="small"
          loading={loading}
          dataSource={models}
          pagination={false}
          locale={{ emptyText: '暂未配置外部模型，当前 AI 助手默认使用内置规则引擎' }}
          columns={[
            {
              title: '名称',
              dataIndex: 'name',
              render: (v: string, r: AIModelProfileItem) => (
                <Space size={6}>
                  <span style={{ fontWeight: 600 }}>{v}</span>
                  {r.isDefault && (
                    <Tag color="gold" icon={<StarFilled />}>
                      默认
                    </Tag>
                  )}
                  {!r.enabled && <Tag>已停用</Tag>}
                </Space>
              )
            },
            {
              title: '协议与模型',
              render: (_: unknown, r: AIModelProfileItem) => (
                <Space direction="vertical" size={0}>
                  <span className="qs-mono">{r.model}</span>
                  <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                    {r.providerPreset} · {r.apiStyle}
                  </Typography.Text>
                </Space>
              )
            },
            {
              title: '接口地址',
              dataIndex: 'baseUrl',
              ellipsis: true,
              render: (v?: string) => <span className="qs-mono">{v || '-'}</span>
            },
            {
              title: 'API Key',
              width: 110,
              render: (_: unknown, r: AIModelProfileItem) =>
                r.hasApiKey ? (
                  <Tag color="success">已加密存储</Tag>
                ) : r.sendApiKey ? (
                  <Tag color="warning">未填写</Tag>
                ) : (
                  <Tag>免密</Tag>
                )
            },
            {
              title: '可用角色',
              width: 170,
              render: (_: unknown, r: AIModelProfileItem) =>
                !r.allowedRoles || r.allowedRoles.length === 0 ? (
                  <Tag color="blue">全部角色</Tag>
                ) : (
                  <Space wrap size={4}>
                    {r.allowedRoles.map((code) => (
                      <Tag key={code} style={{ margin: 0 }}>
                        {code}
                      </Tag>
                    ))}
                  </Space>
                )
            },
            {
              title: '操作',
              width: 240,
              render: (_: unknown, r: AIModelProfileItem) => (
                <Space size={4}>
                  {!r.isDefault && (
                    <Button
                      size="small"
                      icon={<StarOutlined />}
                      onClick={async () => {
                        await aiMcpApi.setDefaultModel(r.id);
                        message.success(`已将 ${r.name} 设为默认模型`);
                        await loadAll();
                      }}
                    >
                      设为默认
                    </Button>
                  )}
                  <Button
                    size="small"
                    icon={<ApiOutlined />}
                    onClick={async () => {
                      const res = await aiMcpApi.testModel({ modelId: r.id });
                      if (res.ok) {
                        message.success(`${r.name} 连通成功 (${res.latencyMs} ms)`);
                      } else {
                        showErrorModal({ key: `ai-test:${r.id}`, title: `测试 ${r.name} 失败`, error: res.error });
                      }
                    }}
                  >
                    测试
                  </Button>
                  <Button size="small" icon={<EditOutlined />} onClick={() => openEditModal(r)}>
                    编辑
                  </Button>
                  <Popconfirm
                    title={`确认删除模型配置「${r.name}」？`}
                    onConfirm={async () => {
                      await aiMcpApi.deleteModel(r.id);
                      message.success('已删除模型配置');
                      await loadAll();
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

      <Card
        size="small"
        title="全局 AI 助手权限与安全策略"
        extra={
          <Button
            size="small"
            type="primary"
            icon={<SaveOutlined />}
            loading={savingPolicy}
            onClick={() => void handleSavePolicy()}
          >
            保存策略
          </Button>
        }
      >
        <Form layout="vertical" size="small">
          <Space wrap size={24} style={{ marginBottom: 12 }}>
            <Form.Item label="启用全局 AI 助手" style={{ marginBottom: 0 }}>
              <Switch checked={policy.enabled} onChange={(v) => setPolicy((p) => ({ ...p, enabled: v }))} />
            </Form.Item>
            <Form.Item label="自动附带表结构上下文" style={{ marginBottom: 0 }}>
              <Switch
                checked={policy.allowSchemaAutoEnrich}
                onChange={(v) => setPolicy((p) => ({ ...p, allowSchemaAutoEnrich: v }))}
              />
            </Form.Item>
            <Form.Item label="自动执行只读 EXPLAIN" style={{ marginBottom: 0 }}>
              <Switch
                checked={policy.allowExplainAutoEnrich}
                onChange={(v) => setPolicy((p) => ({ ...p, allowExplainAutoEnrich: v }))}
              />
            </Form.Item>
            <Form.Item label="上下文 PII 脱敏保护" style={{ marginBottom: 0 }}>
              <Switch
                checked={policy.maskPiiInContext}
                onChange={(v) => setPolicy((p) => ({ ...p, maskPiiInContext: v }))}
              />
            </Form.Item>
          </Space>
          <Form.Item label="允许 AI 自动读取元数据的环境层级">
            <Checkbox.Group
              options={ENV_TIER_OPTIONS}
              value={policy.allowedEnvTiers}
              onChange={(vals) => setPolicy((p) => ({ ...p, allowedEnvTiers: vals as string[] }))}
            />
          </Form.Item>
          <Form.Item label="主模型失败时自动切换的备用模型">
            <Select
              allowClear
              style={{ maxWidth: 360 }}
              placeholder="不启用（失败后回退内置规则引擎）"
              value={policy.fallbackModelId || undefined}
              onChange={(v) => setPolicy((p) => ({ ...p, fallbackModelId: v || '' }))}
              options={models
                .filter((m) => m.enabled)
                .map((m) => ({ value: m.id, label: `${m.name} (${m.model})${m.isDefault ? ' · 默认' : ''}` }))}
            />
          </Form.Item>
          <Form.Item label="每日单用户调用配额 (0 为不限)">
            <InputNumber
              min={0}
              max={10000}
              style={{ width: 140 }}
              value={policy.dailyQuotaPerUser ?? 0}
              onChange={(v) => setPolicy((p) => ({ ...p, dailyQuotaPerUser: Number(v || 0) }))}
            />
          </Form.Item>
          <Form.Item label="全局系统指令 (System Prompt)">
            <Input.TextArea
              rows={3}
              value={policy.globalSystemPrompt}
              onChange={(e) => setPolicy((p) => ({ ...p, globalSystemPrompt: e.target.value }))}
              placeholder="例如：优先生成只读 SELECT 并限制 LIMIT 100；禁止在生产环境建议 DROP/TRUNCATE 操作。"
            />
          </Form.Item>
        </Form>
      </Card>

      <Modal
        title={editing ? `编辑 AI 模型 · ${editing.name}` : '添加 AI 模型配置'}
        open={modalOpen}
        width={680}
        onCancel={() => setModalOpen(false)}
        footer={
          <Space>
            <Button icon={<ApiOutlined />} loading={testingModel} onClick={() => void handleTestConnectivity()}>
              测试连通性
            </Button>
            <Button onClick={() => setModalOpen(false)}>取消</Button>
            <Button type="primary" loading={savingModel} onClick={() => void handleSaveModel()}>
              加密保存
            </Button>
          </Space>
        }
      >
        <Form form={form} layout="vertical" size="small">
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
            <Form.Item name="name" label="配置名称" rules={[{ required: true, message: '请输入配置名称' }]}>
              <Input placeholder="例如：DeepSeek 生产 SQL 助手" />
            </Form.Item>
            <Form.Item name="providerPreset" label="服务商预设">
              <Select
                onChange={handlePresetChange}
                options={presets.map((p) => ({ value: p.id, label: p.title }))}
              />
            </Form.Item>
          </div>

          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1.6fr', gap: 12 }}>
            <Form.Item name="apiStyle" label="API 协议格式">
              <Select options={API_STYLE_OPTIONS} />
            </Form.Item>
            <Form.Item name="baseUrl" label="接口地址 (Base URL)" rules={[{ required: true, message: '请输入接口地址' }]}>
              <Input className="qs-mono" placeholder="https://api.openai.com/v1/chat/completions" />
            </Form.Item>
          </div>

          <Form.Item label="模型名称" required>
            <Space.Compact style={{ width: '100%' }}>
              <Form.Item name="model" noStyle rules={[{ required: true, message: '请输入或拉取模型名' }]}>
                <AutoComplete
                  style={{ width: '100%' }}
                  placeholder="例如：deepseek-chat / gpt-4o / claude-sonnet-4"
                  options={discoveredModels.map((m) => ({ value: m, label: m }))}
                />
              </Form.Item>
              <Button icon={<SearchOutlined />} loading={discovering} onClick={() => void handleDiscoverModels()}>
                拉取模型列表
              </Button>
            </Space.Compact>
          </Form.Item>

          <div style={{ display: 'grid', gridTemplateColumns: '1.6fr 1fr', gap: 12 }}>
            <Form.Item
              name="apiKey"
              label={editing?.hasApiKey ? 'API Key（已加密保存，留空保持不变）' : 'API Key'}
            >
              <Input.Password placeholder="输入密钥后由服务端 Vault 加密保存" />
            </Form.Item>
            <Form.Item name="proxyUrl" label="HTTP 代理 (可选)">
              <Input className="qs-mono" placeholder="http://127.0.0.1:7890" />
            </Form.Item>
          </div>

          <div style={{ display: 'grid', gridTemplateColumns: 'repeat(4, 1fr)', gap: 12 }}>
            <Form.Item name="temperature" label="Temperature">
              <InputNumber min={0} max={2} step={0.1} style={{ width: '100%' }} />
            </Form.Item>
            <Form.Item name="contextTokens" label="上下文 Tokens">
              <InputNumber min={0} max={2000000} style={{ width: '100%' }} />
            </Form.Item>
            <Form.Item name="outputTokens" label="最大输出 Tokens">
              <InputNumber min={0} max={128000} style={{ width: '100%' }} />
            </Form.Item>
            <Form.Item name="maxRetries" label="失败重试次数">
              <InputNumber min={0} max={5} style={{ width: '100%' }} />
            </Form.Item>
          </div>

          <Form.Item name="allowedRoles" label="允许使用的角色（留空表示所有登录用户可用）">
            <Select
              mode="multiple"
              allowClear
              placeholder="选择可使用该模型的角色"
              options={roles.map((r) => ({ value: r.roleCode, label: `${r.roleName} (${r.roleCode})` }))}
            />
          </Form.Item>

          <Form.Item
            name="customHeadersText"
            label={
              <Space size={6} wrap>
                <span>自定义请求头 (Vault 加密，每行一条 Header: Value)</span>
                {(editing?.customHeaderKeys || []).map((k) => (
                  <Tag key={k} color="cyan" style={{ margin: 0 }}>
                    {k}
                  </Tag>
                ))}
              </Space>
            }
          >
            <Input.TextArea
              rows={2}
              className="qs-mono"
              placeholder={'X-Tenant-Id: acme\nOpenAI-Organization: org-xxx'}
            />
          </Form.Item>

          <Space wrap size={20}>
            <Form.Item name="enabled" label="启用" valuePropName="checked" style={{ marginBottom: 0 }}>
              <Switch />
            </Form.Item>
            <Form.Item name="isDefault" label="设为默认" valuePropName="checked" style={{ marginBottom: 0 }}>
              <Switch />
            </Form.Item>
            <Form.Item name="sendApiKey" label="发送 API Key" valuePropName="checked" style={{ marginBottom: 0 }}>
              <Switch />
            </Form.Item>
            {editing?.hasApiKey && (
              <Form.Item name="clearApiKey" label="清除已存密钥" valuePropName="checked" style={{ marginBottom: 0 }}>
                <Switch />
              </Form.Item>
            )}
            {editing?.hasCustomHeaders && (
              <Form.Item name="clearCustomHeaders" label="清除自定义头" valuePropName="checked" style={{ marginBottom: 0 }}>
                <Switch />
              </Form.Item>
            )}
          </Space>

          {testResult && (
            <Alert
              style={{ marginTop: 12 }}
              type={testResult.ok ? 'success' : 'error'}
              showIcon
              icon={testResult.ok ? <CheckCircleOutlined /> : undefined}
              message={testResult.text}
            />
          )}
          <div style={{ marginTop: 8, fontSize: 11.5, color: c.textMuted }}>
            提示：Docker 容器内访问宿主机 Ollama 服务时，接口地址请填写 http://host.docker.internal:11434/v1/chat/completions。
          </div>
        </Form>
      </Modal>
            </Space>
          )
        },
        {
          key: 'audit-stats',
          label: '调用统计与审计',
          children: <AiAuditStatsTab />
        },
        {
          key: 'glossary',
          label: '业务词典 / SQL RAG',
          children: <AiGlossaryTab />
        }
      ]}
    />
  );
};
