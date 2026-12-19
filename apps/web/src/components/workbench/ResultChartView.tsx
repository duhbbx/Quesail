import React, { useEffect, useMemo, useRef, useState } from 'react';
import { Button, Empty, Input, Modal, Segmented, Select, Space, Tag, Typography, message } from 'antd';
import {
  AreaChartOutlined,
  BarChartOutlined,
  DownloadOutlined,
  LineChartOutlined,
  PieChartOutlined,
  PushpinOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { QueryResultSet } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

type ChartKind = 'bar' | 'line' | 'area' | 'pie';

interface ResultChartViewProps {
  resultSet: QueryResultSet | null;
  assetId?: string;
  database?: string;
  schema?: string;
  sql?: string;
  onPinnedToBi?: () => void;
}

function isNumericValue(v: unknown): boolean {
  if (typeof v === 'number') return Number.isFinite(v);
  if (typeof v === 'string' && v.trim() !== '') {
    return Number.isFinite(Number(v));
  }
  return false;
}

export const ResultChartView: React.FC<ResultChartViewProps> = ({
  resultSet,
  assetId,
  database,
  schema,
  sql,
  onPinnedToBi
}) => {
  const { themeSpec } = useApp();
  const svgRef = useRef<SVGSVGElement | null>(null);
  const [pinOpen, setPinOpen] = useState(false);
  const [pinTitle, setPinTitle] = useState('');
  const [pinDesc, setPinDesc] = useState('');
  const [pinSaving, setPinSaving] = useState(false);

  const c = themeSpec.colors;
  const ed = themeSpec.editor;
  const seriesPalette = useMemo(
    () => [c.accent, c.success, c.warning, c.danger, ed.keyword, ed.functionName, ed.identifierSchema],
    [c.accent, c.success, c.warning, c.danger, ed.keyword, ed.functionName, ed.identifierSchema]
  );

  const numericColumns = useMemo(() => {
    if (!resultSet || resultSet.rows.length === 0) return [];
    return resultSet.columns.filter((_, idx) => {
      const sample = resultSet.rows.slice(0, 20).map((r) => r[idx]).filter((v) => v !== null && v !== undefined);
      return sample.length > 0 && sample.every(isNumericValue);
    });
  }, [resultSet]);

  const defaultXCol = useMemo(() => {
    if (!resultSet || resultSet.columns.length === 0) return '';
    const nonNum = resultSet.columns.find((col) => !numericColumns.includes(col));
    return nonNum || resultSet.columns[0];
  }, [resultSet, numericColumns]);

  const [chartType, setChartType] = useState<ChartKind>('bar');
  const [xCol, setXCol] = useState<string>('');
  const [yCol, setYCol] = useState<string>('');
  const [limitN, setLimitN] = useState<number>(20);
  const [hoveredIdx, setHoveredIdx] = useState<number | null>(null);

  useEffect(() => {
    if (resultSet) {
      setXCol((prev) => (prev && resultSet.columns.includes(prev) ? prev : defaultXCol));
      setYCol((prev) => (prev && numericColumns.includes(prev) ? prev : numericColumns[0] || ''));
    }
  }, [resultSet, defaultXCol, numericColumns]);

  const dataPoints = useMemo(() => {
    if (!resultSet || !xCol || !yCol) return [];
    const xi = resultSet.columns.indexOf(xCol);
    const yi = resultSet.columns.indexOf(yCol);
    if (xi < 0 || yi < 0) return [];
    return resultSet.rows.slice(0, limitN).map((r, i) => ({
      idx: i,
      label: r[xi] === null || r[xi] === undefined ? '(NULL)' : String(r[xi]),
      value: Number(r[yi] ?? 0) || 0
    }));
  }, [resultSet, xCol, yCol, limitN]);

  if (!resultSet || resultSet.rows.length === 0) {
    return (
      <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无查询结果可用于图表可视化" />
      </div>
    );
  }

  if (numericColumns.length === 0) {
    return (
      <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="当前结果集未检测到数值列（需至少包含 1 个数值列以绘制图表）" />
      </div>
    );
  }

  const width = 820;
  const height = 270;
  const padLeft = 58;
  const padRight = 24;
  const padTop = 20;
  const padBottom = 46;
  const plotW = width - padLeft - padRight;
  const plotH = height - padTop - padBottom;

  const maxVal = Math.max(...dataPoints.map((d) => d.value), 1);
  const minVal = Math.min(...dataPoints.map((d) => d.value), 0);
  const span = Math.max(maxVal - minVal, 1e-6);

  const exportSvg = () => {
    if (!svgRef.current) return;
    const serializer = new XMLSerializer();
    const raw = serializer.serializeToString(svgRef.current);
    const blob = new Blob([raw], { type: 'image/svg+xml;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-chart-${Date.now()}.svg`;
    a.click();
    URL.revokeObjectURL(url);
    message.success('已导出 SVG 图表');
  };

  const renderCartesian = () => {
    const count = Math.max(dataPoints.length, 1);
    const stepX = plotW / count;
    const zeroY = padTop + plotH - ((0 - minVal) / span) * plotH;

    const polyPoints = dataPoints
      .map((d, i) => {
        const cx = padLeft + stepX * i + stepX / 2;
        const cy = padTop + plotH - ((d.value - minVal) / span) * plotH;
        return `${cx.toFixed(1)},${cy.toFixed(1)}`;
      })
      .join(' ');

    const areaPath =
      dataPoints.length > 0
        ? `M ${(padLeft + stepX / 2).toFixed(1)},${zeroY.toFixed(1)} ` +
          dataPoints
            .map((d, i) => {
              const cx = padLeft + stepX * i + stepX / 2;
              const cy = padTop + plotH - ((d.value - minVal) / span) * plotH;
              return `L ${cx.toFixed(1)},${cy.toFixed(1)}`;
            })
            .join(' ') +
          ` L ${(padLeft + stepX * (dataPoints.length - 1) + stepX / 2).toFixed(1)},${zeroY.toFixed(1)} Z`
        : '';

    return (
      <svg
        ref={svgRef}
        viewBox={`0 0 ${width} ${height}`}
        style={{ width: '100%', height: '100%', maxHeight: 320, background: c.bgSurface }}
      >
        {/* Grid lines */}
        {[0, 0.25, 0.5, 0.75, 1].map((t, idx) => {
          const gy = padTop + plotH * (1 - t);
          const tickVal = minVal + span * t;
          return (
            <g key={idx}>
              <line x1={padLeft} y1={gy} x2={width - padRight} y2={gy} stroke={c.borderSubtle} strokeDasharray="3 3" />
              <text x={padLeft - 8} y={gy + 4} textAnchor="end" fontSize={10} fill={c.textMuted}>
                {tickVal >= 1000 ? `${(tickVal / 1000).toFixed(1)}k` : Math.round(tickVal * 100) / 100}
              </text>
            </g>
          );
        })}

        {/* Axes */}
        <line x1={padLeft} y1={padTop} x2={padLeft} y2={padTop + plotH} stroke={c.border} />
        <line x1={padLeft} y1={padTop + plotH} x2={width - padRight} y2={padTop + plotH} stroke={c.border} />

        {/* Bar chart */}
        {chartType === 'bar' &&
          dataPoints.map((d, i) => {
            const barW = Math.max(8, Math.min(42, stepX * 0.62));
            const bx = padLeft + stepX * i + (stepX - barW) / 2;
            const valY = padTop + plotH - ((d.value - minVal) / span) * plotH;
            const barTop = Math.min(valY, zeroY);
            const barH = Math.max(2, Math.abs(zeroY - valY));
            const isHovered = hoveredIdx === i;
            return (
              <g
                key={i}
                onMouseEnter={() => setHoveredIdx(i)}
                onMouseLeave={() => setHoveredIdx(null)}
                style={{ cursor: 'pointer' }}
              >
                <rect
                  x={bx}
                  y={barTop}
                  width={barW}
                  height={barH}
                  rx={2}
                  fill={isHovered ? c.accentHover : c.accent}
                  opacity={isHovered ? 1 : 0.88}
                />
              </g>
            );
          })}

        {/* Area chart */}
        {chartType === 'area' && areaPath && (
          <path d={areaPath} fill={c.accentSoft} stroke="none" />
        )}

        {/* Line / Area stroke & dots */}
        {(chartType === 'line' || chartType === 'area') && dataPoints.length > 0 && (
          <>
            <polyline fill="none" stroke={c.accent} strokeWidth={2.2} points={polyPoints} />
            {dataPoints.map((d, i) => {
              const cx = padLeft + stepX * i + stepX / 2;
              const cy = padTop + plotH - ((d.value - minVal) / span) * plotH;
              const isHovered = hoveredIdx === i;
              return (
                <circle
                  key={i}
                  cx={cx}
                  cy={cy}
                  r={isHovered ? 5.5 : 3.5}
                  fill={isHovered ? c.warning : c.accent}
                  stroke={c.bgSurface}
                  strokeWidth={1.5}
                  onMouseEnter={() => setHoveredIdx(i)}
                  onMouseLeave={() => setHoveredIdx(null)}
                  style={{ cursor: 'pointer' }}
                />
              );
            })}
          </>
        )}

        {/* X labels */}
        {dataPoints.map((d, i) => {
          const skipStep = dataPoints.length > 14 ? Math.ceil(dataPoints.length / 10) : 1;
          if (i % skipStep !== 0 && hoveredIdx !== i) return null;
          const lx = padLeft + stepX * i + stepX / 2;
          const shortLabel = d.label.length > 11 ? `${d.label.slice(0, 10)}..` : d.label;
          return (
            <text
              key={`lbl-${i}`}
              x={lx}
              y={padTop + plotH + 16}
              textAnchor="middle"
              fontSize={10}
              fill={hoveredIdx === i ? c.textPrimary : c.textMuted}
            >
              {shortLabel}
            </text>
          );
        })}
      </svg>
    );
  };

  const renderPie = () => {
    const positive = dataPoints.filter((d) => d.value > 0);
    const total = positive.reduce((s, d) => s + d.value, 0) || 1;
    const cx = 180;
    const cy = 135;
    const radius = 98;
    let angleAcc = -Math.PI / 2;

    return (
      <div style={{ display: 'flex', alignItems: 'center', gap: 18, flexWrap: 'wrap', padding: '4px 10px' }}>
        <svg ref={svgRef} viewBox="0 0 360 270" style={{ width: 320, height: 240, flexShrink: 0 }}>
          {positive.map((d, i) => {
            const slice = (d.value / total) * Math.PI * 2;
            const startA = angleAcc;
            const endA = angleAcc + slice;
            angleAcc = endA;
            const x1 = cx + radius * Math.cos(startA);
            const y1 = cy + radius * Math.sin(startA);
            const x2 = cx + radius * Math.cos(endA);
            const y2 = cy + radius * Math.sin(endA);
            const largeArc = slice > Math.PI ? 1 : 0;
            const pathD =
              positive.length === 1
                ? `M ${cx},${cy - radius} A ${radius},${radius} 0 1,1 ${cx - 0.01},${cy - radius} Z`
                : `M ${cx},${cy} L ${x1.toFixed(2)},${y1.toFixed(2)} A ${radius},${radius} 0 ${largeArc},1 ${x2.toFixed(2)},${y2.toFixed(2)} Z`;
            const color = seriesPalette[i % seriesPalette.length];
            const isHovered = hoveredIdx === d.idx;
            return (
              <path
                key={d.idx}
                d={pathD}
                fill={color}
                stroke={c.bgSurface}
                strokeWidth={2}
                opacity={hoveredIdx === null || isHovered ? 0.94 : 0.55}
                onMouseEnter={() => setHoveredIdx(d.idx)}
                onMouseLeave={() => setHoveredIdx(null)}
                style={{ cursor: 'pointer' }}
              />
            );
          })}
        </svg>

        <div style={{ flex: 1, minWidth: 220, maxHeight: 230, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 4 }}>
          {positive.map((d, i) => {
            const pct = ((d.value / total) * 100).toFixed(1);
            const color = seriesPalette[i % seriesPalette.length];
            return (
              <div
                key={d.idx}
                onMouseEnter={() => setHoveredIdx(d.idx)}
                onMouseLeave={() => setHoveredIdx(null)}
                style={{
                  display: 'flex',
                  alignItems: 'center',
                  justifyContent: 'space-between',
                  gap: 10,
                  padding: '3px 8px',
                  background: hoveredIdx === d.idx ? c.bgHover : 'transparent',
                  cursor: 'pointer'
                }}
              >
                <Space size={6}>
                  <span style={{ display: 'inline-block', width: 10, height: 10, background: color, borderRadius: 2 }} />
                  <span style={{ fontSize: 12, color: c.textPrimary }}>{d.label}</span>
                </Space>
                <span className="qs-mono" style={{ fontSize: 12, color: c.textSecondary }}>
                  {d.value} ({pct}%)
                </span>
              </div>
            );
          })}
        </div>
      </div>
    );
  };

  const activePoint = hoveredIdx !== null ? dataPoints.find((d) => d.idx === hoveredIdx) : null;

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%', minHeight: 0, overflow: 'hidden' }}>
      <div
        style={{
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 8,
          padding: '6px 10px',
          borderBottom: `1px solid ${c.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Space wrap size={8}>
          <Segmented
            size="small"
            value={chartType}
            onChange={(v) => setChartType(v as ChartKind)}
            options={[
              { value: 'bar', icon: <BarChartOutlined />, label: '柱状图' },
              { value: 'line', icon: <LineChartOutlined />, label: '折线图' },
              { value: 'area', icon: <AreaChartOutlined />, label: '面积图' },
              { value: 'pie', icon: <PieChartOutlined />, label: '饼图' }
            ]}
          />
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              维度 X:
            </Typography.Text>
            <Select
              size="small"
              style={{ width: 130 }}
              value={xCol}
              onChange={setXCol}
              options={resultSet.columns.map((col) => ({ value: col, label: col }))}
            />
          </Space>
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              指标 Y:
            </Typography.Text>
            <Select
              size="small"
              style={{ width: 130 }}
              value={yCol}
              onChange={setYCol}
              options={numericColumns.map((col) => ({ value: col, label: col }))}
            />
          </Space>
          <Select
            size="small"
            style={{ width: 96 }}
            value={limitN}
            onChange={setLimitN}
            options={[10, 20, 50].map((n) => ({ value: n, label: `前 ${n} 项` }))}
          />
        </Space>

        <Space size={8}>
          {activePoint && (
            <Tag color="blue" style={{ margin: 0 }}>
              {activePoint.label}: {activePoint.value}
            </Tag>
          )}
          {assetId && sql && (
            <Button
              size="small"
              icon={<PushpinOutlined />}
              onClick={() => {
                setPinTitle(`${xCol || '指标'} · ${yCol || '趋势'} 报表`);
                setPinDesc('');
                setPinOpen(true);
              }}
            >
              固定到 BI 看板
            </Button>
          )}
          <Button size="small" icon={<DownloadOutlined />} onClick={exportSvg}>
            导出 SVG
          </Button>
        </Space>
      </div>

      <div style={{ flex: 1, minHeight: 0, overflow: 'auto', padding: 8 }}>
        {chartType === 'pie' ? renderPie() : renderCartesian()}
      </div>

      <Modal
        open={pinOpen}
        onCancel={() => setPinOpen(false)}
        title="固定到轻报表 BI 看板"
        okText="保存到看板"
        confirmLoading={pinSaving}
        onOk={async () => {
          if (!pinTitle.trim() || !assetId || !sql) {
            message.warning('请填写报表标题');
            return;
          }
          setPinSaving(true);
          try {
            await api.saveBIReport({
              reportName: pinTitle.trim(),
              description: pinDesc.trim() || undefined,
              assetId,
              databaseName: database || undefined,
              schemaName: schema || undefined,
              sqlText: sql,
              chartKind: chartType,
              chartConfig: { xCol, yCol, limitN } as Record<string, unknown>,
              params: [],
              refreshSec: 0,
              isShared: false
            });
            message.success('已固定到轻报表看板');
            setPinOpen(false);
            onPinnedToBi?.();
          } catch (err) {
            showErrorModal({ key: 'pin-bi-err', title: '固定到 BI 看板失败', error: err });
          } finally {
            setPinSaving(false);
          }
        }}
      >
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          <Input
            placeholder="报表标题"
            value={pinTitle}
            onChange={(e) => setPinTitle(e.target.value)}
          />
          <Input.TextArea
            rows={2}
            placeholder="可选：报表说明"
            value={pinDesc}
            onChange={(e) => setPinDesc(e.target.value)}
          />
          <Space wrap>
            <Tag color="blue">图表：{chartType}</Tag>
            <Tag>维度 X：{xCol}</Tag>
            <Tag>指标 Y：{yCol}</Tag>
          </Space>
        </Space>
      </Modal>
    </div>
  );
};
