import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Button,
  Card,
  Empty,
  Form,
  Input,
  Modal,
  Popconfirm,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  DeleteOutlined,
  DiffOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { NotificationChannel, SchemaDriftCheck, SchemaDriftDiff } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

const DIFF_KIND_LABEL: Record<string, { label: string; color: string }> = {
  missing_table: { label: '目标缺表', color: 'red' },
  extra_table: { label: '目标多余表', color: 'orange' },
  missing_column: { label: '目标缺列', color: 'red' },
  extra_column: { label: '目标多余列', color: 'gold' },
  column_type_mismatch: { label: '字段类型不一致', color: 'volcano' },
  nullable_mismatch: { label: '空值约束不一致', color: 'purple' }
};

export const SchemaDriftPanel: React.FC = () => {
  const { assets } = useApp();
  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);

  const [items, setItems] = useState<SchemaDriftCheck[]>([]);
  const [channels, setChannels] = useState<NotificationChannel[]>([]);
  const [loading, setLoading] = useState(false);
  const [runningId, setRunningId] = useState<string | null>(null);
  const [inspectItem, setInspectItem] = useState<SchemaDriftCheck | null>(null);

  const [createOpen, setCreateOpen] = useState(false);
  const [name, setName] = useState('');
  const [baseAssetId, setBaseAssetId] = useState('');
  const [baseDb, setBaseDb] = useState('');
  const [baseSchema, setBaseSchema] = useState('');
  const [tgtAssetId, setTgtAssetId] = useState('');
  const [tgtDb, setTgtDb] = useState('');
  const [tgtSchema, setTgtSchema] = useState('');
  const [notifyChannelId, setNotifyChannelId] = useState<string | undefined>(undefined);

  const loadData = useCallback(async () => {
    setLoading(true);
    try {
      const [driftsRes, chRes] = await Promise.all([api.listSchemaDrifts(), api.listNotificationChannels()]);
      setItems(driftsRes.items || []);
      setChannels(chRes.items || []);
    } catch (err) {
      showErrorModal({ key: 'drift-load-err', title: '加载结构漂移巡检失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  const openCreate = () => {
    const dev = dbAssets.find((a) => a.envTier === 'test' || a.envTier === 'dev') || dbAssets[0];
    const prod = dbAssets.find((a) => a.envTier === 'prod') || dbAssets[1] || dbAssets[0];
    setName('');
    setBaseAssetId(dev?.id || '');
    setBaseDb(dev?.dbName || '');
    setBaseSchema('');
    setTgtAssetId(prod?.id || '');
    setTgtDb(prod?.dbName || '');
    setTgtSchema('');
    setNotifyChannelId(channels[0]?.id);
    setCreateOpen(true);
  };

  const handleSave = async () => {
    if (!name.trim() || !baseAssetId || !tgtAssetId) {
      message.warning('请填写规则名称并选择基准与目标数据源');
      return;
    }
    try {
      await api.saveSchemaDrift({
        name: name.trim(),
        baselineAssetId: baseAssetId,
        baselineDb: baseDb.trim(),
        baselineSchema: baseSchema.trim(),
        targetAssetId: tgtAssetId,
        targetDb: tgtDb.trim(),
        targetSchema: tgtSchema.trim(),
        notifyChannelId: notifyChannelId || '',
        enabled: true
      });
      message.success('已保存结构漂移巡检规则');
      setCreateOpen(false);
      await loadData();
    } catch (err) {
      showErrorModal({ key: 'drift-save-err', title: '保存结构漂移规则失败', error: err });
    }
  };

  const handleRun = async (item: SchemaDriftCheck) => {
    setRunningId(item.id);
    try {
      const updated = await api.runSchemaDrift(item.id);
      setItems((prev) => prev.map((x) => (x.id === item.id ? updated : x)));
      setInspectItem(updated);
      if (updated.lastDriftCount > 0) {
        message.warning(`检测到 ${updated.lastDriftCount} 处结构漂移`);
      } else {
        message.success('基准与目标库结构完全一致');
      }
    } catch (err) {
      showErrorModal({ key: `drift-run:${item.id}`, title: `执行巡检「${item.name}」失败`, error: err });
    } finally {
      setRunningId(null);
    }
  };

  const assetName = (id: string) => dbAssets.find((a) => a.id === id)?.assetName || id;

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Card size="small">
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
          <div>
            <Typography.Text strong>Schema Drift 结构漂移巡检</Typography.Text>
            <div>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                对比基准库（如测试/预发）与生产库实时元数据，及时发现绕过工单的私自建表/加列/改字段类型，并支持推送 IM 告警。
              </Typography.Text>
            </div>
          </div>
          <Space size={8}>
            <Button icon={<ReloadOutlined spin={loading} />} onClick={() => void loadData()}>
              刷新
            </Button>
            <Button type="primary" icon={<PlusOutlined />} onClick={openCreate}>
              新建漂移巡检
            </Button>
          </Space>
        </div>
      </Card>

      <Card size="small">
        {items.length === 0 ? (
          <Empty description="暂无结构漂移巡检规则" />
        ) : (
          <Table<SchemaDriftCheck>
            rowKey="id"
            size="small"
            dataSource={items}
            pagination={false}
            columns={[
              { title: '巡检名称', dataIndex: 'name', width: 180 },
              {
                title: '基准环境',
                render: (_, r) => (
                  <span className="qs-mono" style={{ fontSize: 12 }}>
                    {assetName(r.baselineAssetId)}
                    {r.baselineSchema ? ` (${r.baselineSchema})` : ''}
                  </span>
                )
              },
              {
                title: '目标环境',
                render: (_, r) => (
                  <span className="qs-mono" style={{ fontSize: 12 }}>
                    {assetName(r.targetAssetId)}
                    {r.targetSchema ? ` (${r.targetSchema})` : ''}
                  </span>
                )
              },
              {
                title: '最近结果',
                width: 145,
                render: (_, r) =>
                  r.lastState === 'clean' ? (
                    <Tag color="success">结构一致</Tag>
                  ) : r.lastState === 'drifted' ? (
                    <Tag color="warning">发现 {r.lastDriftCount} 处漂移</Tag>
                  ) : r.lastState === 'error' ? (
                    <Tag color="error">扫描失败</Tag>
                  ) : (
                    <Tag>未执行</Tag>
                  )
              },
              {
                title: '上次扫描时间',
                dataIndex: 'lastRunMs',
                width: 165,
                render: (ms: number) => (ms > 0 ? new Date(ms).toLocaleString() : '-')
              },
              {
                title: '操作',
                width: 240,
                render: (_, r) => (
                  <Space size={6}>
                    <Button
                      size="small"
                      type="primary"
                      icon={<PlayCircleOutlined />}
                      loading={runningId === r.id}
                      onClick={() => void handleRun(r)}
                    >
                      立即巡检
                    </Button>
                    <Button size="small" icon={<DiffOutlined />} onClick={() => setInspectItem(r)}>
                      查看差异
                    </Button>
                    <Popconfirm
                      title="确认删除该巡检规则？"
                      onConfirm={async () => {
                        await api.deleteSchemaDrift(r.id);
                        await loadData();
                      }}
                    >
                      <Button size="small" danger icon={<DeleteOutlined />} />
                    </Popconfirm>
                  </Space>
                )
              }
            ]}
          />
        )}
      </Card>

      <Modal
        title="新建结构漂移巡检规则"
        open={createOpen}
        width={640}
        onCancel={() => setCreateOpen(false)}
        onOk={() => void handleSave()}
        okText="保存"
      >
        <Form layout="vertical">
          <Form.Item label="规则名称" required>
            <Input placeholder="例如：测试 vs 生产 core 库结构核对" value={name} onChange={(e) => setName(e.target.value)} />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="基准连接 (Baseline)" style={{ width: 260 }} required>
              <Select
                showSearch
                value={baseAssetId}
                onChange={(v) => {
                  setBaseAssetId(v);
                  setBaseDb(dbAssets.find((a) => a.id === v)?.dbName || '');
                }}
                options={dbAssets.map((a) => ({ value: a.id, label: `[${a.envTier.toUpperCase()}] ${a.assetName}` }))}
              />
            </Form.Item>
            <Form.Item label="基准库 (Database)" style={{ width: 150 }}>
              <Input value={baseDb} onChange={(e) => setBaseDb(e.target.value)} />
            </Form.Item>
            <Form.Item label="基准 Schema (可选)" style={{ width: 150 }}>
              <Input placeholder="例如 public" value={baseSchema} onChange={(e) => setBaseSchema(e.target.value)} />
            </Form.Item>
          </Space>
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="目标连接 (Target)" style={{ width: 260 }} required>
              <Select
                showSearch
                value={tgtAssetId}
                onChange={(v) => {
                  setTgtAssetId(v);
                  setTgtDb(dbAssets.find((a) => a.id === v)?.dbName || '');
                }}
                options={dbAssets.map((a) => ({ value: a.id, label: `[${a.envTier.toUpperCase()}] ${a.assetName}` }))}
              />
            </Form.Item>
            <Form.Item label="目标库 (Database)" style={{ width: 150 }}>
              <Input value={tgtDb} onChange={(e) => setTgtDb(e.target.value)} />
            </Form.Item>
            <Form.Item label="目标 Schema (可选)" style={{ width: 150 }}>
              <Input placeholder="例如 public" value={tgtSchema} onChange={(e) => setTgtSchema(e.target.value)} />
            </Form.Item>
          </Space>
          <Form.Item label="发现漂移时推送通知渠道（可选）">
            <Select
              allowClear
              placeholder="选择飞书 / 钉钉 / 企业微信渠道"
              value={notifyChannelId}
              onChange={setNotifyChannelId}
              options={channels.map((ch) => ({ value: ch.id, label: `${ch.name} (${ch.kind})` }))}
            />
          </Form.Item>
        </Form>
      </Modal>

      <Modal
        title={inspectItem ? `漂移对比明细：${inspectItem.name}` : '漂移对比明细'}
        open={Boolean(inspectItem)}
        width={820}
        footer={[
          <Button key="close" type="primary" onClick={() => setInspectItem(null)}>
            关闭
          </Button>
        ]}
        onCancel={() => setInspectItem(null)}
      >
        {inspectItem && inspectItem.diffs.length === 0 ? (
          <Empty description="基准与目标环境无结构差异" />
        ) : (
          <Table<SchemaDriftDiff>
            size="small"
            rowKey={(d, idx) => `${d.kind}-${d.table}-${d.column || ''}-${idx}`}
            pagination={{ pageSize: 20, size: 'small' }}
            dataSource={inspectItem?.diffs || []}
            columns={[
              {
                title: '差异类型',
                dataIndex: 'kind',
                width: 135,
                render: (k: string) => {
                  const m = DIFF_KIND_LABEL[k] || { label: k, color: 'default' };
                  return <Tag color={m.color}>{m.label}</Tag>;
                }
              },
              { title: '表名', dataIndex: 'table', width: 140, render: (v: string) => <span className="qs-mono">{v}</span> },
              { title: '列名', dataIndex: 'column', width: 120, render: (v: string) => <span className="qs-mono">{v || '-'}</span> },
              { title: '基准定义', dataIndex: 'baselineVal', width: 120, render: (v: string) => <span className="qs-mono">{v || '-'}</span> },
              { title: '目标定义', dataIndex: 'targetVal', width: 120, render: (v: string) => <span className="qs-mono">{v || '-'}</span> },
              { title: '详细说明', dataIndex: 'detail' }
            ]}
          />
        )}
      </Modal>
    </Space>
  );
};
