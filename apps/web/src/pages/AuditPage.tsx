import React, { useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Drawer,
  Input,
  Modal,
  Row,
  Select,
  Space,
  Statistic,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CheckCircleOutlined,
  DownloadOutlined,
  EyeOutlined,
  PlaySquareOutlined,
  SafetyCertificateOutlined,
  SearchOutlined,
  WarningOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { ComplianceReportTab } from '../components/audit/ComplianceReportTab';
import { UebaAlertsTab } from '../components/audit/UebaAlertsTab';
import { useI18n } from '../i18n';
import type {
  AuditChainVerifyReport,
  AuditLogItem,
  ComplianceReport,
  SshRecordingItem,
  StegoWatermarkDecodeResult,
  WatermarkTraceResponse
} from '../types/api';
import { EnvBadge } from '../components/EnvBadge';
import { CodeMirrorEditor } from '../components/CodeMirrorEditor';
import { AsciinemaPlayer } from '../components/AsciinemaPlayer';
import { showErrorModal } from '../components/ErrorDialog';

export const AuditPage: React.FC = () => {
  const { t } = useI18n();
  const [logs, setLogs] = useState<AuditLogItem[]>([]);
  const [recordings, setRecordings] = useState<SshRecordingItem[]>([]);
  const [opKind, setOpKind] = useState<string>('');
  const [riskLevel, setRiskLevel] = useState<string>('');
  const [queryText, setQueryText] = useState<string>('');
  const [timeRange, setTimeRange] = useState<'all' | '24h' | '7d' | '30d'>('all');
  const [exportingLogs, setExportingLogs] = useState(false);
  const [verifyingChain, setVerifyingChain] = useState(false);
  const [chainReport, setChainReport] = useState<AuditChainVerifyReport | null>(null);
  const [detailLog, setDetailLog] = useState<AuditLogItem | null>(null);
  const [replayItem, setReplayItem] = useState<{ rec: SshRecordingItem; cast: string } | null>(null);

  const [reportRangeHours, setReportRangeHours] = useState<number>(168);
  const [complianceReport, setComplianceReport] = useState<ComplianceReport | null>(null);
  const [loadingReport, setLoadingReport] = useState(false);

  const [watermarkInput, setWatermarkInput] = useState('');
  const [watermarkWindowMin, setWatermarkWindowMin] = useState(60);
  const [traceResult, setTraceResult] = useState<WatermarkTraceResponse | null>(null);
  const [tracing, setTracing] = useState(false);

  const [stegoInput, setStegoInput] = useState('');
  const [decodingStego, setDecodingStego] = useState(false);
  const [stegoResult, setStegoResult] = useState<StegoWatermarkDecodeResult | null>(null);

  const loadComplianceReport = async (hours = reportRangeHours) => {
    setLoadingReport(true);
    try {
      const endMs = Date.now();
      const startMs = endMs - hours * 3600 * 1000;
      const rep = await api.getComplianceReport({ startMs, endMs });
      setComplianceReport(rep);
    } catch (err) {
      showErrorModal({ key: 'compliance-report-load', title: '加载合规审计报表失败', error: err });
    } finally {
      setLoadingReport(false);
    }
  };

  const handleDownloadReport = async (format: 'csv' | 'markdown') => {
    try {
      const endMs = Date.now();
      const startMs = endMs - reportRangeHours * 3600 * 1000;
      await api.downloadComplianceReport(format, { startMs, endMs });
      message.success(`已导出 ${format.toUpperCase()} 合规审计报告`);
    } catch (err) {
      showErrorModal({ key: 'compliance-report-export', title: '导出合规审计报告失败', error: err });
    }
  };

  const handleTraceWatermark = async () => {
    if (!watermarkInput.trim()) {
      message.warning('请先粘贴水印文本（如 用户名 · IP · 时间）');
      return;
    }
    setTracing(true);
    try {
      const res = await api.traceWatermark(watermarkInput.trim(), watermarkWindowMin);
      setTraceResult(res);
    } catch (err) {
      showErrorModal({ key: 'watermark-trace', title: '水印溯源查询失败', error: err });
    } finally {
      setTracing(false);
    }
  };

  const loadLogs = async () => {
    const res = await api.listAuditLogs({
      opKind: opKind || undefined,
      riskLevel: riskLevel || undefined,
      q: queryText || undefined
    });
    setLogs(res.items);
  };

  const handleDownloadLogs = async (format: 'csv' | 'json') => {
    setExportingLogs(true);
    try {
      const now = Date.now();
      const rangeHours =
        timeRange === '24h' ? 24 : timeRange === '7d' ? 24 * 7 : timeRange === '30d' ? 24 * 30 : 0;
      await api.downloadAuditLogs(format, {
        opKind: opKind || undefined,
        riskLevel: riskLevel || undefined,
        q: queryText || undefined,
        fromMs: rangeHours > 0 ? now - rangeHours * 3600 * 1000 : undefined,
        toMs: rangeHours > 0 ? now : undefined
      });
      message.success(`已导出 ${format.toUpperCase()} 审计日志`);
    } catch (err) {
      showErrorModal({ key: 'audit-logs-export', title: '导出审计日志失败', error: err });
    } finally {
      setExportingLogs(false);
    }
  };

  const handleVerifyAuditChain = async () => {
    setVerifyingChain(true);
    try {
      const rep = await api.verifyAuditChain();
      setChainReport(rep);
      if (rep.valid) {
        message.success(`防篡改哈希链校验通过（已验证 ${rep.checkedRows} 条记录）`);
      } else {
        message.error(`发现 ${rep.brokenEntries?.length || 0} 处哈希链异常，请核对下方明细`);
      }
    } catch (err) {
      showErrorModal({ key: 'audit-chain-verify', title: '校验审计哈希链失败', error: err });
    } finally {
      setVerifyingChain(false);
    }
  };

  const loadRecordings = async () => {
    const res = await api.listRecordings();
    setRecordings(res.items);
  };

  useEffect(() => {
    void loadLogs();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [opKind, riskLevel]);

  useEffect(() => {
    void loadRecordings();
    void loadComplianceReport(168);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const handleReplay = async (rec: SshRecordingItem) => {
    const cast = await api.getRecordingCast(rec.id);
    setReplayItem({ rec, cast });
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
      <Card size="small">
        <Typography.Title level={5} style={{ margin: 0 }}>
          {t('audit.title')}
        </Typography.Title>
      </Card>

      <Tabs
        items={[
          {
            key: 'logs',
            label: t('audit.tabLogs'),
            children: (
              <Card size="small">
                <Space wrap style={{ marginBottom: 12 }}>
                  <Select
                    allowClear
                    placeholder="操作类型"
                    style={{ width: 140 }}
                    value={opKind || undefined}
                    onChange={(v) => setOpKind(v || '')}
                    options={[
                      { value: 'login', label: '登录认证' },
                      { value: 'query', label: 'SQL 查询' },
                      { value: 'ticket', label: '工单流转' },
                      { value: 'ssh_cmd', label: 'SSH 命令' },
                      { value: 'sftp', label: 'SFTP 传输' },
                      { value: 'rbac', label: 'RBAC 变更' },
                      { value: 'inspect', label: '健康巡检' },
                      { value: 'server_ops', label: '服务器运维' }
                    ]}
                  />
                  <Select
                    allowClear
                    placeholder="风险级别"
                    style={{ width: 120 }}
                    value={riskLevel || undefined}
                    onChange={(v) => setRiskLevel(v || '')}
                    options={[
                      { value: 'high', label: 'HIGH' },
                      { value: 'medium', label: 'MEDIUM' },
                      { value: 'low', label: 'LOW' }
                    ]}
                  />
                  <Input
                    prefix={<SearchOutlined />}
                    placeholder="搜索用户、资产、SQL 或命令关键字"
                    value={queryText}
                    onChange={(e) => setQueryText(e.target.value)}
                    onPressEnter={() => void loadLogs()}
                    style={{ width: 260 }}
                  />
                  <Select
                    style={{ width: 120 }}
                    value={timeRange}
                    onChange={(v) => setTimeRange(v)}
                    options={[
                      { value: 'all', label: '全部时间' },
                      { value: '24h', label: '近 24 小时' },
                      { value: '7d', label: '近 7 天' },
                      { value: '30d', label: '近 30 天' }
                    ]}
                  />
                  <Button type="primary" onClick={() => void loadLogs()}>
                    {t('common.search')}
                  </Button>
                  <Button
                    icon={<DownloadOutlined />}
                    loading={exportingLogs}
                    onClick={() => void handleDownloadLogs('csv')}
                  >
                    导出 CSV
                  </Button>
                  <Button
                    icon={<DownloadOutlined />}
                    loading={exportingLogs}
                    onClick={() => void handleDownloadLogs('json')}
                  >
                    导出 JSON
                  </Button>
                  <Button
                    icon={<SafetyCertificateOutlined />}
                    loading={verifyingChain}
                    onClick={() => void handleVerifyAuditChain()}
                  >
                    校验防篡改哈希链
                  </Button>
                </Space>

                {chainReport && (
                  <Alert
                    style={{ marginBottom: 12 }}
                    type={chainReport.valid ? 'success' : 'error'}
                    showIcon
                    icon={chainReport.valid ? <CheckCircleOutlined /> : <WarningOutlined />}
                    closable
                    onClose={() => setChainReport(null)}
                    message={
                      chainReport.valid
                        ? `SHA-256 防篡改哈希链完整通过：校验 ${chainReport.checkedRows} 条（历史未上链 ${chainReport.legacyRows} 条），链尾序列 #${chainReport.lastSeq}`
                        : `警告：检测到 ${chainReport.brokenEntries.length} 处哈希链断裂或记录被篡改`
                    }
                    description={
                      <Space direction="vertical" size={6} style={{ width: '100%' }}>
                        <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 12 }}>
                          校验范围 #{chainReport.firstSeq} ~ #{chainReport.lastSeq} · 链尾摘要：{chainReport.lastRowHash || '-'} · 核验时间：{new Date(chainReport.verifiedAtMs).toLocaleString()}
                        </Typography.Text>
                        {!chainReport.valid && chainReport.brokenEntries.length > 0 && (
                          <Table
                            size="small"
                            pagination={false}
                            rowKey={(r) => `${r.chainSeq}-${r.id}`}
                            dataSource={chainReport.brokenEntries}
                            columns={[
                              { title: '序列 #', dataIndex: 'chainSeq', width: 90 },
                              { title: '记录 ID', dataIndex: 'id', width: 220, render: (v: string) => <span className="qs-mono">{v}</span> },
                              { title: '异常原因', dataIndex: 'reason', width: 180, render: (v: string) => <Tag color="error">{v}</Tag> },
                              { title: '期望摘要', dataIndex: 'expectedHash', ellipsis: true, render: (v?: string) => <span className="qs-mono">{v || '-'}</span> },
                              { title: '实际摘要', dataIndex: 'actualHash', ellipsis: true, render: (v?: string) => <span className="qs-mono">{v || '-'}</span> }
                            ]}
                          />
                        )}
                      </Space>
                    }
                  />
                )}

                <Table
                  rowKey="id"
                  size="small"
                  dataSource={logs}
                  columns={[
                    {
                      title: '时间',
                      dataIndex: 'createdMs',
                      width: 175,
                      render: (ms: number) => new Date(ms).toLocaleString()
                    },
                    { title: '用户', dataIndex: 'username', width: 120 },
                    {
                      title: '环境 / 资产',
                      width: 210,
                      render: (_, r) =>
                        r.assetName ? (
                          <Space size={6}>
                            {r.envTier && <EnvBadge env={r.envTier} />}
                            <span>{r.assetName}</span>
                          </Space>
                        ) : (
                          '-'
                        )
                    },
                    { title: '类型', dataIndex: 'opKind', width: 100, render: (k: string) => <Tag>{k}</Tag> },
                    { title: '动作', dataIndex: 'opAction', width: 160, render: (a: string) => <span className="qs-mono">{a}</span> },
                    {
                      title: '风险',
                      dataIndex: 'riskLevel',
                      width: 90,
                      render: (lv: string) => (
                        <Tag color={lv === 'high' ? 'red' : lv === 'medium' ? 'orange' : 'green'}>
                          {lv.toUpperCase()}
                        </Tag>
                      )
                    },
                    { title: '客户端 IP', dataIndex: 'clientIp', width: 130 },
                    {
                      title: '详情',
                      width: 90,
                      render: (_, r) => (
                        <Button size="small" icon={<EyeOutlined />} onClick={() => setDetailLog(r)}>
                          查看
                        </Button>
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'recordings',
            label: t('audit.tabRecordings'),
            children: (
              <Card size="small">
                <Table
                  rowKey="id"
                  size="small"
                  dataSource={recordings}
                  columns={[
                    {
                      title: '开始时间',
                      dataIndex: 'startedMs',
                      width: 180,
                      render: (ms: number) => new Date(ms).toLocaleString()
                    },
                    {
                      title: 'SSH 资产',
                      render: (_, r) => (
                        <Space size={6}>
                          <EnvBadge env={r.envTier} />
                          <span>{r.assetName || r.assetId}</span>
                        </Space>
                      )
                    },
                    { title: '操作用户', dataIndex: 'username', width: 130 },
                    {
                      title: '时长',
                      dataIndex: 'durationMs',
                      width: 100,
                      render: (ms: number) => `${(ms / 1000).toFixed(1)}s`
                    },
                    {
                      title: '录像体积 (.cast.gz)',
                      dataIndex: 'fileBytes',
                      width: 140,
                      render: (b: number) => `${(b / 1024).toFixed(1)} KB`
                    },
                    {
                      title: '截断保护',
                      dataIndex: 'truncated',
                      width: 100,
                      render: (tr: boolean) => (tr ? <Tag color="red">50MB 截断</Tag> : <Tag color="green">完整</Tag>)
                    },
                    {
                      title: t('common.actions'),
                      width: 130,
                      render: (_, rec) => (
                        <Button
                          type="primary"
                          size="small"
                          icon={<PlaySquareOutlined />}
                          onClick={() => handleReplay(rec)}
                        >
                          {t('audit.replay')}
                        </Button>
                      )
                    }
                  ]}
                />
              </Card>
            )
          },
          {
            key: 'compliance',
            label: '合规审计报表',
            children: (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
                <Card
                  size="small"
                  title={
                    <Space size={8}>
                      <SafetyCertificateOutlined />
                      <span>安全合规周期审计报告</span>
                    </Space>
                  }
                  extra={
                    <Space size={8}>
                      <Select
                        size="small"
                        style={{ width: 140 }}
                        value={reportRangeHours}
                        onChange={(v) => {
                          setReportRangeHours(v);
                          void loadComplianceReport(v);
                        }}
                        options={[
                          { value: 24, label: '最近 24 小时' },
                          { value: 168, label: '最近 7 天' },
                          { value: 720, label: '最近 30 天' }
                        ]}
                      />
                      <Button size="small" loading={loadingReport} onClick={() => void loadComplianceReport()}>
                        刷新统计
                      </Button>
                      <Button size="small" icon={<DownloadOutlined />} onClick={() => void handleDownloadReport('csv')}>
                        导出 CSV
                      </Button>
                      <Button
                        size="small"
                        type="primary"
                        icon={<DownloadOutlined />}
                        onClick={() => void handleDownloadReport('markdown')}
                      >
                        导出 Markdown 报告
                      </Button>
                    </Space>
                  }
                >
                  {complianceReport && (
                    <Space direction="vertical" size={12} style={{ width: '100%' }}>
                      <Row gutter={12}>
                        <Col span={4}>
                          <Statistic title="审计总事件" value={complianceReport.totalEvents} />
                        </Col>
                        <Col span={4}>
                          <Statistic title="高危/严重" value={complianceReport.highRiskCount} />
                        </Col>
                        <Col span={4}>
                          <Statistic title="失败/拦截" value={complianceReport.failedLogins} />
                        </Col>
                        <Col span={4}>
                          <Statistic title="工单变更" value={complianceReport.ticketOps} />
                        </Col>
                        <Col span={4}>
                          <Statistic title="查询与导出" value={complianceReport.queryOps} />
                        </Col>
                        <Col span={4}>
                          <Statistic title="SSH 运维" value={complianceReport.sshOps} />
                        </Col>
                      </Row>

                      <Row gutter={12}>
                        <Col span={12}>
                          <Card size="small" title="按操作类型分布">
                            <Table
                              rowKey="key"
                              size="small"
                              pagination={false}
                              dataSource={complianceReport.byOpKind}
                              columns={[
                                { title: '类别', dataIndex: 'key', render: (k: string) => <Tag>{k}</Tag> },
                                { title: '事件数', dataIndex: 'count' }
                              ]}
                            />
                          </Card>
                        </Col>
                        <Col span={12}>
                          <Card size="small" title="活跃操作人 Top 排行">
                            <Table
                              rowKey="key"
                              size="small"
                              pagination={false}
                              dataSource={complianceReport.topUsers.slice(0, 10)}
                              columns={[
                                { title: '用户名', dataIndex: 'key', render: (k: string) => <span className="qs-mono">{k}</span> },
                                { title: '事件数', dataIndex: 'count' }
                              ]}
                            />
                          </Card>
                        </Col>
                      </Row>

                      <Card size="small" title="高危审计事件明细">
                        <Table
                          rowKey="id"
                          size="small"
                          pagination={{ pageSize: 8 }}
                          dataSource={complianceReport.highRiskEvents}
                          columns={[
                            {
                              title: '时间',
                              dataIndex: 'createdMs',
                              width: 170,
                              render: (ms: number) => new Date(ms).toLocaleString()
                            },
                            { title: '用户', dataIndex: 'username', width: 110 },
                            { title: '动作', dataIndex: 'opAction', width: 160, render: (v: string) => <Tag color="red">{v}</Tag> },
                            { title: 'IP', dataIndex: 'clientIp', width: 130 },
                            {
                              title: '操作',
                              width: 90,
                              render: (_, r) => (
                                <Button size="small" icon={<EyeOutlined />} onClick={() => setDetailLog(r)}>
                                  详情
                                </Button>
                              )
                            }
                          ]}
                        />
                      </Card>
                    </Space>
                  )}
                </Card>
              </Space>
            )
          },
          {
            key: 'watermark',
            label: '水印溯源追踪',
            children: (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
              <Card size="small" title="泄密截图水印逆向追踪">
                <Space direction="vertical" size={12} style={{ width: '100%' }}>
                  <Alert
                    type="info"
                    showIcon
                    message="将外泄截图或导屏上的防泄密水印字符（如：alice · 10.0.1.5 · 2026-12-17 14:20）粘贴到下方，系统将自动解析用户、来源 IP 与时间窗并关联还原该时段的全部审计行为。"
                  />
                  <Space wrap style={{ width: '100%' }}>
                    <Input
                      allowClear
                      style={{ width: 420 }}
                      placeholder="输入水印文本，如 alice 10.0.1.5 2026-12-17 14:20"
                      value={watermarkInput}
                      onChange={(e) => setWatermarkInput(e.target.value)}
                      onPressEnter={() => void handleTraceWatermark()}
                    />
                    <Select
                      style={{ width: 130 }}
                      value={watermarkWindowMin}
                      onChange={setWatermarkWindowMin}
                      options={[
                        { value: 30, label: '前后 30 分钟' },
                        { value: 60, label: '前后 1 小时' },
                        { value: 1440, label: '前后 24 小时' }
                      ]}
                    />
                    <Button
                      type="primary"
                      icon={<SearchOutlined />}
                      loading={tracing}
                      onClick={() => void handleTraceWatermark()}
                    >
                      开始溯源检索
                    </Button>
                  </Space>

                  {traceResult && (
                    <Space direction="vertical" size={12} style={{ width: '100%' }}>
                      <Alert type="success" showIcon message={traceResult.summary} />
                      {traceResult.matchedUsers && traceResult.matchedUsers.length > 0 && (
                        <Card size="small" title="匹配账号档案">
                          <Space wrap>
                            {traceResult.matchedUsers.map((u) => (
                              <Tag key={u.id} color="blue">
                                {`${u.displayName} (${u.username}) · ${u.email || '-'}`}
                              </Tag>
                            ))}
                          </Space>
                        </Card>
                      )}
                      <Table
                        rowKey="id"
                        size="small"
                        dataSource={traceResult.events}
                        pagination={{ pageSize: 10 }}
                        columns={[
                          {
                            title: '时间',
                            dataIndex: 'createdMs',
                            width: 170,
                            render: (ms: number) => new Date(ms).toLocaleString()
                          },
                          { title: '用户', dataIndex: 'username', width: 110 },
                          { title: '类别', dataIndex: 'opKind', width: 100, render: (v: string) => <Tag>{v}</Tag> },
                          { title: '动作', dataIndex: 'opAction', width: 150 },
                          {
                            title: '风险',
                            dataIndex: 'riskLevel',
                            width: 90,
                            render: (r: string) => (
                              <Tag color={r === 'high' || r === 'critical' ? 'red' : 'blue'}>{r}</Tag>
                            )
                          },
                          { title: '来源 IP', dataIndex: 'clientIp', width: 130 },
                          {
                            title: '载荷详情',
                            width: 90,
                            render: (_, r) => (
                              <Button size="small" icon={<EyeOutlined />} onClick={() => setDetailLog(r)}>
                                查看
                              </Button>
                            )
                          }
                        ]}
                      />
                    </Space>
                  )}
                </Space>
              </Card>
                <Card size="small" title="导出文件零宽 Unicode 隐写水印解码溯源" style={{ marginTop: 12 }}>
                  <Space direction="vertical" size={10} style={{ width: '100%' }}>
                    <Alert
                      type="info"
                      showIcon
                      message="粘贴从 CSV / JSONL / SQL 导出文件中复制的文本片段（含不可见零宽 Unicode 序列、_qs_wm 或 qs-wm 标签），系统将验证服务端 HMAC 签名并反查导出人、IP 与导出任务。"
                    />
                    <Input.TextArea
                      rows={4}
                      value={stegoInput}
                      onChange={(e) => setStegoInput(e.target.value)}
                      placeholder="直接粘贴泄露的 CSV 首行、JSONL 首条记录或 SQL 注释片段"
                    />
                    <Button
                      type="primary"
                      icon={<SearchOutlined />}
                      loading={decodingStego}
                      onClick={async () => {
                        if (!stegoInput.trim()) return;
                        setDecodingStego(true);
                        try {
                          const res = await api.decodeExportWatermark(stegoInput);
                          setStegoResult(res);
                          message.success('隐写水印解析成功');
                        } catch (err) {
                          showErrorModal({ key: 'audit-stego-decode', title: '隐写水印解码失败', error: err });
                        } finally {
                          setDecodingStego(false);
                        }
                      }}
                    >
                      解码导出隐写水印
                    </Button>
                    {stegoResult && (
                      <Alert
                        type={stegoResult.decoded.verified ? 'success' : 'warning'}
                        showIcon
                        message={
                          stegoResult.decoded.verified
                            ? `HMAC 验签通过 (${stegoResult.decoded.method}) · 导出人 ${stegoResult.decoded.payload.n}`
                            : '已解码载荷，但签名核验未通过'
                        }
                        description={`导出任务: ${stegoResult.decoded.payload.e} · 来源 IP: ${stegoResult.decoded.payload.i || '-'} · 环境: ${stegoResult.decoded.payload.v || '-'} · 时间: ${new Date(stegoResult.decoded.payload.t).toLocaleString()}`}
                      />
                    )}
                  </Space>
                </Card>
              </Space>
            )
          },
          {
            key: 'ueba',
            label: t('audit.tabUeba'),
            children: <UebaAlertsTab />
          },
          {
            key: 'compliance',
            label: t('audit.tabCompliance'),
            children: <ComplianceReportTab />
          }
        ]}
      />

      <Drawer
        title="审计事件载荷详情"
        width={560}
        open={Boolean(detailLog)}
        onClose={() => setDetailLog(null)}
      >
        {detailLog && (
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            {(detailLog.chainSeq ?? 0) > 0 && (
              <Alert
                type="info"
                showIcon
                message={`防篡改哈希链索引 #${detailLog.chainSeq}`}
                description={
                  <div className="qs-mono" style={{ fontSize: 11.5, wordBreak: 'break-all' }}>
                    <div>PrevHash: {detailLog.prevHash || '-'}</div>
                    <div>RowHash: {detailLog.rowHash || '-'}</div>
                  </div>
                }
              />
            )}
            <div style={{ height: 420 }}>
              <CodeMirrorEditor value={JSON.stringify(detailLog, null, 2)} language="json" readOnly />
            </div>
          </Space>
        )}
      </Drawer>

      <Modal
        title={
          replayItem
            ? `SSH 会话录像回放 · ${replayItem.rec.assetName || replayItem.rec.assetId} (${replayItem.rec.username})`
            : ''
        }
        width={880}
        open={Boolean(replayItem)}
        onCancel={() => setReplayItem(null)}
        footer={null}
        destroyOnHidden
      >
        {replayItem && <AsciinemaPlayer castText={replayItem.cast} />}
      </Modal>
    </div>
  );
};
