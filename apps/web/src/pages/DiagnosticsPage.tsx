import React, { useEffect, useMemo, useState } from 'react';
import { Alert, Button, Card, Col, Descriptions, Drawer, Empty, Form, Input, Modal, Progress, Row, Segmented, Select, Space, Statistic, Switch, Table, Tabs, Tag, Typography, message } from 'antd';
import { BulbOutlined, CopyOutlined, DownloadOutlined, FileSearchOutlined, PlusOutlined, ReloadOutlined, RocketOutlined, SearchOutlined, StopOutlined, ThunderboltOutlined } from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type { AssetItem, DbMonitorSnapshot, InspectionFinding, InspectionReport, InspectionSchedule, SlowSqlEntry } from '../types/api';
import { ProdWatermarkGuard } from '../components/ProdWatermarkGuard';
import { AssetSelect } from '../components/AssetSelect';
import { EnvBadge } from '../components/EnvBadge';
import { showErrorModal } from '../components/ErrorDialog';
import { CodeMirrorEditor } from '../components/CodeMirrorEditor';
import { SchemaDriftPanel } from '../components/diagnostics/SchemaDriftPanel';
import { DataArchivePanel } from '../components/diagnostics/DataArchivePanel';
import { LockTopologyPanel } from '../components/diagnostics/LockTopologyPanel';
import { ObservabilityPanel } from '../components/diagnostics/ObservabilityPanel';
import { AIOpsAttributionPanel } from '../components/diagnostics/AIOpsAttributionPanel';
import { TraceWaterfallPanel } from '../components/diagnostics/TraceWaterfallPanel';
import { StabilityGuardPanel } from '../components/diagnostics/StabilityGuardPanel';

const CATEGORY_LABEL: Record<string, string> = {
  configuration: '参数配置',
  performance: '查询性能',
  locks_sessions: '锁与会话',
  storage_bloat: '存储与膨胀',
  security_compliance: '安全合规'
};

function normalizeInspectionReport(raw: unknown, assets: AssetItem[]): InspectionReport {
  const obj = (raw && typeof raw === 'object' ? raw : {}) as Record<string, unknown>;
  const nested = (obj.report && typeof obj.report === 'object' ? obj.report : {}) as Record<string, unknown>;
  const rawFindings = Array.isArray(obj.findings)
    ? obj.findings
    : Array.isArray(nested.findings)
      ? nested.findings
      : [];
  const assetId = String(obj.assetId ?? nested.connectionId ?? '');
  const matched = assets.find((a) => a.id === assetId);
  const summaryTxt = String(obj.summaryTxt ?? obj.summary ?? nested.summary ?? '');
  const assetName = String(obj.assetName ?? nested.connectionName ?? matched?.assetName ?? '');
  return {
    id: String(obj.id ?? ''),
    assetId,
    assetName: assetName || undefined,
    driver: obj.driver ? String(obj.driver) : nested.driver ? String(nested.driver) : matched?.driverKey,
    scheduleId: (obj.scheduleId as string | null | undefined) ?? null,
    score: Number(obj.score ?? nested.score ?? 0) || 0,
    summaryTxt,
    findings: rawFindings as InspectionFinding[],
    triggeredBy: String(obj.triggeredBy ?? ''),
    capturedMs: Number(obj.capturedMs ?? Date.now()) || Date.now()
  };
}

function normalizeMonitorSnapshot(raw: unknown): DbMonitorSnapshot {
  const obj = (raw && typeof raw === 'object' ? raw : {}) as Record<string, unknown>;
  const m = (obj.metrics && typeof obj.metrics === 'object' ? obj.metrics : {}) as Record<string, unknown>;
  return {
    metrics: {
      activeConnections: Number(m.activeConnections ?? 0) || 0,
      activeQueries: Number(m.activeQueries ?? 0) || 0,
      qpsEstimate: Number(m.qpsEstimate ?? 0) || 0,
      bufferHitRatio: Number(m.bufferHitRatio ?? 0) || 0,
      blockedSessions: Number(m.blockedSessions ?? 0) || 0,
      capturedAtUtcMs: Number(m.capturedAtUtcMs ?? Date.now()) || Date.now()
    },
    sessions: Array.isArray(obj.sessions) ? (obj.sessions as DbMonitorSnapshot['sessions']) : [],
    lockEdges: Array.isArray(obj.lockEdges) ? (obj.lockEdges as DbMonitorSnapshot['lockEdges']) : []
  };
}

export const DiagnosticsPage: React.FC = () => {
  const { assets, activeAssetId, setActiveAssetId, themeSpec, openTicketModal, hasCapability } = useApp();
  const { t } = useI18n();

  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);
  const selectedAsset = useMemo(
    () => dbAssets.find((a) => a.id === activeAssetId) || dbAssets[0] || null,
    [dbAssets, activeAssetId]
  );

  const [reports, setReports] = useState<InspectionReport[]>([]);
  const [schedules, setSchedules] = useState<InspectionSchedule[]>([]);
  const [slowList, setSlowList] = useState<SlowSqlEntry[]>([]);
  const [monitor, setMonitor] = useState<DbMonitorSnapshot | null>(null);
  const [runningInspect, setRunningInspect] = useState(false);
  const [selectedSlow, setSelectedSlow] = useState<SlowSqlEntry | null>(null);
  const [aiDiagSlow, setAiDiagSlow] = useState<SlowSqlEntry | null>(null);
  const [scheduleModalOpen, setScheduleModalOpen] = useState(false);
  const [cronExpr, setCronExpr] = useState('0 3 * * *');
  const [webhookUrl, setWebhookUrl] = useState('');
  const [autoRefreshSec, setAutoRefreshSec] = useState<0 | 5 | 10 | 30>(0);
  const [refreshingMonitor, setRefreshingMonitor] = useState(false);
  const [sessionSearch, setSessionSearch] = useState('');
  const [sessionFilterMode, setSessionFilterMode] = useState<'all' | 'blocking' | 'active' | 'slow'>('all');
  const [inspectSessionSql, setInspectSessionSql] = useState<{
    sessionId: string;
    user: string;
    host?: string;
    state: string;
    durationMs: number;
    sqlText: string;
  } | null>(null);

  const loadAll = async () => {
    const [repRes, schedRes] = await Promise.allSettled([
      api.listInspectionReports(),
      api.listInspectionSchedules()
    ]);
    if (repRes.status === 'fulfilled') {
      const items = Array.isArray(repRes.value?.items) ? repRes.value.items : [];
      setReports(items.map((r) => normalizeInspectionReport(r, dbAssets)));
    }
    if (schedRes.status === 'fulfilled') {
      setSchedules(Array.isArray(schedRes.value?.items) ? schedRes.value.items : []);
    }
    if (selectedAsset) {
      const [slowRes, monRes] = await Promise.allSettled([
        api.listSlowSql(selectedAsset.id),
        api.getDbMonitor(selectedAsset.id)
      ]);
      if (slowRes.status === 'fulfilled') {
        setSlowList(Array.isArray(slowRes.value?.entries) ? slowRes.value.entries : []);
      }
      if (monRes.status === 'fulfilled') {
        setMonitor(normalizeMonitorSnapshot(monRes.value));
      }
    }
  };

  useEffect(() => {
    void loadAll();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selectedAsset?.id]);

  const refreshMonitorOnly = async () => {
    if (!selectedAsset) return;
    setRefreshingMonitor(true);
    try {
      const monRes = await api.getDbMonitor(selectedAsset.id);
      setMonitor(normalizeMonitorSnapshot(monRes));
    } catch (err) {
      showErrorModal({ key: 'diag-monitor-refresh', title: '刷新实时监控失败', error: err, asset: selectedAsset });
    } finally {
      setRefreshingMonitor(false);
    }
  };

  useEffect(() => {
    if (!selectedAsset || autoRefreshSec <= 0) return;
    const timer = window.setInterval(() => {
      void api
        .getDbMonitor(selectedAsset.id)
        .then((monRes) => setMonitor(normalizeMonitorSnapshot(monRes)))
        .catch(() => {
          // ignore transient poll errors
        });
    }, autoRefreshSec * 1000);
    return () => window.clearInterval(timer);
  }, [selectedAsset, autoRefreshSec]);

  const filteredSessions = useMemo(() => {
    if (!monitor) return [];
    const blockingSet = new Set<string>();
    monitor.lockEdges.forEach((e) => {
      blockingSet.add(e.blockingSessionId);
      blockingSet.add(e.waitingSessionId);
    });
    const q = sessionSearch.trim().toLowerCase();
    return monitor.sessions.filter((s) => {
      if (sessionFilterMode === 'blocking') {
        const involved = Boolean(s.blockingSessionId) || blockingSet.has(s.sessionId) || s.state === 'waiting';
        if (!involved) return false;
      } else if (sessionFilterMode === 'active') {
        if (s.state !== 'active' && s.state !== 'running') return false;
      } else if (sessionFilterMode === 'slow') {
        if ((s.durationMs || 0) < 1000) return false;
      }
      if (!q) return true;
      return (
        s.sessionId.toLowerCase().includes(q) ||
        (s.user || '').toLowerCase().includes(q) ||
        (s.host || '').toLowerCase().includes(q) ||
        (s.sqlText || '').toLowerCase().includes(q)
      );
    });
  }, [monitor, sessionSearch, sessionFilterMode]);

  const latestReport = useMemo(
    () => reports.find((r) => !selectedAsset || r.assetId === selectedAsset.id) || reports[0] || null,
    [reports, selectedAsset]
  );
  const latestFindings = useMemo(
    () => (Array.isArray(latestReport?.findings) ? latestReport.findings : []),
    [latestReport]
  );

  const handleRunInspect = async () => {
    if (!selectedAsset) return;
    setRunningInspect(true);
    try {
      const rep = normalizeInspectionReport(await api.runInspection(selectedAsset.id), dbAssets);
      message.success(`健康巡检完成，评分 ${rep.score}/100`);
      setReports((prev) => [rep, ...prev.filter((x) => x.id !== rep.id)]);
      await loadAll();
    } catch (err) {
      showErrorModal({ key: 'diag-inspect-run', title: '执行健康巡检失败', error: err, asset: selectedAsset });
    } finally {
      setRunningInspect(false);
    }
  };

  const handleKillSession = (sessionId: string) => {
    if (!selectedAsset) return;
    Modal.confirm({
      title: `确认终止会话 #${sessionId}？`,
      content: '终止会话将强制回滚该会话当前未提交事务，操作会记入不可篡改审计日志。',
      okText: t('diagnostics.killSession'),
      okButtonProps: { danger: true },
      onOk: async () => {
        const res = await api.killSession(selectedAsset.id, sessionId);
        message.success(res.message);
        const mon = await api.getDbMonitor(selectedAsset.id);
        setMonitor(mon);
      }
    });
  };

  const exportMarkdownReport = () => {
    if (!latestReport) return;
    const md = [
      `# Quesail 数据库健康巡检报告 - ${latestReport.assetName || latestReport.assetId}`,
      `- 综合评分: **${latestReport.score} / 100**`,
      `- 摘要: ${latestReport.summaryTxt}`,
      `- 采集时间: ${new Date(latestReport.capturedMs).toISOString()}`,
      '',
      '## 巡检发现明细',
      ...latestFindings.map(
        (f) => `### [${(f.severity || 'info').toUpperCase()}] (${CATEGORY_LABEL[f.category] || f.category || '其他'}) ${f.title}\n- 详情: ${f.detail}\n- 建议: ${f.recommendation}\n`
      )
    ].join('\n');
    const blob = new Blob([md], { type: 'text/markdown;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `health-report-${latestReport.assetId}.md`;
    a.click();
    URL.revokeObjectURL(url);
  };

  // Historical score SVG polyline points
  const trendPoints = useMemo(() => {
    const list = reports.slice(0, 8).reverse();
    if (list.length < 2) return '';
    return list
      .map((r, i) => {
        const x = (i / (list.length - 1)) * 220 + 10;
        const y = 70 - (r.score / 100) * 55;
        return `${x},${y}`;
      })
      .join(' ');
  }, [reports]);

  return (
    <ProdWatermarkGuard asset={selectedAsset} fillHeight={false}>
      <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
        <Card size="small">
          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 10 }}>
            <Space wrap>
              <Typography.Title level={5} style={{ margin: 0 }}>
                {t('diagnostics.title')}
              </Typography.Title>
              <AssetSelect
                assets={dbAssets}
                showEnv={false}
                style={{ width: 240 }}
                value={selectedAsset?.id}
                onChange={(id) => setActiveAssetId(id)}
              />
              {selectedAsset && <EnvBadge env={selectedAsset.envTier} />}
            </Space>

            <Space>
              <Button icon={<DownloadOutlined />} onClick={exportMarkdownReport} disabled={!latestReport}>
                导出 Markdown 报告
              </Button>
              <Button
                type="primary"
                icon={<ThunderboltOutlined />}
                loading={runningInspect}
                onClick={handleRunInspect}
              >
                {t('diagnostics.runInspect')}
              </Button>
            </Space>
          </div>
        </Card>

        <Tabs
          items={[
            {
              key: 'health',
              label: t('diagnostics.tabHealth'),
              children: latestReport ? (
                <Space direction="vertical" style={{ width: '100%' }} size={12}>
                  <Row gutter={12}>
                    <Col xs={24} md={7}>
                      <Card size="small" style={{ textAlign: 'center', height: '100%' }}>
                        <Progress
                          type="dashboard"
                          percent={latestReport.score}
                          strokeColor={
                            latestReport.score >= 85
                              ? themeSpec.colors.success
                              : latestReport.score >= 65
                                ? themeSpec.colors.warning
                                : themeSpec.colors.danger
                          }
                        />
                        <div style={{ fontWeight: 600 }}>{t('diagnostics.healthScore')}</div>
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                          {latestReport.summaryTxt}
                        </Typography.Text>
                      </Card>
                    </Col>

                    <Col xs={24} md={17}>
                      <Card size="small" title="五维巡检分布与历史评分趋势" style={{ height: '100%' }}>
                        <Space wrap size={10} style={{ marginBottom: 12 }}>
                          {Object.keys(CATEGORY_LABEL).map((cat) => {
                            const items = latestFindings.filter((f) => f.category === cat);
                            const hasWarn = items.some((f) => f.severity !== 'info');
                            return (
                              <Tag key={cat} color={hasWarn ? 'orange' : 'green'} style={{ padding: '4px 10px' }}>
                                {CATEGORY_LABEL[cat]} ({items.length})
                              </Tag>
                            );
                          })}
                        </Space>
                        {trendPoints && (
                          <div style={{ marginTop: 6 }}>
                            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                              历史巡检趋势：
                            </Typography.Text>
                            <svg width={240} height={80} style={{ display: 'block', marginTop: 4 }}>
                              <polyline
                                fill="none"
                                stroke={themeSpec.colors.accent}
                                strokeWidth={2.5}
                                points={trendPoints}
                              />
                            </svg>
                          </div>
                        )}
                      </Card>
                    </Col>
                  </Row>

                  <Card size="small" title="五大维度巡检明细">
                    <Table
                      rowKey={(r, idx) => `${r.category || 'other'}-${r.title || 'item'}-${idx ?? 0}`}
                      size="small"
                      pagination={false}
                      dataSource={latestFindings}
                      columns={[
                        {
                          title: '维度',
                          dataIndex: 'category',
                          width: 120,
                          render: (c: string) => <Tag>{CATEGORY_LABEL[c] || c || '其他'}</Tag>
                        },
                        {
                          title: '级别',
                          dataIndex: 'severity',
                          width: 100,
                          render: (s: string) => (
                            <Tag color={s === 'critical' ? 'red' : s === 'warning' ? 'orange' : 'blue'}>
                              {(s || 'info').toUpperCase()}
                            </Tag>
                          )
                        },
                        { title: '检查项', dataIndex: 'title', width: 220 },
                        { title: '当前值', dataIndex: 'metricValue', width: 130 },
                        { title: '详情', dataIndex: 'detail' },
                        { title: '优化建议', dataIndex: 'recommendation' }
                      ]}
                    />
                  </Card>
                </Space>
              ) : (
                <Card size="small">
                  <Empty description="暂无健康巡检报告，点击右上角「立即巡检」开始采集" />
                </Card>
              )
            },
            {
              key: 'slow-sql',
              label: t('diagnostics.tabSlowSql'),
              children: (
                <Card size="small">
                  <Table
                    rowKey="sqlDigest"
                    size="middle"
                    dataSource={slowList}
                    columns={[
                      {
                        title: 'SQL 指纹',
                        dataIndex: 'sqlDigest',
                        ellipsis: true,
                        render: (v: string) => <span className="qs-mono">{v}</span>
                      },
                      { title: '执行次数', dataIndex: 'execCount', width: 100, sorter: (a, b) => a.execCount - b.execCount },
                      {
                        title: '总耗时 (ms)',
                        dataIndex: 'totalTimeMs',
                        width: 120,
                        defaultSortOrder: 'descend',
                        sorter: (a, b) => a.totalTimeMs - b.totalTimeMs
                      },
                      { title: '平均 (ms)', dataIndex: 'avgTimeMs', width: 110 },
                      { title: '最大 (ms)', dataIndex: 'maxTimeMs', width: 110 },
                      { title: '扫描行数', dataIndex: 'rowsExamined', width: 120 },
                      {
                        title: t('common.actions'),
                        width: 280,
                        render: (_, row) => (
                          <Space wrap size={4}>
                            <Button size="small" onClick={() => setSelectedSlow(row)}>
                              执行计划
                            </Button>
                            <Button size="small" icon={<BulbOutlined />} onClick={() => setAiDiagSlow(row)}>
                              AI 索引诊断
                            </Button>
                            {row.suggestedIndexSql && (
                              <Button
                                size="small"
                                type="primary"
                                onClick={() =>
                                  openTicketModal({
                                    kind: 'ddl_change',
                                    assetId: selectedAsset?.id,
                                    database: selectedAsset?.dbName,
                                    title: '慢 SQL 索引优化工单',
                                    sql: row.suggestedIndexSql
                                  })
                                }
                              >
                                转建索引工单
                              </Button>
                            )}
                          </Space>
                        )
                      }
                    ]}
                  />
                </Card>
              )
            },
            {
              key: 'monitor',
              label: t('diagnostics.tabMonitor'),
              children: monitor && (
                <Space direction="vertical" style={{ width: '100%' }} size={12}>
                  <Card size="small">
                    <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
                      <Space wrap size={8}>
                        <Input
                          size="small"
                          allowClear
                          prefix={<SearchOutlined />}
                          placeholder="按 SID、用户、客户端或 SQL 搜索会话"
                          value={sessionSearch}
                          onChange={(e) => setSessionSearch(e.target.value)}
                          style={{ width: 240 }}
                        />
                        <Segmented
                          size="small"
                          value={sessionFilterMode}
                          onChange={(v) => setSessionFilterMode(v as 'all' | 'blocking' | 'active' | 'slow')}
                          options={[
                            { value: 'all', label: `全部 (${monitor.sessions.length})` },
                            { value: 'blocking', label: '阻塞/等待' },
                            { value: 'active', label: '活跃中' },
                            { value: 'slow', label: '慢会话 >=1s' }
                          ]}
                        />
                      </Space>
                      <Space size={8}>
                        <Select<0 | 5 | 10 | 30>
                          size="small"
                          value={autoRefreshSec}
                          onChange={setAutoRefreshSec}
                          style={{ width: 118 }}
                          options={[
                            { value: 0, label: '手动刷新' },
                            { value: 5, label: '每 5 秒刷新' },
                            { value: 10, label: '每 10 秒刷新' },
                            { value: 30, label: '每 30 秒刷新' }
                          ]}
                        />
                        <Button
                          size="small"
                          icon={<ReloadOutlined spin={refreshingMonitor} />}
                          onClick={() => void refreshMonitorOnly()}
                        >
                          立即刷新
                        </Button>
                      </Space>
                    </div>
                  </Card>

                  <Row gutter={12}>
                    <Col xs={12} md={5}>
                      <Card size="small">
                        <Statistic title="活跃连接数" value={monitor.metrics.activeConnections} />
                      </Card>
                    </Col>
                    <Col xs={12} md={5}>
                      <Card size="small">
                        <Statistic title="执行中查询" value={monitor.metrics.activeQueries} />
                      </Card>
                    </Col>
                    <Col xs={12} md={5}>
                      <Card size="small">
                        <Statistic title="QPS 估算" value={monitor.metrics.qpsEstimate} />
                      </Card>
                    </Col>
                    <Col xs={12} md={5}>
                      <Card size="small">
                        <Statistic title="缓存命中率" value={monitor.metrics.bufferHitRatio} suffix="%" />
                      </Card>
                    </Col>
                    <Col xs={12} md={4}>
                      <Card size="small">
                        <Statistic
                          title="阻塞会话"
                          value={monitor.metrics.blockedSessions}
                          valueStyle={{
                            color: monitor.metrics.blockedSessions > 0 ? themeSpec.colors.danger : undefined
                          }}
                        />
                      </Card>
                    </Col>
                  </Row>

                  <LockTopologyPanel
                    asset={selectedAsset}
                    monitor={monitor}
                    canKillSession={hasCapability('diagnostics:kill_session')}
                    onKillSession={handleKillSession}
                    onRefresh={() => void refreshMonitorOnly()}
                    refreshing={refreshingMonitor}
                  />

                  <Card size="small" title={`实时活动会话明细 (${filteredSessions.length}/${monitor.sessions.length})`}>
                    <Table
                      rowKey="sessionId"
                      size="small"
                      pagination={{ pageSize: 15, size: 'small' }}
                      dataSource={filteredSessions}
                      columns={[
                        { title: 'SID', dataIndex: 'sessionId', width: 80 },
                        { title: '用户', dataIndex: 'user', width: 110 },
                        { title: '客户端', dataIndex: 'host', width: 150 },
                        { title: '状态', dataIndex: 'state', width: 95, render: (s: string) => <Tag color={s === 'waiting' ? 'red' : 'green'}>{s}</Tag> },
                        {
                          title: '阻塞源',
                          dataIndex: 'blockingSessionId',
                          width: 95,
                          render: (b?: string) => (b ? <Tag color="red">#{b}</Tag> : '-')
                        },
                        { title: '耗时 (ms)', dataIndex: 'durationMs', width: 100 },
                        {
                          title: 'SQL',
                          dataIndex: 'sqlText',
                          ellipsis: true,
                          render: (sql: string, row) => (
                            <Space size={6} style={{ maxWidth: '100%' }}>
                              <span
                                className="qs-mono"
                                style={{ cursor: sql ? 'pointer' : 'default' }}
                                onClick={() => sql && setInspectSessionSql(row)}
                              >
                                {sql || '-'}
                              </span>
                              {sql && (
                                <Button
                                  size="small"
                                  type="text"
                                  icon={<FileSearchOutlined />}
                                  onClick={() => setInspectSessionSql(row)}
                                />
                              )}
                            </Space>
                          )
                        },
                        {
                          title: t('common.actions'),
                          width: 110,
                          render: (_, s) => (
                            <Button
                              size="small"
                              danger
                              icon={<StopOutlined />}
                              onClick={() => handleKillSession(s.sessionId)}
                            >
                              {t('diagnostics.killSession')}
                            </Button>
                          )
                        }
                      ]}
                    />
                  </Card>
                </Space>
              )
            },
            {
              key: 'schedules',
              label: t('diagnostics.tabSchedules'),
              children: (
                <Card
                  size="small"
                  extra={
                    <Button type="primary" size="small" icon={<PlusOutlined />} onClick={() => setScheduleModalOpen(true)}>
                      新增 Cron 巡检计划
                    </Button>
                  }
                >
                  <Table
                    rowKey="id"
                    size="small"
                    dataSource={schedules}
                    columns={[
                      { title: '资产', dataIndex: 'assetName' },
                      { title: 'Cron 表达式', dataIndex: 'cronExpr', render: (c: string) => <Tag className="qs-mono">{c}</Tag> },
                      {
                        title: '启用状态',
                        dataIndex: 'isEnabled',
                        render: (v: boolean) => <Switch checked={v} size="small" disabled />
                      },
                      { title: 'Webhook 告警地址', dataIndex: 'webhookUrl', ellipsis: true },
                      {
                        title: '上次巡检',
                        dataIndex: 'lastRunMs',
                        render: (ms?: number) => (ms ? new Date(ms).toLocaleString() : '-')
                      }
                    ]}
                  />
                </Card>
              )
            },
            {
              key: 'observability',
              label: '慢 SQL 指纹与存储膨胀',
              children: (
                <ObservabilityPanel
                  asset={selectedAsset}
                  onOpenTicket={(sql, title) =>
                    openTicketModal({
                      assetId: selectedAsset?.id,
                      database: selectedAsset?.dbName,
                      title,
                      sql
                    })
                  }
                />
              )
            },
            {
              key: 'aiops_attribution',
              label: 'AIOps 故障自动归因',
              children: (
                <AIOpsAttributionPanel
                  asset={selectedAsset}
                  onOpenTicket={(sql, title) =>
                    openTicketModal({
                      assetId: selectedAsset?.id,
                      database: selectedAsset?.dbName,
                      title,
                      sql
                    })
                  }
                />
              )
            },
            {
              key: 'otel_traces',
              label: 'OpenTelemetry 链路追踪',
              children: <TraceWaterfallPanel />
            },
            {
              key: 'stability_guard',
              label: '高并发配额与熔断守卫',
              children: <StabilityGuardPanel />
            },
            {
              key: 'schema_drift',
              label: '结构漂移巡检',
              children: <SchemaDriftPanel />
            },
            {
              key: 'data_archive',
              label: '定时归档清理',
              children: <DataArchivePanel />
            }
          ]}
        />
      </div>

      <Drawer
        title="慢 SQL 执行计划与 AI 索引优化"
        width={680}
        open={Boolean(selectedSlow)}
        onClose={() => setSelectedSlow(null)}
      >
        {selectedSlow && (
          <Space direction="vertical" style={{ width: '100%' }} size={14}>
            <Descriptions bordered size="small" column={2}>
              <Descriptions.Item label="执行次数">{selectedSlow.execCount}</Descriptions.Item>
              <Descriptions.Item label="平均耗时">{selectedSlow.avgTimeMs} ms</Descriptions.Item>
              <Descriptions.Item label="最大耗时">{selectedSlow.maxTimeMs} ms</Descriptions.Item>
              <Descriptions.Item label="扫描行数">{selectedSlow.rowsExamined}</Descriptions.Item>
            </Descriptions>

            <div>
              <Typography.Text strong>示例 SQL</Typography.Text>
              <div style={{ height: 110, marginTop: 6 }}>
                <CodeMirrorEditor value={selectedSlow.sampleSql} language="sql" readOnly />
              </div>
            </div>

            {selectedSlow.explainPlan && (
              <div>
                <Typography.Text strong>EXPLAIN ANALYZE 执行计划</Typography.Text>
                <pre
                  className="qs-mono"
                  style={{
                    marginTop: 6,
                    padding: 10,
                    borderRadius: 6,
                    background: themeSpec.colors.bgSubtle,
                    border: `1px solid ${themeSpec.colors.borderSubtle}`,
                    fontSize: 12,
                    overflow: 'auto'
                  }}
                >
                  {selectedSlow.explainPlan}
                </pre>
              </div>
            )}

            {selectedSlow.aiSuggestion && (
              <Alert type="info" showIcon message="AI 根因诊断与改写建议" description={selectedSlow.aiSuggestion} />
            )}

            {selectedSlow.suggestedIndexSql && (
              <div>
                <Typography.Text strong>推荐索引 DDL</Typography.Text>
                <div style={{ height: 90, marginTop: 6 }}>
                  <CodeMirrorEditor value={selectedSlow.suggestedIndexSql} language="sql" readOnly />
                </div>
                <Button
                  type="primary"
                  icon={<RocketOutlined />}
                  style={{ marginTop: 10 }}
                  onClick={() => {
                    const sql = selectedSlow.suggestedIndexSql!;
                    setSelectedSlow(null);
                    openTicketModal({
                      kind: 'ddl_change',
                      assetId: selectedAsset?.id,
                      database: selectedAsset?.dbName,
                      title: '慢 SQL 索引优化变更工单',
                      sql
                    });
                  }}
                >
                  {t('diagnostics.createOptTicket')}
                </Button>
              </div>
            )}
          </Space>
        )}
      </Drawer>

      <Modal
        title="新增 Cron 定时健康巡检"
        open={scheduleModalOpen}
        onCancel={() => setScheduleModalOpen(false)}
        onOk={async () => {
          if (!selectedAsset) return;
          await api.saveInspectionSchedule({
            assetId: selectedAsset.id,
            cronExpr,
            webhookUrl,
            isEnabled: true
          });
          setScheduleModalOpen(false);
          message.success('定时巡检计划已保存');
          await loadAll();
        }}
      >
        <Form layout="vertical">
          <Form.Item label="目标资产">
            <Input value={selectedAsset?.assetName} disabled />
          </Form.Item>
          <Form.Item label="Cron 表达式（如每日凌晨 3 点 0 3 * * *）">
            <Input value={cronExpr} onChange={(e) => setCronExpr(e.target.value)} className="qs-mono" />
          </Form.Item>
          <Form.Item label="异常告警 Webhook（可选）">
            <Input value={webhookUrl} onChange={(e) => setWebhookUrl(e.target.value)} placeholder="https://open.feishu.cn/..." />
          </Form.Item>
        </Form>
      </Modal>

      {/* AI Index Diagnosis Modal */}
      <Modal
        title="AI 索引诊断与建索引建议"
        open={Boolean(aiDiagSlow)}
        width={680}
        onCancel={() => setAiDiagSlow(null)}
        footer={[
          <Button key="close" onClick={() => setAiDiagSlow(null)}>
            {t('common.close')}
          </Button>,
          aiDiagSlow?.suggestedIndexSql && (
            <Button
              key="ticket"
              type="primary"
              icon={<RocketOutlined />}
              onClick={() => {
                const idxSql = aiDiagSlow.suggestedIndexSql!;
                setAiDiagSlow(null);
                openTicketModal({
                  kind: 'ddl_change',
                  assetId: selectedAsset?.id,
                  database: selectedAsset?.dbName,
                  title: 'AI 索引诊断建索引工单',
                  sql: idxSql
                });
              }}
            >
              转建索引工单
            </Button>
          )
        ].filter(Boolean)}
      >
        {aiDiagSlow && (
          <Space direction="vertical" style={{ width: '100%' }} size={12}>
            <Descriptions bordered size="small" column={3}>
              <Descriptions.Item label="执行次数">{aiDiagSlow.execCount}</Descriptions.Item>
              <Descriptions.Item label="平均耗时">{aiDiagSlow.avgTimeMs} ms</Descriptions.Item>
              <Descriptions.Item label="扫描行数">{aiDiagSlow.rowsExamined}</Descriptions.Item>
            </Descriptions>

            <div>
              <Typography.Text strong>慢 SQL 样本</Typography.Text>
              <div style={{ height: 100, marginTop: 6 }}>
                <CodeMirrorEditor value={aiDiagSlow.sampleSql} language="sql" readOnly />
              </div>
            </div>

            <Alert
              type="info"
              showIcon
              message="AI 索引诊断结论"
              description={
                aiDiagSlow.aiSuggestion ||
                '建议为 WHERE 过滤列与 ORDER BY 排序列建立联合索引，避免大表全表扫描与 Filesort。'
              }
            />

            <div>
              <Typography.Text strong>推荐建索引 DDL</Typography.Text>
              <div style={{ height: 95, marginTop: 6 }}>
                <CodeMirrorEditor
                  value={
                    aiDiagSlow.suggestedIndexSql ||
                    '-- 暂未生成推荐索引 DDL，请结合执行计划确认过滤列选择性'
                  }
                  language="sql"
                  readOnly
                />
              </div>
            </div>
          </Space>
        )}
      </Modal>
      <Modal
        open={Boolean(inspectSessionSql)}
        title={`会话 #${inspectSessionSql?.sessionId || ''} SQL 详情`}
        width={680}
        onCancel={() => setInspectSessionSql(null)}
        footer={[
          <Button
            key="copy"
            icon={<CopyOutlined />}
            onClick={() => {
              if (inspectSessionSql?.sqlText) {
                void navigator.clipboard?.writeText(inspectSessionSql.sqlText);
                message.success('已复制会话 SQL');
              }
            }}
          >
            复制 SQL
          </Button>,
          <Button
            key="kill"
            danger
            icon={<StopOutlined />}
            onClick={() => {
              const sid = inspectSessionSql?.sessionId;
              setInspectSessionSql(null);
              if (sid) handleKillSession(sid);
            }}
          >
            {t('diagnostics.killSession')}
          </Button>,
          <Button key="close" type="primary" onClick={() => setInspectSessionSql(null)}>
            关闭
          </Button>
        ]}
      >
        {inspectSessionSql && (
          <Space direction="vertical" size={10} style={{ width: '100%' }}>
            <Space size={8} wrap>
              <Tag color={inspectSessionSql.state === 'waiting' ? 'red' : 'green'}>{inspectSessionSql.state}</Tag>
              <Tag>用户: {inspectSessionSql.user || '-'}</Tag>
              {inspectSessionSql.host && <Tag>客户端: {inspectSessionSql.host}</Tag>}
              <Tag>耗时: {inspectSessionSql.durationMs} ms</Tag>
            </Space>
            <div style={{ height: 220, display: 'flex', flexDirection: 'column' }}>
              <CodeMirrorEditor value={inspectSessionSql.sqlText || ''} language="sql" dialect={selectedAsset?.driverKey} readOnly />
            </div>
          </Space>
        )}
      </Modal>
    </ProdWatermarkGuard>
  );
};
