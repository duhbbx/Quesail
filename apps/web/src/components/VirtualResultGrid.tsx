import React, { useEffect, useMemo, useRef, useState } from 'react';
import {
  flexRender,
  getCoreRowModel,
  getSortedRowModel,
  useReactTable,
  type ColumnDef,
  type SortingState
} from '@tanstack/react-table';
import { useVirtualizer } from '@tanstack/react-virtual';
import { BarChartOutlined, CloseOutlined, SafetyCertificateOutlined } from '@ant-design/icons';
import { Button, Empty, Space, Tag, Tooltip, Typography } from 'antd';
import type { QueryResultResponse } from '../types/api';
import { computeAutoColumnWidth } from '../utils/tableColumnSizing';

interface VirtualResultGridProps {
  result: QueryResultResponse | null;
  onInspectCell?: (payload: { column: string; columnType: string; value: string; rowIndex: number }) => void;
}

type RowObj = Record<string, string | number | boolean | null>;

export const VirtualResultGrid: React.FC<VirtualResultGridProps> = ({ result, onInspectCell }) => {
  const parentRef = useRef<HTMLDivElement>(null);
  const [sorting, setSorting] = useState<SortingState>([]);
  const [selectedColName, setSelectedColName] = useState<string | null>(null);

  useEffect(() => {
    if (!result || !selectedColName || !result.columns.includes(selectedColName)) {
      setSelectedColName(null);
    }
  }, [result, selectedColName]);

  const selectedColStats = useMemo(() => {
    if (!result || !selectedColName) return null;
    const colIdx = result.columns.indexOf(selectedColName);
    if (colIdx < 0) return null;

    let total = 0;
    let nullCount = 0;
    const distinct = new Set<string>();
    let numericCount = 0;
    let sum = 0;
    let minVal = Infinity;
    let maxVal = -Infinity;

    for (const row of result.rows) {
      total += 1;
      const v = row[colIdx];
      if (v === null || v === undefined) {
        nullCount += 1;
        continue;
      }
      distinct.add(String(v));
      if (typeof v === 'number' && Number.isFinite(v)) {
        numericCount += 1;
        sum += v;
        if (v < minVal) minVal = v;
        if (v > maxVal) maxVal = v;
      } else if (typeof v === 'string' && v.trim() !== '') {
        const n = Number(v);
        if (Number.isFinite(n)) {
          numericCount += 1;
          sum += n;
          if (n < minVal) minVal = n;
          if (n > maxVal) maxVal = n;
        }
      }
    }

    const fmtNum = (n: number) =>
      Number.isInteger(n) ? n.toLocaleString() : Number(n.toFixed(4)).toLocaleString();

    return {
      colName: selectedColName,
      total,
      nonNull: total - nullCount,
      nullCount,
      distinctCount: distinct.size,
      numericCount,
      sumStr: numericCount > 0 ? fmtNum(sum) : null,
      avgStr: numericCount > 0 ? fmtNum(sum / numericCount) : null,
      minStr: numericCount > 0 ? fmtNum(minVal) : null,
      maxStr: numericCount > 0 ? fmtNum(maxVal) : null
    };
  }, [result, selectedColName]);

  const data = useMemo<RowObj[]>(() => {
    if (!result) return [];
    return result.rows.map((r) => {
      const obj: RowObj = {};
      result.columns.forEach((col, i) => {
        obj[col] = r[i] ?? null;
      });
      return obj;
    });
  }, [result]);

  const maskedColSet = useMemo(
    () => new Set((result?.maskedColumns || []).map((c) => c.toLowerCase())),
    [result?.maskedColumns]
  );

  const columns = useMemo<ColumnDef<RowObj>[]>(() => {
    if (!result) return [];
    return result.columns.map((col, idx) => {
      const colType = result.columnTypes[idx] || 'TEXT';
      const isMaskedCol = maskedColSet.has(col.toLowerCase());
      return {
        accessorKey: col,
        header: () => (
          <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 6, width: '100%' }}>
            <div style={{ display: 'flex', alignItems: 'center', gap: 6, minWidth: 0, overflow: 'hidden' }}>
              <span style={{ overflow: 'hidden', textOverflow: 'ellipsis' }}>{col}</span>
              {isMaskedCol && (
                <Tooltip title="该字段已命中敏感数据策略并执行动态脱敏">
                  <SafetyCertificateOutlined style={{ fontSize: 12, color: 'var(--qs-accent)', flexShrink: 0 }} />
                </Tooltip>
              )}
              <span style={{ fontSize: 10, color: 'var(--qs-textMuted)', fontWeight: 400 }}>{colType}</span>
            </div>
            <Tooltip title="查看该列分布与聚合统计">
              <BarChartOutlined
                style={{
                  fontSize: 12,
                  color: selectedColName === col ? 'var(--qs-accent)' : 'var(--qs-textMuted)',
                  flexShrink: 0
                }}
                onClick={(e) => {
                  e.stopPropagation();
                  setSelectedColName((prev) => (prev === col ? null : col));
                }}
              />
            </Tooltip>
          </div>
        ),
        size: computeAutoColumnWidth(
          col,
          result.rows.slice(0, 80).map((r) => r[idx]),
          {
            headerExtraPx: Math.round(colType.length * 6.5) + (isMaskedCol ? 18 : 0) + 48,
            cellExtraPx: 26,
            minPx: 84,
            maxPx: 460
          }
        ),
        minSize: 80,
        maxSize: 960,
        cell: (info) => {
          const v = info.getValue();
          if (v === null || v === undefined) {
            return (
              <Tag style={{ fontSize: 10, lineHeight: '16px', margin: 0, opacity: 0.7 }}>
                NULL
              </Tag>
            );
          }
          return <span className="qs-mono">{String(v)}</span>;
        }
      };
    });
  }, [result, selectedColName, maskedColSet]);

  const table = useReactTable({
    data,
    columns,
    state: { sorting },
    onSortingChange: setSorting,
    columnResizeMode: 'onChange',
    getCoreRowModel: getCoreRowModel(),
    getSortedRowModel: getSortedRowModel()
  });

  const { rows } = table.getRowModel();

  const rowVirtualizer = useVirtualizer({
    count: rows.length,
    getScrollElement: () => parentRef.current,
    estimateSize: () => 31,
    overscan: 12
  });

  if (!result || result.columns.length === 0) {
    return (
      <div style={{ padding: 36, display: 'flex', justifyContent: 'center', alignItems: 'center', height: '100%' }}>
        <Empty description="暂无查询结果" />
      </div>
    );
  }

  const virtualRows = rowVirtualizer.getVirtualItems();
  const totalHeight = rowVirtualizer.getTotalSize();

  return (
    <div style={{ height: '100%', width: '100%', display: 'flex', flexDirection: 'column', minHeight: 0 }}>
      <div
        ref={parentRef}
        style={{
          flex: 1,
          minHeight: 0,
          width: '100%',
          overflow: 'auto',
          background: 'var(--qs-bgSurface)',
          borderTop: '1px solid var(--qs-borderSubtle)'
        }}
      >
        <table className="qs-vgrid-table">
          <thead style={{ position: 'sticky', top: 0, zIndex: 2 }}>
            {table.getHeaderGroups().map((hg) => (
              <tr key={hg.id}>
                <th className="qs-vgrid-th" style={{ width: 50, textAlign: 'center' }}>
                  #
                </th>
                {hg.headers.map((header) => (
                  <th
                    key={header.id}
                    className="qs-vgrid-th"
                    style={{
                      width: header.getSize(),
                      background: header.column.id === selectedColName ? 'var(--qs-accentSoft)' : undefined
                    }}
                    onClick={header.column.getToggleSortingHandler()}
                  >
                    {flexRender(header.column.columnDef.header, header.getContext())}
                    <div
                      onMouseDown={header.getResizeHandler()}
                      onTouchStart={header.getResizeHandler()}
                      onDoubleClick={(e) => {
                        e.stopPropagation();
                        table.setColumnSizing((prev) => {
                          const next = { ...prev };
                          delete next[header.column.id];
                          return next;
                        });
                      }}
                      onClick={(e) => e.stopPropagation()}
                      title="拖拽调整列宽，双击自适应"
                      className="qs-vgrid-resizer"
                    />
                  </th>
                ))}
              </tr>
            ))}
          </thead>
          <tbody style={{ position: 'relative', height: totalHeight }}>
            {virtualRows.length > 0 && virtualRows[0].start > 0 && (
              <tr style={{ height: virtualRows[0].start }}>
                <td colSpan={columns.length + 1} />
              </tr>
            )}
            {virtualRows.map((vRow) => {
              const row = rows[vRow.index];
              return (
                <tr key={row.id} className="qs-vgrid-tr" style={{ height: vRow.size }}>
                  <td
                    className="qs-vgrid-td"
                    style={{ width: 50, textAlign: 'center', color: 'var(--qs-textMuted)', background: 'var(--qs-bgSubtle)' }}
                  >
                    {vRow.index + 1}
                  </td>
                  {row.getVisibleCells().map((cell, colIdx) => {
                    const raw = cell.getValue();
                    const colName = result.columns[colIdx] || cell.column.id;
                    const colType = result.columnTypes[colIdx] || 'TEXT';
                    return (
                      <td
                        key={cell.id}
                        className="qs-vgrid-td"
                        style={{ maxWidth: cell.column.getSize(), width: cell.column.getSize() }}
                        title={raw === null ? 'NULL' : String(raw)}
                        onClick={() =>
                          onInspectCell?.({
                            column: colName,
                            columnType: colType,
                            value: raw === null || raw === undefined ? '' : String(raw),
                            rowIndex: vRow.index
                          })
                        }
                      >
                        {flexRender(cell.column.columnDef.cell, cell.getContext())}
                      </td>
                    );
                  })}
                </tr>
              );
            })}
            {virtualRows.length > 0 && (
              <tr style={{ height: Math.max(0, totalHeight - virtualRows[virtualRows.length - 1].end) }}>
                <td colSpan={columns.length + 1} />
              </tr>
            )}
          </tbody>
        </table>
      </div>

      {selectedColStats && (
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            flexWrap: 'wrap',
            gap: 8,
            padding: '4px 10px',
            background: 'var(--qs-bgPanelHeader)',
            borderTop: '1px solid var(--qs-borderSubtle)',
            flexShrink: 0,
            fontSize: 12
          }}
        >
          <Space size={8} wrap>
            <Tag color="blue" style={{ margin: 0 }}>
              列统计: {selectedColStats.colName}
            </Tag>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              总行 {selectedColStats.total} · 非空 {selectedColStats.nonNull} · NULL {selectedColStats.nullCount} · 去重{' '}
              {selectedColStats.distinctCount}
            </Typography.Text>
            {selectedColStats.numericCount > 0 && (
              <Typography.Text strong style={{ fontSize: 12 }}>
                Sum {selectedColStats.sumStr} · Avg {selectedColStats.avgStr} · Min {selectedColStats.minStr} · Max{' '}
                {selectedColStats.maxStr}
              </Typography.Text>
            )}
          </Space>
          <Button
            size="small"
            type="text"
            icon={<CloseOutlined style={{ fontSize: 11 }} />}
            onClick={() => setSelectedColName(null)}
            style={{ width: 22, height: 22, padding: 0 }}
          />
        </div>
      )}
    </div>
  );
};
