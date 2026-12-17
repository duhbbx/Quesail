import React, { useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Card,
  Col,
  Descriptions,
  Drawer,
  Form,
  Input,
  Modal,
  Progress,
  Row,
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
  BulbOutlined,
  DownloadOutlined,
  PlusOutlined,
  RocketOutlined,
  StopOutlined,
  ThunderboltOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type {
  DbMonitorSnapshot,
  InspectionFinding,
  InspectionReport,
  InspectionSchedule,
  SlowSqlEntry
} from '../types/api';
import { ProdWatermarkGuard } from '../components/ProdWatermarkGuard';
import { EnvBadge } from '../components/EnvBadge';
import { CodeMirrorEditor } from '../components/CodeMirrorEditor';

const CATEGORY_LABEL: Record<InspectionFinding['category'], string> = {
  configuration: '参数配置',
  performance: '查询性能',
  locks_sessions: '锁与会话',
  storage_bloat: '存储与膨胀',
  security_compliance: '安全合规'
};

export const DiagnosticsPage: React.FC = () => {
  const navigate = useNavigate();
  const { assets, activeAssetId, setActiveAssetId, themeSpec } = useApp();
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

  const loadAll = async () => {
    const [repRes, schedRes] = await Promise.all([
      api.listInspectionReports(),
      api.listInspectionSchedules()
    ]);
    setReports(repRes.items);
    setSchedules(schedRes.items);
    if (selectedAsset) {
      const [slowRes, monRes] = await Promise.all([
        api.listSlowSql(selectedAsset.id),
        api.getDbMonitor(selectedAsset.id)
      ]);
      setSlowList(slowRes.entries);
      setMonitor(monRes);
    }
  };

  useEffect(() => {
    void loadAll();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selectedAsset?.id]);

  const latestReport = useMemo(
    () => reports.find((r) => !selectedAsset || r.assetId === selectedAsset.id) || reports[0] || null,
    [reports, selectedAsset]
  );

  const handleRunInspect = async () => {
    if (!selectedAsset) return;
    setRunningInspect(true);
    try {
      const rep = await api.runInspection(selectedAsset.id);
      message.success(`健康巡检完成，评分 ${rep.score}/100`);
      await loadAll();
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
      ...latestReport.findings.map(
        (f) => `### [${f.severity.toUpperCase()}] (${CATEGORY_LABEL[f.category]}) ${f.title}\n- 详情: ${f.detail}\n- 建议: ${f.recommendation}\n`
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

  // Build Lock Wait Blocking Tree hierarchy (blockerPid / blockingSessionId -> waiting sessions)
  const lockTreeRows = useMemo(() => {
    if (!monitor) return [];
    const byId = new Map(monitor.sessions.map((s) => [s.sessionId, s]));
    const blockerOf = new Map<string, string>();
    const lockModeOf = new Map<string, string>();

    monitor.sessions.forEach((s) => {
      if (s.blockingSessionId) blockerOf.set(s.sessionId, s.blockingSessionId);
    });
    monitor.lockEdges.forEach((e) => {
      blockerOf.set(e.waitingSessionId, e.blockingSessionId);
      lockModeOf.set(e.waitingSessionId, e.lockMode);
    });

    if (blockerOf.size === 0) return [];

    const involvedIds = new Set<string>();
    const childrenMap = new Map<string, string[]>();
    for (const [waiter, blocker] of blockerOf.entries()) {
      involvedIds.add(waiter);
      involvedIds.add(blocker);
      const list = childrenMap.get(blocker) || [];
      if (!list.includes(waiter)) list.push(waiter);
      childrenMap.set(blocker, list);
    }

    const roots = Array.from(involvedIds).filter((id) => !blockerOf.has(id));
    const flat: Array<{
      key: string;
      sessionId: string;
      blockerPid?: string;
      depth: number;
      isRootBlocker: boolean;
      lockMode?: string;
      user: string;
      state: string;
      durationMs: number;
      sqlText: string;
    }> = [];
    const visited = new Set<string>();

    const walk = (sid: string, depth: number) => {
      if (visited.has(sid)) return;
      visited.add(sid);
      const sess = byId.get(sid);
      const children = childrenMap.get(sid) || [];
      flat.push({
        key: `${depth}-${sid}`,
        sessionId: sid,
        blockerPid: blockerOf.get(sid),
        depth,
        isRootBlocker: depth === 0 && children.length > 0,
        lockMode: lockModeOf.get(sid) || sess?.waitEvent,
        user: sess?.user || '-',
        state: sess?.state || (depth === 0 ? 'blocking' : 'waiting'),
        durationMs: sess?.durationMs ?? 0,
        sqlText: sess?.sqlText || ''
      });
      children.forEach((childId) => walk(childId, depth + 1));
    };

    roots.forEach((r) => walk(r, 0));
    // Include any cycle nodes if a deadlock loop existed
    Array.from(involvedIds).forEach((id) => {
      if (!visited.has(id)) walk(id, 0);
    });
    return flat;
  }, [monitor]);

  return (
    <ProdWatermarkGuard asset={selectedAsset}>
      <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
        <Card size="small">
          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 10 }}>
            <Space wrap>
              <Typography.Title level={5} style={{ margin: 0 }}>
                {t('diagnostics.title')}
              </Typography.Title>
              <Select
                style={{ width: 240 }}
                value={selectedAsset?.id}
                onChange={(id) => setActiveAssetId(id)}
                options={dbAssets.map((a) => ({
                  value: a.id,
                  label: `${a.assetName} (${a.driverKey})`
                }))}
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
              children: latestReport && (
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
                          {(Object.keys(CATEGORY_LABEL) as Array<InspectionFinding['category']>).map((cat) => {
                            const items = latestReport.findings.filter((f) => f.category === cat);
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
                      rowKey={(r) => `${r.category}-${r.title}`}
                      size="small"
                      pagination={false}
                      dataSource={latestReport.findings}
                      columns={[
                        {
                          title: '维度',
                          dataIndex: 'category',
                          width: 120,
                          render: (c: InspectionFinding['category']) => <Tag>{CATEGORY_LABEL[c]}</Tag>
                        },
                        {
                          title: '级别',
                          dataIndex: 'severity',
                          width: 100,
                          render: (s: string) => (
                            <Tag color={s === 'critical' ? 'red' : s === 'warning' ? 'orange' : 'blue'}>
                              {s.toUpperCase()}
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
                                  navigate('/tickets', {
                                    state: {
                                      kind: 'sql_change',
                                      assetId: selectedAsset?.id,
                                      title: '慢 SQL 索引优化工单',
                                      prefillSql: row.suggestedIndexSql
                                    }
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

                  {monitor.lockEdges.length > 0 && (
                    <Alert
                      type="error"
                      showIcon
                      message="检测到锁等待阻塞链路"
                      description={monitor.lockEdges
                        .map((e) => `会话 #${e.waitingSessionId} 正在等待会话 #${e.blockingSessionId} (${e.lockMode})`)
                        .join('；')}
                    />
                  )}

                  <Card size="small" title="Lock Wait 阻塞树视图 (blockerPid 层级)">
                    {lockTreeRows.length === 0 ? (
                      <Typography.Text type="secondary" style={{ fontSize: 12.5 }}>
                        当前无活跃锁等待阻塞链
                      </Typography.Text>
                    ) : (
                      <Table
                        rowKey="key"
                        size="small"
                        pagination={false}
                        dataSource={lockTreeRows}
                        columns={[
                          {
                            title: '阻塞树层级 (PID / SID)',
                            width: 220,
                            render: (_, row) => (
                              <Space size={6} style={{ paddingLeft: row.depth * 20 }}>
                                {row.depth > 0 && (
                                  <span className="qs-mono" style={{ color: themeSpec.colors.textMuted }}>
                                    ↳
                                  </span>
                                )}
                                <Tag color={row.isRootBlocker ? 'red' : 'orange'} style={{ margin: 0 }}>
                                  #{row.sessionId}
                                </Tag>
                                {row.isRootBlocker && (
                                  <Tag color="error" style={{ margin: 0 }}>
                                    根阻塞源
                                  </Tag>
                                )}
                              </Space>
                            )
                          },
                          {
                            title: 'blockerPid',
                            dataIndex: 'blockerPid',
                            width: 110,
                            render: (b?: string) => (b ? <span className="qs-mono">#{b}</span> : '-')
                          },
                          { title: '用户', dataIndex: 'user', width: 100 },
                          {
                            title: '锁模式 / 状态',
                            width: 150,
                            render: (_, row) => (
                              <Space size={4}>
                                <Tag color={row.isRootBlocker ? 'warning' : 'error'}>{row.state}</Tag>
                                {row.lockMode && <Tag>{row.lockMode}</Tag>}
                              </Space>
                            )
                          },
                          { title: '耗时 (ms)', dataIndex: 'durationMs', width: 95 },
                          {
                            title: 'SQL',
                            dataIndex: 'sqlText',
                            ellipsis: true,
                            render: (s: string) => <span className="qs-mono">{s || '-'}</span>
                          },
                          {
                            title: t('common.actions'),
                            width: 130,
                            render: (_, row) => (
                              <Button
                                size="small"
                                danger
                                type={row.isRootBlocker ? 'primary' : 'default'}
                                icon={<StopOutlined />}
                                onClick={() => handleKillSession(row.sessionId)}
                              >
                                {row.isRootBlocker ? 'Kill 阻塞源' : t('diagnostics.killSession')}
                              </Button>
                            )
                          }
                        ]}
                      />
                    )}
                  </Card>

                  <Card size="small" title="实时活动会话明细">
                    <Table
                      rowKey="sessionId"
                      size="small"
                      dataSource={monitor.sessions}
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
                          render: (sql: string) => <span className="qs-mono">{sql}</span>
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
                    navigate('/tickets', {
                      state: {
                        kind: 'sql_change',
                        assetId: selectedAsset?.id,
                        title: '慢 SQL 索引优化变更工单',
                        prefillSql: sql
                      }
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
                navigate('/tickets', {
                  state: {
                    kind: 'sql_change',
                    assetId: selectedAsset?.id,
                    title: 'AI 索引诊断建索引工单',
                    prefillSql: idxSql
                  }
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
    </ProdWatermarkGuard>
  );
};
