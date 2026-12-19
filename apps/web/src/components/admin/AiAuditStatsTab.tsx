import React, { useCallback, useEffect, useState } from 'react';
import { Button, Card, Space, Statistic, Table, Tag, Typography } from 'antd';
import { ReloadOutlined } from '@ant-design/icons';
import { aiMcpApi, type AIChatAuditItem, type AIStatsResponse } from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import { showErrorModal } from '../ErrorDialog';

const STATUS_COLOR: Record<string, string> = {
  ok: 'success',
  fallback: 'warning',
  builtin: 'default',
  error: 'error'
};

export const AiAuditStatsTab: React.FC = () => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const [loading, setLoading] = useState(false);
  const [stats, setStats] = useState<AIStatsResponse | null>(null);
  const [audits, setAudits] = useState<AIChatAuditItem[]>([]);

  const loadData = useCallback(async () => {
    setLoading(true);
    try {
      const [sRes, aRes] = await Promise.all([aiMcpApi.getAdminAiStats(), aiMcpApi.listAdminAiAudit()]);
      setStats(sRes);
      setAudits(aRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'ai-audit-load', title: '加载 AI 调用统计与审计失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  const successRate =
    stats && stats.totalCalls > 0
      ? Math.round(((stats.successCalls + stats.fallbackCalls) / stats.totalCalls) * 100)
      : 0;

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
        <Typography.Text type="secondary" style={{ fontSize: 12.5 }}>
          统计最近 500 次 AI 助手调用量、估算 Token 消耗、备用模型接管与敏感脱敏次数。
        </Typography.Text>
        <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadData()}>
          刷新统计
        </Button>
      </div>

      <div style={{ display: 'grid', gridTemplateColumns: 'repeat(auto-fit, minmax(140px, 1fr))', gap: 10 }}>
        <Card size="small" style={{ background: c.bgSubtle }}>
          <Statistic title="总调用次数" value={stats?.totalCalls ?? 0} />
        </Card>
        <Card size="small" style={{ background: c.bgSubtle }}>
          <Statistic title="远端成功率" value={successRate} suffix="%" />
        </Card>
        <Card size="small" style={{ background: c.bgSubtle }}>
          <Statistic title="备用/内置回退" value={(stats?.fallbackCalls ?? 0) + (stats?.builtinCalls ?? 0)} />
        </Card>
        <Card size="small" style={{ background: c.bgSubtle }}>
          <Statistic
            title="估算 Tokens"
            value={(stats?.totalPromptTokens ?? 0) + (stats?.totalOutputTokens ?? 0)}
          />
        </Card>
        <Card size="small" style={{ background: c.bgSubtle }}>
          <Statistic title="PII 脱敏次数" value={stats?.totalRedacted ?? 0} />
        </Card>
        <Card size="small" style={{ background: c.bgSubtle }}>
          <Statistic title="平均耗时" value={stats?.avgElapsedMs ?? 0} suffix="ms" />
        </Card>
      </div>

      {(stats?.byModel?.length ?? 0) > 0 && (
        <Card size="small" title="按模型统计">
          <Space wrap size={8}>
            {stats!.byModel.map((m) => (
              <Tag key={m.name} color="blue" style={{ padding: '2px 8px' }}>
                {m.name} · {m.calls} 次 · 约 {m.tokens.toLocaleString()} tokens
              </Tag>
            ))}
          </Space>
        </Card>
      )}

      <Card size="small" title={`AI 调用审计明细 (${audits.length})`}>
        <Table
          rowKey="id"
          size="small"
          loading={loading}
          dataSource={audits}
          pagination={{ pageSize: 15, size: 'small' }}
          columns={[
            {
              title: '时间',
              dataIndex: 'createdMs',
              width: 165,
              render: (ms: number) => new Date(ms).toLocaleString()
            },
            { title: '用户', dataIndex: 'username', width: 110 },
            { title: '模型', dataIndex: 'modelName', width: 160, render: (v?: string) => v || '-' },
            { title: '连接', dataIndex: 'assetName', width: 140, render: (v?: string) => v || '-' },
            { title: '模式', dataIndex: 'mode', width: 100, render: (v: string) => <Tag>{v}</Tag> },
            {
              title: '状态',
              dataIndex: 'status',
              width: 110,
              render: (st: string, r: AIChatAuditItem) => (
                <Space size={4}>
                  <Tag color={STATUS_COLOR[st] || 'default'}>{st.toUpperCase()}</Tag>
                  {r.fallbackFrom && <Tag color="gold">接管</Tag>}
                </Space>
              )
            },
            {
              title: 'Tokens (入/出)',
              width: 120,
              render: (_: unknown, r: AIChatAuditItem) => `${r.estPromptTokens} / ${r.estOutputTokens}`
            },
            { title: '脱敏', dataIndex: 'redactedCount', width: 70 },
            { title: '耗时', dataIndex: 'elapsedMs', width: 85, render: (ms: number) => `${ms} ms` }
          ]}
        />
      </Card>
    </Space>
  );
};
