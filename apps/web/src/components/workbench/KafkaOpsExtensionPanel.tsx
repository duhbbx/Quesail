import React, { useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Input,
  InputNumber,
  Modal,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { ReloadOutlined, RetweetOutlined, SearchOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import type { AssetItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

interface KafkaOpsExtensionPanelProps {
  asset: AssetItem | null;
  canDirectWrite: boolean;
  onSubmitTicket: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

interface ConsumerLagRow {
  key: string;
  group: string;
  topic: string;
  partition: string;
  currentOffset: string;
  endOffset: string;
  lag: number;
}

interface InspectedMessage {
  key: string;
  partition: string;
  offset: string;
  timestamp: string;
  msgKey: string;
  value: string;
}

export const KafkaOpsExtensionPanel: React.FC<KafkaOpsExtensionPanelProps> = ({
  asset,
  canDirectWrite,
  onSubmitTicket
}) => {
  const [groupFilter, setGroupFilter] = useState('');
  const [lagLoading, setLagLoading] = useState(false);
  const [lagRows, setLagRows] = useState<ConsumerLagRow[]>([]);

  const [topic, setTopic] = useState('');
  const [partition, setPartition] = useState(0);
  const [offset, setOffset] = useState(0);
  const [limit, setLimit] = useState(20);
  const [msgLoading, setMsgLoading] = useState(false);
  const [messages, setMessages] = useState<InspectedMessage[]>([]);

  const [replayMsg, setReplayMsg] = useState<InspectedMessage | null>(null);
  const [targetTopic, setTargetTopic] = useState('');
  const [replaying, setReplaying] = useState(false);

  const loadLag = async () => {
    if (!asset) return;
    setLagLoading(true);
    try {
      const cmd = groupFilter.trim()
        ? { operation: 'group_lag', group: groupFilter.trim() }
        : { operation: 'consumer_groups' };
      const res = await api.runWorkbenchQuery(asset.id, { sql: JSON.stringify(cmd), maxRows: 200 });
      const rs = res;
      const rows = (rs?.rows || []).map((r, idx) => {
        const rec: Record<string, unknown> = {};
        (rs?.columns || []).forEach((col, cIdx) => {
          rec[col.toLowerCase()] = r[cIdx];
        });
        const lagNum = Number(rec.lag ?? 0) || 0;
        return {
          key: `${idx}-${String(rec.group ?? rec.groupid ?? '')}-${String(rec.partition ?? '')}`,
          group: String(rec.group ?? rec.groupid ?? rec.name ?? '-'),
          topic: String(rec.topic ?? '-'),
          partition: String(rec.partition ?? '-'),
          currentOffset: String(rec.currentoffset ?? rec.offset ?? '-'),
          endOffset: String(rec.endoffset ?? rec.logendoffset ?? '-'),
          lag: lagNum
        };
      });
      setLagRows(rows);
    } catch (err) {
      showErrorModal({ key: 'kafka-lag-err', title: '查询消费组 Lag 失败', error: err, asset });
    } finally {
      setLagLoading(false);
    }
  };

  const lookupMessages = async () => {
    if (!asset || !topic.trim()) {
      message.warning('请输入要检索的 Topic 名称');
      return;
    }
    setMsgLoading(true);
    try {
      const payload = {
        operation: 'consume',
        topic: topic.trim(),
        partition,
        offset,
        limit
      };
      const res = await api.runWorkbenchQuery(asset.id, { sql: JSON.stringify(payload), maxRows: limit });
      const rs = res;
      const rows = (rs?.rows || []).map((r, idx) => {
        const rec: Record<string, unknown> = {};
        (rs?.columns || []).forEach((col, cIdx) => {
          rec[col.toLowerCase()] = r[cIdx];
        });
        return {
          key: `${idx}-${String(rec.offset ?? idx)}`,
          partition: String(rec.partition ?? partition),
          offset: String(rec.offset ?? idx),
          timestamp: String(rec.timestamp ?? rec.time ?? '-'),
          msgKey: String(rec.key ?? ''),
          value: typeof rec.value === 'string' ? rec.value : JSON.stringify(rec.value ?? r)
        };
      });
      setMessages(rows);
    } catch (err) {
      showErrorModal({ key: 'kafka-lookup-err', title: '按 Offset 检索消息失败', error: err, asset });
    } finally {
      setMsgLoading(false);
    }
  };

  const handleConfirmReplay = async () => {
    if (!asset || !replayMsg || !targetTopic.trim()) return;
    const producePayload = JSON.stringify(
      {
        operation: 'produce',
        topic: targetTopic.trim(),
        key: replayMsg.msgKey || undefined,
        value: replayMsg.value
      },
      null,
      2
    );
    if (!canDirectWrite) {
      onSubmitTicket(producePayload, `Kafka 死信重放 → ${targetTopic.trim()}`, asset.id);
      setReplayMsg(null);
      return;
    }
    setReplaying(true);
    try {
      await api.runWorkbenchQuery(asset.id, { sql: producePayload, maxRows: 10 });
      message.success(`已重放消息到 ${targetTopic.trim()}`);
      setReplayMsg(null);
    } catch (err) {
      showErrorModal({ key: 'kafka-replay-err', title: '死信消息重放失败', error: err, asset });
    } finally {
      setReplaying(false);
    }
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title="消费组 Lag 监控"
        extra={
          <Space size={6}>
            <Input
              size="small"
              style={{ width: 180 }}
              placeholder="可选：Consumer Group ID"
              value={groupFilter}
              onChange={(e) => setGroupFilter(e.target.value)}
            />
            <Button size="small" icon={<ReloadOutlined />} loading={lagLoading} onClick={() => void loadLag()}>
              刷新 Lag
            </Button>
          </Space>
        }
      >
        <Table<ConsumerLagRow>
          size="small"
          rowKey="key"
          pagination={{ pageSize: 6, hideOnSinglePage: true }}
          dataSource={lagRows}
          columns={[
            { title: 'Group', dataIndex: 'group', ellipsis: true },
            { title: 'Topic', dataIndex: 'topic', ellipsis: true },
            { title: '分区', dataIndex: 'partition', width: 70 },
            { title: '当前 Offset', dataIndex: 'currentOffset', width: 110 },
            { title: '末尾 Offset', dataIndex: 'endOffset', width: 110 },
            {
              title: '积压 Lag',
              dataIndex: 'lag',
              width: 110,
              render: (v: number) => (
                <Tag color={v > 10000 ? 'red' : v > 1000 ? 'orange' : 'green'}>{v}</Tag>
              )
            }
          ]}
        />
      </Card>

      <Card
        size="small"
        title="按 Partition / Offset 检索消息与死信重放"
        extra={
          <Space wrap size={6}>
            <Input
              size="small"
              style={{ width: 160 }}
              placeholder="Topic 名称（如 orders.dlq）"
              value={topic}
              onChange={(e) => setTopic(e.target.value)}
            />
            <InputNumber size="small" min={0} addonBefore="P" style={{ width: 88 }} value={partition} onChange={(v) => setPartition(v ?? 0)} />
            <InputNumber size="small" min={0} addonBefore="Offset" style={{ width: 132 }} value={offset} onChange={(v) => setOffset(v ?? 0)} />
            <InputNumber size="small" min={1} max={100} addonBefore="条数" style={{ width: 100 }} value={limit} onChange={(v) => setLimit(v ?? 20)} />
            <Button size="small" type="primary" icon={<SearchOutlined />} loading={msgLoading} onClick={() => void lookupMessages()}>
              检索
            </Button>
          </Space>
        }
      >
        <Table<InspectedMessage>
          size="small"
          rowKey="key"
          pagination={{ pageSize: 6, hideOnSinglePage: true }}
          dataSource={messages}
          columns={[
            { title: 'P/Offset', width: 100, render: (_, r) => <span className="qs-mono">{r.partition}:{r.offset}</span> },
            { title: '时间', dataIndex: 'timestamp', width: 150, ellipsis: true },
            { title: 'Key', dataIndex: 'msgKey', width: 120, ellipsis: true },
            {
              title: 'Payload',
              dataIndex: 'value',
              render: (v: string) => (
                <Typography.Text className="qs-mono" style={{ fontSize: 12 }} ellipsis={{ tooltip: v }}>
                  {v}
                </Typography.Text>
              )
            },
            {
              title: '操作',
              width: 110,
              render: (_, r) => (
                <Button
                  size="small"
                  type="link"
                  icon={<RetweetOutlined />}
                  onClick={() => {
                    setReplayMsg(r);
                    setTargetTopic(topic.replace(/\.dlq$/i, ''));
                  }}
                >
                  死信重放
                </Button>
              )
            }
          ]}
        />
      </Card>

      <Modal
        open={Boolean(replayMsg)}
        onCancel={() => setReplayMsg(null)}
        title={canDirectWrite ? '重放消息到目标 Topic' : '提交死信重放审批工单'}
        okText={canDirectWrite ? '立即重放' : '提交审批工单'}
        confirmLoading={replaying}
        onOk={() => void handleConfirmReplay()}
      >
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          {!canDirectWrite && (
            <Alert type="warning" showIcon message="当前环境禁止直写，确认后将自动生成变更审批工单。" />
          )}
          <Input
            addonBefore="目标 Topic"
            placeholder="例如 orders.events"
            value={targetTopic}
            onChange={(e) => setTargetTopic(e.target.value)}
          />
          <pre className="qs-mono" style={{ maxHeight: 180, overflow: 'auto', fontSize: 12, margin: 0 }}>
            {replayMsg?.value}
          </pre>
        </Space>
      </Modal>
    </Space>
  );
};
