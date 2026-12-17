import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Button,
  Card,
  Empty,
  Form,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Select,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  DeleteOutlined,
  ExperimentOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { DataArchiveJob } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

export const DataArchivePanel: React.FC = () => {
  const { assets } = useApp();
  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);

  const [items, setItems] = useState<DataArchiveJob[]>([]);
  const [loading, setLoading] = useState(false);
  const [runningId, setRunningId] = useState<string | null>(null);
  const [createOpen, setCreateOpen] = useState(false);

  const [name, setName] = useState('');
  const [assetId, setAssetId] = useState('');
  const [dbName, setDbName] = useState('');
  const [schemaName, setSchemaName] = useState('public');
  const [sourceTable, setSourceTable] = useState('');
  const [targetTable, setTargetTable] = useState('');
  const [timeColumn, setTimeColumn] = useState('created_at');
  const [retainDays, setRetainDays] = useState<number>(90);
  const [extraWhere, setExtraWhere] = useState('');
  const [batchSize, setBatchSize] = useState<number>(500);
  const [sleepMs, setSleepMs] = useState<number>(150);
  const [deleteSource, setDeleteSource] = useState<boolean>(true);

  const loadJobs = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listDataArchives();
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'archive-list-err', title: '加载数据归档任务失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadJobs();
  }, [loadJobs]);

  const openCreate = () => {
    const first = dbAssets[0];
    setName('');
    setAssetId(first?.id || '');
    setDbName(first?.dbName || '');
    setSchemaName('public');
    setSourceTable('orders');
    setTargetTable('orders_archive');
    setTimeColumn('created_at');
    setRetainDays(90);
    setExtraWhere('');
    setBatchSize(500);
    setSleepMs(150);
    setDeleteSource(true);
    setCreateOpen(true);
  };

  const handleSave = async () => {
    if (!name.trim() || !assetId || !sourceTable.trim() || !targetTable.trim() || !timeColumn.trim()) {
      message.warning('请填写完整的归档任务名称、源表、归档表与时间字段');
      return;
    }
    try {
      await api.saveDataArchive({
        name: name.trim(),
        assetId,
        databaseName: dbName.trim(),
        schemaName: schemaName.trim(),
        sourceTable: sourceTable.trim(),
        targetTable: targetTable.trim(),
        timeColumn: timeColumn.trim(),
        retainDays,
        extraWhere: extraWhere.trim(),
        batchSize,
        sleepMs,
        deleteSource,
        enabled: true
      });
      message.success('已保存数据归档清理规则');
      setCreateOpen(false);
      await loadJobs();
    } catch (err) {
      showErrorModal({ key: 'archive-save-err', title: '保存归档规则失败', error: err });
    }
  };

  const handleRun = async (job: DataArchiveJob, dryRun: boolean) => {
    setRunningId(job.id);
    try {
      const res = await api.runDataArchive(job.id, dryRun);
      setItems((prev) => prev.map((it) => (it.id === job.id ? res.item : it)));
      if (dryRun) {
        message.info(`试算命中可归档历史数据 ${res.matchedRows} 行（未真实写入或删除）`);
      } else {
        message.success(
          `归档完成：本次迁移 ${res.item.lastArchivedRows} 行，源表清理 ${res.item.lastDeletedRows} 行`
        );
      }
    } catch (err) {
      showErrorModal({ key: `archive-run:${job.id}`, title: `执行归档「${job.name}」失败`, error: err });
    } finally {
      setRunningId(null);
    }
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Card size="small">
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
          <div>
            <Typography.Text strong>历史冷数据归档与限流清理</Typography.Text>
            <div>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                按时间字段分批迁移超出保留天数的历史数据到归档表并限流清理源表（控制每批行数与批间隔，避免大事务锁表或主从延迟）。
              </Typography.Text>
            </div>
          </div>
          <Space size={8}>
            <Button icon={<ReloadOutlined spin={loading} />} onClick={() => void loadJobs()}>
              刷新
            </Button>
            <Button type="primary" icon={<PlusOutlined />} onClick={openCreate}>
              新建归档策略
            </Button>
          </Space>
        </div>
      </Card>

      <Card size="small">
        {items.length === 0 ? (
          <Empty description="暂无历史数据归档策略" />
        ) : (
          <Table<DataArchiveJob>
            rowKey="id"
            size="small"
            dataSource={items}
            pagination={false}
            scroll={{ x: 'max-content' }}
            columns={[
              { title: '任务名称', dataIndex: 'name', width: 170 },
              {
                title: '数据源',
                width: 170,
                render: (_, r) => dbAssets.find((a) => a.id === r.assetId)?.assetName || r.assetId
              },
              {
                title: '归档路径',
                width: 240,
                render: (_, r) => (
                  <span className="qs-mono" style={{ fontSize: 12 }}>
                    {r.sourceTable} → {r.targetTable}
                  </span>
                )
              },
              {
                title: '条件与限流',
                width: 240,
                render: (_, r) => (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    {r.timeColumn} &lt; {r.retainDays} 天 · 批大小 {r.batchSize} · 间隔 {r.sleepMs}ms
                  </Typography.Text>
                )
              },
              {
                title: '最近结果',
                width: 190,
                render: (_, r) => (
                  <Space size={4} wrap>
                    <Tag
                      color={
                        r.lastState === 'succeeded'
                          ? 'success'
                          : r.lastState === 'dry_run'
                          ? 'processing'
                          : r.lastState === 'failed'
                          ? 'error'
                          : 'default'
                      }
                    >
                      {r.lastState}
                    </Tag>
                    <Typography.Text style={{ fontSize: 12 }}>
                      归档 {r.lastArchivedRows} / 清理 {r.lastDeletedRows}
                    </Typography.Text>
                  </Space>
                )
              },
              {
                title: '操作',
                width: 240,
                render: (_, r) => (
                  <Space size={6}>
                    <Button
                      size="small"
                      icon={<ExperimentOutlined />}
                      loading={runningId === r.id}
                      onClick={() => void handleRun(r, true)}
                    >
                      试算行数
                    </Button>
                    <Popconfirm
                      title={`确认按批大小 ${r.batchSize} 执行归档${r.deleteSource ? '并清理源表数据' : ''}？`}
                      onConfirm={() => void handleRun(r, false)}
                    >
                      <Button size="small" type="primary" icon={<PlayCircleOutlined />} loading={runningId === r.id}>
                        执行归档
                      </Button>
                    </Popconfirm>
                    <Popconfirm
                      title="确认删除该归档策略？"
                      onConfirm={async () => {
                        await api.deleteDataArchive(r.id);
                        await loadJobs();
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
        title="新建历史数据归档清理策略"
        open={createOpen}
        width={620}
        onCancel={() => setCreateOpen(false)}
        onOk={() => void handleSave()}
        okText="保存"
      >
        <Form layout="vertical">
          <Form.Item label="任务名称" required>
            <Input placeholder="例如：订单历史 90 天冷备归档" value={name} onChange={(e) => setName(e.target.value)} />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="目标数据源" style={{ width: 250 }} required>
              <Select
                showSearch
                value={assetId}
                onChange={(v) => {
                  setAssetId(v);
                  setDbName(dbAssets.find((a) => a.id === v)?.dbName || '');
                }}
                options={dbAssets.map((a) => ({ value: a.id, label: `[${a.envTier.toUpperCase()}] ${a.assetName}` }))}
              />
            </Form.Item>
            <Form.Item label="Database" style={{ width: 150 }}>
              <Input value={dbName} onChange={(e) => setDbName(e.target.value)} />
            </Form.Item>
            <Form.Item label="Schema" style={{ width: 150 }}>
              <Input value={schemaName} onChange={(e) => setSchemaName(e.target.value)} />
            </Form.Item>
          </Space>
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="源表名" style={{ width: 180 }} required>
              <Input value={sourceTable} onChange={(e) => setSourceTable(e.target.value)} />
            </Form.Item>
            <Form.Item label="归档目标表名" style={{ width: 180 }} required>
              <Input value={targetTable} onChange={(e) => setTargetTable(e.target.value)} />
            </Form.Item>
            <Form.Item label="时间字段" style={{ width: 180 }} required>
              <Input value={timeColumn} onChange={(e) => setTimeColumn(e.target.value)} />
            </Form.Item>
          </Space>
          <Space style={{ width: '100%' }} size={12} wrap>
            <Form.Item label="保留天数" style={{ width: 130 }}>
              <InputNumber min={1} max={3650} value={retainDays} onChange={(v) => setRetainDays(Number(v || 90))} />
            </Form.Item>
            <Form.Item label="每批行数" style={{ width: 130 }}>
              <InputNumber min={50} max={5000} value={batchSize} onChange={(v) => setBatchSize(Number(v || 500))} />
            </Form.Item>
            <Form.Item label="批间隔 (ms)" style={{ width: 130 }}>
              <InputNumber min={0} max={2000} value={sleepMs} onChange={(v) => setSleepMs(Number(v || 0))} />
            </Form.Item>
            <Form.Item label="迁移后清理源表">
              <Switch checked={deleteSource} onChange={setDeleteSource} />
            </Form.Item>
          </Space>
          <Form.Item label="附加 WHERE 条件（可选，如 status = 'CLOSED'）">
            <Input value={extraWhere} onChange={(e) => setExtraWhere(e.target.value)} />
          </Form.Item>
        </Form>
      </Modal>
    </Space>
  );
};
