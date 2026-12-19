import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Input,
  InputNumber,
  Modal,
  Select,
  Space,
  Statistic,
  Switch,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ClusterOutlined,
  EyeOutlined,
  FormatPainterOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, QueryResultResponse } from '../../types/api';
import { canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { AssetSelect, filterTextOption } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { SplitPane } from './SplitPane';

interface MqWorkbenchTabViewProps {
  initialAssetId?: string;
  assets: AssetItem[];
  onSubmitTicket: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

type MqProtocol = 'kafka' | 'rabbitmq' | 'rocketmq' | 'other';

function detectMqProtocol(driverKey?: string): MqProtocol {
  const d = (driverKey || '').toLowerCase();
  if (d.includes('kafka')) return 'kafka';
  if (d.includes('rabbitmq')) return 'rabbitmq';
  if (d.includes('rocketmq')) return 'rocketmq';
  return 'other';
}

function queryResultToRecords(res: QueryResultResponse | null): Array<Record<string, unknown>> {
  if (!res || !Array.isArray(res.rows)) return [];
  return res.rows.map((row, idx) => {
    const rec: Record<string, unknown> = { __rowIndex: idx };
    res.columns.forEach((col, cIdx) => {
      rec[col] = row[cIdx];
    });
    return rec;
  });
}

function defaultCommandForProtocol(protocol: MqProtocol): string {
  switch (protocol) {
    case 'kafka':
      return JSON.stringify({ operation: 'topics' }, null, 2);
    case 'rabbitmq':
      return JSON.stringify({ resource: 'overview' }, null, 2);
    case 'rocketmq':
      return JSON.stringify({ operation: 'topics' }, null, 2);
    default:
      return JSON.stringify({ operation: 'status' }, null, 2);
  }
}

export const MqWorkbenchTabView: React.FC<MqWorkbenchTabViewProps> = ({
  initialAssetId,
  assets,
  onSubmitTicket
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;

  const mqAssets = useMemo(
    () => assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'mq'),
    [assets]
  );
  const candidateAssets = mqAssets.length > 0 ? mqAssets : assets;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(
    initialAssetId || candidateAssets[0]?.id || ''
  );
  useEffect(() => {
    if (initialAssetId) setSelectedAssetId(initialAssetId);
  }, [initialAssetId]);

  const targetAsset = useMemo(
    () => candidateAssets.find((a) => a.id === selectedAssetId) || candidateAssets[0] || null,
    [candidateAssets, selectedAssetId]
  );
  const protocol = detectMqProtocol(targetAsset?.driverKey);
  const canDirectWrite = useMemo(
    () => canWriteAssetDirectly(targetAsset, hasCapability('query:write_direct')),
    [targetAsset, hasCapability]
  );

  const [loading, setLoading] = useState(false);

  // Kafka state
  const [topicsRes, setTopicsRes] = useState<QueryResultResponse | null>(null);
  const [selectedTopic, setSelectedTopic] = useState('');
  const [partitionsRes, setPartitionsRes] = useState<QueryResultResponse | null>(null);
  const [groupsRes, setGroupsRes] = useState<QueryResultResponse | null>(null);
  const [selectedGroup, setSelectedGroup] = useState('');
  const [lagRes, setLagRes] = useState<QueryResultResponse | null>(null);
  const [previewLatest, setPreviewLatest] = useState(true);
  const [previewMaxRows, setPreviewMaxRows] = useState(20);
  const [previewRes, setPreviewRes] = useState<QueryResultResponse | null>(null);
  const [previewPayloadText, setPreviewPayloadText] = useState('');
  const [pubTopic, setPubTopic] = useState('');
  const [pubKey, setPubKey] = useState('');
  const [pubValue, setPubValue] = useState('{\n  "event": "test",\n  "ok": true\n}');
  const [createTopicOpen, setCreateTopicOpen] = useState(false);
  const [newTopicName, setNewTopicName] = useState('');
  const [newTopicPartitions, setNewTopicPartitions] = useState(3);
  const [newTopicRf, setNewTopicRf] = useState(1);

  // RabbitMQ state
  const [rmqOverview, setRmqOverview] = useState<QueryResultResponse | null>(null);
  const [rmqVhosts, setRmqVhosts] = useState<string[]>(['/']);
  const [rmqVhost, setRmqVhost] = useState('/');
  const [rmqQueues, setRmqQueues] = useState<QueryResultResponse | null>(null);
  const [rmqExchanges, setRmqExchanges] = useState<QueryResultResponse | null>(null);
  const [rmqBindings, setRmqBindings] = useState<QueryResultResponse | null>(null);
  const [rmqConsumers, setRmqConsumers] = useState<QueryResultResponse | null>(null);
  const [rmqPubExchange, setRmqPubExchange] = useState('amq.default');
  const [rmqPubKey, setRmqPubKey] = useState('');
  const [rmqPubPayload, setRmqPubPayload] = useState('{\n  "msg": "hello"\n}');
  const [rmqPubPersistent, setRmqPubPersistent] = useState(true);

  // Advanced JSON command console (all protocols + RocketMQ/NATS/MQTT/Pulsar)
  const [rawCmd, setRawCmd] = useState(defaultCommandForProtocol(protocol));
  const [rawRes, setRawRes] = useState<QueryResultResponse | null>(null);

  const execWorkerCmd = useCallback(
    async (cmdObj: Record<string, unknown>, maxRows = 200): Promise<QueryResultResponse | null> => {
      if (!targetAsset) return null;
      const out = await api.runWorkbenchQuery(targetAsset.id, {
        database: targetAsset.dbName || '',
        sql: JSON.stringify(cmdObj),
        maxRows
      });
      if (out.error) throw new Error(out.error);
      return out;
    },
    [targetAsset]
  );

  const loadKafkaOverview = useCallback(async () => {
    if (!targetAsset) return;
    setLoading(true);
    try {
      const [tRes, gRes] = await Promise.all([
        execWorkerCmd({ operation: 'topics' }),
        execWorkerCmd({ operation: 'groups' }).catch(() => null)
      ]);
      setTopicsRes(tRes);
      setGroupsRes(gRes);
      const tRecs = queryResultToRecords(tRes);
      if (tRecs.length > 0) {
        const firstT = String(Object.values(tRecs[0]).find((v) => typeof v === 'string' && v) || '');
        if (firstT) {
          setSelectedTopic(firstT);
          setPubTopic(firstT);
        }
      }
    } catch (err) {
      showErrorModal({
        key: `mq-kafka-init:${targetAsset.id}`,
        title: `${targetAsset.assetName} 读取 Kafka 元数据失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  }, [targetAsset, execWorkerCmd]);

  const loadRabbitOverview = useCallback(
    async (vhostOverride?: string) => {
      if (!targetAsset) return;
      const vh = vhostOverride || rmqVhost || '/';
      setLoading(true);
      try {
        const [ov, vhs, qs, exs, bds, cons] = await Promise.all([
          execWorkerCmd({ resource: 'overview' }),
          execWorkerCmd({ resource: 'vhosts' }).catch(() => null),
          execWorkerCmd({ resource: 'queues', vhost: vh }).catch(() => null),
          execWorkerCmd({ resource: 'exchanges', vhost: vh }).catch(() => null),
          execWorkerCmd({ resource: 'bindings', vhost: vh }).catch(() => null),
          execWorkerCmd({ resource: 'consumers', vhost: vh }).catch(() => null)
        ]);
        setRmqOverview(ov);
        if (vhs) {
          const list = queryResultToRecords(vhs)
            .map((r) => String(r['虚拟主机'] ?? r.name ?? ''))
            .filter(Boolean);
          if (list.length > 0) setRmqVhosts(list);
        }
        setRmqQueues(qs);
        setRmqExchanges(exs);
        setRmqBindings(bds);
        setRmqConsumers(cons);
      } catch (err) {
        showErrorModal({
          key: `mq-rmq-init:${targetAsset.id}`,
          title: `${targetAsset.assetName} 读取 RabbitMQ 状态失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoading(false);
      }
    },
    [targetAsset, rmqVhost, execWorkerCmd]
  );

  useEffect(() => {
    setRawCmd(defaultCommandForProtocol(protocol));
    setRawRes(null);
    setTopicsRes(null);
    setPartitionsRes(null);
    setGroupsRes(null);
    setLagRes(null);
    setPreviewRes(null);
    if (!targetAsset) return;
    if (protocol === 'kafka') {
      void loadKafkaOverview();
    } else if (protocol === 'rabbitmq') {
      void loadRabbitOverview();
    } else {
      setLoading(true);
      execWorkerCmd(JSON.parse(defaultCommandForProtocol(protocol)) as Record<string, unknown>)
        .then((res) => setRawRes(res))
        .catch((err) =>
          showErrorModal({
            key: `mq-init:${targetAsset.id}`,
            title: `${targetAsset.assetName} 连接 MQ 失败`,
            error: err,
            asset: targetAsset
          })
        )
        .finally(() => setLoading(false));
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [targetAsset?.id, protocol]);

  const loadTopicPartitions = async (topicName: string) => {
    if (!topicName) return;
    setSelectedTopic(topicName);
    setPubTopic(topicName);
    try {
      const res = await execWorkerCmd({ operation: 'partitions', topic: topicName });
      setPartitionsRes(res);
    } catch (err) {
      showErrorModal({
        key: `mq-part:${topicName}`,
        title: `读取 Topic ${topicName} 分区失败`,
        error: err,
        asset: targetAsset || undefined
      });
    }
  };

  const loadGroupLag = async (groupId: string) => {
    if (!groupId) return;
    setSelectedGroup(groupId);
    try {
      const res = await execWorkerCmd({ operation: 'lag', group: groupId });
      setLagRes(res);
    } catch (err) {
      showErrorModal({
        key: `mq-lag:${groupId}`,
        title: `读取消费组 ${groupId} 积压失败`,
        error: err,
        asset: targetAsset || undefined
      });
    }
  };

  const handleKafkaPreview = async () => {
    if (!selectedTopic) {
      message.warning('请先选择或输入 Topic');
      return;
    }
    setLoading(true);
    try {
      const res = await execWorkerCmd(
        { operation: 'preview', topic: selectedTopic, latest: previewLatest },
        previewMaxRows
      );
      setPreviewRes(res);
    } catch (err) {
      showErrorModal({
        key: `mq-preview:${selectedTopic}`,
        title: '预览 Kafka 消息失败',
        error: err,
        asset: targetAsset || undefined
      });
    } finally {
      setLoading(false);
    }
  };

  const handleKafkaPublish = async () => {
    if (!targetAsset || !pubTopic.trim()) {
      message.warning('请填写目标 Topic');
      return;
    }
    const payloadObj: Record<string, unknown> = {
      operation: 'publish',
      topic: pubTopic.trim(),
      value: pubValue
    };
    if (pubKey.trim()) payloadObj.key = pubKey.trim();

    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(payloadObj, null, 2),
        `Kafka 生产消息: ${pubTopic.trim()}`,
        targetAsset.id,
        targetAsset.dbName || ''
      );
      return;
    }
    setLoading(true);
    try {
      await execWorkerCmd(payloadObj);
      message.success(`消息已发送至 ${pubTopic.trim()}`);
    } catch (err) {
      showErrorModal({
        key: `mq-pub:${targetAsset.id}`,
        title: '发送 Kafka 消息失败',
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  };

  const handleKafkaCreateTopic = async () => {
    if (!targetAsset || !newTopicName.trim()) {
      message.warning('请填写 Topic 名称');
      return;
    }
    const cmdObj = {
      operation: 'create_topic',
      topic: newTopicName.trim(),
      partitions: newTopicPartitions,
      replication_factor: newTopicRf,
      confirm: newTopicName.trim()
    };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmdObj, null, 2),
        `Kafka 新建 Topic: ${newTopicName.trim()}`,
        targetAsset.id,
        targetAsset.dbName || ''
      );
      setCreateTopicOpen(false);
      return;
    }
    try {
      await execWorkerCmd(cmdObj);
      message.success(`Topic ${newTopicName.trim()} 已创建`);
      setCreateTopicOpen(false);
      void loadKafkaOverview();
    } catch (err) {
      showErrorModal({
        key: `mq-create-topic:${targetAsset.id}`,
        title: '创建 Kafka Topic 失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleRabbitPublish = async () => {
    if (!targetAsset) return;
    const ex = rmqPubExchange.trim();
    const cmdObj = {
      resource: 'publish',
      vhost: rmqVhost || '/',
      name: ex,
      key: rmqPubKey.trim(),
      payload: rmqPubPayload,
      persistent: rmqPubPersistent,
      confirm: ex || 'amq.default'
    };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmdObj, null, 2),
        `RabbitMQ 发布消息: ${ex || 'amq.default'} (${rmqPubKey || '-'})`,
        targetAsset.id,
        rmqVhost
      );
      return;
    }
    setLoading(true);
    try {
      await execWorkerCmd(cmdObj);
      message.success('RabbitMQ 消息已发布');
    } catch (err) {
      showErrorModal({
        key: `mq-rmq-pub:${targetAsset.id}`,
        title: 'RabbitMQ 发布消息失败',
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  };

  const handleRunRawCmd = async () => {
    if (!targetAsset) return;
    let parsed: Record<string, unknown>;
    try {
      parsed = JSON.parse(rawCmd) as Record<string, unknown>;
    } catch {
      message.error('命令必须是合法 JSON');
      return;
    }
    setLoading(true);
    try {
      const res = await execWorkerCmd(parsed, 200);
      setRawRes(res);
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      if (msg.includes('工单') || msg.includes('禁止直接写入')) {
        onSubmitTicket(
          JSON.stringify(parsed, null, 2),
          `MQ 变更操作 (${targetAsset.assetName})`,
          targetAsset.id,
          targetAsset.dbName || ''
        );
      } else {
        showErrorModal({
          key: `mq-raw:${targetAsset.id}`,
          title: '执行 MQ 命令失败',
          error: err,
          asset: targetAsset
        });
      }
    } finally {
      setLoading(false);
    }
  };

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无 Kafka / RabbitMQ / RocketMQ 等消息队列连接" />
      </div>
    );
  }

  const renderQueryTable = (
    res: QueryResultResponse | null,
    rowKeyFn?: (rec: Record<string, unknown>) => string,
    onSelectRow?: (rec: Record<string, unknown>) => void,
    selectedValue?: string
  ) => {
    const recs = queryResultToRecords(res);
    const cols = res?.columns || [];
    return (
      <Table
        size="small"
        loading={loading && recs.length === 0}
        pagination={{ pageSize: 15, size: 'small' }}
        rowKey={(r) => (rowKeyFn ? rowKeyFn(r) : String(r.__rowIndex))}
        dataSource={recs}
        scroll={{ x: 'max-content' }}
        onRow={
          onSelectRow
            ? (rec) => {
                const firstVal = String(rec[cols[0]] ?? '');
                return {
                  style: {
                    cursor: 'pointer',
                    background: selectedValue && firstVal === selectedValue ? c.bgSelected : undefined
                  },
                  onClick: () => onSelectRow(rec)
                };
              }
            : undefined
        }
        columns={cols.map((col) => ({
          title: col,
          dataIndex: col,
          ellipsis: true,
          render: (v: unknown) => <span className="qs-mono">{v === null || v === undefined ? '-' : String(v)}</span>
        }))}
      />
    );
  };

  const rmqStatsRow = queryResultToRecords(rmqOverview)[0] || null;

  return (
    <ProdWatermarkGuard asset={targetAsset}>
      <div className="qs-flat-pane">
        <div
          style={{
            padding: '6px 10px',
            background: c.bgPanelHeader,
            borderBottom: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            justifyContent: 'space-between',
            alignItems: 'center',
            flexWrap: 'wrap',
            gap: 8,
            flexShrink: 0
          }}
        >
          <Space wrap size={8}>
            <ClusterOutlined style={{ color: c.accent }} />
            <AssetSelect
              assets={candidateAssets}
              showEnv={false}
              size="small"
              style={{ width: 250 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Tag color="blue" style={{ margin: 0 }}>
              {targetAsset.driverKey.toUpperCase()}
            </Tag>
            {protocol === 'rabbitmq' && (
              <Select
                size="small"
                showSearch
                filterOption={filterTextOption}
                style={{ width: 160 }}
                value={rmqVhost}
                onChange={(v) => {
                  setRmqVhost(v);
                  void loadRabbitOverview(v);
                }}
                options={rmqVhosts.map((v) => ({ value: v, label: `vhost: ${v}` }))}
              />
            )}
          </Space>

          <Space wrap size={6}>
            <Button
              size="small"
              icon={<ReloadOutlined spin={loading} />}
              onClick={() => {
                if (protocol === 'kafka') void loadKafkaOverview();
                else if (protocol === 'rabbitmq') void loadRabbitOverview();
                else void handleRunRawCmd();
              }}
            >
              刷新
            </Button>
            {protocol === 'kafka' && (
              <Button
                size="small"
                icon={<PlusOutlined />}
                onClick={() => {
                  setNewTopicName('');
                  setCreateTopicOpen(true);
                }}
              >
                新建 Topic
              </Button>
            )}
            {!canDirectWrite && (
              <Tag color="warning" style={{ margin: 0 }}>
                生产 / 投递需审批
              </Tag>
            )}
          </Space>
        </div>

        <div style={{ flex: 1, minHeight: 0, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
          {protocol === 'kafka' ? (
            <Tabs
              className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
              size="small"
              style={{ flex: 1, minHeight: 0 }}
              items={[
                {
                  key: 'topics',
                  label: `Topics 与分区 (${topicsRes?.rows?.length || 0})`,
                  children: (
                    <SplitPane
                      direction="horizontal"
                      defaultRatio={0.38}
                      minFirstPx={260}
                      minSecondPx={360}
                      first={
                        <div style={{ padding: 8, height: '100%', overflow: 'auto' }}>
                          {renderQueryTable(
                            topicsRes,
                            (r) => String(r[topicsRes?.columns[0] || ''] ?? r.__rowIndex),
                            (r) => {
                              const tName = String(r[topicsRes?.columns[0] || ''] ?? '');
                              if (tName) void loadTopicPartitions(tName);
                            },
                            selectedTopic
                          )}
                        </div>
                      }
                      second={
                        <div style={{ padding: 8, height: '100%', overflow: 'auto' }}>
                          <Space style={{ marginBottom: 8 }}>
                            <Typography.Text strong>
                              分区拓扑: {selectedTopic || '点击左侧 Topic 查看'}
                            </Typography.Text>
                          </Space>
                          {renderQueryTable(partitionsRes)}
                        </div>
                      }
                    />
                  )
                },
                {
                  key: 'preview',
                  label: '消息预览',
                  children: (
                    <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, height: '100%' }}>
                      <Space wrap size={8}>
                        <Input
                          size="small"
                          addonBefore="Topic"
                          value={selectedTopic}
                          onChange={(e) => setSelectedTopic(e.target.value)}
                          style={{ width: 220 }}
                        />
                        <Space size={4}>
                          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                            从最新位点
                          </Typography.Text>
                          <Switch size="small" checked={previewLatest} onChange={setPreviewLatest} />
                        </Space>
                        <InputNumber
                          size="small"
                          min={1}
                          max={200}
                          value={previewMaxRows}
                          onChange={(v) => setPreviewMaxRows(v || 20)}
                          style={{ width: 80 }}
                        />
                        <Button
                          size="small"
                          type="primary"
                          icon={<EyeOutlined />}
                          loading={loading}
                          onClick={() => void handleKafkaPreview()}
                        >
                          拉取预览
                        </Button>
                      </Space>
                      <SplitPane
                        direction="horizontal"
                        defaultRatio={0.45}
                        minFirstPx={300}
                        minSecondPx={280}
                        first={
                          <div style={{ height: '100%', overflow: 'auto' }}>
                            {renderQueryTable(
                              previewRes,
                              undefined,
                              (rec) => {
                                const rawVal =
                                  rec.Value ??
                                  rec.value ??
                                  rec['消息内容'] ??
                                  Object.values(rec).slice(-1)[0];
                                const str = rawVal === null || rawVal === undefined ? '' : String(rawVal);
                                try {
                                  setPreviewPayloadText(JSON.stringify(JSON.parse(str), null, 2));
                                } catch {
                                  setPreviewPayloadText(str);
                                }
                              }
                            )}
                          </div>
                        }
                        second={
                          <div style={{ height: '100%', display: 'flex', flexDirection: 'column' }}>
                            <CodeMirrorEditor
                              value={previewPayloadText || '// 点击左侧消息行查看完整 Payload'}
                              language="json"
                              readOnly
                            />
                          </div>
                        }
                      />
                    </div>
                  )
                },
                {
                  key: 'groups',
                  label: `消费组与 Lag (${groupsRes?.rows?.length || 0})`,
                  children: (
                    <SplitPane
                      direction="horizontal"
                      defaultRatio={0.38}
                      minFirstPx={250}
                      minSecondPx={360}
                      first={
                        <div style={{ padding: 8, height: '100%', overflow: 'auto' }}>
                          {renderQueryTable(
                            groupsRes,
                            (r) => String(r[groupsRes?.columns[0] || ''] ?? r.__rowIndex),
                            (r) => {
                              const g = String(r[groupsRes?.columns[0] || ''] ?? '');
                              if (g) void loadGroupLag(g);
                            },
                            selectedGroup
                          )}
                        </div>
                      }
                      second={
                        <div style={{ padding: 8, height: '100%', overflow: 'auto' }}>
                          <Typography.Text strong style={{ display: 'block', marginBottom: 8 }}>
                            消费积压详情: {selectedGroup || '点击左侧消费组查看'}
                          </Typography.Text>
                          {renderQueryTable(lagRes)}
                        </div>
                      }
                    />
                  )
                },
                {
                  key: 'publish',
                  label: '生产消息',
                  children: (
                    <div style={{ display: 'flex', flexDirection: 'column', gap: 10, padding: 10, height: '100%' }}>
                      <Space wrap size={8}>
                        <Input
                          size="small"
                          addonBefore="Topic"
                          value={pubTopic}
                          onChange={(e) => setPubTopic(e.target.value)}
                          style={{ width: 240 }}
                        />
                        <Input
                          size="small"
                          addonBefore="Key (可选)"
                          value={pubKey}
                          onChange={(e) => setPubKey(e.target.value)}
                          style={{ width: 220 }}
                        />
                        <Button
                          size="small"
                          type="primary"
                          icon={<SendOutlined />}
                          loading={loading}
                          onClick={() => void handleKafkaPublish()}
                        >
                          {canDirectWrite ? '发送消息' : '转工单审批'}
                        </Button>
                      </Space>
                      <div style={{ flex: 1, minHeight: 220, display: 'flex', flexDirection: 'column' }}>
                        <CodeMirrorEditor value={pubValue} onChange={setPubValue} language="json" />
                      </div>
                    </div>
                  )
                },
                {
                  key: 'raw',
                  label: '高级 JSON 命令',
                  children: (
                    <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, height: '100%' }}>
                      <Space>
                        <Button
                          size="small"
                          icon={<FormatPainterOutlined />}
                          onClick={() => {
                            try {
                              setRawCmd(JSON.stringify(JSON.parse(rawCmd), null, 2));
                            } catch {
                              message.info('命令非标准 JSON');
                            }
                          }}
                        >
                          格式化
                        </Button>
                        <Button
                          size="small"
                          type="primary"
                          icon={<PlayCircleOutlined />}
                          loading={loading}
                          onClick={() => void handleRunRawCmd()}
                        >
                          执行命令
                        </Button>
                      </Space>
                      <div style={{ height: 150, display: 'flex', flexDirection: 'column', flexShrink: 0 }}>
                        <CodeMirrorEditor value={rawCmd} onChange={setRawCmd} language="json" />
                      </div>
                      <div style={{ flex: 1, overflow: 'auto' }}>{renderQueryTable(rawRes)}</div>
                    </div>
                  )
                }
              ]}
            />
          ) : protocol === 'rabbitmq' ? (
            <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, flex: 1, minHeight: 0 }}>
              {rmqStatsRow && (
                <Space wrap size={10}>
                  {Object.entries(rmqStatsRow)
                    .filter(([k]) => k !== '__rowIndex')
                    .map(([k, v]) => (
                      <Card key={k} size="small">
                        <Statistic title={k} value={String(v ?? '-')} valueStyle={{ fontSize: 14 }} />
                      </Card>
                    ))}
                </Space>
              )}
              <Tabs
                className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
                size="small"
                style={{ flex: 1, minHeight: 0 }}
                items={[
                  {
                    key: 'queues',
                    label: `队列 (${rmqQueues?.rows?.length || 0})`,
                    children: <div style={{ overflow: 'auto', height: '100%' }}>{renderQueryTable(rmqQueues)}</div>
                  },
                  {
                    key: 'exchanges',
                    label: `交换机 (${rmqExchanges?.rows?.length || 0})`,
                    children: <div style={{ overflow: 'auto', height: '100%' }}>{renderQueryTable(rmqExchanges)}</div>
                  },
                  {
                    key: 'bindings',
                    label: `绑定关系 (${rmqBindings?.rows?.length || 0})`,
                    children: <div style={{ overflow: 'auto', height: '100%' }}>{renderQueryTable(rmqBindings)}</div>
                  },
                  {
                    key: 'consumers',
                    label: `消费者 (${rmqConsumers?.rows?.length || 0})`,
                    children: <div style={{ overflow: 'auto', height: '100%' }}>{renderQueryTable(rmqConsumers)}</div>
                  },
                  {
                    key: 'publish',
                    label: '发布消息',
                    children: (
                      <div style={{ display: 'flex', flexDirection: 'column', gap: 10, padding: 8, height: '100%' }}>
                        <Space wrap size={8}>
                          <Input
                            size="small"
                            addonBefore="Exchange"
                            value={rmqPubExchange}
                            onChange={(e) => setRmqPubExchange(e.target.value)}
                            style={{ width: 220 }}
                          />
                          <Input
                            size="small"
                            addonBefore="Routing Key"
                            value={rmqPubKey}
                            onChange={(e) => setRmqPubKey(e.target.value)}
                            style={{ width: 220 }}
                          />
                          <Space size={4}>
                            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                              持久化
                            </Typography.Text>
                            <Switch size="small" checked={rmqPubPersistent} onChange={setRmqPubPersistent} />
                          </Space>
                          <Button
                            size="small"
                            type="primary"
                            icon={<SendOutlined />}
                            loading={loading}
                            onClick={() => void handleRabbitPublish()}
                          >
                            {canDirectWrite ? '发布消息' : '转工单审批'}
                          </Button>
                        </Space>
                        <div style={{ flex: 1, minHeight: 200, display: 'flex', flexDirection: 'column' }}>
                          <CodeMirrorEditor value={rmqPubPayload} onChange={setRmqPubPayload} language="json" />
                        </div>
                      </div>
                    )
                  }
                ]}
              />
            </div>
          ) : (
            <div style={{ display: 'flex', flexDirection: 'column', gap: 10, padding: 10, height: '100%' }}>
              <Alert
                type="info"
                showIcon
                message={`${targetAsset.driverKey.toUpperCase()} 控制台 · 支持通过 JSON 管理命令直接交互，写入与投递在生产环境自动拦截并转变更工单`}
              />
              <Space wrap size={6}>
                <Select
                  size="small"
                  placeholder="快速命令模板"
                  style={{ width: 210 }}
                  onChange={(tpl) => setRawCmd(tpl)}
                  options={[
                    { value: '{\n  "operation": "status"\n}', label: '查看服务状态 (status)' },
                    { value: '{\n  "operation": "topics"\n}', label: '查看 Topic 列表 (topics)' },
                    { value: '{\n  "operation": "groups"\n}', label: '查看消费组 (groups)' },
                    {
                      value: '{\n  "operation": "publish",\n  "topic": "demo_topic",\n  "payload": "{\\"ok\\":true}"\n}',
                      label: '投递测试消息 (publish)'
                    }
                  ]}
                />
                <Button
                  size="small"
                  icon={<FormatPainterOutlined />}
                  onClick={() => {
                    try {
                      setRawCmd(JSON.stringify(JSON.parse(rawCmd), null, 2));
                    } catch {
                      message.info('命令非标准 JSON');
                    }
                  }}
                >
                  格式化
                </Button>
                <Button
                  size="small"
                  type="primary"
                  icon={<PlayCircleOutlined />}
                  loading={loading}
                  onClick={() => void handleRunRawCmd()}
                >
                  执行命令
                </Button>
                <Button
                  size="small"
                  icon={<SendOutlined />}
                  onClick={() =>
                    onSubmitTicket(rawCmd, `MQ 变更工单 (${targetAsset.assetName})`, targetAsset.id, targetAsset.dbName || '')
                  }
                >
                  转工单审批
                </Button>
              </Space>
              <div style={{ height: 170, display: 'flex', flexDirection: 'column', flexShrink: 0 }}>
                <CodeMirrorEditor value={rawCmd} onChange={setRawCmd} language="json" />
              </div>
              <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>{renderQueryTable(rawRes)}</div>
            </div>
          )}
        </div>

        <Modal
          title="新建 Kafka Topic"
          open={createTopicOpen}
          onCancel={() => setCreateTopicOpen(false)}
          onOk={() => void handleKafkaCreateTopic()}
          okText={canDirectWrite ? '创建 Topic' : '转工单审批'}
          width={480}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Input
              addonBefore="Topic 名称"
              value={newTopicName}
              onChange={(e) => setNewTopicName(e.target.value)}
              placeholder="例如 orders_events"
            />
            <Space>
              <InputNumber
                addonBefore="分区数"
                min={1}
                max={256}
                value={newTopicPartitions}
                onChange={(v) => setNewTopicPartitions(v || 1)}
              />
              <InputNumber
                addonBefore="副本因子"
                min={1}
                max={16}
                value={newTopicRf}
                onChange={(v) => setNewTopicRf(v || 1)}
              />
            </Space>
          </Space>
        </Modal>
      </div>
    </ProdWatermarkGuard>
  );
};
