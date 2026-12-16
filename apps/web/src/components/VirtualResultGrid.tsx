import React, { useMemo, useRef, useState } from 'react';
import {
  flexRender,
  getCoreRowModel,
  getSortedRowModel,
  useReactTable,
  type ColumnDef,
  type SortingState
} from '@tanstack/react-table';
import { useVirtualizer } from '@tanstack/react-virtual';
import { Empty, Tag } from 'antd';
import type { QueryResultResponse } from '../types/api';

interface VirtualResultGridProps {
  result: QueryResultResponse | null;
  onInspectCell?: (payload: { column: string; columnType: string; value: string; rowIndex: number }) => void;
}

type RowObj = Record<string, string | number | boolean | null>;

export const VirtualResultGrid: React.FC<VirtualResultGridProps> = ({ result, onInspectCell }) => {
  const parentRef = useRef<HTMLDivElement>(null);
  const [sorting, setSorting] = useState<SortingState>([]);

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

  const columns = useMemo<ColumnDef<RowObj>[]>(() => {
    if (!result) return [];
    return result.columns.map((col, idx) => {
      const colType = result.columnTypes[idx] || 'TEXT';
      return {
        accessorKey: col,
        header: () => (
          <div style={{ display: 'flex', alignItems: 'center', gap: 6 }}>
            <span>{col}</span>
            <span style={{ fontSize: 10, color: 'var(--qs-textMuted)', fontWeight: 400 }}>{colType}</span>
          </div>
        ),
        size: col.includes('json') || col.includes('xml') || col.includes('yaml') || col.includes('payload') ? 230 : 145,
        minSize: 80,
        maxSize: 520,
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
  }, [result]);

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
    <div
      ref={parentRef}
      style={{
        height: '100%',
        width: '100%',
        overflow: 'auto',
        background: 'var(--qs-bgSurface)',
        border: '1px solid var(--qs-borderSubtle)',
        borderRadius: 6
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
                  style={{ width: header.getSize() }}
                  onClick={header.column.getToggleSortingHandler()}
                >
                  {flexRender(header.column.columnDef.header, header.getContext())}
                  <div
                    onMouseDown={header.getResizeHandler()}
                    onTouchStart={header.getResizeHandler()}
                    onClick={(e) => e.stopPropagation()}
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
  );
};
