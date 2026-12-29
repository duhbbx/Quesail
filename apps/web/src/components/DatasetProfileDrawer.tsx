import React, { useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Drawer,
  Empty,
  Input,
  Radio,
  Space,
  Spin,
  Table,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import {
  BarChartOutlined,
  CopyOutlined,
  DiffOutlined,
  DownloadOutlined,
  FilterOutlined,
  PushpinOutlined,
  ReloadOutlined,
  WarningOutlined
} from '@ant-design/icons';
import type { ColumnsType } from 'antd/es/table';
import type { QueryResultResponse } from '../types/api';
import {
  profileApi,
  type ColumnProfileDTO,
  type DatasetProfileDiffDTO,
  type DatasetProfileReportDTO,
  type ProfileRequestPayload
} from '../api/profileClient';
import { buildLocalProfileDiffMarkdown } from '../utils/sqlLiveTemplates';

interface DatasetProfileDrawerProps {
  open: boolean;
  result: QueryResultResponse | null;
  title?: string;
  onClose: () => void;
  onFilterByValue?: (columnName: string, value: string) => void;
}

type QualityFilter = 'all' | 'alerts' | 'high_null' | 'outliers' | 'numeric';

function downloadTextFile(filename: string, content: string, mime: string) {
  const blob = new Blob([content], { type: mime });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
  URL.revokeObjectURL(url);
}

const FillRateBar: React.FC<{ col: ColumnProfileDTO }> = ({ col }) => {
  const total = Math.max(col.totalRows, 1);
  const validPct = Math.round((col.validNonEmptyCount / total) * 1000) / 10;
  const emptyPct = Math.round(((col.emptyStringCount + col.whitespaceOnlyCount) / total) * 1000) / 10;
  const nullPct = Math.round((col.nullCount / total) * 1000) / 10;
  return (
    <Tooltip title={`有效 ${validPct}% · 空串/空白 ${emptyPct}% · NULL ${nullPct}%`}>
      <div style={{ display: 'flex', alignItems: 'center', gap: 6, minWidth: 110 }}>
        <div
          style={{
            flex: 1,
            height: 8,
            borderRadius: 4,
            overflow: 'hidden',
            display: 'flex',
            background: 'var(--qs-borderSubtle)'
          }}
        >
          <div style={{ width: `${validPct}%`, background: 'var(--qs-accent)' }} />
          <div style={{ width: `${emptyPct}%`, background: '#faad14' }} />
          <div style={{ width: `${nullPct}%`, background: '#ff4d4f' }} />
        </div>
        <span style={{ fontSize: 11, fontVariantNumeric: 'tabular-nums', width: 38, textAlign: 'right' }}>
          {col.fillRatePercent.toFixed(0)}%
        </span>
      </div>
    </Tooltip>
  );
};

export const DatasetProfileDrawer: React.FC<DatasetProfileDrawerProps> = ({
  open,
  result,
  title,
  onClose,
  onFilterByValue
}) => {
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [report, setReport] = useState<DatasetProfileReportDTO | null>(null);
  const [search, setSearch] = useState('');
  const [qualityFilter, setQualityFilter] = useState<QualityFilter>('all');
  const [selectedColName, setSelectedColName] = useState<string | null>(null);
  const [baselinePayload, setBaselinePayload] = useState<ProfileRequestPayload | null>(null);
  const [baselineReport, setBaselineReport] = useState<DatasetProfileReportDTO | null>(null);
  const [diffMode, setDiffMode] = useState(false);
  const [diffLoading, setDiffLoading] = useState(false);
  const [diffReport, setDiffReport] = useState<DatasetProfileDiffDTO | null>(null);
  const [diffFallbackMd, setDiffFallbackMd] = useState<string | null>(null);

  const pinCurrentAsBaseline = () => {
    if (!result || !report) return;
    setBaselinePayload({
      title: title || '基线样本',
      columns: result.columns,
      columnTypes: result.columnTypes || [],
      rows: result.rows,
      topLimit: 12,
      histogramBins: 12
    });
    setBaselineReport(report);
    setDiffReport(null);
    setDiffFallbackMd(null);
    message.success(`已固定「${report.title}」为漂移对比基线`);
  };

  const runDriftDiff = async () => {
    if (!baselinePayload || !baselineReport || !result || !report) return;
    setDiffMode(true);
    setDiffLoading(true);
    setDiffFallbackMd(null);
    try {
      const right: ProfileRequestPayload = {
        title: title || '当前样本',
        columns: result.columns,
        columnTypes: result.columnTypes || [],
        rows: result.rows,
        topLimit: 12,
        histogramBins: 12
      };
      const diff = await profileApi.diffProfiles(baselinePayload, right);
      setDiffReport(diff);
    } catch {
      setDiffReport(null);
      setDiffFallbackMd(buildLocalProfileDiffMarkdown(baselineReport, report));
    } finally {
      setDiffLoading(false);
    }
  };

  const loadProfile = async () => {
    if (!result || result.columns.length === 0) return;
    setLoading(true);
    setError(null);
    try {
      const data = await profileApi.computeProfile({
        title: title || '查询结果画像',
        columns: result.columns,
        columnTypes: result.columnTypes || [],
        rows: result.rows,
        topLimit: 12,
        histogramBins: 12
      });
      setReport(data);
      if (data.columns.length > 0 && (!selectedColName || !data.columns.some((c) => c.columnName === selectedColName))) {
        setSelectedColName(data.columns[0].columnName);
      }
    } catch (e) {
      setError(e instanceof Error ? e.message : '数据画像计算失败');
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    if (open && result && result.columns.length > 0) {
      void loadProfile();
    }
  }, [open, result]);

  const filteredColumns = useMemo(() => {
    if (!report) return [];
    const q = search.trim().toLowerCase();
    return report.columns.filter((c) => {
      if (q && !c.columnName.toLowerCase().includes(q) && !c.inferredKind.toLowerCase().includes(q)) {
        return false;
      }
      if (qualityFilter === 'alerts') return c.hasQualityWarning;
      if (qualityFilter === 'high_null') return c.nullRatePercent >= 50 || c.inferredKind === 'all_null';
      if (qualityFilter === 'outliers') return c.lowOutlierCount + c.highOutlierCount > 0;
      if (qualityFilter === 'numeric') return c.hasNumeric;
      return true;
    });
  }, [report, search, qualityFilter]);

  const activeCol = useMemo(() => {
    if (!report || !selectedColName) return null;
    return report.columns.find((c) => c.columnName === selectedColName) || null;
  }, [report, selectedColName]);

  const tableColumns: ColumnsType<ColumnProfileDTO> = [
    {
      title: '列名',
      dataIndex: 'columnName',
      key: 'columnName',
      width: 160,
      sorter: (a, b) => a.columnName.localeCompare(b.columnName),
      render: (name: string, rec) => (
        <Space size={4}>
          <Typography.Text strong={rec.columnName === selectedColName} className="qs-mono" style={{ fontSize: 12 }}>
            {name}
          </Typography.Text>
          {rec.maxSeverity === 'critical' && <Tag color="red" style={{ margin: 0, fontSize: 10 }}>严重</Tag>}
          {rec.maxSeverity === 'warning' && <Tag color="orange" style={{ margin: 0, fontSize: 10 }}>告警</Tag>}
        </Space>
      )
    },
    {
      title: '类型',
      dataIndex: 'inferredKind',
      key: 'inferredKind',
      width: 82,
      render: (kind: string) => <Tag style={{ margin: 0 }}>{kind}</Tag>
    },
    {
      title: '完整率',
      dataIndex: 'fillRatePercent',
      key: 'fillRatePercent',
      width: 136,
      sorter: (a, b) => a.fillRatePercent - b.fillRatePercent,
      render: (_, rec) => <FillRateBar col={rec} />
    },
    {
      title: '唯一值',
      dataIndex: 'distinctCount',
      key: 'distinctCount',
      width: 86,
      align: 'right',
      sorter: (a, b) => a.distinctCount - b.distinctCount,
      render: (v: number, rec) => (
        <Tooltip title={`基数 ${rec.cardinalityPercent.toFixed(1)}% (${rec.cardinalityTag})`}>
          <span style={{ fontVariantNumeric: 'tabular-nums' }}>{v}</span>
        </Tooltip>
      )
    },
    {
      title: 'NULL%',
      dataIndex: 'nullRatePercent',
      key: 'nullRatePercent',
      width: 78,
      align: 'right',
      sorter: (a, b) => a.nullRatePercent - b.nullRatePercent,
      render: (v: number) => (
        <span style={{ color: v >= 50 ? '#ff4d4f' : undefined, fontVariantNumeric: 'tabular-nums' }}>
          {v.toFixed(1)}%
        </span>
      )
    },
    {
      title: '均值 / 范围',
      key: 'stats',
      width: 140,
      render: (_, rec) =>
        rec.hasNumeric ? (
          <Typography.Text type="secondary" style={{ fontSize: 11, fontVariantNumeric: 'tabular-nums' }}>
            {rec.mean.toFixed(2)} ({rec.minNum}~{rec.maxNum})
          </Typography.Text>
        ) : rec.hasTextLength ? (
          <Typography.Text type="secondary" style={{ fontSize: 11 }}>
            长度 {rec.minLength}~{rec.maxLength}
          </Typography.Text>
        ) : (
          <Typography.Text type="secondary">-</Typography.Text>
        )
    }
  ];

  const handleCopy = async (label: string, content: string) => {
    try {
      await navigator.clipboard.writeText(content);
      message.success(`已复制 ${label}`);
    } catch {
      message.warning('剪贴板不可用');
    }
  };

  const maxHistCount = activeCol ? Math.max(...activeCol.histogram.map((b) => b.count), 1) : 1;

  return (
    <Drawer
      title={
        <Space size={8}>
          <BarChartOutlined />
          <span>数据集画像</span>
          {report && (
            <Tag color="blue" style={{ margin: 0 }}>
              {report.sampledRows} 行 × {report.columnCount} 列
            </Tag>
          )}
        </Space>
      }
      open={open}
      onClose={onClose}
      width={780}
      extra={
        <Space size={6}>
          {report && (
            <Button size="small" icon={<PushpinOutlined />} onClick={pinCurrentAsBaseline}>
              设为漂移基线
            </Button>
          )}
          {report && baselineReport && (
            <Button
              size="small"
              type={diffMode ? 'primary' : 'default'}
              icon={<DiffOutlined />}
              loading={diffLoading}
              onClick={() => (diffMode ? setDiffMode(false) : void runDriftDiff())}
            >
              {diffMode ? '返回画像' : '漂移对比'}
            </Button>
          )}
          <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadProfile()} loading={loading}>
            刷新
          </Button>
          {report && (
            <>
              <Button size="small" icon={<CopyOutlined />} onClick={() => void handleCopy('Markdown', report.markdown)}>
                Markdown
              </Button>
              <Button
                size="small"
                icon={<DownloadOutlined />}
                onClick={() => downloadTextFile('profile.csv', report.csv, 'text/csv;charset=utf-8')}
              >
                CSV
              </Button>
              <Button
                size="small"
                icon={<DownloadOutlined />}
                onClick={() =>
                  downloadTextFile('profile.json', JSON.stringify(report, null, 2), 'application/json;charset=utf-8')
                }
              >
                JSON
              </Button>
            </>
          )}
        </Space>
      }
    >
      {loading && !report ? (
        <div style={{ display: 'flex', justifyContent: 'center', padding: 48 }}>
          <Spin tip="正在计算数据画像" />
        </div>
      ) : error ? (
        <Alert type="error" message="画像计算失败" description={error} showIcon />
      ) : !report ? (
        <Empty description="暂无可分析的数据" />
      ) : diffMode ? (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
          <Space wrap>
            <Tag color="blue">基线: {baselineReport?.title} ({baselineReport?.totalRows} 行)</Tag>
            <Tag color="cyan">当前: {report.title} ({report.totalRows} 行)</Tag>
            {diffReport && (
              <>
                <Tag color={diffReport.driftedCount > 0 ? 'orange' : 'success'}>漂移 {diffReport.driftedCount} 列</Tag>
                <Tag color="green">新增 {diffReport.addedCount} 列</Tag>
                <Tag color="red">移除 {diffReport.removedCount} 列</Tag>
              </>
            )}
            <Button
              size="small"
              icon={<DownloadOutlined />}
              onClick={() =>
                downloadTextFile('profile-drift.md', diffReport?.markdown || diffFallbackMd || '', 'text/markdown;charset=utf-8')
              }
            >
              导出对比 MD
            </Button>
          </Space>
          {diffLoading ? (
            <Spin tip="正在计算分布漂移" />
          ) : diffReport ? (
            <Table<DatasetProfileDiffDTO['columns'][number]>
              rowKey="columnName"
              size="small"
              pagination={{ pageSize: 12, size: 'small', hideOnSinglePage: true }}
              dataSource={diffReport.columns}
              columns={[
                { title: '列名', dataIndex: 'columnName', render: (n: string) => <span className="qs-mono">{n}</span> },
                {
                  title: '状态',
                  dataIndex: 'driftKind',
                  width: 90,
                  render: (k: string, r) => (
                    <Tag color={k === 'added' ? 'green' : k === 'removed' ? 'red' : r.significantDrift ? 'orange' : 'default'}>
                      {k === 'added' ? '新增' : k === 'removed' ? '移除' : r.significantDrift ? '显著漂移' : '稳定'}
                    </Tag>
                  )
                },
                { title: '填充率 Δ', dataIndex: 'fillRateDelta', width: 95, render: (v: number) => `${v >= 0 ? '+' : ''}${v.toFixed(1)}%` },
                { title: '基数 Δ', dataIndex: 'cardinalityDelta', width: 90, render: (v: number) => `${v >= 0 ? '+' : ''}${v.toFixed(1)}%` },
                { title: '均值 Δ', dataIndex: 'meanDeltaPercent', width: 90, render: (v: number, r) => (r.hasNumericMean ? `${v >= 0 ? '+' : ''}${v.toFixed(1)}%` : '-') },
                { title: '摘要', dataIndex: 'summary', ellipsis: true }
              ]}
            />
          ) : (
            <pre className="qs-mono" style={{ padding: 12, background: 'var(--qs-bgSubtle)', borderRadius: 6, overflow: 'auto', fontSize: 12 }}>
              {diffFallbackMd || '暂无漂移数据'}
            </pre>
          )}
        </div>
      ) : (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
          {/* KPI Strip */}
          <div style={{ display: 'grid', gridTemplateColumns: 'repeat(4, minmax(0, 1fr))', gap: 8 }}>
            {[
              { label: '采样行数', value: String(report.sampledRows), sub: report.truncated ? '已截断' : `共 ${report.totalRows} 行` },
              { label: '平均完整率', value: `${report.avgFillRatePercent.toFixed(1)}%`, sub: `${report.columnCount} 列` },
              { label: '质量告警列', value: String(report.alertColumnCount), sub: `高空值 ${report.highNullColumnCount}`, warn: report.alertColumnCount > 0 },
              { label: '离群值列', value: String(report.outlierColumnCount), sub: 'IQR 1.5x 检测', warn: report.outlierColumnCount > 0 }
            ].map((kpi) => (
              <div
                key={kpi.label}
                style={{
                  padding: '8px 12px',
                  borderRadius: 6,
                  border: '1px solid var(--qs-borderSubtle)',
                  background: 'var(--qs-bgSubtle)'
                }}
              >
                <Typography.Text type="secondary" style={{ fontSize: 11 }}>{kpi.label}</Typography.Text>
                <div
                  style={{
                    fontSize: 18,
                    fontWeight: 700,
                    fontVariantNumeric: 'tabular-nums',
                    color: kpi.warn ? '#fa8c16' : 'var(--qs-textPrimary)'
                  }}
                >
                  {kpi.value}
                </div>
                <Typography.Text type="secondary" style={{ fontSize: 11 }}>{kpi.sub}</Typography.Text>
              </div>
            ))}
          </div>

          {/* Search & Quality Filter Pills */}
          <div style={{ display: 'flex', flexWrap: 'wrap', gap: 8, alignItems: 'center', justifyContent: 'space-between' }}>
            <Input.Search
              allowClear
              placeholder="筛选列名或类型"
              value={search}
              onChange={(e) => setSearch(e.target.value)}
              style={{ width: 220 }}
              size="small"
            />
            <Radio.Group
              size="small"
              value={qualityFilter}
              onChange={(e) => setQualityFilter(e.target.value as QualityFilter)}
              optionType="button"
              buttonStyle="solid"
            >
              <Radio.Button value="all">全部 ({report.columns.length})</Radio.Button>
              <Radio.Button value="alerts">告警 ({report.alertColumnCount})</Radio.Button>
              <Radio.Button value="high_null">高空值 ({report.highNullColumnCount})</Radio.Button>
              <Radio.Button value="outliers">离群 ({report.outlierColumnCount})</Radio.Button>
              <Radio.Button value="numeric">数值</Radio.Button>
            </Radio.Group>
          </div>

          {/* Column Overview Table */}
          <Table<ColumnProfileDTO>
            rowKey="columnName"
            size="small"
            columns={tableColumns}
            dataSource={filteredColumns}
            pagination={{ pageSize: 8, size: 'small', hideOnSinglePage: true }}
            onRow={(rec) => ({
              onClick: () => setSelectedColName(rec.columnName),
              style: {
                cursor: 'pointer',
                background: rec.columnName === selectedColName ? 'var(--qs-accentSoft)' : undefined
              }
            })}
          />

          {/* Selected Column Detail */}
          {activeCol && (
            <div
              style={{
                border: '1px solid var(--qs-borderSubtle)',
                borderRadius: 6,
                padding: 12,
                background: 'var(--qs-bgSurface)'
              }}
            >
              <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', marginBottom: 8 }}>
                <Space size={6} wrap>
                  <Typography.Text strong className="qs-mono">{activeCol.columnName}</Typography.Text>
                  <Tag style={{ margin: 0 }}>{activeCol.inferredKind}</Tag>
                  <Tag color="blue" style={{ margin: 0 }}>{activeCol.cardinalityTag}</Tag>
                  {activeCol.qualityFlags.map((flag) => (
                    <Tooltip key={flag.code} title={flag.detail}>
                      <Tag
                        icon={<WarningOutlined />}
                        color={flag.severity === 'critical' ? 'red' : 'orange'}
                        style={{ margin: 0 }}
                      >
                        {flag.label}
                      </Tag>
                    </Tooltip>
                  ))}
                </Space>
              </div>

              {activeCol.hasNumeric && (
                <div style={{ marginBottom: 12 }}>
                  <div style={{ display: 'flex', flexWrap: 'wrap', gap: 12, fontSize: 11.5, marginBottom: 8 }}>
                    <span>Min: <b>{activeCol.minNum}</b></span>
                    <span>P05: <b>{activeCol.p05}</b></span>
                    <span>Q1: <b>{activeCol.q1}</b></span>
                    <span>P50: <b>{activeCol.median}</b></span>
                    <span>Q3: <b>{activeCol.q3}</b></span>
                    <span>P95: <b>{activeCol.p95}</b></span>
                    <span>Max: <b>{activeCol.maxNum}</b></span>
                    <span>均值: <b>{activeCol.mean}</b></span>
                    <span>标准差: <b>{activeCol.stdDev}</b></span>
                    <span>零值: <b>{activeCol.zeroCount}</b></span>
                    <span>负数: <b>{activeCol.negativeCount}</b></span>
                    <span>离群: <b>{activeCol.lowOutlierCount + activeCol.highOutlierCount}</b></span>
                  </div>
                  {activeCol.histogram.length > 0 && (
                    <div style={{ display: 'flex', alignItems: 'flex-end', gap: 4, height: 76, paddingTop: 6 }}>
                      {activeCol.histogram.map((bin, idx) => {
                        const pctH = Math.max(4, Math.round((bin.count / maxHistCount) * 64));
                        return (
                          <Tooltip
                            key={idx}
                            title={`${bin.label}: ${bin.count} 行 (${bin.percent.toFixed(1)}%)${bin.hasOutliers ? ' [含离群]' : ''}`}
                          >
                            <div
                              style={{
                                flex: 1,
                                height: pctH,
                                borderRadius: '3px 3px 0 0',
                                background: bin.hasOutliers ? '#fa8c16' : 'var(--qs-accent)',
                                opacity: bin.count > 0 ? 0.85 : 0.2
                              }}
                            />
                          </Tooltip>
                        );
                      })}
                    </div>
                  )}
                </div>
              )}

              {activeCol.topValues.length > 0 && (
                <div>
                  <Typography.Text type="secondary" style={{ fontSize: 11, display: 'block', marginBottom: 6 }}>
                    Top 取值分布{onFilterByValue ? '（点击取值筛选）' : ''}
                  </Typography.Text>
                  <div style={{ display: 'flex', flexDirection: 'column', gap: 5 }}>
                    {activeCol.topValues.map((tv) => (
                      <div key={tv.value} style={{ display: 'flex', alignItems: 'center', gap: 8, fontSize: 12 }}>
                        <Typography.Text
                          ellipsis
                          title={tv.value}
                          className="qs-mono"
                          style={{ width: 160, fontSize: 11.5 }}
                        >
                          {tv.value}
                        </Typography.Text>
                        <div style={{ flex: 1, height: 10, borderRadius: 3, background: 'var(--qs-bgSubtle)', overflow: 'hidden' }}>
                          <div
                            style={{
                              width: `${Math.min(100, tv.percent)}%`,
                              height: '100%',
                              background: 'var(--qs-accent)',
                              opacity: 0.78
                            }}
                          />
                        </div>
                        <span style={{ width: 88, textAlign: 'right', fontSize: 11, fontVariantNumeric: 'tabular-nums' }}>
                          {tv.count} ({tv.percent.toFixed(1)}%)
                        </span>
                        {onFilterByValue && (
                          <Button
                            size="small"
                            type="text"
                            icon={<FilterOutlined />}
                            onClick={() => onFilterByValue(activeCol.columnName, tv.value)}
                            title={`按 ${activeCol.columnName} = ${tv.value} 筛选`}
                          />
                        )}
                      </div>
                    ))}
                  </div>
                </div>
              )}
            </div>
          )}
        </div>
      )}
    </Drawer>
  );
};
