import React, { useEffect, useState } from 'react';
import { Alert, Button, Card, Empty, Input, InputNumber, Space, Tag, Typography, message } from 'antd';
import { DeploymentUnitOutlined, ReloadOutlined, ThunderboltOutlined } from '@ant-design/icons';
import { enterpriseNextApi, type EdgeTopologyNode } from '../../api/enterpriseNextClient';
import { useApp } from '../../contexts/AppContext';
import { showErrorModal } from '../ErrorDialog';

export const EdgeTopologyGraph: React.FC = () => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [zones, setZones] = useState<Record<string, EdgeTopologyNode[]>>({});
  const [loading, setLoading] = useState(false);
  const [primaryZone, setPrimaryZone] = useState('');
  const [fallbackZone, setFallbackZone] = useState('');
  const [targetHost, setTargetHost] = useState('127.0.0.1');
  const [targetPort, setTargetPort] = useState<number>(5432);
  const [testing, setTesting] = useState(false);
  const [hops, setHops] = useState<Array<{ zoneId: string; agentId?: string; ok: boolean; latencyMs: number; error?: string }>>([]);

  const loadTopology = async () => {
    setLoading(true);
    try {
      const res = await enterpriseNextApi.getEdgeTopology();
      const zMap = res.zones || {};
      setZones(zMap);
      const keys = Object.keys(zMap);
      if (!primaryZone && keys.length > 0) setPrimaryZone(keys[0]);
    } catch (e: unknown) {
      showErrorModal({ title: '加载 VPC 网域拓扑失败', error: e });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void loadTopology();
  }, []);

  const handleFailoverTest = async () => {
    const zone = primaryZone.trim() || Object.keys(zones)[0];
    if (!zone) {
      message.warning('请先创建并注册至少一个 VPC 网域');
      return;
    }
    setTesting(true);
    try {
      const res = await enterpriseNextApi.testEdgeFailover(zone, {
        fallbackZones: fallbackZone.trim() ? [fallbackZone.trim()] : [],
        host: targetHost.trim() || '127.0.0.1',
        port: targetPort || 5432
      });
      setHops(res.hops || []);
      if (res.ok) message.success('跨 VPC 多节点故障切换拨测成功');
      else message.warning(`拨测未连通：${res.error || '全部网域节点不可用'}`);
    } catch (e: unknown) {
      showErrorModal({ title: '执行多节点故障切换测试失败', error: e });
    } finally {
      setTesting(false);
    }
  };

  const zoneEntries = Object.entries(zones);

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title={
          <Space>
            <DeploymentUnitOutlined />
            <span>跨 VPC mTLS 反向隧道与多级跳板网域拓扑</span>
          </Space>
        }
        extra={
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadTopology()}>
            刷新拓扑
          </Button>
        }
      >
        <div
          style={{
            padding: 10,
            borderRadius: 6,
            background: c.bgSubtle,
            border: `1px solid ${c.borderSubtle}`,
            marginBottom: 12,
            display: 'flex',
            flexWrap: 'wrap',
            gap: 8,
            alignItems: 'center'
          }}
        >
          <Input size="small" style={{ width: 150 }} placeholder="主网域 ZoneID" value={primaryZone} onChange={(e) => setPrimaryZone(e.target.value)} />
          <Input size="small" style={{ width: 150 }} placeholder="备网域 ZoneID (可选)" value={fallbackZone} onChange={(e) => setFallbackZone(e.target.value)} />
          <Input size="small" style={{ width: 150 }} placeholder="内网目标 Host" value={targetHost} onChange={(e) => setTargetHost(e.target.value)} />
          <InputNumber size="small" min={1} max={65535} value={targetPort} onChange={(v) => setTargetPort(v || 5432)} />
          <Button size="small" type="primary" icon={<ThunderboltOutlined />} loading={testing} onClick={handleFailoverTest}>
            执行多节点故障切换测试
          </Button>
        </div>

        {zoneEntries.length === 0 ? (
          <Empty description="暂无已注册的 Edge Agent 网域节点" />
        ) : (
          <div style={{ display: 'grid', gridTemplateColumns: 'repeat(auto-fill, minmax(280px, 1fr))', gap: 12 }}>
            {zoneEntries.map(([zoneId, nodes]) => (
              <div
                key={zoneId}
                style={{
                  padding: 12,
                  borderRadius: 8,
                  background: c.bgSurface,
                  border: `1px solid ${c.border}`
                }}
              >
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 8 }}>
                  <Typography.Text strong style={{ color: c.textPrimary }}>
                    网域: {zoneId}
                  </Typography.Text>
                  <Tag color="blue">{nodes.length} 节点</Tag>
                </div>
                <Space direction="vertical" size={6} style={{ width: '100%' }}>
                  {nodes.map((node) => (
                    <div
                      key={node.agentId}
                      style={{
                        padding: 8,
                        borderRadius: 6,
                        background: c.bgSubtle,
                        border: `1px solid ${node.online ? c.accentBorder : c.borderSubtle}`
                      }}
                    >
                      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 6 }}>
                        <Typography.Text strong style={{ fontSize: 12 }}>
                          {node.agentName}
                        </Typography.Text>
                        <Space size={4}>
                          {node.mtlsEnabled && <Tag color="purple">mTLS</Tag>}
                          <Tag
                            color={
                              node.healthState === 'healthy'
                                ? 'success'
                                : node.healthState === 'degraded'
                                ? 'warning'
                                : node.healthState === 'unhealthy'
                                ? 'error'
                                : 'default'
                            }
                          >
                            {node.healthState}
                          </Tag>
                        </Space>
                      </div>
                      <div style={{ fontSize: 11, color: c.textMuted, marginTop: 4 }}>
                        隧道: {node.activeTunnels} · 失败: {node.failures}
                        {node.parentZone ? ` · 上级跳板: ${node.parentZone}` : ''}
                      </div>
                    </div>
                  ))}
                </Space>
              </div>
            ))}
          </div>
        )}

        {hops.length > 0 && (
          <div style={{ marginTop: 12, display: 'flex', flexDirection: 'column', gap: 6 }}>
            {hops.map((h, i) => (
              <Alert
                key={i}
                type={h.ok ? 'success' : 'warning'}
                showIcon
                message={`跳点 #${i + 1}: Zone=${h.zoneId} Agent=${h.agentId || '-'} · ${h.latencyMs}ms`}
                description={h.error || 'TCP 隧道握手成功'}
              />
            ))}
          </div>
        )}
      </Card>
    </Space>
  );
};
