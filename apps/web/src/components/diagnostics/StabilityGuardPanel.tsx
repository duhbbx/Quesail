import React, { useEffect, useState } from 'react';
import { Button, Card, InputNumber, Space, Switch, Table, Tag, Typography, message } from 'antd';
import { ReloadOutlined, SafetyCertificateOutlined, SaveOutlined } from '@ant-design/icons';
import { enterpriseNextApi, type QueryGuardSnapshot } from '../../api/enterpriseNextClient';
import { realtimeEvents } from '../../api/realtime';
import { useApp } from '../../contexts/AppContext';
import { showErrorModal } from '../ErrorDialog';

export const StabilityGuardPanel: React.FC = () => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [snapshot, setSnapshot] = useState<QueryGuardSnapshot | null>(null);
  const [transport, setTransport] = useState(() => realtimeEvents.getTransportStats());
  const [loading, setLoading] = useState(false);

  const loadAll = async () => {
    setLoading(true);
    try {
      const res = await enterpriseNextApi.getStabilityGuard();
      setSnapshot(res);
      setTransport(realtimeEvents.getTransportStats());
    } catch (e: unknown) {
      showErrorModal({ title: '加载高并发配额与熔断状态失败', error: e });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void loadAll();
  }, []);

  const handleSaveCfg = async () => {
    if (!snapshot) return;
    try {
      const res = await enterpriseNextApi.saveStabilityGuardConfig(snapshot.config);
      setSnapshot({ ...snapshot, config: res.config });
      message.success('并发查询配额与慢查询熔断阈值已保存');
    } catch (e: unknown) {
      showErrorModal({ title: '更新稳定性守卫配置失败', error: e });
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title="Web 多标签页 BroadcastChannel 共享长连接状态"
        extra={
          <Button size="small" icon={<ReloadOutlined />} onClick={() => setTransport(realtimeEvents.getTransportStats())}>
            刷新通道状态
          </Button>
        }
      >
        <Space wrap size={16}>
          <Tag color={transport.isLeader ? 'green' : 'blue'}>
            {transport.isLeader ? 'Leader 主连接标签页 (持有唯一 SSE 长连接)' : 'Follower 从标签页 (复用共享通道)'}
          </Tag>
          <Tag>通道状态: {transport.status}</Tag>
          <Tag>同源共享标签页数: {transport.peerTabCount}</Tag>
          <Typography.Text className="qs-mono" style={{ fontSize: 12, color: c.textMuted }}>
            TabID: {transport.tabId}
          </Typography.Text>
        </Space>
      </Card>

      {snapshot && (
        <Card
          size="small"
          title={
            <Space>
              <SafetyCertificateOutlined />
              <span>单租户 / 单资产并发查询配额与慢查询熔断器</span>
            </Space>
          }
          extra={
            <Space>
              <Tag color="orange">累计限流/熔断拦截: {snapshot.totalRejected}</Tag>
              <Tag color="red">触发熔断次数: {snapshot.totalTripped}</Tag>
              <Button size="small" icon={<SaveOutlined />} type="primary" onClick={handleSaveCfg}>
                保存阈值
              </Button>
              <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadAll()}>
                刷新
              </Button>
            </Space>
          }
        >
          <Space wrap size={16} style={{ marginBottom: 12 }}>
            <Space size={6}>
              <Switch
                size="small"
                checked={snapshot.config.enabled}
                onChange={(v) => setSnapshot({ ...snapshot, config: { ...snapshot.config, enabled: v } })}
              />
              <Typography.Text style={{ fontSize: 12 }}>启用守卫</Typography.Text>
            </Space>
            <InputNumber
              size="small"
              addonBefore="单租户最大并发"
              min={1}
              max={100}
              value={snapshot.config.maxConcurrentPerTenant}
              onChange={(v) =>
                setSnapshot({ ...snapshot, config: { ...snapshot.config, maxConcurrentPerTenant: v || 8 } })
              }
            />
            <InputNumber
              size="small"
              addonBefore="单资产最大并发"
              min={1}
              max={200}
              value={snapshot.config.maxConcurrentPerAsset}
              onChange={(v) =>
                setSnapshot({ ...snapshot, config: { ...snapshot.config, maxConcurrentPerAsset: v || 16 } })
              }
            />
            <InputNumber
              size="small"
              addonBefore="慢查询阈值(ms)"
              min={500}
              max={120000}
              value={snapshot.config.slowThresholdMs}
              onChange={(v) => setSnapshot({ ...snapshot, config: { ...snapshot.config, slowThresholdMs: v || 10000 } })}
            />
            <InputNumber
              size="small"
              addonBefore="触发熔断次数"
              min={1}
              max={50}
              value={snapshot.config.breakerTripCount}
              onChange={(v) => setSnapshot({ ...snapshot, config: { ...snapshot.config, breakerTripCount: v || 5 } })}
            />
          </Space>

          <Table
            size="small"
            pagination={false}
            rowKey="assetId"
            dataSource={snapshot.assets}
            columns={[
              { title: '资产 ID', dataIndex: 'assetId', className: 'qs-mono' },
              { title: '当前并发查询', dataIndex: 'inFlight', width: 120 },
              {
                title: '熔断器状态',
                dataIndex: 'state',
                width: 110,
                render: (v: string) => (
                  <Tag color={v === 'open' ? 'red' : v === 'half_open' ? 'gold' : 'green'}>{v}</Tag>
                )
              },
              { title: '窗口内慢查询数', dataIndex: 'recentSlowCount', width: 130 },
              { title: '最近触发原因', dataIndex: 'lastReason' },
              {
                title: '操作',
                width: 110,
                render: (_, r) => (
                  <Button
                    size="small"
                    onClick={async () => {
                      await enterpriseNextApi.resetStabilityGuardAsset(r.assetId);
                      message.success('已手动重置该资产熔断器');
                      await loadAll();
                    }}
                  >
                    重置熔断
                  </Button>
                )
              }
            ]}
          />
        </Card>
      )}
    </Space>
  );
};
