import React, { useCallback, useEffect, useState } from 'react';
import { Button, Card, InputNumber, Space, Switch, Table, Tag, Typography, message } from 'antd';
import { ReloadOutlined, SaveOutlined } from '@ant-design/icons';
import { enterpriseApi, type UEBAAlert, type UEBAConfig } from '../../api/enterpriseSuiteClient';
import { showErrorModal } from '../ErrorDialog';

export const UebaAlertsTab: React.FC = () => {
  const [cfg, setCfg] = useState<UEBAConfig>({
    enabled: true,
    maxQueriesPerMin: 120,
    quietHoursStart: 23,
    quietHoursEnd: 6,
    largeRowThreshold: 5000,
    autoAlert: true
  });
  const [alerts, setAlerts] = useState<UEBAAlert[]>([]);
  const [loading, setLoading] = useState(false);

  const load = useCallback(async () => {
    setLoading(true);
    try {
      const [cRes, aRes] = await Promise.all([enterpriseApi.getUEBAConfig(), enterpriseApi.listUEBAAlerts()]);
      setCfg(cRes.config);
      setAlerts(aRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'ueba-load', title: '加载 UEBA 监测失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void load();
  }, [load]);

  const handleSave = async () => {
    try {
      await enterpriseApi.saveUEBAConfig(cfg);
      message.success('UEBA 异常检测阈值已保存');
    } catch (err) {
      showErrorModal({ key: 'ueba-save', title: '保存 UEBA 配置失败', error: err });
    }
  };

  const handleAct = async (id: string, action: 'dismiss' | 'mitigate') => {
    try {
      await enterpriseApi.mitigateUEBAAlert(id, action);
      message.success(action === 'dismiss' ? '已忽略告警' : '已标记止血处置');
      void load();
    } catch (err) {
      showErrorModal({ key: 'ueba-act', title: '处置告警失败', error: err });
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title="UEBA 异常拖库检测基线"
        extra={
          <Space size={6}>
            <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>
            <Button size="small" type="primary" icon={<SaveOutlined />} onClick={() => void handleSave()}>保存基线</Button>
          </Space>
        }
      >
        <Space wrap size={16}>
          <Space size={6}>
            <Typography.Text style={{ fontSize: 12 }}>启用检测</Typography.Text>
            <Switch size="small" checked={cfg.enabled} onChange={(v) => setCfg((p) => ({ ...p, enabled: v }))} />
          </Space>
          <InputNumber size="small" min={10} addonBefore="单人每分钟查询上限" value={cfg.maxQueriesPerMin} onChange={(v) => setCfg((p) => ({ ...p, maxQueriesPerMin: v || 120 }))} />
          <InputNumber size="small" min={100} addonBefore="大结果集阈值(行)" value={cfg.largeRowThreshold} onChange={(v) => setCfg((p) => ({ ...p, largeRowThreshold: v || 5000 }))} />
        </Space>
      </Card>
      <Card size="small" title={`异常访问告警 (${alerts.length})`}>
        <Table<UEBAAlert>
          size="small"
          rowKey="id"
          pagination={{ pageSize: 10, hideOnSinglePage: true }}
          dataSource={alerts}
          columns={[
            { title: '时间', dataIndex: 'createdMs', width: 165, render: (ms: number) => new Date(ms).toLocaleString() },
            { title: '用户', dataIndex: 'username', width: 110 },
            { title: '规则', dataIndex: 'rule', width: 120, render: (v: string) => <Tag color="orange">{v}</Tag> },
            { title: '说明', dataIndex: 'message' },
            {
              title: '状态',
              dataIndex: 'status',
              width: 90,
              render: (v: string) => <Tag color={v === 'open' ? 'red' : v === 'mitigated' ? 'green' : 'default'}>{v}</Tag>
            },
            {
              title: '操作',
              width: 150,
              render: (_, r) =>
                r.status === 'open' ? (
                  <Space size={4}>
                    <Button size="small" type="link" onClick={() => void handleAct(r.id, 'mitigate')}>止血</Button>
                    <Button size="small" type="link" onClick={() => void handleAct(r.id, 'dismiss')}>忽略</Button>
                  </Space>
                ) : (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>{r.resolvedBy || '-'}</Typography.Text>
                )
            }
          ]}
        />
      </Card>
    </Space>
  );
};
