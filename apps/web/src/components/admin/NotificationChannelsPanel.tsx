import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Checkbox,
  Empty,
  Input,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  BellOutlined,
  CopyOutlined,
  CreditCardOutlined,
  ReloadOutlined,
  SaveOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { showErrorModal } from '../ErrorDialog';
import type { NotificationChannel, NotificationDeliveryLog, NotifySettings } from '../../types/api';

const EVENT_LABELS: Record<string, string> = {
  'ticket.created': '工单新建待审批 (含卡片按钮)',
  'ticket.approved': '工单审批通过',
  'ticket.rejected': '工单被驳回',
  'ticket.executed': '工单执行完成',
  'ticket.failed': '工单执行失败',
  'access_request.created': '库权限申请提交',
  'break_glass.activated': '紧急通道开启 (Critical)',
  'break_glass.revoked': '紧急通道手动终止',
  'break_glass.expired': '紧急通道超时回收',
  'online_ddl.completed': '无锁 DDL 变更完成',
  'online_ddl.failed': '无锁 DDL 变更失败'
};

interface Props {
  channels: NotificationChannel[];
}

export const NotificationChannelsPanel: React.FC<Props> = ({ channels }) => {
  const [settings, setSettings] = useState<NotifySettings>({
    publicBaseUrl: '',
    subscribedEvents: Object.keys(EVENT_LABELS)
  });
  const [supportedEvents, setSupportedEvents] = useState<string[]>(Object.keys(EVENT_LABELS));
  const [saving, setSaving] = useState(false);

  const [deliveries, setDeliveries] = useState<NotificationDeliveryLog[]>([]);
  const [loadingLogs, setLoadingLogs] = useState(false);
  const [filterChanId, setFilterChanId] = useState<string>('');
  const [testingCardId, setTestingCardId] = useState<string>('');

  const loadData = useCallback(async () => {
    setLoadingLogs(true);
    try {
      const [cfgRes, delRes] = await Promise.all([
        api.getNotifySettings(),
        api.listNotifyDeliveries(filterChanId || undefined)
      ]);
      setSettings(cfgRes.settings);
      if (cfgRes.supportedEvents?.length) {
        setSupportedEvents(cfgRes.supportedEvents);
      }
      setDeliveries(delRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'notify-cfg-load', title: '加载通知订阅与投递日志失败', error: err });
    } finally {
      setLoadingLogs(false);
    }
  }, [filterChanId]);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  const handleSaveSettings = async () => {
    setSaving(true);
    try {
      const saved = await api.saveNotifySettings(settings);
      setSettings(saved);
      message.success('已保存回调域名与事件订阅配置');
    } catch (err) {
      showErrorModal({ key: 'notify-cfg-save', title: '保存配置失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handleTestInteractiveCard = async (channelId: string) => {
    setTestingCardId(channelId);
    try {
      const res = await api.testNotificationCard(channelId);
      message.success(`测试审批卡片投递成功 (HTTP ${res.delivery.httpCode}, ${res.delivery.latencyMs}ms)`);
      await loadData();
    } catch (err) {
      showErrorModal({ key: 'notify-test-card', title: '发送测试审批卡片失败', error: err });
      await loadData();
    } finally {
      setTestingCardId('');
    }
  };

  const originPreview = (settings.publicBaseUrl || window.location.origin).replace(/\/+$/, '');
  const copyText = (val: string) => {
    navigator.clipboard?.writeText(val).then(() => message.success('已复制到剪贴板'));
  };

  return (
    <Space orientation="vertical" size={14} style={{ width: '100%', marginTop: 14 }}>
      <Alert
        type="info"
        showIcon
        icon={<BellOutlined />}
        title="IM 交互式审批卡片与双向回调配置"
        description="当变更工单触发审批时，系统自动向飞书（Interactive Card）、钉钉（ActionCard）、企微（Markdown Action）发送带 HMAC-SHA256 签名审批按钮的卡片；审批人点击按钮或确认页即可直接批准或驳回工单并实时推送 SSE 到工作台。"
      />

      <Card
        size="small"
        title="公网回调域名与事件订阅"
        extra={
          <Button type="primary" icon={<SaveOutlined />} loading={saving} onClick={handleSaveSettings}>
            保存订阅设置
          </Button>
        }
      >
        <Space orientation="vertical" size={12} style={{ width: '100%' }}>
          <Input
            addonBefore="公网访问基址 (Public Base URL)"
            placeholder="例如 https://quesail.company.com (留空则使用相对路径)"
            value={settings.publicBaseUrl}
            onChange={(e) => setSettings((p) => ({ ...p, publicBaseUrl: e.target.value }))}
          />
          <Space wrap size={8}>
            <Tag color="blue">飞书卡片回调</Tag>
            <Typography.Text className="qs-mono" style={{ fontSize: 12 }}>
              {`${originPreview}/api/v1/callbacks/im/feishu`}
            </Typography.Text>
            <Button
              size="small"
              icon={<CopyOutlined />}
              onClick={() => copyText(`${originPreview}/api/v1/callbacks/im/feishu`)}
            />
            <Tag color="cyan">通用签名确认页</Tag>
            <Typography.Text className="qs-mono" style={{ fontSize: 12 }}>
              {`${originPreview}/api/v1/callbacks/im/action`}
            </Typography.Text>
            <Button
              size="small"
              icon={<CopyOutlined />}
              onClick={() => copyText(`${originPreview}/api/v1/callbacks/im/action`)}
            />
          </Space>
          <div>
            <Typography.Text strong style={{ display: 'block', marginBottom: 6, fontSize: 12 }}>
              启用推送的平台事件类型
            </Typography.Text>
            <Checkbox.Group
              value={settings.subscribedEvents}
              onChange={(vals) => setSettings((p) => ({ ...p, subscribedEvents: vals as string[] }))}
            >
              <Space wrap size={[12, 8]}>
                {supportedEvents.map((ev) => (
                  <Checkbox key={ev} value={ev}>
                    {EVENT_LABELS[ev] || ev}
                  </Checkbox>
                ))}
              </Space>
            </Checkbox.Group>
          </div>
          {channels.length > 0 && (
            <div>
              <Typography.Text strong style={{ display: 'block', marginBottom: 6, fontSize: 12 }}>
                快速发送「交互审批卡片」测试
              </Typography.Text>
              <Space wrap size={8}>
                {channels.map((ch) => (
                  <Button
                    key={ch.id}
                    size="small"
                    icon={<CreditCardOutlined />}
                    loading={testingCardId === ch.id}
                    onClick={() => void handleTestInteractiveCard(ch.id)}
                  >
                    发送测试卡片 → {ch.name} ({ch.kind})
                  </Button>
                ))}
              </Space>
            </div>
          )}
        </Space>
      </Card>

      <Card
        size="small"
        title="Webhook / IM 卡片投递审计日志"
        extra={
          <Space size={8}>
            <Input
              allowClear
              size="small"
              style={{ width: 170 }}
              placeholder="按渠道 ID 筛选 (可选)"
              value={filterChanId}
              onChange={(e) => setFilterChanId(e.target.value)}
            />
            <Button size="small" icon={<ReloadOutlined />} loading={loadingLogs} onClick={() => void loadData()}>
              刷新日志
            </Button>
          </Space>
        }
      >
        <Table
          rowKey="id"
          size="small"
          loading={loadingLogs}
          scroll={{ x: 'max-content' }}
          locale={{ emptyText: <Empty description="暂无通知投递记录" /> }}
          dataSource={deliveries}
          columns={[
            {
              title: '投递时间',
              dataIndex: 'createdMs',
              width: 155,
              render: (v: number) => new Date(v).toLocaleString()
            },
            {
              title: '渠道',
              key: 'chan',
              width: 160,
              render: (_, r) => (
                <Space size={4}>
                  <span>{r.channelName}</span>
                  <Tag>{r.channelType}</Tag>
                </Space>
              )
            },
            {
              title: '事件',
              dataIndex: 'eventKind',
              width: 150,
              render: (v: string) => <Tag color="blue">{v}</Tag>
            },
            { title: '卡片标题', dataIndex: 'title', width: 220, ellipsis: true },
            {
              title: '结果 / HTTP / 耗时',
              key: 'res',
              width: 160,
              render: (_, r) => (
                <Space size={4}>
                  <Tag color={r.deliveryState === 'sent' ? 'green' : 'red'}>
                    {r.deliveryState === 'sent' ? '成功' : '失败'}
                  </Tag>
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    {r.httpCode || '-'} · {r.latencyMs}ms
                  </Typography.Text>
                </Space>
              )
            },
            {
              title: '错误或响应摘要',
              dataIndex: 'errorMsg',
              ellipsis: true,
              render: (v: string) => v || <Typography.Text type="secondary">-</Typography.Text>
            }
          ]}
        />
      </Card>
    </Space>
  );
};
