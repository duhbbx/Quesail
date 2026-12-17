import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Input,
  Segmented,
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
  CodeOutlined,
  LineChartOutlined,
  PlayCircleOutlined,
  ReloadOutlined,
  SendOutlined,
  TableOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, InfraInspectResponse, QueryResultResponse } from '../../types/api';
import { canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { SplitPane } from './SplitPane';

interface TimeSeriesWorkbenchTabViewProps {
  initialAssetId?: string;
  initialDatabase?: string;
  assets: AssetItem[];
  onSubmitTicket: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

type TsSubEngine = 'prometheus' | 'influx' | 'tdengine';

interface TsPoint {
  ts: number;
  val: number;
}

interface TsSeries {
  name: string;
  points: TsPoint[];
  min: number;
  max: number;
  avg: number;
  latest: number;
}

function detectTsEngine(driverKey?: string): TsSubEngine {
  const d = (driverKey || '').toLowerCase();
  if (d.includes('prometheus')) return 'prometheus';
  if (d.includes('influx')) return 'influx';
  return 'tdengine';
}

function parseRangeSeconds(rangeKey: string): number {
  switch (rangeKey) {
    case '15m':
      return 15 * 60;
    case '1h':
      return 3600;
    case '6h':
      return 6 * 3600;
    case '24h':
      return 24 * 3600;
    case '7d':
      return 7 * 24 * 3600;
    default:
      return 3600;
  }
}

function computeStats(name: string, rawPts: TsPoint[]): TsSeries | null {
  const pts = rawPts.filter((p) => Number.isFinite(p.ts) && Number.isFinite(p.val)).sort((a, b) => a.ts - b.ts);
  if (pts.length === 0) return null;
  let min = pts[0].val;
  let max = pts[0].val;
  let sum = 0;
  for (const p of pts) {
    if (p.val < min) min = p.val;
    if (p.val > max) max = p.val;
    sum += p.val;
  }
  return {
    name,
    points: pts,
    min,
    max,
    avg: sum / pts.length,
    latest: pts[pts.length - 1].val
  };
}

function parseTimeSeriesData(
  engine: TsSubEngine,
  rawHttpText: string,
  sqlRes: QueryResultResponse | null
): { series: TsSeries[]; rows: Array<Record<string, unknown>> } {
  const rows: Array<Record<string, unknown>> = [];
  const series: TsSeries[] = [];

  if (engine === 'prometheus' && rawHttpText.trim()) {
    try {
      const parsed = JSON.parse(rawHttpText) as Record<string, unknown>;
      const dataObj = (parsed.data || {}) as Record<string, unknown>;
      const resArr = Array.isArray(dataObj.result) ? (dataObj.result as Array<Record<string, unknown>>) : [];
      resArr.forEach((item, idx) => {
        const metricObj = (item.metric || {}) as Record<string, unknown>;
        const labelStr = Object.entries(metricObj)
          .filter(([k]) => k !== '__name__')
          .map(([k, v]) => `${k}=${String(v)}`)
          .join(', ');
        const sName = `${String(metricObj.__name__ || `series_${idx + 1}`)}${labelStr ? `{${labelStr}}` : ''}`;
        const pts: TsPoint[] = [];
        if (Array.isArray(item.values)) {
          for (const pair of item.values) {
            if (Array.isArray(pair) && pair.length >= 2) {
              const t = Number(pair[0]) * 1000;
              const v = Number(pair[1]);
              pts.push({ ts: t, val: v });
              rows.push({
                __rowIndex: rows.length,
                series: sName,
                timestamp: new Date(t).toISOString(),
                value: v
              });
            }
          }
        } else if (Array.isArray(item.value) && item.value.length >= 2) {
          const t = Number(item.value[0]) * 1000;
          const v = Number(item.value[1]);
          pts.push({ ts: t, val: v });
          rows.push({
            __rowIndex: rows.length,
            series: sName,
            timestamp: new Date(t).toISOString(),
            value: v
          });
        }
        const computed = computeStats(sName, pts);
        if (computed) series.push(computed);
      });
    } catch {
      // ignore parse fallback
    }
    return { series: series.slice(0, 8), rows };
  }

  if (engine === 'influx' && rawHttpText.trim()) {
    const trimmed = rawHttpText.trim();
    if (trimmed.startsWith('{')) {
      try {
        const parsed = JSON.parse(trimmed) as Record<string, unknown>;
        const results = Array.isArray(parsed.results) ? (parsed.results as Array<Record<string, unknown>>) : [];
        for (const r of results) {
          const sList = Array.isArray(r.series) ? (r.series as Array<Record<string, unknown>>) : [];
          for (const s of sList) {
            const cols = Array.isArray(s.columns) ? (s.columns as string[]) : [];
            const vals = Array.isArray(s.values) ? (s.values as unknown[][]) : [];
            const sName = String(s.name || 'influx_series');
            const pts: TsPoint[] = [];
            vals.forEach((vRow) => {
              const rec: Record<string, unknown> = { __rowIndex: rows.length, measurement: sName };
              cols.forEach((col, i) => {
                rec[col] = vRow[i];
              });
              rows.push(rec);
              const t = Date.parse(String(vRow[0] ?? ''));
              const valNum = Number(vRow[1]);
              if (Number.isFinite(t) && Number.isFinite(valNum)) {
                pts.push({ ts: t, val: valNum });
              }
            });
            const computed = computeStats(sName, pts);
            if (computed) series.push(computed);
          }
        }
      } catch {
        // ignore
      }
    } else {
      // Influx v2 CSV response
      const lines = trimmed.split(/\r?\n/).filter((l) => l && !l.startsWith('#'));
      if (lines.length >= 2) {
        const headers = lines[0].split(',');
        const timeIdx = headers.indexOf('_time');
        const valIdx = headers.indexOf('_value');
        const fieldIdx = headers.indexOf('_field');
        const byField = new Map<string, TsPoint[]>();
        for (let i = 1; i < lines.length; i++) {
          const parts = lines[i].split(',');
          const rec: Record<string, unknown> = { __rowIndex: rows.length };
          headers.forEach((h, hi) => {
            rec[h || `col_${hi}`] = parts[hi] ?? '';
          });
          rows.push(rec);
          if (timeIdx >= 0 && valIdx >= 0) {
            const t = Date.parse(parts[timeIdx] || '');
            const v = Number(parts[valIdx]);
            const fName = (fieldIdx >= 0 ? parts[fieldIdx] : '') || 'value';
            if (Number.isFinite(t) && Number.isFinite(v)) {
              const arr = byField.get(fName) || [];
              arr.push({ ts: t, val: v });
              byField.set(fName, arr);
            }
          }
        }
        byField.forEach((pts, name) => {
          const computed = computeStats(name, pts);
          if (computed) series.push(computed);
        });
      }
    }
    return { series: series.slice(0, 8), rows };
  }

  // TDengine or SQL fallback result
  if (sqlRes && Array.isArray(sqlRes.rows)) {
    const cols = sqlRes.columns || [];
    const byCol = new Map<string, TsPoint[]>();
    sqlRes.rows.forEach((r, rIdx) => {
      const rec: Record<string, unknown> = { __rowIndex: rIdx };
      cols.forEach((col, cIdx) => {
        rec[col] = r[cIdx];
      });
      rows.push(rec);

      if (cols.length >= 2) {
        const tRaw = r[0];
        const tsNum = typeof tRaw === 'number' ? tRaw : Date.parse(String(tRaw ?? ''));
        const effectiveTs = Number.isFinite(tsNum) ? tsNum : rIdx;
        for (let cIdx = 1; cIdx < cols.length; cIdx++) {
          const vNum = Number(r[cIdx]);
          if (Number.isFinite(vNum)) {
            const arr = byCol.get(cols[cIdx]) || [];
            arr.push({ ts: effectiveTs, val: vNum });
            byCol.set(cols[cIdx], arr);
          }
        }
      }
    });
    byCol.forEach((pts, name) => {
      const computed = computeStats(name, pts);
      if (computed) series.push(computed);
    });
  }
  return { series: series.slice(0, 8), rows };
}

function isTsWriteQuery(engine: TsSubEngine, q: string): boolean {
  if (engine === 'prometheus') return false;
  const up = q.trim().toUpperCase();
  return /^(INSERT|CREATE|DROP|ALTER|DELETE|UPDATE)\b/.test(up);
}

export const TimeSeriesWorkbenchTabView: React.FC<TimeSeriesWorkbenchTabViewProps> = ({
  initialAssetId,
  initialDatabase,
  assets,
  onSubmitTicket
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;
  const ed = themeSpec.editor;

  const tsAssets = useMemo(
    () => assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'timeseries'),
    [assets]
  );
  const candidateAssets = tsAssets.length > 0 ? tsAssets : assets;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(
    initialAssetId || candidateAssets[0]?.id || ''
  );
  useEffect(() => {
    if (initialAssetId) setSelectedAssetId(initialAssetId);
  }, [initialAssetId]);

  const targetAsset = useMemo(
    () => candidateAssets.find((a) => a.id === selectedAssetId) || candidateAssets[0] || null,
    [candidateAssets, selectedAssetId]
  );
  const engine = detectTsEngine(targetAsset?.driverKey);

  const [dbBucket, setDbBucket] = useState(initialDatabase || targetAsset?.dbName || '');
  useEffect(() => {
    setDbBucket(initialDatabase || targetAsset?.dbName || '');
  }, [initialDatabase, targetAsset?.id, targetAsset?.dbName]);

  const canDirectWrite = useMemo(
    () => canWriteAssetDirectly(targetAsset, hasCapability('query:write_direct'), dbBucket),
    [targetAsset, hasCapability, dbBucket]
  );

  const [timeRange, setTimeRange] = useState<'15m' | '1h' | '6h' | '24h' | '7d'>('1h');
  const [step, setStep] = useState('60s');
  const [queryText, setQueryText] = useState('up');
  const [overview, setOverview] = useState<InfraInspectResponse | null>(null);
  const [rawResp, setRawResp] = useState('');
  const [sqlRes, setSqlRes] = useState<QueryResultResponse | null>(null);
  const [loading, setLoading] = useState(false);

  const loadMeta = useCallback(async () => {
    if (!targetAsset) return;
    if (engine === 'tdengine') return;
    try {
      const res = await api.infraInspect(targetAsset.id, { action: 'overview' });
      setOverview(res);
    } catch {
      // non-fatal metadata probe
    }
  }, [targetAsset, engine]);

  useEffect(() => {
    setRawResp('');
    setSqlRes(null);
    setOverview(null);
    if (engine === 'prometheus') setQueryText('up');
    else if (engine === 'influx') setQueryText('SHOW MEASUREMENTS');
    else setQueryText('SHOW DATABASES;');
    void loadMeta();
  }, [targetAsset?.id, engine, loadMeta]);

  const runTimeSeriesQuery = useCallback(
    async (overrideQ?: string) => {
      if (!targetAsset) return;
      const q = (overrideQ ?? queryText).trim();
      if (!q) return;

      if (isTsWriteQuery(engine, q) && !canDirectWrite) {
        onSubmitTicket(
          q,
          `${engine.toUpperCase()} 变更工单 (${targetAsset.assetName})`,
          targetAsset.id,
          dbBucket
        );
        return;
      }

      setLoading(true);
      try {
        if (engine === 'prometheus') {
          const now = Math.floor(Date.now() / 1000);
          const start = now - parseRangeSeconds(timeRange);
          const res = await api.infraInspect(targetAsset.id, {
            action: 'query_range',
            query: q,
            start: String(start),
            end: String(now),
            step
          });
          const raw = res.raw || '';
          try {
            setRawResp(JSON.stringify(JSON.parse(raw), null, 2));
          } catch {
            setRawResp(raw);
          }
          setSqlRes(null);
        } else if (engine === 'influx') {
          const res = await api.infraInspect(targetAsset.id, {
            action: 'query',
            index: dbBucket,
            query: q
          });
          const raw = res.raw || '';
          try {
            setRawResp(JSON.stringify(JSON.parse(raw), null, 2));
          } catch {
            setRawResp(raw);
          }
          setSqlRes(null);
        } else {
          const res = await api.runWorkbenchQuery(targetAsset.id, {
            database: dbBucket || targetAsset.dbName || '',
            sql: q,
            maxRows: 1000
          });
          if (res.error) throw new Error(res.error);
          setSqlRes(res);
          setRawResp(JSON.stringify(res, null, 2));
        }
        message.success('时序查询完成');
      } catch (err) {
        showErrorModal({
          key: `ts-query:${targetAsset.id}`,
          title: `${targetAsset.assetName} 时序查询执行失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoading(false);
      }
    },
    [targetAsset, engine, queryText, timeRange, step, dbBucket, canDirectWrite, onSubmitTicket]
  );

  const parsed = useMemo(
    () => parseTimeSeriesData(engine, rawResp, sqlRes),
    [engine, rawResp, sqlRes]
  );

  const seriesPalette = useMemo(
    () => [c.accent, c.success, c.warning, ed.keyword, ed.stringLiteral, ed.functionName, ed.number, c.danger],
    [c, ed]
  );

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无 Prometheus / InfluxDB / TDengine 时序数据源" />
      </div>
    );
  }

  const metricHints = Array.isArray(overview?.items) ? (overview.items as unknown[]) : [];
  const isWrite = isTsWriteQuery(engine, queryText);

  // Compute SVG chart bounds
  const allPts = parsed.series.flatMap((s) => s.points);
  const minTs = allPts.length > 0 ? Math.min(...allPts.map((p) => p.ts)) : 0;
  const maxTs = allPts.length > 0 ? Math.max(...allPts.map((p) => p.ts)) : 1;
  const minVal = allPts.length > 0 ? Math.min(...allPts.map((p) => p.val)) : 0;
  const maxVal = allPts.length > 0 ? Math.max(...allPts.map((p) => p.val)) : 1;
  const tsSpan = Math.max(1, maxTs - minTs);
  const valSpan = Math.max(1e-6, maxVal - minVal);
  const chartW = 760;
  const chartH = 230;
  const padL = 56;
  const padR = 16;
  const padT = 16;
  const padB = 28;
  const plotW = chartW - padL - padR;
  const plotH = chartH - padT - padB;

  const formatNum = (n: number) => (Math.abs(n) >= 1000 ? n.toFixed(1) : Number(n.toFixed(3)).toString());

  return (
    <ProdWatermarkGuard asset={targetAsset}>
      <div className="qs-flat-pane">
        <div
          style={{
            padding: '6px 10px',
            background: c.bgPanelHeader,
            borderBottom: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            justifyContent: 'space-between',
            alignItems: 'center',
            flexWrap: 'wrap',
            gap: 8,
            flexShrink: 0
          }}
        >
          <Space wrap size={8}>
            <LineChartOutlined style={{ color: c.accent }} />
            <Select
              size="small"
              style={{ width: 240 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Tag color="blue" style={{ margin: 0 }}>
              {engine.toUpperCase()}
            </Tag>
            {engine !== 'prometheus' && (
              <Input
                size="small"
                addonBefore={engine === 'influx' ? 'Bucket / DB' : 'DB'}
                value={dbBucket}
                onChange={(e) => setDbBucket(e.target.value)}
                style={{ width: 180 }}
              />
            )}
            {engine === 'prometheus' && (
              <>
                <Segmented
                  size="small"
                  value={timeRange}
                  onChange={(v) => setTimeRange(v as typeof timeRange)}
                  options={['15m', '1h', '6h', '24h', '7d']}
                />
                <Select
                  size="small"
                  style={{ width: 84 }}
                  value={step}
                  onChange={setStep}
                  options={['15s', '30s', '60s', '5m', '15m', '1h'].map((s) => ({ value: s, label: s }))}
                />
              </>
            )}
          </Space>

          <Space wrap size={6}>
            {metricHints.length > 0 && engine === 'prometheus' && (
              <Select
                showSearch
                size="small"
                placeholder="选择指标名"
                style={{ width: 190 }}
                onChange={(m: string) => setQueryText(m)}
                options={metricHints.slice(0, 120).map((m) => ({ value: String(m), label: String(m) }))}
              />
            )}
            {engine === 'tdengine' && (
              <Button
                size="small"
                icon={<ReloadOutlined />}
                onClick={() => void runTimeSeriesQuery('SHOW STABLES;')}
              >
                超级表
              </Button>
            )}
            <Button
              size="small"
              type="primary"
              icon={isWrite && !canDirectWrite ? <SendOutlined /> : <PlayCircleOutlined />}
              loading={loading}
              onClick={() => void runTimeSeriesQuery()}
            >
              {isWrite && !canDirectWrite ? '转工单审批' : '执行查询'}
            </Button>
          </Space>
        </div>

        <SplitPane
          direction="vertical"
          defaultRatio={0.26}
          minFirstPx={110}
          minSecondPx={260}
          first={
            <div style={{ height: '100%', display: 'flex', flexDirection: 'column' }}>
              <CodeMirrorEditor
                value={queryText}
                onChange={setQueryText}
                language={engine === 'prometheus' ? 'text' : 'sql'}
              />
            </div>
          }
          second={
            <Tabs
              className="qs-workbench-tabs qs-workbench-tabs--inner"
              size="small"
              style={{ height: '100%' }}
              items={[
                {
                  key: 'chart',
                  label: (
                    <span>
                      <LineChartOutlined /> 时序折线图 ({parsed.series.length} 条序列)
                    </span>
                  ),
                  children: (
                    <div style={{ display: 'flex', flexDirection: 'column', gap: 10, padding: 8, overflow: 'auto', height: '100%' }}>
                      {parsed.series.length === 0 ? (
                        <Alert
                          type="info"
                          showIcon
                          message={
                            rawResp || sqlRes
                              ? '当前结果集未包含时间+数值序列，请切换「数据表格」查看明细'
                              : '点击「执行查询」渲染时序折线图'
                          }
                        />
                      ) : (
                        <>
                          <div
                            style={{
                              border: `1px solid ${c.borderSubtle}`,
                              borderRadius: 6,
                              background: c.bgCanvas,
                              padding: 8
                            }}
                          >
                            <svg viewBox={`0 0 ${chartW} ${chartH}`} style={{ width: '100%', height: 240 }}>
                              {[0, 0.25, 0.5, 0.75, 1].map((ratio) => {
                                const y = padT + plotH * ratio;
                                const labelVal = maxVal - valSpan * ratio;
                                return (
                                  <g key={ratio}>
                                    <line
                                      x1={padL}
                                      y1={y}
                                      x2={chartW - padR}
                                      y2={y}
                                      stroke={c.borderSubtle}
                                      strokeDasharray="3 3"
                                    />
                                    <text
                                      x={padL - 6}
                                      y={y + 3}
                                      textAnchor="end"
                                      fontSize={10}
                                      fill={c.textSecondary}
                                    >
                                      {formatNum(labelVal)}
                                    </text>
                                  </g>
                                );
                              })}
                              {parsed.series.map((s, idx) => {
                                const stroke = seriesPalette[idx % seriesPalette.length];
                                const ptsStr = s.points
                                  .map((pt) => {
                                    const x = padL + ((pt.ts - minTs) / tsSpan) * plotW;
                                    const y = padT + plotH - ((pt.val - minVal) / valSpan) * plotH;
                                    return `${x.toFixed(1)},${y.toFixed(1)}`;
                                  })
                                  .join(' ');
                                return (
                                  <polyline
                                    key={s.name}
                                    fill="none"
                                    stroke={stroke}
                                    strokeWidth={2}
                                    points={ptsStr}
                                  />
                                );
                              })}
                              <text x={padL} y={chartH - 8} fontSize={10} fill={c.textMuted}>
                                {new Date(minTs).toLocaleTimeString()}
                              </text>
                              <text x={chartW - padR} y={chartH - 8} textAnchor="end" fontSize={10} fill={c.textMuted}>
                                {new Date(maxTs).toLocaleTimeString()}
                              </text>
                            </svg>
                          </div>

                          <Space wrap size={10}>
                            {parsed.series.map((s, idx) => (
                              <Card key={s.name} size="small" style={{ minWidth: 220 }}>
                                <Space direction="vertical" size={2}>
                                  <Space size={6}>
                                    <Tag color="blue" style={{ margin: 0 }}>
                                      #{idx + 1}
                                    </Tag>
                                    <Typography.Text strong style={{ fontSize: 12 }}>
                                      {s.name}
                                    </Typography.Text>
                                  </Space>
                                  <Space size={12}>
                                    <Statistic title="最新" value={formatNum(s.latest)} valueStyle={{ fontSize: 13 }} />
                                    <Statistic title="最小" value={formatNum(s.min)} valueStyle={{ fontSize: 13 }} />
                                    <Statistic title="最大" value={formatNum(s.max)} valueStyle={{ fontSize: 13 }} />
                                    <Statistic title="均值" value={formatNum(s.avg)} valueStyle={{ fontSize: 13 }} />
                                  </Space>
                                </Space>
                              </Card>
                            ))}
                          </Space>
                        </>
                      )}
                    </div>
                  )
                },
                {
                  key: 'table',
                  label: (
                    <span>
                      <TableOutlined /> 数据表格 ({parsed.rows.length})
                    </span>
                  ),
                  children: (
                    <div style={{ padding: 8, overflow: 'auto', height: '100%' }}>
                      <Table
                        size="small"
                        pagination={{ pageSize: 25, size: 'small' }}
                        rowKey={(r) => String(r.__rowIndex)}
                        dataSource={parsed.rows}
                        scroll={{ x: 'max-content' }}
                        columns={
                          parsed.rows[0]
                            ? Object.keys(parsed.rows[0])
                                .filter((k) => k !== '__rowIndex')
                                .map((col) => ({
                                  title: col,
                                  dataIndex: col,
                                  ellipsis: true,
                                  render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                                }))
                            : []
                        }
                      />
                    </div>
                  )
                },
                {
                  key: 'raw',
                  label: (
                    <span>
                      <CodeOutlined /> 原始响应
                    </span>
                  ),
                  children: (
                    <div style={{ padding: 8, height: '100%', display: 'flex', flexDirection: 'column' }}>
                      <CodeMirrorEditor
                        value={rawResp || '// 暂无响应数据'}
                        language={rawResp.trim().startsWith('{') ? 'json' : 'text'}
                        readOnly
                      />
                    </div>
                  )
                }
              ]}
            />
          }
        />
      </div>
    </ProdWatermarkGuard>
  );
};
