import React, { useState } from 'react';
import { Button, Card, Input, Select, Space, Table, Tag, Typography, message } from 'antd';
import { PlayCircleOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import {
  aiMcpApi,
  type MCPSimulateRow,
  type MCPTokenItem,
  type MCPToolAdminItem
} from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, UserItem } from '../../types/api';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';

interface McpPlaygroundTabProps {
  assets: AssetItem[];
  users: UserItem[];
  tokens: MCPTokenItem[];
  tools: MCPToolAdminItem[];
}

const PERM_LABEL: Record<string, string> = {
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

const LIMIT_LABEL: Record<string, string> = {
  none: '无限制',
  production: '生产上限只读',
  read_only_connection: '连接只读保护',
  propose_only: '全局仅提案',
  token_scope: '令牌权限上限',
  rbac_denied: 'RBAC 未授权',
  token_asset_denied: '令牌未授权该连接'
};

export const McpPlaygroundTab: React.FC<McpPlaygroundTabProps> = ({ assets, users, tokens, tools }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const dbAssets = assets.filter((a) => a.assetKind === 'database');

  // Simulation state
  const [simUserId, setSimUserId] = useState<string | undefined>(undefined);
  const [simTokenId, setSimTokenId] = useState<string | undefined>(undefined);
  const [simDb, setSimDb] = useState('');
  const [simLoading, setSimLoading] = useState(false);
  const [simRows, setSimRows] = useState<MCPSimulateRow[]>([]);
  const [simLabel, setSimLabel] = useState('');

  // Playground state
  const [pgTool, setPgTool] = useState<string>(tools[0]?.name || 'quesail_connections');
  const [pgUserId, setPgUserId] = useState<string | undefined>(undefined);
  const [pgArgsText, setPgArgsText] = useState('{}');
  const [pgLoading, setPgLoading] = useState(false);
  const [pgResult, setPgResult] = useState<{ ok: boolean; elapsedMs: number; text: string } | null>(null);

  const handleSimulate = async () => {
    setSimLoading(true);
    try {
      const res = await aiMcpApi.simulateMcp({
        userId: simUserId,
        tokenId: simTokenId,
        database: simDb.trim() || undefined
      });
      setSimRows(res.rows || []);
      setSimLabel(`用户 ${res.user}${res.token ? ` · 令牌 ${res.token}` : ''}`);
    } catch (err) {
      showErrorModal({ key: 'mcp-sim', title: '运行权限预览仿真失败', error: err });
    } finally {
      setSimLoading(false);
    }
  };

  const handleToolChange = (name: string) => {
    setPgTool(name);
    const firstConn = dbAssets[0]?.id || '<ASSET_ID>';
    const samples: Record<string, Record<string, unknown>> = {
      quesail_connections: {},
      quesail_catalog: { connection: firstConn },
      quesail_search: { connection: firstConn, keyword: 'order' },
      quesail_sample: { connection: firstConn, table: 'orders', limit: 5 },
      quesail_query: { connection: firstConn, sql: 'SELECT 1 AS ok' },
      quesail_select: { connection: firstConn, table: 'orders', limit: 5 },
      quesail_explain: { connection: firstConn, sql: 'SELECT 1' },
      quesail_health_inspect: { connection: firstConn }
    };
    setPgArgsText(JSON.stringify(samples[name] ?? {}, null, 2));
  };

  const handleRunPlayground = async () => {
    let parsedArgs: Record<string, unknown> = {};
    try {
      parsedArgs = JSON.parse(pgArgsText || '{}');
    } catch {
      message.warning('参数 JSON 格式无效，请检查后重试');
      return;
    }
    setPgLoading(true);
    try {
      const res = await aiMcpApi.runMcpPlayground({
        toolName: pgTool,
        arguments: parsedArgs,
        userId: pgUserId
      });
      setPgResult({
        ok: res.ok,
        elapsedMs: res.elapsedMs,
        text: JSON.stringify(res.result, null, 2)
      });
    } catch (err) {
      showErrorModal({ key: 'mcp-pg', title: 'MCP 在线调试执行失败', error: err });
    } finally {
      setPgLoading(false);
    }
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Card
        size="small"
        title={
          <Space size={6}>
            <SafetyCertificateOutlined />
            <span>权限预览仿真（RBAC ∩ MCP 策略 ∩ 环境限制 ∩ 令牌上限）</span>
          </Space>
        }
      >
        <Space wrap size={8} style={{ marginBottom: 10 }}>
          <Select
            allowClear
            showSearch
            optionFilterProp="label"
            style={{ width: 200 }}
            placeholder="选择模拟用户（默认当前）"
            value={simUserId}
            onChange={setSimUserId}
            options={users.map((u) => ({ value: u.id, label: `${u.displayName} (${u.username})` }))}
          />
          <Select
            allowClear
            showSearch
            optionFilterProp="label"
            style={{ width: 220 }}
            placeholder="可选：叠加 MCP 令牌"
            value={simTokenId}
            onChange={setSimTokenId}
            options={tokens.filter((t) => !t.revoked).map((t) => ({ value: t.id, label: `${t.name} (${t.maxPermission})` }))}
          />
          <Input
            style={{ width: 170 }}
            placeholder="可选数据库名"
            value={simDb}
            onChange={(e) => setSimDb(e.target.value)}
          />
          <Button type="primary" size="small" loading={simLoading} onClick={() => void handleSimulate()}>
            预览最终权限
          </Button>
          {simLabel && <Tag color="blue">{simLabel}</Tag>}
        </Space>
        <Table
          rowKey="assetId"
          size="small"
          pagination={{ pageSize: 8, size: 'small' }}
          dataSource={simRows}
          locale={{ emptyText: '选择用户或令牌后点击「预览最终权限」' }}
          columns={[
            {
              title: '数据库连接',
              render: (_: unknown, r: MCPSimulateRow) => (
                <Space size={6}>
                  <span style={{ fontWeight: 500 }}>{r.assetName}</span>
                  <EnvBadge env={r.envTier as 'dev' | 'test' | 'staging' | 'prod'} />
                </Space>
              )
            },
            {
              title: 'RBAC',
              dataIndex: 'rbacAllowed',
              width: 85,
              render: (v: boolean) => <Tag color={v ? 'success' : 'error'}>{v ? '允许' : '拒绝'}</Tag>
            },
            {
              title: '令牌范围',
              dataIndex: 'tokenAllowed',
              width: 90,
              render: (v: boolean) => <Tag color={v ? 'success' : 'warning'}>{v ? '允许' : '受限'}</Tag>
            },
            {
              title: '最终有效权限',
              dataIndex: 'effective',
              width: 120,
              render: (v: string) => <Tag color={PERM_COLOR[v] || 'default'}>{PERM_LABEL[v] || v}</Tag>
            },
            {
              title: '限制原因',
              dataIndex: 'limit',
              render: (v: string) => <Typography.Text type="secondary">{LIMIT_LABEL[v] || v}</Typography.Text>
            }
          ]}
        />
      </Card>

      <Card
        size="small"
        title={
          <Space size={6}>
            <PlayCircleOutlined />
            <span>MCP 在线调试台</span>
          </Space>
        }
      >
        <Space wrap size={8} style={{ marginBottom: 8 }}>
          <Select
            showSearch
            style={{ width: 240 }}
            value={pgTool}
            onChange={handleToolChange}
            options={tools.map((t) => ({ value: t.name, label: `${t.name} (${t.title})` }))}
          />
          <Select
            allowClear
            showSearch
            optionFilterProp="label"
            style={{ width: 200 }}
            placeholder="模拟用户身份（默认当前）"
            value={pgUserId}
            onChange={setPgUserId}
            options={users.map((u) => ({ value: u.id, label: `${u.displayName} (${u.username})` }))}
          />
          <Button type="primary" size="small" icon={<PlayCircleOutlined />} loading={pgLoading} onClick={() => void handleRunPlayground()}>
            运行调试
          </Button>
          {pgResult && (
            <Tag color={pgResult.ok ? 'success' : 'error'}>
              {pgResult.ok ? '调用成功' : '已拦截/失败'} · {pgResult.elapsedMs} ms
            </Tag>
          )}
        </Space>
        <Input.TextArea
          rows={5}
          className="qs-mono"
          value={pgArgsText}
          onChange={(e) => setPgArgsText(e.target.value)}
          placeholder='{"connection": "...", "sql": "SELECT 1"}'
        />
        {pgResult && (
          <pre
            className="qs-mono"
            style={{
              marginTop: 10,
              marginBottom: 0,
              padding: 10,
              borderRadius: 6,
              maxHeight: 280,
              overflow: 'auto',
              fontSize: 11.5,
              background: c.bgSubtle,
              border: `1px solid ${c.borderSubtle}`
            }}
          >
            {pgResult.text}
          </pre>
        )}
      </Card>
    </Space>
  );
};
