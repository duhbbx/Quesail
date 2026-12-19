import React, { useCallback, useEffect, useState } from 'react';
import { Alert, Button, Card, Form, Input, InputNumber, Modal, Popconfirm, Select, Space, Switch, Table, Tabs, Tag, Typography, message } from 'antd';
import { ApiOutlined, CopyOutlined, DeleteOutlined, KeyOutlined, ReloadOutlined, SafetyCertificateOutlined, SaveOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import {
  aiMcpApi,
  type MCPAuditItem,
  type MCPClientSnippets,
  type MCPConnectionPolicy,
  type MCPEffectiveMatrixRow,
  type MCPPermissionLevel,
  type MCPPolicyConfig,
  type MCPTokenItem,
  type MCPToolAdminItem
} from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, NotificationChannel, UserItem } from '../../types/api';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { McpPlaygroundTab } from './McpPlaygroundTab';

interface McpGovernancePanelProps {
  assets: AssetItem[];
  users: UserItem[];
}

const PERM_LABELS: Record<string, string> = {
  inherit: '继承默认',
  disabled: '关闭',
  schema: '仅结构',
  read_only: '只读',
  data_write: '数据读写',
  full_access: '完全访问'
};

const PERM_COLOR: Record<string, string> = {
  disabled: 'default',
  schema: 'cyan',
  read_only: 'blue',
  data_write: 'orange',
  full_access: 'red'
};

const LIMIT_LABELS: Record<string, string> = {
  none: '无额外限制',
  production: '生产环境上限只读（支持工单提案）',
  read_only_connection: '连接已开启只读保护',
  propose_only: '全局仅提案模式',
  token_scope: '受令牌最高权限限制'
};

const DEFAULT_POLICY: MCPPolicyConfig = {
  enabled: true,
  defaultPermission: 'read_only',
  defaultAllDatabases: true,
  requireWriteConfirmation: true,
  proposeActionOnly: false,
  maskSensitiveResults: true,
  auditEnabled: true,
  queryTimeoutSeconds: 15,
  maxRows: 200,
  queryStatementLimit: 1,
  allowUserSelfTokens: true,
  selfTokenMaxPermission: 'read_only',
  selfTokenMaxDays: 30,
  disabledTools: [],
  connectionPolicies: {}
};

function copyText(text: string, label: string) {
  navigator.clipboard?.writeText(text).then(
    () => message.success(`已复制${label}`),
    () => message.warning('复制失败，请手动选中文本复制')
  );
}

export const McpGovernancePanel: React.FC<McpGovernancePanelProps> = ({ assets, users }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [loading, setLoading] = useState(false);
  const [saving, setSaving] = useState(false);
  const [policy, setPolicy] = useState<MCPPolicyConfig>(DEFAULT_POLICY);
  const [matrix, setMatrix] = useState<MCPEffectiveMatrixRow[]>([]);
  const [tools, setTools] = useState<MCPToolAdminItem[]>([]);
  const [tokens, setTokens] = useState<MCPTokenItem[]>([]);
  const [audits, setAudits] = useState<MCPAuditItem[]>([]);
  const [snippets, setSnippets] = useState<MCPClientSnippets | null>(null);

  const [tokenModalOpen, setTokenModalOpen] = useState(false);
  const [createdTokenPlain, setCreatedTokenPlain] = useState<string | null>(null);
  const [createdTokenSnippets, setCreatedTokenSnippets] = useState<MCPClientSnippets | null>(null);
  const [tokenForm] = Form.useForm();

  const [scopeAsset, setScopeAsset] = useState<MCPEffectiveMatrixRow | null>(null);
  const [scopeAllDbs, setScopeAllDbs] = useState(true);
  const [scopeRows, setScopeRows] = useState<Record<string, string>>({});
  const [scopeDbList, setScopeDbList] = useState<string[]>([]);
  const [scopeLoading, setScopeLoading] = useState(false);
  const [scopeNewDb, setScopeNewDb] = useState('');
  const [channels, setChannels] = useState<NotificationChannel[]>([]);

  const dbAssets = assets.filter((a) => a.assetKind === 'database');

  const loadAll = useCallback(async () => {
    setLoading(true);
    try {
      const [polRes, toolsRes, tokRes, audRes, snipRes] = await Promise.all([
        aiMcpApi.getMcpPolicy(),
        aiMcpApi.listMcpTools(),
        aiMcpApi.listMcpTokens(),
        aiMcpApi.listMcpAudit(),
        aiMcpApi.getMcpClientSnippets()
      ]);
      setPolicy(polRes.policy || DEFAULT_POLICY);
      setMatrix(polRes.effectiveMatrix || []);
      setTools(toolsRes.tools || []);
      setTokens(tokRes.items || []);
      setAudits(audRes.items || []);
      setSnippets(snipRes);
      api.listNotificationChannels().then((r) => setChannels(r.items || [])).catch(() => {});
    } catch (err) {
      showErrorModal({ key: 'mcp-gov-load', title: '加载 MCP 与连接权限策略失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadAll();
  }, [loadAll]);

  const savePolicy = async (next: MCPPolicyConfig) => {
    setSaving(true);
    try {
      const res = await aiMcpApi.saveMcpPolicy(next);
      setPolicy(res.policy);
      setMatrix(res.effectiveMatrix || []);
      const toolsRes = await aiMcpApi.listMcpTools();
      setTools(toolsRes.tools || []);
      message.success('MCP 与连接权限策略已保存');
    } catch (err) {
      showErrorModal({ key: 'mcp-gov-save', title: '保存 MCP 策略失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const updateConnPolicy = (assetId: string, patch: Partial<MCPConnectionPolicy>) => {
    setPolicy((prev) => {
      const cur: MCPConnectionPolicy = prev.connectionPolicies[assetId] || { permission: 'inherit' };
      return {
        ...prev,
        connectionPolicies: {
          ...prev.connectionPolicies,
          [assetId]: { ...cur, ...patch }
        }
      };
    });
  };

  const openScopeModal = async (row: MCPEffectiveMatrixRow) => {
    const cur = policy.connectionPolicies[row.assetId];
    const existingScopes = { ...(cur?.databaseScopes || {}) };
    setScopeAsset(row);
    setScopeAllDbs(cur?.allDatabases !== false);
    setScopeRows(existingScopes);
    setScopeNewDb('');
    setScopeDbList(Object.keys(existingScopes));
    setScopeLoading(true);
    try {
      const res = await aiMcpApi.listMcpAssetDatabases(row.assetId);
      const merged = Array.from(new Set([...(res.databases || []), ...Object.keys(existingScopes)])).sort();
      setScopeDbList(merged);
    } catch {
      // keep existing scopes
    } finally {
      setScopeLoading(false);
    }
  };

  const applyScopeModal = () => {
    if (!scopeAsset) return;
    const scopes: Record<string, string> = {};
    Object.entries(scopeRows).forEach(([dbName, perm]) => {
      if (dbName.trim() && perm && perm !== 'inherit') scopes[dbName.trim()] = perm;
    });
    updateConnPolicy(scopeAsset.assetId, { allDatabases: scopeAllDbs, databaseScopes: scopes });
    setScopeAsset(null);
    message.info('已更新库级作用域草稿，请点击右上角「保存策略」生效');
  };

  const handleCreateToken = async () => {
    const vals = await tokenForm.validateFields();
    const cidrs = String(vals.allowedCidrsText || '')
      .split(/[\s,;]+/)
      .map((s) => s.trim())
      .filter(Boolean);
    try {
      const res = await aiMcpApi.createMcpToken({
        name: vals.name,
        userId: vals.userId || undefined,
        maxPermission: vals.maxPermission,
        allowedAssetIds: vals.allowedAssetIds || [],
        expireDays: Number(vals.expireDays ?? 30),
        allowedCidrs: cidrs,
        rateLimitRpm: Number(vals.rateLimitRpm || 0)
      });
      setCreatedTokenPlain(res.token);
      setCreatedTokenSnippets(res.snippets || null);
      setTokenModalOpen(false);
      tokenForm.resetFields();
      await loadAll();
    } catch (err) {
      showErrorModal({ key: 'mcp-token-create', title: '签发 MCP 访问令牌失败', error: err });
    }
  };

  const toggleTool = (name: string, enabled: boolean) => {
    const set = new Set(policy.disabledTools || []);
    if (enabled) set.delete(name);
    else set.add(name);
    setPolicy((prev) => ({ ...prev, disabledTools: Array.from(set) }));
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Card
        size="small"
        title="Web MCP 服务与 AI 连接权限治理"
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadAll()}>
              刷新
            </Button>
            <Button
              size="small"
              type="primary"
              icon={<SaveOutlined />}
              loading={saving}
              onClick={() => void savePolicy(policy)}
            >
              保存策略
            </Button>
          </Space>
        }
      >
        <Alert
          type="info"
          showIcon
          style={{ marginBottom: 12 }}
          message="架构说明：Web MCP 复用 C++ quesail-worker 作为底层数据库执行引擎，并对齐桌面端 6 态连接权限模型；同时由 Go 控制面叠加多租户令牌、四层 RBAC、动态 PII 脱敏与变更工单审批流。"
        />

        <Tabs
          size="small"
          items={[
            {
              key: 'service',
              label: (
                <Space size={4}>
                  <ApiOutlined />
                  <span>服务接入与令牌</span>
                </Space>
              ),
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={12}>
                  <div
                    style={{
                      display: 'flex',
                      flexWrap: 'wrap',
                      alignItems: 'center',
                      justifyContent: 'space-between',
                      gap: 10,
                      padding: 10,
                      borderRadius: 6,
                      background: c.bgSubtle,
                      border: `1px solid ${c.borderSubtle}`
                    }}
                  >
                    <Space size={12} wrap>
                      <Space size={6}>
                        <Typography.Text strong>启用 Web MCP 服务</Typography.Text>
                        <Switch checked={policy.enabled} onChange={(v) => setPolicy((p) => ({ ...p, enabled: v }))} />
                      </Space>
                      <Tag color="blue" className="qs-mono">
                        {snippets?.endpoint || `${window.location.origin}/api/v1/mcp`}
                      </Tag>
                      <Button
                        size="small"
                        icon={<CopyOutlined />}
                        onClick={() => copyText(snippets?.endpoint || `${window.location.origin}/api/v1/mcp`, 'MCP 接入地址')}
                      >
                        复制地址
                      </Button>
                    </Space>
                    <Button
                      size="small"
                      type="primary"
                      icon={<KeyOutlined />}
                      onClick={() => {
                        tokenForm.resetFields();
                        tokenForm.setFieldsValue({ maxPermission: 'read_only', expireDays: 30, allowedAssetIds: [] });
                        setTokenModalOpen(true);
                      }}
                    >
                      签发访问令牌
                    </Button>
                  </div>

                  <Space wrap size={16} style={{ padding: '6px 10px', borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}>
                    <Space size={6}>
                      <span>允许个人自助签发</span>
                      <Switch size="small" checked={policy.allowUserSelfTokens !== false} onChange={(v) => setPolicy((p) => ({ ...p, allowUserSelfTokens: v }))} />
                    </Space>
                    <Space size={6}>
                      <span>自助上限权限</span>
                      <Select
                        size="small" style={{ width: 110 }}
                        value={policy.selfTokenMaxPermission || 'read_only'}
                        onChange={(v) => setPolicy((p) => ({ ...p, selfTokenMaxPermission: v }))}
                        options={['schema', 'read_only', 'data_write', 'full_access'].map((k) => ({ value: k, label: PERM_LABELS[k] }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>最长天数</span>
                      <InputNumber size="small" min={1} max={365} style={{ width: 72 }} value={policy.selfTokenMaxDays ?? 30} onChange={(v) => setPolicy((p) => ({ ...p, selfTokenMaxDays: Number(v || 30) }))} />
                    </Space>
                    <Space size={6}>
                      <span>高危告警通知渠道</span>
                      <Select
                        size="small" allowClear placeholder="不启用告警推送" style={{ width: 170 }}
                        value={policy.alertChannelId || undefined}
                        onChange={(v) => setPolicy((p) => ({ ...p, alertChannelId: v || '' }))}
                        options={channels.filter((ch) => ch.isEnabled).map((ch) => ({ value: ch.id, label: `${ch.name} (${ch.kind})` }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>拦截告警</span>
                      <Switch size="small" checked={Boolean(policy.alertOnDenied)} onChange={(v) => setPolicy((p) => ({ ...p, alertOnDenied: v }))} />
                    </Space>
                    <Space size={6}>
                      <span>生产提案告警</span>
                      <Switch size="small" checked={Boolean(policy.alertOnProdPropose)} onChange={(v) => setPolicy((p) => ({ ...p, alertOnProdPropose: v }))} />
                    </Space>
                  </Space>

                  {createdTokenPlain && (
                    <Alert
                      type="success"
                      showIcon
                      closable
                      onClose={() => { setCreatedTokenPlain(null); setCreatedTokenSnippets(null); }}
                      message="新签发的 MCP 访问令牌（仅展示一次，以下配置已自动填入令牌）"
                      description={
                        <Space direction="vertical" style={{ width: '100%', marginTop: 6 }} size={8}>
                          <Space>
                            <span className="qs-mono" style={{ fontWeight: 600 }}>{createdTokenPlain}</span>
                            <Button size="small" icon={<CopyOutlined />} onClick={() => copyText(createdTokenPlain, 'MCP 令牌')}>复制令牌</Button>
                          </Space>
                          {createdTokenSnippets && (
                            <Space wrap size={6}>
                              <Button size="small" onClick={() => copyText(createdTokenSnippets.cursor, 'Cursor 配置')}>复制 Cursor 配置</Button>
                              <Button size="small" onClick={() => copyText(createdTokenSnippets.claudeDesktop, 'Claude 配置')}>复制 Claude 配置</Button>
                              <Button size="small" onClick={() => copyText(createdTokenSnippets.vscode, 'VS Code 配置')}>复制 VS Code 配置</Button>
                            </Space>
                          )}
                        </Space>
                      }
                    />
                  )}

                  <Table
                    rowKey="id"
                    size="small"
                    pagination={false}
                    dataSource={tokens}
                    locale={{ emptyText: '暂无 MCP 访问令牌，点击右上角签发供 Cursor / Claude / Codex 接入' }}
                    columns={[
                      { title: '名称', dataIndex: 'name' },
                      { title: '前缀', dataIndex: 'tokenPrefix', render: (v: string) => <span className="qs-mono">{v}</span> },
                      { title: '绑定用户', dataIndex: 'username' },
                      {
                        title: '最高权限',
                        dataIndex: 'maxPermission',
                        render: (v: string) => <Tag color={PERM_COLOR[v] || 'default'}>{PERM_LABELS[v] || v}</Tag>
                      },
                      {
                        title: '状态',
                        render: (_: unknown, r: MCPTokenItem) =>
                          r.revoked ? (
                            <Tag color="error">已吊销</Tag>
                          ) : r.expireMs > 0 && r.expireMs <= Date.now() ? (
                            <Tag color="warning">已过期</Tag>
                          ) : (
                            <Tag color="success">有效</Tag>
                          )
                      },
                      {
                        title: '安全约束',
                        render: (_: unknown, r: MCPTokenItem) => (
                          <Space size={4} wrap>
                            {r.allowedCidrs && r.allowedCidrs.length > 0 ? (
                              <Tag color="cyan" style={{ margin: 0 }}>CIDR: {r.allowedCidrs.join(',')}</Tag>
                            ) : (
                              <Tag style={{ margin: 0 }}>不限 IP</Tag>
                            )}
                            {(r.rateLimitRpm ?? 0) > 0 && (
                              <Tag color="gold" style={{ margin: 0 }}>{r.rateLimitRpm} RPM</Tag>
                            )}
                          </Space>
                        )
                      },
                      {
                        title: '最近调用',
                        dataIndex: 'lastUsedMs',
                        render: (ms: number) => (ms > 0 ? new Date(ms).toLocaleString() : '未使用')
                      },
                      {
                        title: '操作',
                        width: 140,
                        render: (_: unknown, r: MCPTokenItem) =>
                          !r.revoked && (
                            <Space size={4}>
                              <Popconfirm
                                title={`确认轮换令牌「${r.name}」？旧密钥将立即失效`}
                                onConfirm={async () => {
                                  const res = await aiMcpApi.rotateMcpToken(r.id);
                                  setCreatedTokenPlain(res.token);
                                  setCreatedTokenSnippets(res.snippets || null);
                                  message.success('已轮换令牌并生成新密钥');
                                  await loadAll();
                                }}
                              >
                                <Button size="small">轮换</Button>
                              </Popconfirm>
                              <Popconfirm
                                title={`确认吊销令牌「${r.name}」？`}
                                onConfirm={async () => {
                                  await aiMcpApi.revokeMcpToken(r.id);
                                  message.success('令牌已吊销');
                                  await loadAll();
                                }}
                              >
                                <Button size="small" danger>吊销</Button>
                              </Popconfirm>
                            </Space>
                          )
                      }
                    ]}
                  />

                  {snippets && (
                    <Card size="small" title="客户端接入配置模板">
                      <Tabs
                        size="small"
                        items={[
                          { key: 'claude', label: 'Claude Desktop', content: snippets.claudeDesktop },
                          { key: 'cursor', label: 'Cursor', content: snippets.cursor },
                          { key: 'vscode', label: 'VS Code', content: snippets.vscode },
                          { key: 'codex', label: 'Codex CLI (TOML)', content: snippets.codex }
                        ].map((it) => ({
                          key: it.key,
                          label: it.label,
                          children: (
                            <Space direction="vertical" style={{ width: '100%' }} size={6}>
                              <Button size="small" icon={<CopyOutlined />} onClick={() => copyText(it.content, `${it.label} 配置`)}>
                                复制配置
                              </Button>
                              <pre
                                className="qs-mono"
                                style={{
                                  margin: 0,
                                  padding: 10,
                                  borderRadius: 6,
                                  background: c.bgSubtle,
                                  border: `1px solid ${c.borderSubtle}`,
                                  overflowX: 'auto',
                                  fontSize: 12
                                }}
                              >
                                {it.content}
                              </pre>
                            </Space>
                          )
                        }))}
                      />
                    </Card>
                  )}
                </Space>
              )
            },
            {
              key: 'connections',
              label: (
                <Space size={4}>
                  <SafetyCertificateOutlined />
                  <span>数据库连接权限</span>
                </Space>
              ),
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={12}>
                  <div
                    style={{
                      display: 'flex',
                      flexWrap: 'wrap',
                      gap: 16,
                      alignItems: 'center',
                      padding: 10,
                      borderRadius: 6,
                      background: c.bgSubtle,
                      border: `1px solid ${c.borderSubtle}`
                    }}
                  >
                    <Space size={6}>
                      <span>默认权限</span>
                      <Select
                        size="small"
                        style={{ width: 120 }}
                        value={policy.defaultPermission}
                        onChange={(v) => setPolicy((p) => ({ ...p, defaultPermission: v }))}
                        options={['disabled', 'schema', 'read_only', 'data_write', 'full_access'].map((k) => ({
                          value: k,
                          label: PERM_LABELS[k]
                        }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>默认允许全部库</span>
                      <Switch
                        size="small"
                        checked={policy.defaultAllDatabases}
                        onChange={(v) => setPolicy((p) => ({ ...p, defaultAllDatabases: v }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>写前确认</span>
                      <Switch
                        size="small"
                        checked={policy.requireWriteConfirmation}
                        onChange={(v) => setPolicy((p) => ({ ...p, requireWriteConfirmation: v }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>仅提案模式</span>
                      <Switch
                        size="small"
                        checked={policy.proposeActionOnly}
                        onChange={(v) => setPolicy((p) => ({ ...p, proposeActionOnly: v }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>单次语句上限</span>
                      <InputNumber
                        size="small"
                        min={1}
                        max={8}
                        style={{ width: 64 }}
                        value={policy.queryStatementLimit}
                        onChange={(v) => setPolicy((p) => ({ ...p, queryStatementLimit: Number(v || 1) }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>结果 PII 脱敏</span>
                      <Switch
                        size="small"
                        checked={policy.maskSensitiveResults}
                        onChange={(v) => setPolicy((p) => ({ ...p, maskSensitiveResults: v }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>审计记录</span>
                      <Switch
                        size="small"
                        checked={policy.auditEnabled}
                        onChange={(v) => setPolicy((p) => ({ ...p, auditEnabled: v }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>超时(秒)</span>
                      <InputNumber
                        size="small"
                        min={1}
                        max={120}
                        style={{ width: 72 }}
                        value={policy.queryTimeoutSeconds}
                        onChange={(v) => setPolicy((p) => ({ ...p, queryTimeoutSeconds: Number(v || 15) }))}
                      />
                    </Space>
                    <Space size={6}>
                      <span>最大行数</span>
                      <InputNumber
                        size="small"
                        min={10}
                        max={5000}
                        style={{ width: 84 }}
                        value={policy.maxRows}
                        onChange={(v) => setPolicy((p) => ({ ...p, maxRows: Number(v || 200) }))}
                      />
                    </Space>
                  </div>

                  <Table
                    rowKey="assetId"
                    size="small"
                    pagination={{ pageSize: 12, size: 'small' }}
                    dataSource={matrix}
                    columns={[
                      {
                        title: '数据库连接',
                        render: (_: unknown, r: MCPEffectiveMatrixRow) => (
                          <Space size={6}>
                            <span style={{ fontWeight: 600 }}>{r.assetName}</span>
                            <Tag style={{ margin: 0 }}>{r.driverKey}</Tag>
                            <EnvBadge env={r.envTier as 'dev' | 'test' | 'staging' | 'prod'} />
                            {r.readOnly && <Tag color="default">只读连接</Tag>}
                          </Space>
                        )
                      },
                      {
                        title: '配置权限',
                        width: 145,
                        render: (_: unknown, r: MCPEffectiveMatrixRow) => {
                          const curPerm = policy.connectionPolicies[r.assetId]?.permission || 'inherit';
                          return (
                            <Select
                              size="small"
                              style={{ width: 125 }}
                              value={curPerm}
                              onChange={(v: MCPPermissionLevel) => updateConnPolicy(r.assetId, { permission: v })}
                              options={['inherit', 'disabled', 'schema', 'read_only', 'data_write', 'full_access'].map((k) => ({
                                value: k,
                                label: PERM_LABELS[k]
                              }))}
                            />
                          );
                        }
                      },
                      {
                        title: '实际生效权限',
                        width: 220,
                        render: (_: unknown, r: MCPEffectiveMatrixRow) => (
                          <Space direction="vertical" size={0}>
                            <Tag color={PERM_COLOR[r.effective] || 'default'}>{PERM_LABELS[r.effective] || r.effective}</Tag>
                            {r.limit !== 'none' && (
                              <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                                {LIMIT_LABELS[r.limit] || r.limit}
                              </Typography.Text>
                            )}
                          </Space>
                        )
                      },
                      {
                        title: 'AI 上下文',
                        width: 90,
                        render: (_: unknown, r: MCPEffectiveMatrixRow) => {
                          const cur = policy.connectionPolicies[r.assetId]?.allowAiContext;
                          return (
                            <Switch
                              size="small"
                              checked={cur !== false}
                              onChange={(v) => updateConnPolicy(r.assetId, { allowAiContext: v })}
                            />
                          );
                        }
                      },
                      {
                        title: '工单提案',
                        width: 90,
                        render: (_: unknown, r: MCPEffectiveMatrixRow) => {
                          const cur = policy.connectionPolicies[r.assetId]?.allowWriteReview;
                          return (
                            <Switch
                              size="small"
                              checked={cur !== false}
                              onChange={(v) => updateConnPolicy(r.assetId, { allowWriteReview: v })}
                            />
                          );
                        }
                      },
                      {
                        title: '库级作用域',
                        width: 130,
                        render: (_: unknown, r: MCPEffectiveMatrixRow) => {
                          const cnt = Object.keys(policy.connectionPolicies[r.assetId]?.databaseScopes || {}).length;
                          return (
                            <Button size="small" onClick={() => void openScopeModal(r)}>
                              {cnt > 0 ? `配置库权限 (${cnt})` : '配置库权限'}
                            </Button>
                          );
                        }
                      }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'tools',
              label: '工具目录权限',
              children: (
                <Table
                  rowKey="name"
                  size="small"
                  pagination={false}
                  dataSource={tools}
                  columns={[
                    { title: '工具名', dataIndex: 'name', width: 210, render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '分组', dataIndex: 'group', width: 95, render: (v: string) => <Tag>{v}</Tag> },
                    {
                      title: '说明',
                      render: (_: unknown, r: MCPToolAdminItem) => (
                        <Space direction="vertical" size={0}>
                          <Space size={6}>
                            <span style={{ fontWeight: 500 }}>{r.title}</span>
                            {r.highRisk && <Tag color="red">高危</Tag>}
                          </Space>
                          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                            {r.description}
                          </Typography.Text>
                        </Space>
                      )
                    },
                    {
                      title: '最低权限',
                      dataIndex: 'requiredPermission',
                      width: 110,
                      render: (v: string) => <Tag color={PERM_COLOR[v] || 'default'}>{PERM_LABELS[v] || v}</Tag>
                    },
                    {
                      title: '启用',
                      width: 80,
                      render: (_: unknown, r: MCPToolAdminItem) => (
                        <Switch
                          size="small"
                          checked={!(policy.disabledTools || []).includes(r.name)}
                          onChange={(checked) => toggleTool(r.name, checked)}
                        />
                      )
                    }
                  ]}
                />
              )
            },
            {
              key: 'audit',
              label: `MCP 调用审计 (${audits.length})`,
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={8}>
                  <Space>
                    <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadAll()}>
                      刷新记录
                    </Button>
                    <Popconfirm
                      title="确认清空全部 MCP 调用审计记录？"
                      onConfirm={async () => {
                        await aiMcpApi.clearMcpAudit();
                        message.success('已清空审计记录');
                        await loadAll();
                      }}
                    >
                      <Button size="small" danger icon={<DeleteOutlined />}>
                        清空历史
                      </Button>
                    </Popconfirm>
                  </Space>
                  <Table
                    rowKey="id"
                    size="small"
                    pagination={{ pageSize: 15, size: 'small' }}
                    dataSource={audits}
                    columns={[
                      {
                        title: '时间',
                        dataIndex: 'createdMs',
                        width: 165,
                        render: (ms: number) => new Date(ms).toLocaleString()
                      },
                      { title: '用户', dataIndex: 'username', width: 110 },
                      { title: '客户端', dataIndex: 'clientName', width: 140, ellipsis: true },
                      { title: '工具', dataIndex: 'toolName', width: 170, render: (v: string) => <span className="qs-mono">{v}</span> },
                      { title: '连接', dataIndex: 'assetName', width: 140, render: (v?: string) => v || '-' },
                      {
                        title: '状态',
                        dataIndex: 'status',
                        width: 85,
                        render: (s: string) => (
                          <Tag color={s === 'ok' ? 'success' : s === 'denied' ? 'warning' : 'error'}>{s.toUpperCase()}</Tag>
                        )
                      },
                      { title: '耗时', dataIndex: 'elapsedMs', width: 80, render: (ms: number) => `${ms} ms` },
                      { title: '摘要', dataIndex: 'summary', ellipsis: true }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'playground',
              label: '权限仿真与调试台',
              children: <McpPlaygroundTab assets={assets} users={users} tokens={tokens} tools={tools} />
            }
          ]}
        />
      </Card>

      <Modal
        title="签发 Web MCP 访问令牌"
        open={tokenModalOpen}
        onCancel={() => setTokenModalOpen(false)}
        okText="签发令牌"
        onOk={() => void handleCreateToken()}
      >
        <Form form={tokenForm} layout="vertical" size="small">
          <Form.Item name="name" label="令牌名称" rules={[{ required: true, message: '请输入令牌名称' }]}>
            <Input placeholder="例如：Cursor 本地开发接入" />
          </Form.Item>
          <Form.Item name="userId" label="绑定用户（留空绑定当前管理员）">
            <Select
              allowClear
              showSearch
              optionFilterProp="label"
              options={users.map((u) => ({ value: u.id, label: `${u.displayName} (${u.username})` }))}
            />
          </Form.Item>
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
            <Form.Item name="maxPermission" label="令牌最高权限" rules={[{ required: true }]}>
              <Select
                options={['schema', 'read_only', 'data_write', 'full_access'].map((k) => ({
                  value: k,
                  label: PERM_LABELS[k]
                }))}
              />
            </Form.Item>
            <Form.Item name="expireDays" label="有效天数（0 为永久）">
              <InputNumber min={0} max={3650} style={{ width: '100%' }} />
            </Form.Item>
          </div>
          <Form.Item name="allowedAssetIds" label="限定可访问连接（留空遵循用户与策略范围）">
            <Select
              mode="multiple"
              allowClear
              options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))}
            />
          </Form.Item>
          <div style={{ display: 'grid', gridTemplateColumns: '2fr 1fr', gap: 12 }}>
            <Form.Item name="allowedCidrsText" label="IP / CIDR 白名单（逗号分隔，留空不限）">
              <Input placeholder="例如：127.0.0.1/32, 10.0.0.0/8" />
            </Form.Item>
            <Form.Item name="rateLimitRpm" label="限流上限 (RPM，0 不限)">
              <InputNumber min={0} max={10000} style={{ width: '100%' }} />
            </Form.Item>
          </div>
        </Form>
      </Modal>

      <Modal
        title={`库级作用域配置 · ${scopeAsset?.assetName || ''}`}
        open={Boolean(scopeAsset)}
        width={600}
        onCancel={() => setScopeAsset(null)}
        okText="应用草稿"
        onOk={applyScopeModal}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          <Space>
            <span>允许访问未单独列出的其他数据库</span>
            <Switch checked={scopeAllDbs} onChange={setScopeAllDbs} />
          </Space>
          <Space>
            <Input
              size="small" style={{ width: 220 }} placeholder="手动添加数据库名"
              value={scopeNewDb} onChange={(e) => setScopeNewDb(e.target.value)}
            />
            <Button
              size="small"
              onClick={() => {
                const name = scopeNewDb.trim();
                if (!name) return;
                setScopeDbList((prev) => (prev.includes(name) ? prev : [...prev, name].sort()));
                setScopeRows((prev) => ({ ...prev, [name]: prev[name] || 'read_only' }));
                setScopeNewDb('');
              }}
            >
              添加库
            </Button>
          </Space>
          <Table
            rowKey={(dbName) => dbName}
            size="small"
            loading={scopeLoading}
            pagination={{ pageSize: 8, size: 'small' }}
            dataSource={scopeDbList}
            locale={{ emptyText: '暂未发现数据库，可在上方手动添加' }}
            columns={[
              { title: '数据库名', render: (_, dbName: string) => <span className="qs-mono">{dbName}</span> },
              {
                title: 'MCP 权限',
                width: 170,
                render: (_, dbName: string) => (
                  <Select
                    size="small" style={{ width: 140 }}
                    value={scopeRows[dbName] || 'inherit'}
                    onChange={(v) => setScopeRows((prev) => ({ ...prev, [dbName]: v }))}
                    options={['inherit', 'disabled', 'schema', 'read_only', 'data_write', 'full_access'].map((k) => ({ value: k, label: PERM_LABELS[k] }))}
                  />
                )
              }
            ]}
          />
        </Space>
      </Modal>
    </Space>
  );
};
