import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Descriptions,
  Empty,
  Input,
  InputNumber,
  Progress,
  Radio,
  Row,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CheckCircleOutlined,
  CopyOutlined,
  PauseCircleOutlined,
  PlayCircleOutlined,
  RadarChartOutlined,
  ReloadOutlined,
  RocketOutlined,
  StopOutlined,
  SwapOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { realtimeEvents } from '../../api/realtime';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import type {
  AssetItem,
  OnlineDDLAnalysis,
  OnlineDDLJob,
  OnlineDDLTools,
  TicketItem
} from '../../types/api';

interface Props {
  assets: AssetItem[];
  defaultAssetId?: string;
  initialSql?: string;
  initialTicketId?: string;
}

export const OnlineDdlTabView: React.FC<Props> = ({
  assets,
  defaultAssetId,
  initialSql,
  initialTicketId
}) => {
  const dbAssets = useMemo(
    () => assets.filter((a) => a.assetKind === 'database'),
    [assets]
  );

  const [tools, setTools] = useState<OnlineDDLTools | null>(null);
  const [assetId, setAssetId] = useState<string>(defaultAssetId || '');
  const [database, setDatabase] = useState<string>('');
  const [sql, setSql] = useState<string>(
    initialSql || 'ALTER TABLE orders ADD COLUMN remark VARCHAR(128) DEFAULT \'\';'
  );
  const [ddlTool, setDdlTool] = useState<string>('native_online');
  const [chunkSize, setChunkSize] = useState<number>(1000);
  const [maxLoad, setMaxLoad] = useState<string>('Threads_running=25');
  const [criticalLoad, setCriticalLoad] = useState<string>('Threads_running=100');
  const [cutoverMode, setCutoverMode] = useState<'auto' | 'manual'>('manual');
  const [ticketId, setTicketId] = useState<string>(initialTicketId || '');

  const [approvedTickets, setApprovedTickets] = useState<TicketItem[]>([]);
  const [analyzing, setAnalyzing] = useState(false);
  const [analysis, setAnalysis] = useState<OnlineDDLAnalysis | null>(null);
  const [starting, setStarting] = useState(false);

  const [jobs, setJobs] = useState<OnlineDDLJob[]>([]);
  const [selectedJob, setSelectedJob] = useState<OnlineDDLJob | null>(null);
  const [loadingJobs, setLoadingJobs] = useState(false);

  const selectedAsset = useMemo(
    () => dbAssets.find((a) => a.id === assetId) || null,
    [dbAssets, assetId]
  );

  useEffect(() => {
    if (!assetId && dbAssets.length > 0) {
      setAssetId(dbAssets[0].id);
    }
  }, [assetId, dbAssets]);

  useEffect(() => {
    if (defaultAssetId) setAssetId(defaultAssetId);
  }, [defaultAssetId]);

  useEffect(() => {
    if (initialSql) setSql(initialSql);
  }, [initialSql]);

  useEffect(() => {
    if (initialTicketId) setTicketId(initialTicketId);
  }, [initialTicketId]);

  const loadJobsAndTools = useCallback(async () => {
    setLoadingJobs(true);
    try {
      const [tl, jb, tktRes] = await Promise.all([
        api.getOnlineDDLTools().catch(() => null),
        api.listOnlineDDLJobs(),
        api.listTickets({ state: 'approved' }).catch(() => ({ items: [] as TicketItem[] }))
      ]);
      if (tl) setTools(tl);
      setJobs(jb.items || []);
      setApprovedTickets((tktRes.items || []).filter((t) => t.ticketKind === 'ddl_change' || t.ticketKind === 'sql_change'));
      setSelectedJob((prev) => {
        if (!prev) return jb.items?.[0] || null;
        return jb.items?.find((j) => j.id === prev.id) || prev;
      });
    } catch (err) {
      showErrorModal({ key: 'oddl-load', title: '加载无锁 DDL 状态失败', error: err });
    } finally {
      setLoadingJobs(false);
    }
  }, []);

  useEffect(() => {
    void loadJobsAndTools();
    const unsub = realtimeEvents.on('online_ddl.progress', () => {
      void loadJobsAndTools();
    });
    return () => unsub();
  }, [loadJobsAndTools]);

  const handleAnalyze = async () => {
    if (!assetId || !sql.trim()) {
      message.warning('请选择数据源并输入 ALTER TABLE / CREATE INDEX 语句');
      return;
    }
    setAnalyzing(true);
    try {
      const res = await api.analyzeOnlineDDL({
        assetId,
        database: database.trim() || undefined,
        sql,
        tool: ddlTool,
        options: { chunkSize, maxLoad, criticalLoad, cutoverMode }
      });
      setAnalysis(res.analysis);
      setTools(res.tools);
      if (res.analysis.recommendedTool && !initialTicketId) {
        if (
          res.analysis.recommendedTool === 'native_online' ||
          (res.analysis.recommendedTool === 'gh-ost' && res.tools.ghostInstalled) ||
          (res.analysis.recommendedTool === 'pt-osc' && res.tools.ptoscInstalled)
        ) {
          setDdlTool(res.analysis.recommendedTool);
        }
      }
      message.success('已完成表体量与锁表风险评估');
    } catch (err) {
      showErrorModal({ key: 'oddl-analyze', title: '无锁 DDL 风险评估失败', error: err });
    } finally {
      setAnalyzing(false);
    }
  };

  const handleStart = async () => {
    if (!assetId || !sql.trim()) return;
    setStarting(true);
    try {
      const job = await api.startOnlineDDLJob({
        assetId,
        database: database.trim() || undefined,
        ticketId: ticketId || undefined,
        alterSql: sql,
        ddlTool,
        options: { chunkSize, maxLoad, criticalLoad, cutoverMode }
      });
      message.success(`无锁变更任务已启动 (${job.ddlTool})`);
      setSelectedJob(job);
      await loadJobsAndTools();
    } catch (err) {
      showErrorModal({ key: 'oddl-start', title: '启动无锁 DDL 变更失败', error: err });
    } finally {
      setStarting(false);
    }
  };

  const handleControl = async (job: OnlineDDLJob, action: 'throttle' | 'no-throttle' | 'cutover' | 'abort' | 'update-chunk', value?: string) => {
    try {
      const updated = await api.controlOnlineDDLJob(job.id, action, value);
      setSelectedJob(updated);
      message.success(`控制指令 ${action} 已下发`);
      await loadJobsAndTools();
    } catch (err) {
      showErrorModal({ key: 'oddl-ctrl', title: '下发控制指令失败', error: err });
    }
  };

  return (
    <ProdWatermarkGuard asset={selectedAsset}>
      <div style={{ padding: 14, flex: 1, minHeight: 0, height: '100%', overflow: 'auto' }}>
      <Space orientation="vertical" size={14} style={{ width: '100%' }}>
        <Alert
          type="info"
          showIcon
          icon={<RocketOutlined />}
          title="大表无锁 DDL 在线变更 (gh-ost / pt-online-schema-change / 原生在线 DDL)"
          description="先读取目标表行数、数据/索引体积与主键约束并评估锁等级；生产环境需关联已审批工单或应急 DDL 会话后执行。支持运行中限流、动态调整 ChunkSize 与手动确认 Cut-Over。"
        />

        <Card size="small" title="服务端执行引擎状态">
          <Space wrap size={10}>
            <Tag color={tools?.ghostInstalled ? 'green' : 'default'}>
              gh-ost: {tools?.ghostInstalled ? `就绪 (${tools.ghostVersion || tools.ghostPath})` : '未安装'}
            </Tag>
            <Tag color={tools?.ptoscInstalled ? 'green' : 'default'}>
              pt-online-schema-change: {tools?.ptoscInstalled ? `就绪 (${tools.ptoscVersion || tools.ptoscPath})` : '未安装'}
            </Tag>
            <Tag color="blue">原生在线 DDL (INPLACE / LOCK=NONE / CONCURRENTLY): 始终可用</Tag>
          </Space>
        </Card>

        <Row gutter={14}>
          <Col xs={24} lg={13}>
            <Card size="small" title="变更定义与风险预检">
              <Space orientation="vertical" size={10} style={{ width: '100%' }}>
                <Row gutter={8}>
                  <Col span={14}>
                    <Select
                      showSearch
                      style={{ width: '100%' }}
                      popupMatchSelectWidth={false}
                      placeholder="选择数据库资产"
                      value={assetId || undefined}
                      onChange={setAssetId}
                      optionFilterProp="label"
                      options={dbAssets.map((a) => ({
                        value: a.id,
                        label: `${a.assetName} (${a.driverKey} / ${a.envTier})`
                      }))}
                    />
                  </Col>
                  <Col span={10}>
                    <Input placeholder="数据库名 (可选)" value={database} onChange={(e) => setDatabase(e.target.value)} />
                  </Col>
                </Row>

                <Input.TextArea
                  rows={4}
                  className="qs-mono"
                  value={sql}
                  onChange={(e) => setSql(e.target.value)}
                  placeholder="输入 ALTER TABLE ... 或 CREATE INDEX ... 语句"
                />

                <Row gutter={8} align="middle">
                  <Col span={24}>
                    <Radio.Group value={ddlTool} onChange={(e) => setDdlTool(e.target.value)}>
                      <Radio.Button value="native_online">原生在线 DDL</Radio.Button>
                      <Radio.Button value="gh-ost" disabled={!tools?.ghostInstalled}>
                        gh-ost (无触发器)
                      </Radio.Button>
                      <Radio.Button value="pt-osc" disabled={!tools?.ptoscInstalled}>
                        pt-osc
                      </Radio.Button>
                    </Radio.Group>
                  </Col>
                </Row>

                <Row gutter={8}>
                  <Col span={6}>
                    <InputNumber addonBefore="Chunk" min={100} max={20000} value={chunkSize} onChange={(v) => setChunkSize(v || 1000)} style={{ width: '100%' }} />
                  </Col>
                  <Col span={6}>
                    <Input addonBefore="MaxLoad" value={maxLoad} onChange={(e) => setMaxLoad(e.target.value)} />
                  </Col>
                  <Col span={6}>
                    <Input addonBefore="CritLoad" value={criticalLoad} onChange={(e) => setCriticalLoad(e.target.value)} />
                  </Col>
                  <Col span={6}>
                    <Select
                      style={{ width: '100%' }}
                      value={cutoverMode}
                      onChange={setCutoverMode}
                      options={[
                        { value: 'manual', label: 'Cut-Over: 手动' },
                        { value: 'auto', label: 'Cut-Over: 自动' }
                      ]}
                    />
                  </Col>
                </Row>

                <Select
                  allowClear
                  showSearch
                  style={{ width: '100%' }}
                  placeholder="生产环境请关联已审批通过的变更工单 (ticketId)"
                  value={ticketId || undefined}
                  onChange={(v) => setTicketId(v || '')}
                  optionFilterProp="label"
                  options={approvedTickets
                    .filter((t) => !assetId || t.assetId === assetId)
                    .map((t) => ({ value: t.id, label: `${t.ticketNo} · ${t.title}` }))}
                />

                <Space>
                  <Button icon={<RadarChartOutlined />} loading={analyzing} onClick={handleAnalyze}>
                    分析表体量与锁风险
                  </Button>
                  <Button type="primary" icon={<RocketOutlined />} loading={starting} onClick={handleStart}>
                    启动无锁变更
                  </Button>
                </Space>
              </Space>
            </Card>
          </Col>

          <Col xs={24} lg={11}>
            <Card size="small" title="锁风险与命令预览" style={{ height: '100%' }}>
              {analysis ? (
                <Space orientation="vertical" size={10} style={{ width: '100%' }}>
                  <Descriptions size="small" bordered column={2}>
                    <Descriptions.Item label="目标表">{analysis.parsed.table}</Descriptions.Item>
                    <Descriptions.Item label="估算行数">{analysis.tableRows.toLocaleString()}</Descriptions.Item>
                    <Descriptions.Item label="锁级别">
                      <Tag color={analysis.lockLevel === 'COPY_REBUILD' ? 'red' : analysis.lockLevel === 'INPLACE' ? 'orange' : 'green'}>
                        {analysis.lockLevel}
                      </Tag>
                    </Descriptions.Item>
                    <Descriptions.Item label="主键校验">
                      <Tag color={analysis.hasPrimaryKey ? 'green' : 'red'}>
                        {analysis.hasPrimaryKey ? '具备主键/唯一键' : '缺失主键'}
                      </Tag>
                    </Descriptions.Item>
                    <Descriptions.Item label="推荐引擎" span={2}>
                      <Tag color="blue">{analysis.recommendedTool}</Tag>
                    </Descriptions.Item>
                  </Descriptions>

                  {analysis.warnings.map((w, idx) => (
                    <Alert key={idx} type="warning" showIcon title={w} />
                  ))}

                  <div>
                    <Space style={{ marginBottom: 4 }}>
                      <Typography.Text strong style={{ fontSize: 12 }}>安全命令预览 (密码已脱敏)：</Typography.Text>
                      <Button
                        size="small"
                        icon={<CopyOutlined />}
                        onClick={() => {
                          navigator.clipboard?.writeText(analysis.cmdPreview);
                          message.success('已复制命令预览');
                        }}
                      >
                        复制
                      </Button>
                    </Space>
                    <Input.TextArea readOnly rows={4} value={analysis.cmdPreview} className="qs-mono" />
                  </div>
                </Space>
              ) : (
                <Empty description="点击左侧「分析表体量与锁风险」评估目标表规模与命令预览" />
              )}
            </Card>
          </Col>
        </Row>

        <Card
          size="small"
          title="无锁变更任务队列与实时进度"
          extra={
            <Button size="small" icon={<ReloadOutlined />} loading={loadingJobs} onClick={() => void loadJobsAndTools()}>
              刷新
            </Button>
          }
        >
          <Table
            rowKey="id"
            size="small"
            dataSource={jobs}
            onRow={(rec) => ({ onClick: () => setSelectedJob(rec), style: { cursor: 'pointer' } })}
            locale={{ emptyText: <Empty description="暂无无锁 DDL 执行任务" /> }}
            columns={[
              { title: '数据源 / 库表', key: 'tgt', width: 200, render: (_, j) => `${j.assetName || j.assetId} · ${j.databaseName}.${j.tableName}` },
              { title: '引擎', dataIndex: 'ddlTool', width: 110, render: (v: string) => <Tag>{v}</Tag> },
              {
                title: '状态',
                dataIndex: 'jobState',
                width: 115,
                render: (v: string) => (
                  <Tag color={v === 'succeeded' ? 'green' : v === 'failed' || v === 'aborted' ? 'red' : v === 'paused' ? 'orange' : 'processing'}>
                    {v}
                  </Tag>
                )
              },
              {
                title: '迁移进度',
                key: 'pct',
                width: 220,
                render: (_, j) => (
                  <Progress
                    percent={j.progressPct}
                    size="small"
                    status={j.jobState === 'failed' || j.jobState === 'aborted' ? 'exception' : j.jobState === 'succeeded' ? 'success' : 'active'}
                  />
                )
              },
              { title: '创建人', dataIndex: 'createdBy', width: 100 },
              { title: '时间', dataIndex: 'createdMs', width: 150, render: (v: number) => new Date(v).toLocaleString() }
            ]}
          />
        </Card>

        {selectedJob && (
          <Card
            size="small"
            title={`任务详情与交互控制: ${selectedJob.databaseName}.${selectedJob.tableName} (${selectedJob.ddlTool})`}
            extra={
              <Space wrap size={6}>
                {(selectedJob.jobState === 'running' || selectedJob.jobState === 'paused' || selectedJob.jobState === 'cutting_over') && (
                  <>
                    {selectedJob.throttled ? (
                      <Button size="small" icon={<PlayCircleOutlined />} onClick={() => void handleControl(selectedJob, 'no-throttle')}>
                        恢复迁移
                      </Button>
                    ) : (
                      <Button size="small" icon={<PauseCircleOutlined />} onClick={() => void handleControl(selectedJob, 'throttle')}>
                        限流暂停
                      </Button>
                    )}
                    {selectedJob.cutoverMode === 'manual' && selectedJob.ddlTool === 'gh-ost' && (
                      <Button size="small" type="primary" icon={<SwapOutlined />} onClick={() => void handleControl(selectedJob, 'cutover')}>
                        确认 Cut-Over 切表
                      </Button>
                    )}
                    <Button size="small" danger icon={<StopOutlined />} onClick={() => void handleControl(selectedJob, 'abort')}>
                      紧急中止
                    </Button>
                  </>
                )}
                {selectedJob.jobState === 'succeeded' && <Tag color="green" icon={<CheckCircleOutlined />}>已完成</Tag>}
              </Space>
            }
          >
            <Input.TextArea
              readOnly
              rows={6}
              className="qs-mono"
              value={(selectedJob.logs || []).join('\n')}
            />
          </Card>
        )}
      </Space>
      </div>
    </ProdWatermarkGuard>
  );
};
