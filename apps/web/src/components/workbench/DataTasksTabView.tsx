import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Form,
  Input,
  Modal,
  Popconfirm,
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
  BranchesOutlined,
  ClockCircleOutlined,
  DeleteOutlined,
  DownloadOutlined,
  EditOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  DependenciesResponse,
  ExportJobItem,
  NotificationChannel,
  ScheduledSqlTask
} from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';

interface DataTasksTabViewProps {
  dbAssets: AssetItem[];
  defaultAssetId?: string;
  defaultDatabase?: string;
  onOpenInQuery?: (sql: string, title?: string, assetId?: string) => void;
}

const EXPORT_STATUS_COLOR: Record<string, string> = {
  queued: 'default',
  running: 'processing',
  completed: 'success',
  failed: 'error'
};

export const DataTasksTabView: React.FC<DataTasksTabViewProps> = ({
  dbAssets,
  defaultAssetId,
  defaultDatabase,
  onOpenInQuery
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  // Sub-tab 1: Async Masked Export Center
  const [exportsLoading, setExportsLoading] = useState(false);
  const [exportJobs, setExportJobs] = useState<ExportJobItem[]>([]);
  const [exportModalOpen, setExportModalOpen] = useState(false);
  const [exportAssetId, setExportAssetId] = useState<string>(defaultAssetId || dbAssets[0]?.id || '');
  const [exportDatabase, setExportDatabase] = useState<string>(defaultDatabase || dbAssets[0]?.dbName || '');
  const [exportFormat, setExportFormat] = useState<'csv' | 'jsonl' | 'sql'>('csv');
  const [exportSql, setExportSql] = useState('SELECT id, order_no, customer_phone, email, status, amount_cents FROM public.orders LIMIT 200;');
  const [creatingExport, setCreatingExport] = useState(false);

  // Sub-tab 2: Scheduled SQL Tasks
  const [schedLoading, setSchedLoading] = useState(false);
  const [schedTasks, setSchedTasks] = useState<ScheduledSqlTask[]>([]);
  const [channels, setChannels] = useState<NotificationChannel[]>([]);
  const [schedModalOpen, setSchedModalOpen] = useState(false);
  const [editingTask, setEditingTask] = useState<ScheduledSqlTask | null>(null);
  const [schedSql, setSchedSql] = useState('SELECT status, COUNT(*) AS cnt FROM public.orders GROUP BY status;');
  const [schedForm] = Form.useForm();

  // Sub-tab 3: Object Dependency Lineage
  const [depAssetId, setDepAssetId] = useState<string>(defaultAssetId || dbAssets[0]?.id || '');
  const [depDatabase, setDepDatabase] = useState<string>(defaultDatabase || dbAssets[0]?.dbName || '');
  const [depLoading, setDepLoading] = useState(false);
  const [depData, setDepData] = useState<DependenciesResponse | null>(null);
  const [depFilter, setDepFilter] = useState('');
  const [focusedNodeId, setFocusedNodeId] = useState<string | null>(null);

  const loadExports = useCallback(async () => {
    setExportsLoading(true);
    try {
      const res = await api.listExports();
      setExportJobs(res.items);
    } catch (err) {
      showErrorModal({ key: 'data-tasks-exports', title: '加载脱敏导出列表失败', error: err });
    } finally {
      setExportsLoading(false);
    }
  }, []);

  const loadScheduled = useCallback(async () => {
    setSchedLoading(true);
    try {
      const [tasksRes, chRes] = await Promise.all([
        api.listScheduledSql(),
        api.listNotificationChannels()
      ]);
      setSchedTasks(tasksRes.items);
      setChannels(chRes.items);
    } catch (err) {
      showErrorModal({ key: 'data-tasks-scheduled', title: '加载定时 SQL 任务失败', error: err });
    } finally {
      setSchedLoading(false);
    }
  }, []);

  const loadDependencies = useCallback(async (assetId?: string, db?: string) => {
    const targetId = assetId || depAssetId;
    if (!targetId) return;
    setDepLoading(true);
    try {
      const res = await api.getObjectDependencies(targetId, db !== undefined ? db : depDatabase);
      setDepData(res);
      setFocusedNodeId(res.nodes[0]?.id || null);
    } catch (err) {
      showErrorModal({ key: `data-tasks-deps:${targetId}`, title: '加载对象依赖血缘失败', error: err });
    } finally {
      setDepLoading(false);
    }
  }, [depAssetId, depDatabase]);

  useEffect(() => {
    void loadExports();
    void loadScheduled();
    if (depAssetId) {
      void loadDependencies(depAssetId, depDatabase);
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const openCreateSchedModal = () => {
    setEditingTask(null);
    schedForm.resetFields();
    const targetId = defaultAssetId || dbAssets[0]?.id || '';
    const targetAsset = dbAssets.find((a) => a.id === targetId);
    schedForm.setFieldsValue({
      name: '',
      assetId: targetId,
      database: defaultDatabase || targetAsset?.dbName || '',
      cronExpr: '0 8 * * *',
      channelId: channels[0]?.id,
      isEnabled: true
    });
    setSchedSql('SELECT status, COUNT(*) AS cnt\nFROM public.orders\nGROUP BY status;');
    setSchedModalOpen(true);
  };

  const openEditSchedModal = (task: ScheduledSqlTask) => {
    setEditingTask(task);
    schedForm.resetFields();
    schedForm.setFieldsValue({
      name: task.name,
      assetId: task.assetId,
      database: task.database || '',
      cronExpr: task.cronExpr,
      channelId: task.channelId,
      isEnabled: task.isEnabled
    });
    setSchedSql(task.sql);
    setSchedModalOpen(true);
  };

  const filteredNodes = useMemo(() => {
    const nodes = depData?.nodes || [];
    const kw = depFilter.trim().toLowerCase();
    if (!kw) return nodes;
    return nodes.filter(
      (n) =>
        n.name.toLowerCase().includes(kw) ||
        (n.schema || '').toLowerCase().includes(kw) ||
        n.kind.toLowerCase().includes(kw)
    );
  }, [depData, depFilter]);

  const focusedImpact = useMemo(() => {
    if (!depData || !focusedNodeId) return { upstream: [], downstream: [] };
    const nodeMap = new Map(depData.nodes.map((n) => [n.id, n]));
    const upstream = depData.edges
      .filter((e) => e.from === focusedNodeId)
      .map((e) => ({ edge: e, node: nodeMap.get(e.to) }));
    const downstream = depData.edges
      .filter((e) => e.to === focusedNodeId)
      .map((e) => ({ edge: e, node: nodeMap.get(e.from) }));
    return { upstream, downstream };
  }, [depData, focusedNodeId]);

  const depAsset = useMemo(
    () => dbAssets.find((a) => a.id === depAssetId) || null,
    [dbAssets, depAssetId]
  );

  return (
    <div className="qs-flat-pane">
      <Tabs
        className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
        size="small"
        style={{ flex: 1, minHeight: 0 }}
        items={[
          {
            key: 'exports',
            label: (
              <Space size={5}>
                <DownloadOutlined />
                <span>异步脱敏导出中心 ({exportJobs.length})</span>
              </Space>
            ),
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={10}>
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
                  <Typography.Text type="secondary" style={{ fontSize: 12.5 }}>
                    所有服务端导出均自动应用当前用户角色的四层 RBAC 动态脱敏策略并采用 Bearer JWT 安全流式下载。
                  </Typography.Text>
                  <Space size={6}>
                    <Button size="small" icon={<ReloadOutlined spin={exportsLoading} />} onClick={() => void loadExports()}>
                      刷新列表
                    </Button>
                    <Button
                      size="small"
                      type="primary"
                      icon={<PlusOutlined />}
                      disabled={dbAssets.length === 0}
                      onClick={() => setExportModalOpen(true)}
                    >
                      新建脱敏导出
                    </Button>
                  </Space>
                </div>

                <Table
                  rowKey="id"
                  size="small"
                  loading={exportsLoading}
                  dataSource={exportJobs}
                  pagination={{ pageSize: 15, size: 'small' }}
                  columns={[
                    { title: '任务 ID', dataIndex: 'id', width: 150, render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '数据源', dataIndex: 'assetName', width: 170, render: (v: string | undefined, r: ExportJobItem) => v || r.assetId },
                    {
                      title: '格式',
                      dataIndex: 'format',
                      width: 85,
                      render: (f: string) => <Tag>{f.toUpperCase()}</Tag>
                    },
                    {
                      title: '状态',
                      dataIndex: 'status',
                      width: 105,
                      render: (st: string) => <Tag color={EXPORT_STATUS_COLOR[st] || 'default'}>{st.toUpperCase()}</Tag>
                    },
                    { title: '导出行数', dataIndex: 'rowCount', width: 95, render: (n?: number) => n ?? '-' },
                    {
                      title: 'SQL 预览',
                      dataIndex: 'sql',
                      ellipsis: true,
                      render: (s: string) => <span className="qs-mono">{s}</span>
                    },
                    {
                      title: '创建时间',
                      dataIndex: 'createdMs',
                      width: 165,
                      render: (ms: number) => (ms ? new Date(ms).toLocaleString() : '-')
                    },
                    {
                      title: '操作',
                      width: 160,
                      render: (_: unknown, job: ExportJobItem) => (
                        <Space size={4}>
                          <Button
                            size="small"
                            type="primary"
                            icon={<DownloadOutlined />}
                            disabled={job.status !== 'completed'}
                            onClick={async () => {
                              try {
                                await api.downloadExportFile(
                                  job.id,
                                  job.fileName || `export-${job.id}.${job.format}`
                                );
                                message.success('文件下载已开始');
                              } catch (err) {
                                showErrorModal({ key: `data-tasks-dl:${job.id}`, title: '下载脱敏导出文件失败', error: err });
                              }
                            }}
                          >
                            下载
                          </Button>
                          {onOpenInQuery && (
                            <Button
                              size="small"
                              onClick={() => onOpenInQuery(job.sql, `导出脚本 ${job.id}`, job.assetId)}
                            >
                              SQL
                            </Button>
                          )}
                        </Space>
                      )
                    }
                  ]}
                />
              </Space>
            )
          },
          {
            key: 'scheduled-sql',
            label: (
              <Space size={5}>
                <ClockCircleOutlined />
                <span>定时 SQL 任务 ({schedTasks.length})</span>
              </Space>
            ),
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={10}>
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
                  <Typography.Text type="secondary" style={{ fontSize: 12.5 }}>
                    按 Cron 周期自动执行巡检或统计 SQL，并支持绑定飞书 / 钉钉 / 企业微信通知渠道推送结果摘要。
                  </Typography.Text>
                  <Space size={6}>
                    <Button size="small" icon={<ReloadOutlined spin={schedLoading} />} onClick={() => void loadScheduled()}>
                      刷新任务
                    </Button>
                    <Button
                      size="small"
                      type="primary"
                      icon={<PlusOutlined />}
                      disabled={dbAssets.length === 0}
                      onClick={openCreateSchedModal}
                    >
                      新建定时 SQL
                    </Button>
                  </Space>
                </div>

                <Table
                  rowKey="id"
                  size="small"
                  loading={schedLoading}
                  dataSource={schedTasks}
                  pagination={{ pageSize: 15, size: 'small' }}
                  columns={[
                    { title: '任务名称', dataIndex: 'name', width: 180 },
                    {
                      title: '数据源',
                      dataIndex: 'assetName',
                      width: 160,
                      render: (v: string | undefined, r: ScheduledSqlTask) => v || r.assetId
                    },
                    {
                      title: 'Cron',
                      dataIndex: 'cronExpr',
                      width: 120,
                      render: (cr: string) => <Tag className="qs-mono">{cr}</Tag>
                    },
                    {
                      title: 'IM 通知渠道',
                      dataIndex: 'channelName',
                      width: 150,
                      render: (name: string | undefined, r: ScheduledSqlTask) => {
                        const matched = channels.find((ch) => ch.id === r.channelId);
                        return matched?.name || name || <Typography.Text type="secondary">未绑定</Typography.Text>;
                      }
                    },
                    {
                      title: '启用',
                      dataIndex: 'isEnabled',
                      width: 75,
                      render: (v: boolean, r: ScheduledSqlTask) => (
                        <Switch
                          size="small"
                          checked={v}
                          onChange={async (checked) => {
                            await api.saveScheduledSql({
                              ...r,
                              isEnabled: checked
                            });
                            await loadScheduled();
                          }}
                        />
                      )
                    },
                    {
                      title: '最近执行',
                      width: 200,
                      render: (_: unknown, r: ScheduledSqlTask) => (
                        <Space direction="vertical" size={0}>
                          {r.lastStatus && (
                            <Tag color={r.lastStatus === 'succeeded' ? 'success' : r.lastStatus === 'failed' ? 'error' : 'default'}>
                              {r.lastStatus.toUpperCase()}
                            </Tag>
                          )}
                          <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                            {r.lastRunMs ? new Date(r.lastRunMs).toLocaleString() : '尚未执行'}
                          </Typography.Text>
                        </Space>
                      )
                    },
                    {
                      title: '操作',
                      width: 220,
                      render: (_: unknown, r: ScheduledSqlTask) => (
                        <Space size={4}>
                          <Button
                            size="small"
                            type="primary"
                            icon={<PlayCircleOutlined />}
                            onClick={async () => {
                              try {
                                const res = await api.runScheduledSql(r.id);
                                message.success(res.message || `任务 "${r.name}" 已触发执行`);
                                await loadScheduled();
                              } catch (err) {
                                showErrorModal({ key: `data-tasks-run:${r.id}`, title: `触发任务 "${r.name}" 执行失败`, error: err });
                              }
                            }}
                          >
                            立即执行
                          </Button>
                          <Button size="small" icon={<EditOutlined />} onClick={() => openEditSchedModal(r)}>
                            编辑
                          </Button>
                          <Popconfirm
                            title={`确认删除定时任务 "${r.name}"？`}
                            onConfirm={async () => {
                              await api.deleteScheduledSql(r.id);
                              message.success('已删除定时任务');
                              await loadScheduled();
                            }}
                          >
                            <Button size="small" danger icon={<DeleteOutlined />} />
                          </Popconfirm>
                        </Space>
                      )
                    }
                  ]}
                />
              </Space>
            )
          },
          {
            key: 'dependencies',
            label: (
              <Space size={5}>
                <BranchesOutlined />
                <span>对象依赖血缘</span>
              </Space>
            ),
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                <div
                  style={{
                    display: 'flex',
                    justifyContent: 'space-between',
                    alignItems: 'center',
                    flexWrap: 'wrap',
                    gap: 8,
                    padding: 10,
                    borderRadius: 6,
                    background: c.bgSubtle,
                    border: `1px solid ${c.borderSubtle}`
                  }}
                >
                  <Space wrap size={8}>
                    <Select
                      size="small"
                      style={{ width: 240 }}
                      value={depAssetId}
                      onChange={(id) => {
                        setDepAssetId(id);
                        const a = dbAssets.find((x) => x.id === id);
                        const nextDb = a?.dbName || '';
                        setDepDatabase(nextDb);
                        void loadDependencies(id, nextDb);
                      }}
                      options={dbAssets.map((a) => ({
                        value: a.id,
                        label: `${a.assetName} (${a.driverKey})`
                      }))}
                    />
                    {depAsset && <EnvBadge env={depAsset.envTier} />}
                    <Input
                      size="small"
                      addonBefore="Database"
                      value={depDatabase}
                      onChange={(e) => setDepDatabase(e.target.value)}
                      style={{ width: 200 }}
                      placeholder="可选库名"
                    />
                    <Button
                      size="small"
                      type="primary"
                      icon={<ReloadOutlined spin={depLoading} />}
                      disabled={!depAssetId}
                      onClick={() => void loadDependencies(depAssetId, depDatabase)}
                    >
                      分析依赖血缘
                    </Button>
                  </Space>
                  <Input
                    size="small"
                    placeholder="过滤对象名或类型"
                    value={depFilter}
                    onChange={(e) => setDepFilter(e.target.value)}
                    style={{ width: 200 }}
                    allowClear
                  />
                </div>

                {!depData ? (
                  <Empty description="选择数据源并点击「分析依赖血缘」查看表/视图/例程血缘" />
                ) : (
                  <>
                    <Space wrap size={14}>
                      <Card size="small">
                        <Statistic title="数据库对象节点" value={depData.nodes.length} />
                      </Card>
                      <Card size="small">
                        <Statistic title="血缘/外键关系边" value={depData.edges.length} />
                      </Card>
                      <Card size="small">
                        <Statistic
                          title="视图/例程引用"
                          value={depData.edges.filter((e) => e.relation !== 'FOREIGN_KEY').length}
                        />
                      </Card>
                    </Space>

                    <div style={{ display: 'grid', gridTemplateColumns: 'minmax(260px, 1fr) minmax(360px, 1.4fr)', gap: 12 }}>
                      <Card size="small" title={`对象清单 (${filteredNodes.length})`}>
                        <Table
                          rowKey="id"
                          size="small"
                          pagination={{ pageSize: 10, size: 'small' }}
                          dataSource={filteredNodes}
                          onRow={(rec) => ({
                            style: {
                              cursor: 'pointer',
                              background: rec.id === focusedNodeId ? c.bgSelected : undefined
                            },
                            onClick: () => setFocusedNodeId(rec.id)
                          })}
                          columns={[
                            {
                              title: '对象',
                              render: (_, n) => (
                                <Space size={6}>
                                  <Tag color="blue" style={{ margin: 0 }}>{n.kind}</Tag>
                                  <span className="qs-mono">{n.schema ? `${n.schema}.${n.name}` : n.name}</span>
                                </Space>
                              )
                            }
                          ]}
                        />
                      </Card>

                      <Card
                        size="small"
                        title={
                          focusedNodeId
                            ? `影响面分析 · ${focusedNodeId}`
                            : '血缘影响面分析'
                        }
                      >
                        <Space direction="vertical" style={{ width: '100%' }} size={10}>
                          <Alert
                            type="info"
                            showIcon
                            message={`当前对象直接依赖 ${focusedImpact.upstream.length} 个上游对象，被 ${focusedImpact.downstream.length} 个下游对象引用`}
                          />
                          <div>
                            <Typography.Text strong style={{ fontSize: 12.5 }}>
                              上游依赖 (Depends On / References)
                            </Typography.Text>
                            {focusedImpact.upstream.length === 0 ? (
                              <Typography.Text type="secondary" style={{ display: 'block', marginTop: 4, fontSize: 12 }}>
                                无上游依赖对象
                              </Typography.Text>
                            ) : (
                              <Space wrap style={{ marginTop: 6 }}>
                                {focusedImpact.upstream.map(({ edge, node }, idx) => (
                                  <Tag
                                    key={idx}
                                    color="cyan"
                                    style={{ cursor: 'pointer' }}
                                    onClick={() => setFocusedNodeId(edge.to)}
                                  >
                                    {edge.relation} -&gt; {node ? (node.schema ? `${node.schema}.${node.name}` : node.name) : edge.to}
                                  </Tag>
                                ))}
                              </Space>
                            )}
                          </div>
                          <div>
                            <Typography.Text strong style={{ fontSize: 12.5 }}>
                              下游影响面 (Impacted By Changes)
                            </Typography.Text>
                            {focusedImpact.downstream.length === 0 ? (
                              <Typography.Text type="secondary" style={{ display: 'block', marginTop: 4, fontSize: 12 }}>
                                暂无下游依赖此对象的视图/子表/例程
                              </Typography.Text>
                            ) : (
                              <Space wrap style={{ marginTop: 6 }}>
                                {focusedImpact.downstream.map(({ edge, node }, idx) => (
                                  <Tag
                                    key={idx}
                                    color="orange"
                                    style={{ cursor: 'pointer' }}
                                    onClick={() => setFocusedNodeId(edge.from)}
                                  >
                                    {node ? (node.schema ? `${node.schema}.${node.name}` : node.name) : edge.from} ({edge.relation})
                                  </Tag>
                                ))}
                              </Space>
                            )}
                          </div>
                        </Space>
                      </Card>
                    </div>

                    <Card size="small" title="完整对象血缘关系表">
                      <Table
                        rowKey={(e, idx) => `${e.from}-${e.to}-${e.relation}-${idx}`}
                        size="small"
                        pagination={{ pageSize: 12, size: 'small' }}
                        dataSource={depData.edges}
                        columns={[
                          { title: '源对象 (From)', dataIndex: 'from', render: (v: string) => <span className="qs-mono">{v}</span> },
                          { title: '关系类型', dataIndex: 'relation', width: 180, render: (r: string) => <Tag color="blue">{r}</Tag> },
                          { title: '目标对象 (To)', dataIndex: 'to', render: (v: string) => <span className="qs-mono">{v}</span> }
                        ]}
                      />
                    </Card>
                  </>
                )}
              </Space>
            )
          }
        ]}
      />

      {/* New Export Job Modal */}
      <Modal
        title="新建服务端异步脱敏导出"
        open={exportModalOpen}
        width={680}
        onCancel={() => setExportModalOpen(false)}
        okText="提交导出任务"
        confirmLoading={creatingExport}
        onOk={async () => {
          if (!exportAssetId || !exportSql.trim()) {
            message.warning('请选择数据源并填写导出 SQL');
            return;
          }
          setCreatingExport(true);
          try {
            await api.createExport({
              assetId: exportAssetId,
              database: exportDatabase || undefined,
              sql: exportSql,
              format: exportFormat
            });
            message.success('脱敏导出任务已提交');
            setExportModalOpen(false);
            await loadExports();
          } catch (err) {
            showErrorModal({ key: `data-tasks-create-export:${exportAssetId}`, title: '创建导出任务失败', error: err });
          } finally {
            setCreatingExport(false);
          }
        }}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          <Space wrap style={{ width: '100%' }}>
            <Select
              style={{ width: 240 }}
              value={exportAssetId}
              onChange={(id) => {
                setExportAssetId(id);
                const a = dbAssets.find((x) => x.id === id);
                if (a?.dbName) setExportDatabase(a.dbName);
              }}
              options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.driverKey})` }))}
            />
            <Input
              style={{ width: 180 }}
              addonBefore="DB"
              value={exportDatabase}
              onChange={(e) => setExportDatabase(e.target.value)}
            />
            <Select
              style={{ width: 150 }}
              value={exportFormat}
              onChange={(v) => setExportFormat(v)}
              options={[
                { value: 'csv', label: 'CSV' },
                { value: 'jsonl', label: 'JSONL' },
                { value: 'sql', label: 'SQL INSERT' }
              ]}
            />
          </Space>
          <div style={{ height: 180, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
            <CodeMirrorEditor value={exportSql} onChange={setExportSql} language="sql" />
          </div>
        </Space>
      </Modal>

      {/* Create / Edit Scheduled SQL Modal */}
      <Modal
        title={editingTask ? `编辑定时 SQL · ${editingTask.name}` : '新建定时 SQL 任务'}
        open={schedModalOpen}
        width={700}
        onCancel={() => setSchedModalOpen(false)}
        onOk={async () => {
          const vals = await schedForm.validateFields();
          if (!schedSql.trim()) {
            message.warning('请填写要定时执行的 SQL 语句');
            return;
          }
          await api.saveScheduledSql({
            id: editingTask?.id,
            name: vals.name,
            assetId: vals.assetId,
            database: vals.database || undefined,
            cronExpr: vals.cronExpr,
            channelId: vals.channelId || undefined,
            isEnabled: vals.isEnabled ?? true,
            sql: schedSql
          });
          message.success('定时 SQL 任务已保存');
          setSchedModalOpen(false);
          await loadScheduled();
        }}
      >
        <Form form={schedForm} layout="vertical">
          <Form.Item name="name" label="任务名称" rules={[{ required: true }]}>
            <Input placeholder="例如：每日核心订单对账巡检" />
          </Form.Item>
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item name="assetId" label="数据源" rules={[{ required: true }]} style={{ width: 240 }}>
              <Select options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.driverKey})` }))} />
            </Form.Item>
            <Form.Item name="database" label="Database" style={{ width: 170 }}>
              <Input />
            </Form.Item>
            <Form.Item name="cronExpr" label="Cron 表达式" rules={[{ required: true }]} style={{ width: 180 }}>
              <Input className="qs-mono" placeholder="0 8 * * *" />
            </Form.Item>
          </Space>
          <Space style={{ width: '100%' }} size={12}>
            <Form.Item name="channelId" label="推送通知渠道 (IM)" style={{ width: 320 }}>
              <Select
                allowClear
                placeholder="可选：绑定飞书 / 钉钉 / 企微渠道"
                options={channels.map((ch) => ({
                  value: ch.id,
                  label: `${ch.name} (${ch.kind.toUpperCase()})`
                }))}
              />
            </Form.Item>
            <Form.Item name="isEnabled" label="启用状态" valuePropName="checked">
              <Switch />
            </Form.Item>
          </Space>
          <Form.Item label="SQL 脚本" required>
            <div style={{ height: 170, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
              <CodeMirrorEditor value={schedSql} onChange={setSchedSql} language="sql" />
            </div>
          </Form.Item>
        </Form>
      </Modal>
    </div>
  );
};
