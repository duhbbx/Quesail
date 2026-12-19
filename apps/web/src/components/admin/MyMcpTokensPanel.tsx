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
  Table,
  Tabs,
  Tag,
  message
} from 'antd';
import { CopyOutlined, KeyOutlined, ReloadOutlined } from '@ant-design/icons';
import { aiMcpApi, type MCPClientSnippets, type MCPTokenItem } from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import { showErrorModal } from '../ErrorDialog';

const PERM_ORDER = ['schema', 'read_only', 'data_write', 'full_access'];
const PERM_LABEL: Record<string, string> = {
  schema: '仅结构',
  read_only: '只读',
  data_write: '数据读写',
  full_access: '完全访问'
};

function copyText(text: string, label: string) {
  navigator.clipboard?.writeText(text).then(
    () => message.success(`已复制${label}`),
    () => message.warning('复制失败，请手动选中复制')
  );
}

export const MyMcpTokensPanel: React.FC = () => {
  const { assets, themeSpec } = useApp();
  const c = themeSpec.colors;
  const dbAssets = assets.filter((a) => a.assetKind === 'database');

  const [loading, setLoading] = useState(false);
  const [allowed, setAllowed] = useState(true);
  const [maxPermission, setMaxPermission] = useState('read_only');
  const [maxDays, setMaxDays] = useState(30);
  const [endpoint, setEndpoint] = useState('');
  const [items, setItems] = useState<MCPTokenItem[]>([]);

  const [modalOpen, setModalOpen] = useState(false);
  const [created, setCreated] = useState<{ token: string; snippets: MCPClientSnippets } | null>(null);
  const [form] = Form.useForm();

  const loadMine = useCallback(async () => {
    setLoading(true);
    try {
      const res = await aiMcpApi.listMyMcpTokens();
      setAllowed(res.allowed);
      setMaxPermission(res.maxPermission);
      setMaxDays(res.maxDays);
      setEndpoint(res.endpoint);
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'my-mcp-tokens', title: '加载个人 MCP 令牌失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadMine();
  }, [loadMine]);

  const maxRank = PERM_ORDER.indexOf(maxPermission);
  const allowedPermOptions = PERM_ORDER.filter((_, idx) => idx <= (maxRank >= 0 ? maxRank : 1)).map((k) => ({
    value: k,
    label: PERM_LABEL[k]
  }));

  const handleCreate = async () => {
    const vals = await form.validateFields();
    const cidrs = String(vals.allowedCidrsText || '')
      .split(/[\s,;]+/)
      .map((s) => s.trim())
      .filter(Boolean);
    try {
      const res = await aiMcpApi.createMyMcpToken({
        name: vals.name,
        maxPermission: vals.maxPermission,
        allowedAssetIds: vals.allowedAssetIds || [],
        expireDays: Number(vals.expireDays ?? maxDays),
        allowedCidrs: cidrs,
        rateLimitRpm: Number(vals.rateLimitRpm || 0)
      });
      setCreated({ token: res.token, snippets: res.snippets });
      setModalOpen(false);
      form.resetFields();
      await loadMine();
    } catch (err) {
      showErrorModal({ key: 'my-mcp-create', title: '签发个人 MCP 令牌失败', error: err });
    }
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Card
        size="small"
        title="我的 MCP 访问令牌"
        extra={
          <Space size={6}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadMine()}>
              刷新
            </Button>
            <Button
              size="small"
              type="primary"
              icon={<KeyOutlined />}
              disabled={!allowed}
              onClick={() => {
                form.resetFields();
                form.setFieldsValue({ maxPermission, expireDays: Math.min(30, maxDays), allowedAssetIds: [] });
                setModalOpen(true);
              }}
            >
              签发个人令牌
            </Button>
          </Space>
        }
      >
        {!allowed ? (
          <Alert type="warning" showIcon message="管理员尚未开启个人自助签发 MCP 令牌，或已关闭 Web MCP 服务。" />
        ) : (
          <Alert
            type="info"
            showIcon
            style={{ marginBottom: 10 }}
            message={`接入地址：${endpoint || `${window.location.origin}/api/v1/mcp`} · 权限上限：${PERM_LABEL[maxPermission] || maxPermission} · 最长有效期：${maxDays} 天（自动绑定当前账号 RBAC 权限）`}
          />
        )}

        {created && (
          <Card
            size="small"
            style={{ marginBottom: 12, background: c.bgSubtle, borderColor: c.accentBorder }}
            title="新令牌已生成（明文仅展示一次，以下客户端配置已自动填入令牌）"
            extra={<Button size="small" onClick={() => setCreated(null)}>关闭提示</Button>}
          >
            <Space style={{ marginBottom: 8 }}>
              <span className="qs-mono" style={{ fontWeight: 600 }}>{created.token}</span>
              <Button size="small" icon={<CopyOutlined />} onClick={() => copyText(created.token, 'MCP 令牌')}>
                复制令牌
              </Button>
            </Space>
            <Tabs
              size="small"
              items={[
                { key: 'cursor', label: 'Cursor', text: created.snippets.cursor },
                { key: 'claude', label: 'Claude Desktop', text: created.snippets.claudeDesktop },
                { key: 'vscode', label: 'VS Code', text: created.snippets.vscode },
                { key: 'codex', label: 'Codex CLI', text: created.snippets.codex }
              ].map((it) => ({
                key: it.key,
                label: it.label,
                children: (
                  <Space direction="vertical" style={{ width: '100%' }} size={4}>
                    <Button size="small" icon={<CopyOutlined />} onClick={() => copyText(it.text, `${it.label} 配置`)}>
                      复制配置
                    </Button>
                    <pre className="qs-mono" style={{ margin: 0, padding: 8, fontSize: 11.5, background: c.bgSurface, border: `1px solid ${c.borderSubtle}`, overflowX: 'auto' }}>
                      {it.text}
                    </pre>
                  </Space>
                )
              }))}
            />
          </Card>
        )}

        <Table
          rowKey="id"
          size="small"
          loading={loading}
          pagination={false}
          dataSource={items}
          locale={{ emptyText: '暂无个人 MCP 令牌' }}
          columns={[
            { title: '名称', dataIndex: 'name' },
            { title: '前缀', dataIndex: 'tokenPrefix', render: (v: string) => <span className="qs-mono">{v}</span> },
            { title: '最高权限', dataIndex: 'maxPermission', render: (v: string) => <Tag color="blue">{PERM_LABEL[v] || v}</Tag> },
            {
              title: '状态',
              render: (_: unknown, r: MCPTokenItem) =>
                r.revoked ? <Tag color="error">已吊销</Tag> : r.expireMs > 0 && r.expireMs <= Date.now() ? <Tag color="warning">已过期</Tag> : <Tag color="success">有效</Tag>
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
              title: '到期时间',
              dataIndex: 'expireMs',
              render: (ms: number) => (ms > 0 ? new Date(ms).toLocaleDateString() : '永久')
            },
            {
              title: '操作',
              width: 140,
              render: (_: unknown, r: MCPTokenItem) =>
                !r.revoked && (
                  <Space size={4}>
                    <Popconfirm
                      title={`确认轮换「${r.name}」？旧密钥将立即失效`}
                      onConfirm={async () => {
                        const res = await aiMcpApi.rotateMyMcpToken(r.id);
                        setCreated({ token: res.token, snippets: res.snippets });
                        message.success('已轮换并生成新密钥');
                        await loadMine();
                      }}
                    >
                      <Button size="small">轮换</Button>
                    </Popconfirm>
                    <Popconfirm
                      title={`确认吊销「${r.name}」？`}
                      onConfirm={async () => {
                        await aiMcpApi.revokeMyMcpToken(r.id);
                        message.success('已吊销');
                        await loadMine();
                      }}
                    >
                      <Button size="small" danger>吊销</Button>
                    </Popconfirm>
                  </Space>
                )
            }
          ]}
        />
      </Card>

      <Modal title="签发个人 MCP 访问令牌" open={modalOpen} onCancel={() => setModalOpen(false)} okText="立即签发" onOk={() => void handleCreate()}>
        <Form form={form} layout="vertical" size="small">
          <Form.Item name="name" label="令牌名称" rules={[{ required: true, message: '请输入令牌名称' }]}>
            <Input placeholder="例如：本机 Cursor 接入" />
          </Form.Item>
          <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 12 }}>
            <Form.Item name="maxPermission" label="最高权限">
              <Select options={allowedPermOptions} />
            </Form.Item>
            <Form.Item name="expireDays" label={`有效天数 (上限 ${maxDays} 天)`}>
              <InputNumber min={1} max={maxDays} style={{ width: '100%' }} />
            </Form.Item>
          </div>
          <Form.Item name="allowedAssetIds" label="限定连接（留空遵循当前账号全部授权）">
            <Select mode="multiple" allowClear options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))} />
          </Form.Item>
          <div style={{ display: 'grid', gridTemplateColumns: '2fr 1fr', gap: 12 }}>
            <Form.Item name="allowedCidrsText" label="IP / CIDR 白名单（逗号分隔，留空不限）">
              <Input placeholder="例如：127.0.0.1/32, 192.168.1.0/24" />
            </Form.Item>
            <Form.Item name="rateLimitRpm" label="限流上限 (RPM，0 不限)">
              <InputNumber min={0} max={10000} style={{ width: '100%' }} />
            </Form.Item>
          </div>
        </Form>
      </Modal>
    </Space>
  );
};
