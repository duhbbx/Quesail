import React, { useEffect, useState } from 'react';
import { Button, Card, Empty, Input, Space, Switch, Table, Tag, Typography, message } from 'antd';
import { ApartmentOutlined, ReloadOutlined, SaveOutlined } from '@ant-design/icons';
import { enterpriseNextApi, type TelemetryTraceItem } from '../../api/enterpriseNextClient';
import { useApp } from '../../contexts/AppContext';
import { showErrorModal } from '../ErrorDialog';

export const TraceWaterfallPanel: React.FC = () => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [traces, setTraces] = useState<TelemetryTraceItem[]>([]);
  const [selected, setSelected] = useState<TelemetryTraceItem | null>(null);
  const [search, setSearch] = useState('');
  const [loading, setLoading] = useState(false);
  const [cfg, setCfg] = useState({ enabled: true, serviceName: 'quesail-web-api', otlpEndpoint: '', sampleRate: 1.0 });

  const loadTraces = async () => {
    setLoading(true);
    try {
      const res = await enterpriseNextApi.listTelemetryTraces(search);
      setTraces(res.items || []);
      setCfg(res.config);
      if (res.items.length > 0 && !selected) setSelected(res.items[0]);
    } catch (e: unknown) {
      showErrorModal({ title: '加载全链路追踪数据失败', error: e });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void loadTraces();
  }, []);

  const handleSaveCfg = async () => {
    try {
      await enterpriseNextApi.saveTelemetryConfig(cfg);
      message.success('OpenTelemetry 采样与 OTLP 导出配置已保存');
    } catch (e: unknown) {
      showErrorModal({ title: '保存 OpenTelemetry 配置失败', error: e });
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title={
          <Space>
            <ApartmentOutlined />
            <span>OpenTelemetry 全链路追踪 (Web → Go → quesail-worker → DB)</span>
          </Space>
        }
        extra={
          <Space wrap>
            <Switch size="small" checked={cfg.enabled} onChange={(v) => setCfg({ ...cfg, enabled: v })} />
            <Input
              size="small"
              style={{ width: 230 }}
              placeholder="OTLP/HTTP Endpoint (可选)"
              value={cfg.otlpEndpoint}
              onChange={(e) => setCfg({ ...cfg, otlpEndpoint: e.target.value })}
            />
            <Button size="small" icon={<SaveOutlined />} onClick={handleSaveCfg}>
              保存导出配置
            </Button>
            <Input.Search
              size="small"
              style={{ width: 190 }}
              placeholder="检索 TraceID / 路径"
              value={search}
              onChange={(e) => setSearch(e.target.value)}
              onSearch={() => void loadTraces()}
            />
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadTraces()}>
              刷新
            </Button>
          </Space>
        }
      >
        <div style={{ display: 'grid', gridTemplateColumns: '1fr 1.2fr', gap: 12 }}>
          <Table
            size="small"
            pagination={{ pageSize: 8 }}
            rowKey="traceId"
            dataSource={traces}
            onRow={(r) => ({ style: { cursor: 'pointer' }, onClick: () => setSelected(r) })}
            columns={[
              { title: '根操作', dataIndex: 'rootName', ellipsis: true },
              {
                title: '状态',
                dataIndex: 'status',
                width: 70,
                render: (v: string) => <Tag color={v === 'error' ? 'red' : 'green'}>{v}</Tag>
              },
              {
                title: '耗时',
                dataIndex: 'totalDurationMs',
                width: 85,
                render: (v: number) => `${v.toFixed(1)} ms`
              }
            ]}
          />

          <div style={{ padding: 10, borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}>
            {selected ? (
              <Space direction="vertical" size={8} style={{ width: '100%' }}>
                <Space style={{ justifyContent: 'space-between', width: '100%' }}>
                  <Typography.Text strong className="qs-mono" style={{ fontSize: 12 }}>
                    TraceID: {selected.traceId}
                  </Typography.Text>
                  <Tag color="blue">{selected.totalDurationMs.toFixed(2)} ms</Tag>
                </Space>
                {(selected.spans || []).map((sp) => {
                  const pct =
                    selected.totalDurationMs > 0
                      ? Math.max(4, Math.min(100, (sp.durationMs / selected.totalDurationMs) * 100))
                      : 100;
                  return (
                    <div
                      key={sp.spanId}
                      style={{
                        padding: 8,
                        borderRadius: 6,
                        background: c.bgSurface,
                        border: `1px solid ${c.borderSubtle}`
                      }}
                    >
                      <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 4, fontSize: 12 }}>
                        <Space size={6}>
                          <Tag color="blue">{sp.layer}</Tag>
                          <span className="qs-mono">{sp.name}</span>
                        </Space>
                        <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>
                          {sp.durationMs.toFixed(2)} ms
                        </Typography.Text>
                      </div>
                      <div style={{ height: 6, borderRadius: 3, background: c.bgSubtle, overflow: 'hidden' }}>
                        <div
                          style={{
                            width: `${pct}%`,
                            height: '100%',
                            background: sp.status === 'error' ? c.danger : c.accent
                          }}
                        />
                      </div>
                    </div>
                  );
                })}
              </Space>
            ) : (
              <Empty description="点击左侧 Trace 查看 Span 瀑布图" />
            )}
          </div>
        </div>
      </Card>
    </Space>
  );
};
