import React, { useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Drawer,
  Empty,
  Input,
  Segmented,
  Space,
  Statistic,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { ThunderboltOutlined, ExperimentOutlined } from '@ant-design/icons';
import {
  sqlKernelClient,
  type SqlKernelExplainDrift,
  type SqlKernelExplainFeedbackResponse,
  type SqlKernelPlanNode
} from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';

interface ExplainCalibrationPanelProps {
  open: boolean;
  onClose: () => void;
  asset: AssetItem | null;
  database?: string;
  schema?: string;
  sql: string;
}

type InputMode = 'paste' | 'live';

function planDeltaRows(before: SqlKernelPlanNode[] = [], after: SqlKernelPlanNode[] = []) {
  const map = new Map<string, { key: string; id: number; operator: string; object: string; beforeRows?: number; afterRows?: number; beforeCost?: number; afterCost?: number; calibrated: boolean }>();
  for (const n of before) {
    const k = `${n.id}:${n.operator}:${n.object}`;
    map.set(k, {
      key: k,
      id: n.id,
      operator: n.operator,
      object: n.object || '-',
      beforeRows: n.rows,
      beforeCost: n.cost,
      calibrated: n.calibrated
    });
  }
  for (const n of after) {
    const k = `${n.id}:${n.operator}:${n.object}`;
    const prev = map.get(k);
    if (prev) {
      prev.afterRows = n.rows;
      prev.afterCost = n.cost;
      prev.calibrated = prev.calibrated || n.calibrated;
    } else {
      map.set(k, {
        key: k,
        id: n.id,
        operator: n.operator,
        object: n.object || '-',
        afterRows: n.rows,
        afterCost: n.cost,
        calibrated: n.calibrated
      });
    }
  }
  return Array.from(map.values()).sort((a, b) => a.id - b.id);
}

export const ExplainCalibrationPanel: React.FC<ExplainCalibrationPanelProps> = ({
  open,
  onClose,
  asset,
  database,
  schema,
  sql
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [mode, setMode] = useState<InputMode>(asset ? 'live' : 'paste');
  const [explainText, setExplainText] = useState('');
  const [analyze, setAnalyze] = useState(true);
  const [loading, setLoading] = useState(false);
  const [result, setResult] = useState<SqlKernelExplainFeedbackResponse | null>(null);
  const [errorMsg, setErrorMsg] = useState<string | null>(null);

  const beforeCost = result?.beforeTotalCost ?? result?.beforeCost ?? 0;
  const afterCost = result?.afterTotalCost ?? result?.afterCost ?? 0;
  const diffRows = useMemo(
    () => planDeltaRows(result?.beforePlan, result?.afterPlan),
    [result?.beforePlan, result?.afterPlan]
  );

  const handleRun = async () => {
    setErrorMsg(null);
    const trimmedSql = sql.trim();
    if (mode === 'paste' && !explainText.trim()) {
      setErrorMsg('请先粘贴 EXPLAIN 或 EXPLAIN ANALYZE 文本');
      return;
    }
    if (mode === 'live' && (!asset || !trimmedSql)) {
      setErrorMsg('实时采样需要已选择的连接和只读 SELECT/WITH 语句');
      return;
    }
    setLoading(true);
    try {
      const resp = await sqlKernelClient.explainCalibrate({
        dialect: asset?.driverKey || 'postgresql',
        sql: trimmedSql,
        explainText: mode === 'paste' ? explainText : undefined,
        assetId: mode === 'live' ? asset?.id : undefined,
        database: mode === 'live' ? database : undefined,
        schema: mode === 'live' ? schema : undefined,
        analyze: mode === 'live' ? analyze : undefined
      });
      setResult(resp);
      if (mode === 'live' && resp.explainText) {
        setExplainText(resp.explainText);
      }
      if (!resp.ok && resp.error) {
        setErrorMsg(resp.error);
      } else {
        message.success('已完成 EXPLAIN 代价校准分析');
      }
    } catch (err) {
      setErrorMsg(err instanceof Error ? err.message : 'EXPLAIN 校准请求失败');
    } finally {
      setLoading(false);
    }
  };

  const severityTag = (sev: string) => {
    const s = (sev || '').toLowerCase();
    if (s === 'critical') return <Tag color="error">严重偏差</Tag>;
    if (s === 'warning') return <Tag color="warning">警告</Tag>;
    return <Tag color="default">提示</Tag>;
  };

  return (
    <Drawer
      title="EXPLAIN 代价校准"
      open={open}
      onClose={onClose}
      width={760}
      styles={{ body: { background: c.bgCanvas, color: c.textPrimary } }}
      extra={
        <Space>
          <Button
            type="primary"
            icon={<ThunderboltOutlined />}
            loading={loading}
            onClick={() => void handleRun()}
          >
            执行校准
          </Button>
        </Space>
      }
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            padding: '8px 12px',
            borderRadius: 6,
            background: c.bgSurface,
            border: `1px solid ${c.borderSubtle}`
          }}
        >
          <Segmented
            size="small"
            value={mode}
            onChange={(v) => setMode(v as InputMode)}
            options={[
              { value: 'paste', label: '粘贴 EXPLAIN' },
              { value: 'live', label: '只读实时采样', disabled: !asset }
            ]}
          />
          {mode === 'live' && (
            <Space size={6}>
              <Typography.Text style={{ color: c.textSecondary, fontSize: 12 }}>
                采样方式：
              </Typography.Text>
              <Segmented
                size="small"
                value={analyze ? 'analyze' : 'estimate'}
                onChange={(v) => setAnalyze(v === 'analyze')}
                options={[
                  { value: 'estimate', label: 'EXPLAIN' },
                  { value: 'analyze', label: 'ANALYZE' }
                ]}
              />
            </Space>
          )}
        </div>

        <Input.TextArea
          value={explainText}
          onChange={(e) => setExplainText(e.target.value)}
          rows={5}
          placeholder="粘贴 EXPLAIN / EXPLAIN ANALYZE 输出文本，或切换至只读实时采样自动获取"
          style={{
            fontFamily: 'monospace',
            fontSize: 12,
            background: c.bgSurface,
            color: c.textPrimary,
            borderColor: c.border
          }}
        />

        {errorMsg && <Alert type="error" showIcon message={errorMsg} />}

        {result && (
          <>
            <div
              style={{
                display: 'grid',
                gridTemplateColumns: 'repeat(4, minmax(0, 1fr))',
                gap: 8,
                padding: 12,
                borderRadius: 6,
                background: c.bgSurface,
                border: `1px solid ${c.borderSubtle}`
              }}
            >
              <Statistic title="校准前代价" value={Number(beforeCost.toFixed(2))} />
              <Statistic title="校准后代价" value={Number(afterCost.toFixed(2))} />
              <Statistic title="校准节点数" value={result.calibratedNodes || 0} />
              <Statistic title="执行引擎" value={result.engine || 'unknown'} valueStyle={{ fontSize: 14 }} />
            </div>

            {result.summary && (
              <Alert
                type={result.compatible === false ? 'warning' : 'info'}
                showIcon
                message={result.summary}
              />
            )}

            <div
              style={{
                padding: 12,
                borderRadius: 6,
                background: c.bgSurface,
                border: `1px solid ${c.borderSubtle}`
              }}
            >
              <Typography.Text strong style={{ color: c.textPrimary, display: 'block', marginBottom: 8 }}>
                偏差节点
              </Typography.Text>
              {(result.drifts || []).length > 0 ? (
                <Table<SqlKernelExplainDrift>
                  size="small"
                  pagination={false}
                  rowKey={(r, idx) => `${r.object}-${r.kind}-${idx}`}
                  dataSource={result.drifts || []}
                  columns={[
                    { title: '对象', dataIndex: 'object', width: 120 },
                    { title: '类型', dataIndex: 'kind', width: 150 },
                    {
                      title: '级别',
                      dataIndex: 'severity',
                      width: 90,
                      render: (v: string) => severityTag(v)
                    },
                    { title: '预估', dataIndex: 'localDetail', ellipsis: true },
                    { title: '实际', dataIndex: 'liveDetail', ellipsis: true },
                    { title: '建议', dataIndex: 'recommendation', ellipsis: true }
                  ]}
                />
              ) : (
                <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="未检测到显著基数或访问路径偏差" />
              )}
            </div>

            <div
              style={{
                padding: 12,
                borderRadius: 6,
                background: c.bgSurface,
                border: `1px solid ${c.borderSubtle}`
              }}
            >
              <Typography.Text strong style={{ color: c.textPrimary, display: 'block', marginBottom: 8 }}>
                <ExperimentOutlined /> 校准前后计划对比
              </Typography.Text>
              {diffRows.length > 0 ? (
                <Table
                  size="small"
                  pagination={false}
                  dataSource={diffRows}
                  columns={[
                    { title: '#', dataIndex: 'id', width: 48 },
                    { title: '算子', dataIndex: 'operator', width: 150 },
                    { title: '对象', dataIndex: 'object', width: 120 },
                    { title: '校准前行', dataIndex: 'beforeRows', width: 90 },
                    { title: '校准后行', dataIndex: 'afterRows', width: 90 },
                    { title: '校准前代价', dataIndex: 'beforeCost', width: 100 },
                    { title: '校准后代价', dataIndex: 'afterCost', width: 100 },
                    {
                      title: '状态',
                      dataIndex: 'calibrated',
                      width: 80,
                      render: (v: boolean) => (v ? <Tag color="processing">已校准</Tag> : <Tag>未变</Tag>)
                    }
                  ]}
                />
              ) : (
                <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="暂无可对比的本地计划节点" />
              )}
            </div>

            {(result.suggestions || []).length > 0 && (
              <div
                style={{
                  padding: 12,
                  borderRadius: 6,
                  background: c.bgSurface,
                  border: `1px solid ${c.borderSubtle}`
                }}
              >
                <Typography.Text strong style={{ color: c.textPrimary, display: 'block', marginBottom: 6 }}>
                  优化建议
                </Typography.Text>
                <ul style={{ margin: 0, paddingLeft: 18, color: c.textSecondary, fontSize: 12.5 }}>
                  {(result.suggestions || []).map((s, idx) => (
                    <li key={idx} style={{ marginBottom: 4 }}>
                      {s}
                    </li>
                  ))}
                </ul>
              </div>
            )}
          </>
        )}
      </Space>
    </Drawer>
  );
};
