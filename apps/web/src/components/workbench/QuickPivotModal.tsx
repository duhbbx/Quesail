import React, { useMemo, useState } from 'react';
import { Button, Empty, Modal, Segmented, Select, Space, Table, Tag, Typography, message } from 'antd';
import { BarChartOutlined, DownloadOutlined, TableOutlined } from '@ant-design/icons';
import type { QueryResultResponse } from '../../types/api';

export type PivotAgg = 'COUNT' | 'SUM' | 'AVG' | 'MIN' | 'MAX';

interface QuickPivotModalProps {
  open: boolean;
  result: QueryResultResponse | null;
  onClose: () => void;
}

function toNum(v: unknown): number | null {
  if (typeof v === 'number' && Number.isFinite(v)) return v;
  if (typeof v === 'string' && v.trim() !== '') {
    const n = Number(v);
    if (Number.isFinite(n)) return n;
  }
  return null;
}

function aggValue(values: unknown[], agg: PivotAgg): number {
  if (agg === 'COUNT') return values.length;
  const nums = values.map(toNum).filter((n): n is number => n !== null);
  if (nums.length === 0) return 0;
  if (agg === 'SUM') return nums.reduce((a, b) => a + b, 0);
  if (agg === 'AVG') return nums.reduce((a, b) => a + b, 0) / nums.length;
  if (agg === 'MIN') return Math.min(...nums);
  return Math.max(...nums);
}

function fmt(n: number): string {
  return Number.isInteger(n) ? n.toLocaleString() : Number(n.toFixed(2)).toLocaleString();
}

export const QuickPivotModal: React.FC<QuickPivotModalProps> = ({ open, result, onClose }) => {
  const columns = result?.columns ?? [];
  const [rowField, setRowField] = useState<string>(columns[0] || '');
  const [colField, setColField] = useState<string>('');
  const [valField, setValField] = useState<string>(columns[1] || columns[0] || '');
  const [agg, setAgg] = useState<PivotAgg>('COUNT');
  const [viewMode, setViewMode] = useState<'table' | 'chart'>('table');

  const effectiveRow = columns.includes(rowField) ? rowField : columns[0] || '';
  const effectiveCol = colField && columns.includes(colField) ? colField : '';
  const effectiveVal = columns.includes(valField) ? valField : columns[1] || columns[0] || '';

  const pivot = useMemo(() => {
    if (!result || !effectiveRow) {
      return { rowKeys: [] as string[], colKeys: [] as string[], matrix: new Map<string, Map<string, number>>(), rowTotals: new Map<string, number>(), grandTotal: 0 };
    }
    const rIdx = columns.indexOf(effectiveRow);
    const cIdx = effectiveCol ? columns.indexOf(effectiveCol) : -1;
    const vIdx = columns.indexOf(effectiveVal);

    const buckets = new Map<string, Map<string, unknown[]>>();
    const colKeySet = new Set<string>();

    for (const row of result.rows) {
      const rk = row[rIdx] === null || row[rIdx] === undefined ? '(NULL)' : String(row[rIdx]);
      const ck = cIdx >= 0 ? (row[cIdx] === null || row[cIdx] === undefined ? '(NULL)' : String(row[cIdx])) : agg;
      colKeySet.add(ck);
      if (!buckets.has(rk)) buckets.set(rk, new Map());
      const rowMap = buckets.get(rk)!;
      if (!rowMap.has(ck)) rowMap.set(ck, []);
      rowMap.get(ck)!.push(vIdx >= 0 ? row[vIdx] : 1);
    }

    const rowKeys = Array.from(buckets.keys()).slice(0, 200);
    const colKeys = Array.from(colKeySet).slice(0, 30);
    const matrix = new Map<string, Map<string, number>>();
    const rowTotals = new Map<string, number>();
    let grandTotal = 0;

    for (const rk of rowKeys) {
      const rm = buckets.get(rk)!;
      const out = new Map<string, number>();
      let rTotal = 0;
      for (const ck of colKeys) {
        const vals = rm.get(ck) || [];
        const v = vals.length > 0 ? aggValue(vals, agg) : 0;
        out.set(ck, v);
        rTotal += v;
      }
      matrix.set(rk, out);
      rowTotals.set(rk, rTotal);
      grandTotal += rTotal;
    }

    return { rowKeys, colKeys, matrix, rowTotals, grandTotal };
  }, [result, columns, effectiveRow, effectiveCol, effectiveVal, agg]);

  const maxRowTotal = useMemo(() => Math.max(1, ...Array.from(pivot.rowTotals.values())), [pivot.rowTotals]);

  const exportCsv = () => {
    const header = [effectiveRow, ...pivot.colKeys, ...(effectiveCol ? ['合计'] : [])];
    const lines = [header.map((h) => `"${h.replace(/"/g, '""')}"`).join(',')];
    for (const rk of pivot.rowKeys) {
      const rm = pivot.matrix.get(rk);
      const cells = [
        `"${rk.replace(/"/g, '""')}"`,
        ...pivot.colKeys.map((ck) => String(rm?.get(ck) ?? 0)),
        ...(effectiveCol ? [String(pivot.rowTotals.get(rk) ?? 0)] : [])
      ];
      lines.push(cells.join(','));
    }
    const blob = new Blob([lines.join('\n')], { type: 'text/csv;charset=utf-8;' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `pivot_${effectiveRow}_${agg.toLowerCase()}.csv`;
    a.click();
    URL.revokeObjectURL(url);
    message.success('已导出透视结果 CSV');
  };

  const tableCols = useMemo(() => {
    const cols: Array<Record<string, unknown>> = [
      { title: effectiveRow || '维度', dataIndex: '__rk', fixed: 'left', width: 180 }
    ];
    for (const ck of pivot.colKeys) {
      cols.push({
        title: ck,
        dataIndex: ck,
        align: 'right',
        width: 120,
        render: (v: number) => <span className="qs-mono">{fmt(v)}</span>
      });
    }
    if (effectiveCol) {
      cols.push({
        title: '合计',
        dataIndex: '__total',
        align: 'right',
        width: 120,
        render: (v: number) => <strong className="qs-mono">{fmt(v)}</strong>
      });
    }
    return cols;
  }, [effectiveRow, effectiveCol, pivot.colKeys]);

  const dataSource = useMemo(
    () =>
      pivot.rowKeys.map((rk) => {
        const obj: Record<string, string | number> = { key: rk, __rk: rk, __total: pivot.rowTotals.get(rk) ?? 0 };
        const rm = pivot.matrix.get(rk);
        for (const ck of pivot.colKeys) obj[ck] = rm?.get(ck) ?? 0;
        return obj;
      }),
    [pivot]
  );

  return (
    <Modal
      open={open}
      onCancel={onClose}
      width={920}
      title={
        <Space>
          <span>即时透视 / Group By</span>
          {result && <Tag color="blue">{result.rows.length} 行样本</Tag>}
        </Space>
      }
      footer={
        <Space>
          <Button icon={<DownloadOutlined />} disabled={pivot.rowKeys.length === 0} onClick={exportCsv}>
            导出 CSV
          </Button>
          <Button type="primary" onClick={onClose}>关闭</Button>
        </Space>
      }
    >
      {!result || columns.length === 0 ? (
        <Empty description="暂无可透视的数据" />
      ) : (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
          <Space wrap size={8}>
            <span>行维度:</span>
            <Select
              size="small"
              style={{ width: 150 }}
              value={effectiveRow}
              onChange={setRowField}
              options={columns.map((c) => ({ value: c, label: c }))}
            />
            <span>列维度:</span>
            <Select
              size="small"
              allowClear
              placeholder="(可选)"
              style={{ width: 140 }}
              value={effectiveCol || undefined}
              onChange={(v) => setColField(v || '')}
              options={columns.map((c) => ({ value: c, label: c }))}
            />
            <span>指标列:</span>
            <Select
              size="small"
              style={{ width: 150 }}
              value={effectiveVal}
              onChange={setValField}
              options={columns.map((c) => ({ value: c, label: c }))}
            />
            <Select
              size="small"
              style={{ width: 96 }}
              value={agg}
              onChange={(v) => setAgg(v as PivotAgg)}
              options={['COUNT', 'SUM', 'AVG', 'MIN', 'MAX'].map((a) => ({ value: a, label: a }))}
            />
            <Segmented
              size="small"
              value={viewMode}
              onChange={(v) => setViewMode(v as 'table' | 'chart')}
              options={[
                { value: 'table', icon: <TableOutlined />, label: '透视表' },
                { value: 'chart', icon: <BarChartOutlined />, label: '条形图' }
              ]}
            />
          </Space>

          {viewMode === 'table' ? (
            <Table
              size="small"
              scroll={{ x: 'max-content', y: 380 }}
              pagination={{ pageSize: 20, size: 'small' }}
              columns={tableCols as never}
              dataSource={dataSource}
              summary={() => (
                <Table.Summary.Row>
                  <Table.Summary.Cell index={0}><strong>总计 ({pivot.rowKeys.length} 组)</strong></Table.Summary.Cell>
                  <Table.Summary.Cell index={1} colSpan={pivot.colKeys.length + (effectiveCol ? 1 : 0)} align="right">
                    <strong className="qs-mono">{fmt(pivot.grandTotal)}</strong>
                  </Table.Summary.Cell>
                </Table.Summary.Row>
              )}
            />
          ) : (
            <div style={{ maxHeight: 380, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 6, padding: 8 }}>
              {pivot.rowKeys.map((rk) => {
                const total = pivot.rowTotals.get(rk) ?? 0;
                const pct = Math.max(1, Math.round((total / maxRowTotal) * 100));
                return (
                  <div key={rk} style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
                    <Typography.Text ellipsis style={{ width: 160, fontSize: 12 }} title={rk}>{rk}</Typography.Text>
                    <div style={{ flex: 1, height: 18, background: 'var(--qs-bgSubtle)', borderRadius: 4, overflow: 'hidden' }}>
                      <div style={{ width: `${pct}%`, height: '100%', background: 'var(--qs-accent)', borderRadius: 4 }} />
                    </div>
                    <Typography.Text className="qs-mono" style={{ width: 90, textAlign: 'right', fontSize: 12 }}>
                      {fmt(total)}
                    </Typography.Text>
                  </div>
                );
              })}
            </div>
          )}
        </div>
      )}
    </Modal>
  );
};
