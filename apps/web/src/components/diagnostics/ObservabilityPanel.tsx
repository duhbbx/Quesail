import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Drawer,
  Input,
  Modal,
  Progress,
  Row,
  Space,
  Statistic,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CopyOutlined,
  DatabaseOutlined,
  EyeOutlined,
  FireOutlined,
  ReloadOutlined,
  RobotOutlined,
  SafetyCertificateOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  SlowSQLFingerprint,
  TableStorageStatItem,
  TableStorageStatsSummary
} from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

interface ObservabilityPanelProps {
  asset: AssetItem | null;
  onOpenTicket?: (sql: string, title: string) => void;
}

function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) return '0 B';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let val = bytes;
  let idx = 0;
  while (val >= 1024 && idx < units.length - 1) {
    val /= 1024;
    idx++;
  }
  return `${val >= 100 || idx === 0 ? val.toFixed(0) : val.toFixed(2)} ${units[idx]}`;
}

function buildMaintenanceSql(driverKey: string, item: TableStorageStatItem): string {
  const d = (driverKey || '').toLowerCase();
  const fullName = item.schema ? `${item.schema}.${item.table}` : item.table;
  if (d.includes('mysql') || d.includes('maria') || d.includes('tidb')) {
    return `OPTIMIZE TABLE ${fullName};`;
  }
  if (d.includes('sqlserver') || d.includes('mssql')) {
    return `ALTER INDEX ALL ON ${fullName} REBUILD;`;
  }
  return `VACUUM (VERBOSE, ANALYZE) ${fullName};`;
}

export const ObservabilityPanel: React.FC<ObservabilityPanelProps> = ({ asset, onOpenTicket }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [loadingFp, setLoadingFp] = useState(false);
  const [fpTotalTimeMs, setFpTotalTimeMs] = useState(0);
  const [fingerprints, setFingerprints] = useState<SlowSQLFingerprint[]>([]);
  const [fpSearch, setFpSearch] = useState('');
  const [sampleFp, setSampleFp] = useState<SlowSQLFingerprint | null>(null);

  const [loadingStorage, setLoadingStorage] = useState(false);
  const [storageSupported, setStorageSupported] = useState(true);
  const [storageNote, setStorageNote] = useState('');
  const [storageSummary, setStorageSummary] = useState<TableStorageStatsSummary>({
    totalTables: 0,
    totalBytes: 0,
    totalDataBytes: 0,
    totalIndexBytes: 0,
    highBloatCount: 0
  });
  const [storageItems, setStorageItems] = useState<TableStorageStatItem[]>([]);

  const [aiModal, setAiModal] = useState<{
    open: boolean;
    loading: boolean;
    title: string;
    reply: string;
    sql: string;
  }>({ open: false, loading: false, title: '', reply: '', sql: '' });

  const loadData = useCallback(async () => {
    if (!asset) return;
    setLoadingFp(true);
    setLoadingStorage(true);
    try {
      const [fpRes, stRes] = await Promise.allSettled([
        api.listSlowSqlFingerprints(asset.id, 100),
        api.getTableStorageStats(asset.id, { database: asset.dbName, limit: 30 })
      ]);
      if (fpRes.status === 'fulfilled') {
        setFingerprints(Array.isArray(fpRes.value.items) ? fpRes.value.items : []);
        setFpTotalTimeMs(fpRes.value.totalTimeMs || 0);
      }
      if (stRes.status === 'fulfilled') {
        setStorageSupported(stRes.value.supported);
        setStorageNote(stRes.value.note || '');
        setStorageSummary(stRes.value.summary);
        setStorageItems(Array.isArray(stRes.value.items) ? stRes.value.items : []);
      }
    } catch (err) {
      showErrorModal({ key: `obs-load:${asset.id}`, title: '加载实例可观测性指标失败', error: err, asset });
    } finally {
      setLoadingFp(false);
      setLoadingStorage(false);
    }
  }, [asset]);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  const filteredFingerprints = useMemo(() => {
    const q = fpSearch.trim().toLowerCase();
    if (!q) return fingerprints;
    return fingerprints.filter(
      (f) =>
        f.fingerprint.toLowerCase().includes(q) ||
        f.sampleSql.toLowerCase().includes(q) ||
        f.digest.toLowerCase().includes(q)
    );
  }, [fingerprints, fpSearch]);

  const topSharePct = useMemo(() => {
    if (fingerprints.length === 0) return 0;
    return fingerprints[0].totalTimePct || 0;
  }, [fingerprints]);

  const topChartItems = useMemo(() => storageItems.slice(0, 8), [storageItems]);
  const maxChartBytes = useMemo(
    () => Math.max(1, ...topChartItems.map((it) => it.totalBytes || it.dataBytes + it.indexBytes || 1)),
    [topChartItems]
  );

  const handleAskAiOptimize = async (fp: SlowSQLFingerprint) => {
    if (!asset) return;
    setAiModal({
      open: true,
      loading: true,
      title: `AI 索引与语句重写建议 (${fp.digest.slice(0, 8)})`,
      reply: '',
      sql: ''
    });
    try {
      const res = await api.aiChat({
        assetId: asset.id,
        database: asset.dbName,
        mode: 'optimize',
        currentSql: fp.sampleSql,
        prompt: `该慢 SQL 指纹已执行 ${fp.execCount} 次，平均耗时 ${fp.avgTimeMs} ms，扫描 ${fp.rowsExamined} 行，占总慢查耗时 ${fp.totalTimePct}%。请给出索引创建 DDL 或 SQL 重写建议。`
      });
      setAiModal((prev) => ({
        ...prev,
        loading: false,
        reply: res.reply,
        sql: res.suggestedSql || ''
      }));
    } catch (err) {
      setAiModal((prev) => ({ ...prev, loading: false }));
      showErrorModal({ key: 'ai-fp-opt', title: 'AI 慢 SQL 优化分析失败', error: err, asset });
    }
  };

  if (!asset) {
    return (
      <Card size="small">
        <Typography.Text type="secondary">请先在上方选择一个数据库实例。</Typography.Text>
      </Card>
    );
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      {/* Section 1: Slow SQL Fingerprint Aggregation */}
      <Card
        size="small"
        title={
          <Space size={8}>
            <FireOutlined style={{ color: c.warning }} />
            <span>慢 SQL 指纹归类聚合大盘 (Digest Top N)</span>
          </Space>
        }
        extra={
          <Space size={8}>
            <Input
              allowClear
              size="small"
              style={{ width: 240 }}
              placeholder="过滤指纹 SQL 或摘要 Hash"
              value={fpSearch}
              onChange={(e) => setFpSearch(e.target.value)}
            />
            <Button size="small" icon={<ReloadOutlined spin={loadingFp} />} onClick={() => void loadData()}>
              刷新指标
            </Button>
          </Space>
        }
      >
        <Row gutter={12} style={{ marginBottom: 12 }}>
          <Col span={8}>
            <Statistic title="归类指纹数" value={fingerprints.length} />
          </Col>
          <Col span={8}>
            <Statistic title="累计慢查总耗时 (ms)" value={Math.round(fpTotalTimeMs)} />
          </Col>
          <Col span={8}>
            <Statistic title="头号指纹耗时占比 (%)" value={topSharePct} suffix="%" />
          </Col>
        </Row>

        <Table
          rowKey="digest"
          size="small"
          loading={loadingFp}
          dataSource={filteredFingerprints}
          pagination={{ pageSize: 8 }}
          columns={[
            {
              title: '指纹 SQL 模板',
              dataIndex: 'fingerprint',
              render: (v: string, r) => (
                <Space direction="vertical" size={2} style={{ width: '100%' }}>
                  <span className="qs-mono" style={{ fontSize: 12 }}>
                    {v}
                  </span>
                  <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                    {r.optimizationHint}
                  </Typography.Text>
                </Space>
              )
            },
            {
              title: '耗时占比',
              dataIndex: 'totalTimePct',
              width: 150,
              render: (pct: number) => (
                <Progress
                  percent={Math.min(100, Math.round(pct * 10) / 10)}
                  size="small"
                  status={pct >= 40 ? 'exception' : 'active'}
                />
              )
            },
            { title: '次数', dataIndex: 'execCount', width: 75 },
            {
              title: '平均 (ms)',
              dataIndex: 'avgTimeMs',
              width: 95,
              render: (v: number) => <span className="qs-mono">{v}</span>
            },
            {
              title: '最大 (ms)',
              dataIndex: 'maxTimeMs',
              width: 95,
              render: (v: number) => <span className="qs-mono">{v}</span>
            },
            { title: '扫描行', dataIndex: 'rowsExamined', width: 90 },
            {
              title: '操作',
              width: 210,
              render: (_, r) => (
                <Space size={4}>
                  <Button size="small" icon={<EyeOutlined />} onClick={() => setSampleFp(r)}>
                    样本 SQL
                  </Button>
                  <Button size="small" type="primary" icon={<RobotOutlined />} onClick={() => void handleAskAiOptimize(r)}>
                    AI 索引建议
                  </Button>
                </Space>
              )
            }
          ]}
        />
      </Card>

      {/* Section 2: Table Size & Bloat Top N */}
      <Card
        size="small"
        title={
          <Space size={8}>
            <DatabaseOutlined style={{ color: c.accent }} />
            <span>大表体积与膨胀率分布 Top N</span>
          </Space>
        }
      >
        {!storageSupported ? (
          <Alert type="info" showIcon message={storageNote || '当前引擎暂不支持目录体积统计'} />
        ) : (
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            <Row gutter={12}>
              <Col span={6}>
                <Statistic title="统计表数" value={storageSummary.totalTables} />
              </Col>
              <Col span={6}>
                <Statistic title="总空间占用" value={formatBytes(storageSummary.totalBytes)} />
              </Col>
              <Col span={6}>
                <Statistic
                  title="数据 / 索引占比"
                  value={`${formatBytes(storageSummary.totalDataBytes)} / ${formatBytes(storageSummary.totalIndexBytes)}`}
                />
              </Col>
              <Col span={6}>
                <Statistic title="高膨胀风险表 (>=20%)" value={storageSummary.highBloatCount} />
              </Col>
            </Row>

            {topChartItems.length > 0 && (
              <div
                style={{
                  border: `1px solid ${c.borderSubtle}`,
                  borderRadius: 8,
                  padding: 12,
                  background: c.bgCanvas
                }}
              >
                <div style={{ display: 'flex', justifyContent: 'space-between', marginBottom: 8 }}>
                  <Typography.Text strong style={{ fontSize: 12.5 }}>
                    Top {topChartItems.length} 大表空间分布 (数据 vs 索引)
                  </Typography.Text>
                  <Space size={12}>
                    <Space size={4}>
                      <span style={{ display: 'inline-block', width: 10, height: 10, background: c.accent, borderRadius: 2 }} />
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>数据大小</Typography.Text>
                    </Space>
                    <Space size={4}>
                      <span style={{ display: 'inline-block', width: 10, height: 10, background: c.warning, borderRadius: 2 }} />
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>索引大小</Typography.Text>
                    </Space>
                  </Space>
                </div>
                <svg
                  width="100%"
                  height={topChartItems.length * 28 + 10}
                  viewBox={`0 0 760 ${topChartItems.length * 28 + 10}`}
                >
                  {topChartItems.map((it, idx) => {
                    const y = idx * 28 + 4;
                    const barAreaW = 420;
                    const dataW = Math.max(2, Math.round((it.dataBytes / maxChartBytes) * barAreaW));
                    const idxW = Math.max(0, Math.round((it.indexBytes / maxChartBytes) * barAreaW));
                    const label = `${it.schema ? `${it.schema}.` : ''}${it.table}`;
                    return (
                      <g key={`${label}-${idx}`} transform={`translate(0, ${y})`}>
                        <text x={0} y={15} fontSize={11.5} fill={c.textPrimary}>
                          {label.length > 24 ? `${label.slice(0, 22)}..` : label}
                        </text>
                        <rect x={210} y={4} width={barAreaW} height={14} rx={3} fill={c.bgSubtle} />
                        <rect x={210} y={4} width={dataW} height={14} rx={3} fill={c.accent} />
                        {idxW > 0 && (
                          <rect x={210 + dataW} y={4} width={idxW} height={14} rx={2} fill={c.warning} />
                        )}
                        <text x={642} y={15} fontSize={11.5} fill={c.textSecondary}>
                          {`${formatBytes(it.totalBytes)}${it.bloatPct >= 20 ? ` (${it.bloatPct}% 膨胀)` : ''}`}
                        </text>
                      </g>
                    );
                  })}
                </svg>
              </div>
            )}

            <Table
              rowKey={(r) => `${r.schema}.${r.table}`}
              size="small"
              loading={loadingStorage}
              dataSource={storageItems}
              pagination={{ pageSize: 10 }}
              columns={[
                {
                  title: '表名',
                  render: (_, r) => (
                    <span className="qs-mono">
                      {r.schema ? `${r.schema}.` : ''}
                      {r.table}
                    </span>
                  )
                },
                { title: '预估行数', dataIndex: 'rowEstimate', width: 105 },
                {
                  title: '数据体积',
                  dataIndex: 'dataBytes',
                  width: 105,
                  render: (v: number) => <span className="qs-mono">{formatBytes(v)}</span>
                },
                {
                  title: '索引体积',
                  dataIndex: 'indexBytes',
                  width: 105,
                  render: (v: number) => <span className="qs-mono">{formatBytes(v)}</span>
                },
                {
                  title: '总大小',
                  dataIndex: 'totalBytes',
                  width: 105,
                  render: (v: number) => <span className="qs-mono">{formatBytes(v)}</span>
                },
                {
                  title: '膨胀率 / 死元组',
                  width: 150,
                  render: (_, r) => (
                    <Space size={4}>
                      <Tag color={r.bloatPct >= 20 ? 'red' : r.bloatPct >= 10 ? 'orange' : 'green'}>
                        {r.bloatPct}%
                      </Tag>
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                        ({r.deadTuples})
                      </Typography.Text>
                    </Space>
                  )
                },
                {
                  title: '空间整理方案',
                  width: 210,
                  render: (_, r) => {
                    const maintSql = buildMaintenanceSql(asset.driverKey, r);
                    return (
                      <Space size={4}>
                        <Button
                          size="small"
                          icon={<CopyOutlined />}
                          onClick={async () => {
                            try {
                              await navigator.clipboard.writeText(maintSql);
                              message.success(`已复制整理语句：${maintSql}`);
                            } catch {
                              message.warning('剪贴板写入受限');
                            }
                          }}
                        >
                          复制整理语句
                        </Button>
                        {onOpenTicket && (
                          <Button
                            size="small"
                            icon={<SafetyCertificateOutlined />}
                            onClick={() => onOpenTicket(maintSql, `空间整理: ${r.schema ? `${r.schema}.` : ''}${r.table}`)}
                          >
                            转工单
                          </Button>
                        )}
                      </Space>
                    );
                  }
                }
              ]}
            />
          </Space>
        )}
      </Card>

      <Drawer
        title="慢 SQL 样本详情"
        width={640}
        open={Boolean(sampleFp)}
        onClose={() => setSampleFp(null)}
      >
        {sampleFp && (
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            <Alert type="info" showIcon message={`优化提示：${sampleFp.optimizationHint}`} />
            <div style={{ height: 220 }}>
              <CodeMirrorEditor value={sampleFp.sampleSql} language="sql" dialect={asset.driverKey} readOnly />
            </div>
            <Space>
              <Button
                icon={<CopyOutlined />}
                onClick={async () => {
                  try {
                    await navigator.clipboard.writeText(sampleFp.sampleSql);
                    message.success('已复制样本 SQL');
                  } catch {
                    message.warning('剪贴板写入受限');
                  }
                }}
              >
                复制样本 SQL
              </Button>
              <Button type="primary" icon={<RobotOutlined />} onClick={() => void handleAskAiOptimize(sampleFp)}>
                AI 生成索引建议
              </Button>
            </Space>
          </Space>
        )}
      </Drawer>

      <Modal
        title={aiModal.title}
        width={700}
        open={aiModal.open}
        onCancel={() => setAiModal((prev) => ({ ...prev, open: false }))}
        footer={[
          aiModal.sql && onOpenTicket ? (
            <Button
              key="ticket"
              icon={<SafetyCertificateOutlined />}
              onClick={() => {
                onOpenTicket(aiModal.sql, 'AI 慢查询索引优化变更');
                setAiModal((prev) => ({ ...prev, open: false }));
              }}
            >
              转变更工单
            </Button>
          ) : null,
          <Button key="close" type="primary" onClick={() => setAiModal((prev) => ({ ...prev, open: false }))}>
            关闭
          </Button>
        ].filter(Boolean)}
      >
        <Space direction="vertical" size={12} style={{ width: '100%' }}>
          {aiModal.loading ? (
            <Typography.Text type="secondary">正在结合实例表结构分析并生成优化 SQL</Typography.Text>
          ) : (
            <>
              <div style={{ whiteSpace: 'pre-wrap', lineHeight: 1.6 }}>{aiModal.reply}</div>
              {aiModal.sql && (
                <div style={{ height: 150 }}>
                  <CodeMirrorEditor value={aiModal.sql} language="sql" dialect={asset.driverKey} readOnly />
                </div>
              )}
            </>
          )}
        </Space>
      </Modal>
    </Space>
  );
};
