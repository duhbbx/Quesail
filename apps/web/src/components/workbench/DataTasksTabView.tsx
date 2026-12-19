import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Form,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Progress,
  Segmented,
  Select,
  Space,
  Statistic,
  Switch,
  Table,
  Tabs,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import {
  BranchesOutlined,
  ClearOutlined,
  ClockCircleOutlined,
  CodeOutlined,
  DeleteOutlined,
  DownloadOutlined,
  EditOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  SearchOutlined,
  SendOutlined,
  StopOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  DependenciesResponse,
  ExportJobItem,
  NotificationChannel,
  ScheduledSqlTask,
  StegoWatermarkDecodeResult,
  TableDetailResponse
} from '../../types/api';
import { canWriteAssetDirectly, resolveEngineProfile } from '../../utils/engineProfiles';
import { formatQualifiedSqlName, quoteSqlIdentifier } from '../../utils/sqlIdentifiers';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { discoverAssetTableDetails } from './tableMetadataHelper';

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
  const { themeSpec, envPolicies, hasCapability, openTicketModal } = useApp();
  const c = themeSpec.colors;
  const [activeSubTab, setActiveSubTab] = useState('exports');
  const sqlAssets = useMemo(() => dbAssets.filter((a) => resolveEngineProfile(a).supportsSqlTools), [dbAssets]);
  const initialSqlAsset = sqlAssets.find((a) => a.id === defaultAssetId) || sqlAssets[0];
  const initialSqlDb = initialSqlAsset && initialSqlAsset.id === defaultAssetId ? (defaultDatabase || initialSqlAsset.dbName || '') : (initialSqlAsset?.dbName || '');

  // Sub-tab 1: Async Masked Export Center
  const [exportsLoading, setExportsLoading] = useState(false);
  const [exportJobs, setExportJobs] = useState<ExportJobItem[]>([]);
  const [exportModalOpen, setExportModalOpen] = useState(false);
  const [exportAssetId, setExportAssetId] = useState<string>(defaultAssetId || dbAssets[0]?.id || '');
  const [exportDatabase, setExportDatabase] = useState<string>(defaultDatabase || dbAssets[0]?.dbName || '');
  const [exportFormat, setExportFormat] = useState<'csv' | 'jsonl' | 'sql'>('csv');
  const [exportSql, setExportSql] = useState('SELECT id, order_no, customer_phone, email, status, amount_cents FROM public.orders LIMIT 200;');
  const [creatingExport, setCreatingExport] = useState(false);
  const [decodeModalOpen, setDecodeModalOpen] = useState(false);
  const [decodeInput, setDecodeInput] = useState('');
  const [decodingWm, setDecodingWm] = useState(false);
  const [decodedWmResult, setDecodedWmResult] = useState<StegoWatermarkDecodeResult | null>(null);

  // Sub-tab 2: Scheduled SQL Tasks
  const [schedLoading, setSchedLoading] = useState(false);
  const [schedTasks, setSchedTasks] = useState<ScheduledSqlTask[]>([]);
  const [channels, setChannels] = useState<NotificationChannel[]>([]);
  const [schedModalOpen, setSchedModalOpen] = useState(false);
  const [editingTask, setEditingTask] = useState<ScheduledSqlTask | null>(null);
  const [schedSql, setSchedSql] = useState('SELECT status, COUNT(*) AS cnt FROM public.orders GROUP BY status;');
  const [schedForm] = Form.useForm();

  // Sub-tab 3: Object Dependency Lineage
  const [depAssetId, setDepAssetId] = useState<string>(initialSqlAsset?.id || '');
  const [depDatabase, setDepDatabase] = useState<string>(initialSqlDb);
  const [depLoading, setDepLoading] = useState(false);
  const [depData, setDepData] = useState<DependenciesResponse | null>(null);
  const [depFilter, setDepFilter] = useState('');
  const [focusedNodeId, setFocusedNodeId] = useState<string | null>(null);
  const depAutoLoadedRef = useRef('');

  // Sub-tab 4: Data Archiving & TTL Cleanup Wizard
  const [archAssetId, setArchAssetId] = useState<string>(initialSqlAsset?.id || '');
  const [archTables, setArchTables] = useState<TableDetailResponse[]>([]);
  const [archTableName, setArchTableName] = useState<string>('');
  const [archTimeCol, setArchTimeCol] = useState<string>('');
  const [archDays, setArchDays] = useState<number>(90);
  const [archExtraWhere, setArchExtraWhere] = useState<string>('');
  const [archMode, setArchMode] = useState<'archive_and_delete' | 'delete_only'>('archive_and_delete');
  const [archTargetTable, setArchTargetTable] = useState<string>('');
  const [archBatchSize, setArchBatchSize] = useState<number>(500);
  const [archSleepMs, setArchSleepMs] = useState<number>(200);
  const [archCountLoading, setArchCountLoading] = useState(false);
  const [archMatchedCount, setArchMatchedCount] = useState<number | null>(null);
  const [archRunning, setArchRunning] = useState(false);
  const [archProgress, setArchProgress] = useState<{ batch: number; processed: number; maxBatches: number } | null>(null);
  const archAbortRef = useRef(false);

  const archAsset = useMemo(
    () => sqlAssets.find((a) => a.id === archAssetId) || sqlAssets[0] || null,
    [sqlAssets, archAssetId]
  );

  const activeArchTable = useMemo(() => archTables.find((t) => t.table === archTableName) || archTables[0] || null, [archTables, archTableName]);

  useEffect(() => {
    if (activeSubTab !== 'archive' || !archAsset) {
      if (!archAsset) setArchTables([]);
      return;
    }
    let active = true;
    void discoverAssetTableDetails(archAsset, archAsset.dbName, 30)
      .then((res) => {
        if (!active) return;
        setArchTables(res.details);
        setArchTableName(res.details[0]?.table || '');
      })
      .catch(() => { if (active) setArchTables([]); });
    return () => { active = false; };
  }, [activeSubTab, archAsset]);

  useEffect(() => {
    if (!activeArchTable) {
      setArchTimeCol('');
      setArchTargetTable('');
      setArchMatchedCount(null);
      return;
    }
    const timeCandidate =
      activeArchTable.columns.find((col) => {
        const t = (col.type || '').toLowerCase();
        const n = col.name.toLowerCase();
        return t.includes('date') || t.includes('time') || n.includes('created') || n.includes('updated') || n.endsWith('_at');
      }) || activeArchTable.columns[0];
    setArchTimeCol(timeCandidate?.name || '');
    setArchTargetTable(`${activeArchTable.table}_archive`);
    setArchMatchedCount(null);
  }, [activeArchTable]);

  const archPlan = useMemo(() => {
    if (!archAsset || !activeArchTable || !archTimeCol) {
      return { fullSrc: '', fullTgt: '', countSql: '', batchSql: '', previewSql: '' };
    }
    const dialect = archAsset.driverKey;
    const d = (dialect || '').toLowerCase();
    const fullSrc = formatQualifiedSqlName([activeArchTable.schema, activeArchTable.table], dialect);
    const tgtRaw = (archTargetTable || `${activeArchTable.table}_archive`).trim();
    const fullTgt = tgtRaw.includes('.')
      ? formatQualifiedSqlName(tgtRaw.split('.'), dialect)
      : formatQualifiedSqlName([activeArchTable.schema, tgtRaw], dialect);
    const qCol = quoteSqlIdentifier(archTimeCol, dialect);
    const safeDays = Math.max(1, Math.min(3650, Number(archDays || 90)));

    let timeCutoff = `CURRENT_TIMESTAMP - INTERVAL '${safeDays}' DAY`;
    if (d.includes('mysql') || d.includes('maria') || d.includes('tidb') || d.includes('doris') || d.includes('starrocks')) {
      timeCutoff = `DATE_SUB(NOW(), INTERVAL ${safeDays} DAY)`;
    } else if (d.includes('postgres') || d.includes('kingbase') || d.includes('vastbase') || d.includes('highgo') || d.includes('opengauss') || d.includes('gauss') || d.includes('duckdb')) {
      timeCutoff = `CURRENT_TIMESTAMP - INTERVAL '${safeDays} days'`;
    } else if (d.includes('mssql') || d.includes('sqlserver')) {
      timeCutoff = `DATEADD(day, -${safeDays}, GETDATE())`;
    } else if (d.includes('sqlite')) {
      timeCutoff = `datetime('now', '-${safeDays} days')`;
    } else if (d.includes('oracle') || d.includes('dameng') || d === 'dm' || d === 'dm8' || d.includes('yashan')) {
      timeCutoff = `SYSTIMESTAMP - NUMTODSINTERVAL(${safeDays}, 'DAY')`;
    }

    const extra = archExtraWhere.trim();
    const predicate = extra ? `${qCol} < ${timeCutoff} AND (${extra})` : `${qCol} < ${timeCutoff}`;
    const countSql = `SELECT COUNT(*) AS match_count FROM ${fullSrc} WHERE ${predicate};`;

    let insertStmt = '';
    let deleteStmt = '';
    if (d.includes('postgres') || d.includes('kingbase') || d.includes('vastbase') || d.includes('highgo') || d.includes('opengauss') || d.includes('gauss')) {
      insertStmt = `INSERT INTO ${fullTgt} SELECT * FROM ${fullSrc} WHERE ${predicate} LIMIT ${archBatchSize};`;
      deleteStmt = `DELETE FROM ${fullSrc} WHERE ctid IN (SELECT ctid FROM ${fullSrc} WHERE ${predicate} LIMIT ${archBatchSize});`;
    } else if (d.includes('oracle') || d.includes('dameng') || d === 'dm' || d === 'dm8' || d.includes('yashan')) {
      insertStmt = `INSERT INTO ${fullTgt} SELECT * FROM ${fullSrc} WHERE ${predicate} AND ROWNUM <= ${archBatchSize};`;
      deleteStmt = `DELETE FROM ${fullSrc} WHERE ${predicate} AND ROWNUM <= ${archBatchSize};`;
    } else if (d.includes('mssql') || d.includes('sqlserver')) {
      insertStmt = `INSERT INTO ${fullTgt} SELECT TOP (${archBatchSize}) * FROM ${fullSrc} WHERE ${predicate};`;
      deleteStmt = `DELETE TOP (${archBatchSize}) FROM ${fullSrc} WHERE ${predicate};`;
    } else if (d.includes('sqlite')) {
      insertStmt = `INSERT INTO ${fullTgt} SELECT * FROM ${fullSrc} WHERE ${predicate} LIMIT ${archBatchSize};`;
      deleteStmt = `DELETE FROM ${fullSrc} WHERE rowid IN (SELECT rowid FROM ${fullSrc} WHERE ${predicate} LIMIT ${archBatchSize});`;
    } else {
      insertStmt = `INSERT INTO ${fullTgt} SELECT * FROM ${fullSrc} WHERE ${predicate} LIMIT ${archBatchSize};`;
      deleteStmt = `DELETE FROM ${fullSrc} WHERE ${predicate} LIMIT ${archBatchSize};`;
    }

    const stmts = archMode === 'archive_and_delete' ? [insertStmt, deleteStmt] : [deleteStmt];
    const batchSql = stmts.join('\n');
    const previewSql = `-- 待归档/清理行数预估:\n${countSql}\n\n-- 单批分片执行 (${archBatchSize} 行/批，间隔 ${archSleepMs}ms):\n${batchSql}`;
    return { fullSrc, fullTgt, countSql, batchSql, previewSql };
  }, [archAsset, activeArchTable, archTimeCol, archDays, archExtraWhere, archMode, archTargetTable, archBatchSize, archSleepMs]);

  const archEnvPolicy = useMemo(
    () => envPolicies.find((p) => p.envTier === (archAsset?.envTier === 'staging' ? 'prod' : archAsset?.envTier)),
    [envPolicies, archAsset]
  );

  const canExecuteArchiveDirectly = Boolean(
    archAsset &&
      !archEnvPolicy?.requireTicket &&
      canWriteAssetDirectly(archAsset, hasCapability('query:write_direct'), archAsset.dbName)
  );

  const handleCountArchiveRows = async () => {
    if (!archAsset || !archPlan.countSql) return;
    setArchCountLoading(true);
    try {
      const res = await api.runWorkbenchQuery(archAsset.id, {
        database: archAsset.dbName,
        schema: activeArchTable?.schema || undefined,
        sql: archPlan.countSql,
        maxRows: 10
      });
      const rawVal = res.rows?.[0]?.[0];
      const countNum = Number(rawVal ?? 0);
      setArchMatchedCount(Number.isFinite(countNum) ? countNum : 0);
      message.success(`统计完成：当前符合条件的待处理记录共 ${Number.isFinite(countNum) ? countNum : 0} 行`);
    } catch (err) {
      showErrorModal({
        key: `archive-count:${archAsset.id}`,
        title: '统计待归档行数失败',
        error: err,
        asset: archAsset
      });
    } finally {
      setArchCountLoading(false);
    }
  };

  const handleRunArchiveBatches = () => {
    if (!archAsset || !activeArchTable || !archPlan.batchSql || !canExecuteArchiveDirectly) return;
    Modal.confirm({
      title: `确认对 ${archPlan.fullSrc} 执行分批${archMode === 'archive_and_delete' ? '归档并清理' : 'TTL 清理'}`,
      content: `每批最多处理 ${archBatchSize} 行，批次间隔 ${archSleepMs}ms，单次最多安全推进 50 批。`,
      okText: '开始分批执行',
      cancelText: '取消',
      onOk: async () => {
        archAbortRef.current = false;
        setArchRunning(true);
        const maxBatches = 50;
        let processed = 0;
        setArchProgress({ batch: 0, processed: 0, maxBatches });
        try {
          for (let b = 1; b <= maxBatches; b += 1) {
            if (archAbortRef.current) {
              message.warning(`已停止分批归档：共执行 ${b - 1} 批，累计影响 ${processed} 行`);
              break;
            }
            const res = await api.runWorkbenchQuery(archAsset.id, {
              database: archAsset.dbName,
              schema: activeArchTable.schema || undefined,
              sql: archPlan.batchSql,
              maxRows: 100
            });
            const affected = Number(res.affectedRows || 0);
            processed += affected;
            setArchProgress({ batch: b, processed, maxBatches });
            if (affected === 0 || affected < archBatchSize) {
              message.success(`数据归档/清理已完成：共执行 ${b} 批，累计处理 ${processed} 行`);
              break;
            }
            if (archSleepMs > 0) {
              await new Promise((resolve) => window.setTimeout(resolve, archSleepMs));
            }
          }
        } catch (err) {
          showErrorModal({
            key: `archive-exec:${archAsset.id}`,
            title: `分批归档/清理中断（此前累计 ${processed} 行）`,
            error: err,
            asset: archAsset
          });
        } finally {
          setArchRunning(false);
        }
      }
    });
  };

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

  const depAsset = useMemo(() => sqlAssets.find((a) => a.id === depAssetId) || null, [sqlAssets, depAssetId]);

  const loadDependencies = useCallback(async (assetId?: string, db?: string) => {
    const targetId = assetId || depAssetId;
    if (!targetId) return;
    depAutoLoadedRef.current = targetId;
    setDepLoading(true);
    try {
      const res = await api.getObjectDependencies(targetId, db !== undefined ? db : depDatabase);
      setDepData(res);
      setFocusedNodeId(res.nodes[0]?.id || null);
    } catch (err) {
      showErrorModal({ key: `data-tasks-deps:${targetId}`, title: '加载对象依赖血缘失败', error: err, asset: sqlAssets.find((a) => a.id === targetId) || null });
    } finally { setDepLoading(false); }
  }, [depAssetId, depDatabase, sqlAssets]);

  useEffect(() => {
    void loadExports();
    void loadScheduled();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    if (activeSubTab === 'dependencies' && depAssetId && depAutoLoadedRef.current !== depAssetId && !depLoading) {
      void loadDependencies(depAssetId, depDatabase);
    }
  }, [activeSubTab, depAssetId, depDatabase, depLoading, loadDependencies]);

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

  return (
    <div className="qs-flat-pane">
      <Tabs
        className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
        size="small"
        activeKey={activeSubTab}
        onChange={setActiveSubTab}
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
                    <Button size="small" icon={<SearchOutlined />} onClick={() => setDecodeModalOpen(true)}>
                      隐写水印溯源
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
                      width: 140,
                      render: (st: string) => (
                        <Space size={4}>
                          <Tag color={EXPORT_STATUS_COLOR[st] || 'default'}>{st.toUpperCase()}</Tag>
                          {st === 'completed' && <Tag color="purple">隐写水印</Tag>}
                        </Space>
                      )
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
                      size="small" showSearch optionFilterProp="label" popupMatchSelectWidth={false} style={{ width: 240 }}
                      value={depAssetId || undefined} placeholder="选择 SQL 数据源"
                      onChange={(id) => {
                        setDepAssetId(id);
                        const a = sqlAssets.find((x) => x.id === id);
                        const nextDb = a?.dbName || '';
                        setDepDatabase(nextDb);
                        void loadDependencies(id, nextDb);
                      }}
                      options={sqlAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.driverKey})` }))}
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
          },
          {
            key: 'archive',
            label: (
              <Space size={5}>
                <ClearOutlined />
                <span>数据归档与清理</span>
              </Space>
            ),
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                <Alert
                  type="info"
                  showIcon
                  message="低锁分批归档 / TTL 清理向导：按时间条件小事务限速推进，降低大表一次性删除导致的锁等待与主从延迟"
                />

                <div
                  style={{
                    display: 'flex',
                    flexWrap: 'wrap',
                    gap: 10,
                    alignItems: 'center',
                    padding: 10,
                    borderRadius: 6,
                    background: c.bgSubtle,
                    border: `1px solid ${c.borderSubtle}`
                  }}
                >
                  <Select
                    size="small" showSearch optionFilterProp="label" popupMatchSelectWidth={false} style={{ width: 220 }}
                    value={archAsset?.id} onChange={setArchAssetId} placeholder="选择 SQL 数据源"
                    options={sqlAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.driverKey})` }))}
                  />
                  <Select
                    size="small"
                    showSearch
                    optionFilterProp="label"
                    popupMatchSelectWidth={false}
                    style={{ width: 210 }}
                    value={activeArchTable?.table}
                    onChange={setArchTableName}
                    placeholder="搜索并选择源表"
                    options={archTables.map((t) => ({
                      value: t.table,
                      label: t.schema ? `${t.schema}.${t.table}` : t.table
                    }))}
                  />
                  <Select
                    size="small"
                    showSearch
                    style={{ width: 165 }}
                    value={archTimeCol || undefined}
                    onChange={setArchTimeCol}
                    placeholder="时间基准列"
                    options={(activeArchTable?.columns || []).map((col) => ({
                      value: col.name,
                      label: `${col.name} (${col.type})`
                    }))}
                  />
                  <Space size={4}>
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      保留最近
                    </Typography.Text>
                    <InputNumber
                      size="small"
                      min={1}
                      max={3650}
                      addonAfter="天"
                      style={{ width: 104 }}
                      value={archDays}
                      onChange={(v) => typeof v === 'number' && setArchDays(v)}
                    />
                  </Space>
                  <Segmented
                    size="small"
                    value={archMode}
                    onChange={(val) => setArchMode(val as 'archive_and_delete' | 'delete_only')}
                    options={[
                      { value: 'archive_and_delete', label: '归档并清理' },
                      { value: 'delete_only', label: '仅分批清理' }
                    ]}
                  />
                </div>

                <div
                  style={{
                    display: 'flex',
                    flexWrap: 'wrap',
                    gap: 10,
                    alignItems: 'center',
                    justifyContent: 'space-between',
                    padding: 10,
                    borderRadius: 6,
                    background: c.bgSubtle,
                    border: `1px solid ${c.borderSubtle}`
                  }}
                >
                  <Space wrap size={8}>
                    {archMode === 'archive_and_delete' && (
                      <Input
                        size="small"
                        addonBefore="归档目标表"
                        style={{ width: 250 }}
                        value={archTargetTable}
                        onChange={(e) => setArchTargetTable(e.target.value)}
                      />
                    )}
                    <Input
                      size="small"
                      addonBefore="附加 WHERE"
                      placeholder="例如: status = 'CLOSED'"
                      style={{ width: 250 }}
                      value={archExtraWhere}
                      onChange={(e) => setArchExtraWhere(e.target.value)}
                    />
                    <Select
                      size="small"
                      style={{ width: 125 }}
                      value={archBatchSize}
                      onChange={setArchBatchSize}
                      options={[100, 500, 1000, 2000].map((n) => ({ value: n, label: `${n} 行/批` }))}
                    />
                    <Select
                      size="small"
                      style={{ width: 120 }}
                      value={archSleepMs}
                      onChange={setArchSleepMs}
                      options={[
                        { value: 0, label: '无休眠' },
                        { value: 200, label: '休眠 200ms' },
                        { value: 500, label: '休眠 500ms' },
                        { value: 1000, label: '休眠 1000ms' }
                      ]}
                    />
                  </Space>

                  <Space wrap size={6}>
                    <Button
                      size="small"
                      icon={<SearchOutlined />}
                      loading={archCountLoading}
                      disabled={!archPlan.countSql || archRunning}
                      onClick={() => void handleCountArchiveRows()}
                    >
                      统计待归档行数
                    </Button>
                    <Tooltip
                      title={
                        canExecuteArchiveDirectly
                          ? '按小批次低锁限速执行归档/清理'
                          : '生产环境、只读或无直写权限资产请先预览并转工单审批'
                      }
                    >
                      <Button
                        size="small"
                        type="primary"
                        icon={<PlayCircleOutlined />}
                        loading={archRunning}
                        disabled={!archPlan.batchSql || !canExecuteArchiveDirectly}
                        onClick={handleRunArchiveBatches}
                      >
                        分批执行
                      </Button>
                    </Tooltip>
                    {archRunning && (
                      <Button
                        size="small"
                        danger
                        icon={<StopOutlined />}
                        onClick={() => {
                          archAbortRef.current = true;
                        }}
                      >
                        停止
                      </Button>
                    )}
                    {onOpenInQuery && (
                      <Button
                        size="small"
                        icon={<CodeOutlined />}
                        disabled={!archPlan.previewSql}
                        onClick={() =>
                          onOpenInQuery(
                            archPlan.previewSql,
                            `归档清理 (${activeArchTable?.table || ''})`,
                            archAsset?.id
                          )
                        }
                      >
                        在查询页打开
                      </Button>
                    )}
                    <Button
                      size="small"
                      icon={<SendOutlined />}
                      disabled={!archPlan.batchSql}
                      onClick={() =>
                        openTicketModal({
                          sql: archPlan.batchSql,
                          assetId: archAsset?.id,
                          database: archAsset?.dbName,
                          schema: activeArchTable?.schema,
                          kind: 'dml_change',
                          title: `数据归档清理: ${activeArchTable?.table || ''}`
                        })
                      }
                    >
                      转工单审批
                    </Button>
                  </Space>
                </div>

                {archMatchedCount !== null && (
                  <Alert
                    type={archMatchedCount > 0 ? 'warning' : 'success'}
                    showIcon
                    message={`当前满足条件的历史数据共 ${archMatchedCount.toLocaleString()} 行（按每批 ${archBatchSize} 行约需 ${Math.ceil(
                      archMatchedCount / Math.max(archBatchSize, 1)
                    )} 批）`}
                  />
                )}

                {archRunning && archProgress && (
                  <div
                    style={{
                      padding: '8px 12px',
                      borderRadius: 6,
                      background: c.bgSubtle,
                      border: `1px solid ${c.borderSubtle}`,
                      display: 'flex',
                      alignItems: 'center',
                      gap: 12
                    }}
                  >
                    <Typography.Text strong style={{ fontSize: 12, flexShrink: 0 }}>
                      正在分批执行归档/清理
                    </Typography.Text>
                    <div style={{ flex: 1 }}>
                      <Progress
                        percent={Math.round((archProgress.batch / archProgress.maxBatches) * 100)}
                        size="small"
                        status="active"
                      />
                    </div>
                    <Typography.Text type="secondary" style={{ fontSize: 12, flexShrink: 0 }}>
                      第 {archProgress.batch} 批 · 累计处理 {archProgress.processed} 行
                    </Typography.Text>
                  </div>
                )}

                <div style={{ height: 320, display: 'flex', flexDirection: 'column' }}>
                  <CodeMirrorEditor
                    value={archPlan.previewSql || '-- 请选择源表与时间列后预览分批归档 SQL'}
                    language="sql"
                    dialect={archAsset?.driverKey}
                    readOnly
                  />
                </div>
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
              showSearch
              optionFilterProp="label"
              popupMatchSelectWidth={false}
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

      <Modal
        title="导出文件隐写水印溯源解码"
        open={decodeModalOpen}
        onCancel={() => {
          setDecodeModalOpen(false);
          setDecodedWmResult(null);
        }}
        okText="开始解码"
        confirmLoading={decodingWm}
        onOk={async () => {
          if (!decodeInput.trim()) return;
          setDecodingWm(true);
          try {
            const res = await api.decodeExportWatermark(decodeInput);
            setDecodedWmResult(res);
          } catch (err) {
            showErrorModal({ key: 'stego-decode', title: '隐写水印解码失败', error: err });
          } finally {
            setDecodingWm(false);
          }
        }}
      >
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          <Input.TextArea
            rows={4}
            value={decodeInput}
            onChange={(e) => setDecodeInput(e.target.value)}
            placeholder="粘贴从导出 CSV 首行、JSONL 首条记录或 SQL 文件头部复制的文本片段"
          />
          {decodedWmResult && (
            <Alert
              type={decodedWmResult.decoded.verified ? 'success' : 'warning'}
              showIcon
              message={
                decodedWmResult.decoded.verified
                  ? `HMAC 验签通过 (${decodedWmResult.decoded.method}) · 导出人 ${decodedWmResult.decoded.payload.n}`
                  : '已解出载荷，但服务端签名未通过'
              }
              description={`任务 ID: ${decodedWmResult.decoded.payload.e} · 来源 IP: ${decodedWmResult.decoded.payload.i || '-'} · 环境: ${decodedWmResult.decoded.payload.v || '-'} · 导出时间: ${new Date(decodedWmResult.decoded.payload.t).toLocaleString()}`}
            />
          )}
        </Space>
      </Modal>
    </div>
  );
};
