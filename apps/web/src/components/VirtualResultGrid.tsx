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
import {
  BarChartOutlined,
  CloseOutlined,
  CopyOutlined,
  LockOutlined,
  PushpinOutlined,
  SafetyCertificateOutlined,
  TableOutlined,
  UnlockOutlined
} from '@ant-design/icons';
import { Button, Empty, Space, Tag, Tooltip, Typography, message } from 'antd';
import type { AssetItem, QueryResultResponse, TableForeignKeyDef } from '../types/api';
import { computeAutoColumnWidth } from '../utils/tableColumnSizing';
import { ColumnProfileBar } from './ColumnProfileBar';
import { DatasetProfileDrawer } from './DatasetProfileDrawer';
import { FkPreviewPopover } from './workbench/FkPreviewPopover';
import { QuickPivotModal } from './workbench/QuickPivotModal';
import { computeHeaderMiniStats, computeStickyLeftOffsets } from './workbench/ResultGridToolbarExtras';

export interface ResultGridFkEntry {
  asset: AssetItem;
  database?: string;
  schema: string;
  fk: TableForeignKeyDef;
  refCol: string;
  onJump: () => void;
}

interface VirtualResultGridProps {
  result: QueryResultResponse | null;
  fkMap?: Record<string, ResultGridFkEntry>;
  onInspectCell?: (payload: { column: string; columnType: string; value: string; rowIndex: number }) => void;
  onFilterByValue?: (columnName: string, value: string) => void;
}

type RowObj = Record<string, string | number | boolean | null> & { __srcIdx: number };

interface CellCoord {
  row: number;
  col: number;
}

const MAX_PINNED_ROWS = 10;

function formatStatNum(n: number): string {
  return Number.isInteger(n) ? n.toLocaleString() : Number(n.toFixed(4)).toLocaleString();
}

export const VirtualResultGrid: React.FC<VirtualResultGridProps> = ({ result, fkMap, onInspectCell, onFilterByValue }) => {
  const parentRef = useRef<HTMLDivElement>(null);
  const isDraggingRef = useRef(false);
  const [sorting, setSorting] = useState<SortingState>([]);
  const [selectedColName, setSelectedColName] = useState<string | null>(null);
  const [profileDrawerOpen, setProfileDrawerOpen] = useState(false);
  const [pivotOpen, setPivotOpen] = useState(false);
  const [frozenCols, setFrozenCols] = useState<string[]>([]);
  const [showMiniBars, setShowMiniBars] = useState(false);
  const [pinnedRowIndices, setPinnedRowIndices] = useState<number[]>([]);
  const [selAnchor, setSelAnchor] = useState<CellCoord | null>(null);
  const [selFocus, setSelFocus] = useState<CellCoord | null>(null);

  useEffect(() => {
    setPinnedRowIndices([]);
    setFrozenCols((prev) => (result ? prev.filter((c) => result.columns.includes(c)) : []));
    setSelAnchor(null);
    setSelFocus(null);
    if (!result || !selectedColName || !result.columns.includes(selectedColName)) {
      setSelectedColName(null);
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [result]);

  useEffect(() => {
    const onUp = () => {
      isDraggingRef.current = false;
    };
    window.addEventListener('mouseup', onUp);
    return () => window.removeEventListener('mouseup', onUp);
  }, []);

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
      const num = typeof v === 'number' ? v : typeof v === 'string' && v.trim() !== '' ? Number(v) : NaN;
      if (Number.isFinite(num)) {
        numericCount += 1;
        sum += num;
        if (num < minVal) minVal = num;
        if (num > maxVal) maxVal = num;
      }
    }

    return {
      colName: selectedColName,
      total,
      nonNull: total - nullCount,
      nullCount,
      distinctCount: distinct.size,
      numericCount,
      sumStr: numericCount > 0 ? formatStatNum(sum) : null,
      avgStr: numericCount > 0 ? formatStatNum(sum / numericCount) : null,
      minStr: numericCount > 0 ? formatStatNum(minVal) : null,
      maxStr: numericCount > 0 ? formatStatNum(maxVal) : null
    };
  }, [result, selectedColName]);

  const data = useMemo<RowObj[]>(() => {
    if (!result) return [];
    return result.rows.map((r, rowIdx) => {
      const obj: RowObj = { __srcIdx: rowIdx };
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

  const miniStatsMap = useMemo(
    () => (showMiniBars ? computeHeaderMiniStats(result) : new Map()),
    [showMiniBars, result]
  );

  const toggleFreezeCol = (col: string) => {
    setFrozenCols((prev) => {
      if (prev.includes(col)) return prev.filter((c) => c !== col);
      if (prev.length >= 4) {
        message.info('最多同时冻结 4 列');
        return prev;
      }
      return [...prev, col];
    });
  };

  const columns = useMemo<ColumnDef<RowObj>[]>(() => {
    if (!result) return [];
    return result.columns.map((col, idx) => {
      const colType = result.columnTypes[idx] || 'TEXT';
      const isMaskedCol = maskedColSet.has(col.toLowerCase());
      const isFrozen = frozenCols.includes(col);
      const mini = miniStatsMap.get(col);
      return {
        accessorKey: col,
        header: () => (
          <div style={{ display: 'flex', flexDirection: 'column', gap: 2, width: '100%' }}>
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
              <Space size={4}>
                <Tooltip title={isFrozen ? '取消冻结该列' : '冻结该列到左侧 (最多 4 列)'}>
                  {isFrozen ? (
                    <LockOutlined
                      style={{ fontSize: 11, color: 'var(--qs-accent)', cursor: 'pointer' }}
                      onClick={(e) => { e.stopPropagation(); toggleFreezeCol(col); }}
                    />
                  ) : (
                    <UnlockOutlined
                      style={{ fontSize: 11, color: 'var(--qs-textMuted)', opacity: 0.6, cursor: 'pointer' }}
                      onClick={(e) => { e.stopPropagation(); toggleFreezeCol(col); }}
                    />
                  )}
                </Tooltip>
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
              </Space>
            </div>
            {mini && (
              <Tooltip title={`填充率 ${mini.fillPct}% · 空值 ${mini.nullPct}% · 唯一率 ${mini.distinctRatio}%`}>
                <div style={{ display: 'flex', height: 3, borderRadius: 2, overflow: 'hidden', background: 'var(--qs-borderSubtle)' }}>
                  <div style={{ width: `${mini.fillPct}%`, background: 'var(--qs-accent)' }} />
                  <div style={{ width: `${mini.nullPct}%`, background: 'var(--qs-danger)' }} />
                </div>
              </Tooltip>
            )}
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
  }, [result, selectedColName, maskedColSet, frozenCols, miniStatsMap]);

  const table = useReactTable({
    data,
    columns,
    state: { sorting },
    onSortingChange: setSorting,
    columnResizeMode: 'onChange',
    getCoreRowModel: getCoreRowModel(),
    getSortedRowModel: getSortedRowModel()
  });

  const sortedRows = table.getRowModel().rows;

  // Float pinned rows to the top while preserving their pin order.
  const orderedRows = useMemo(() => {
    if (pinnedRowIndices.length === 0) return sortedRows;
    const pinSet = new Set(pinnedRowIndices);
    const pinnedMap = new Map<number, (typeof sortedRows)[number]>();
    const rest: typeof sortedRows = [];
    for (const r of sortedRows) {
      if (pinSet.has(r.original.__srcIdx)) pinnedMap.set(r.original.__srcIdx, r);
      else rest.push(r);
    }
    const pinned = pinnedRowIndices.map((idx) => pinnedMap.get(idx)).filter((x): x is (typeof sortedRows)[number] => Boolean(x));
    return [...pinned, ...rest];
  }, [sortedRows, pinnedRowIndices]);

  const pinnedSet = useMemo(() => new Set(pinnedRowIndices), [pinnedRowIndices]);

  const selBounds = useMemo(() => {
    if (!selAnchor || !selFocus) return null;
    return {
      r1: Math.min(selAnchor.row, selFocus.row),
      r2: Math.max(selAnchor.row, selFocus.row),
      c1: Math.min(selAnchor.col, selFocus.col),
      c2: Math.max(selAnchor.col, selFocus.col)
    };
  }, [selAnchor, selFocus]);

  const selStats = useMemo(() => {
    if (!result || !selBounds) return null;
    const rowCount = selBounds.r2 - selBounds.r1 + 1;
    const colCount = selBounds.c2 - selBounds.c1 + 1;
    const cellCount = rowCount * colCount;
    if (cellCount < 2) return null;

    let nonNull = 0;
    const distinct = new Set<string>();
    let numericCount = 0;
    let sum = 0;
    let minVal = Infinity;
    let maxVal = -Infinity;

    for (let r = selBounds.r1; r <= selBounds.r2 && r < orderedRows.length; r += 1) {
      const cells = orderedRows[r].getVisibleCells();
      for (let c = selBounds.c1; c <= selBounds.c2 && c < cells.length; c += 1) {
        const v = cells[c].getValue();
        if (v === null || v === undefined) continue;
        nonNull += 1;
        distinct.add(String(v));
        const num = typeof v === 'number' ? v : typeof v === 'string' && v.trim() !== '' ? Number(v) : NaN;
        if (Number.isFinite(num)) {
          numericCount += 1;
          sum += num;
          if (num < minVal) minVal = num;
          if (num > maxVal) maxVal = num;
        }
      }
    }

    return {
      rowCount,
      colCount,
      cellCount,
      nonNull,
      distinctCount: distinct.size,
      numericCount,
      sumStr: numericCount > 0 ? formatStatNum(sum) : null,
      avgStr: numericCount > 0 ? formatStatNum(sum / numericCount) : null,
      minStr: numericCount > 0 ? formatStatNum(minVal) : null,
      maxStr: numericCount > 0 ? formatStatNum(maxVal) : null
    };
  }, [result, selBounds, orderedRows]);

  const copySelectedRangeTsv = async () => {
    if (!selBounds) return;
    const lines: string[] = [];
    for (let r = selBounds.r1; r <= selBounds.r2 && r < orderedRows.length; r += 1) {
      const cells = orderedRows[r].getVisibleCells();
      const parts: string[] = [];
      for (let c = selBounds.c1; c <= selBounds.c2 && c < cells.length; c += 1) {
        const v = cells[c].getValue();
        parts.push(v === null || v === undefined ? '' : String(v));
      }
      lines.push(parts.join('\t'));
    }
    try {
      await navigator.clipboard.writeText(lines.join('\n'));
      message.success(`已复制选区 (${lines.length} 行 TSV)`);
    } catch {
      message.warning('当前环境不支持剪贴板写入');
    }
  };

  const copyStatChip = async (label: string, val: string) => {
    try {
      await navigator.clipboard.writeText(val.replace(/,/g, ''));
      message.success(`已复制 ${label}: ${val}`);
    } catch {
      // ignore
    }
  };

  const togglePinRow = (srcIdx: number) => {
    setPinnedRowIndices((prev) => {
      if (prev.includes(srcIdx)) return prev.filter((x) => x !== srcIdx);
      if (prev.length >= MAX_PINNED_ROWS) {
        message.info(`最多同时固定 ${MAX_PINNED_ROWS} 行`);
        return prev;
      }
      return [...prev, srcIdx];
    });
  };

  const rowVirtualizer = useVirtualizer({
    count: orderedRows.length,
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
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          borderBottom: '1px solid var(--qs-borderSubtle)',
          background: 'var(--qs-bgSubtle)',
          padding: selectedColName ? 0 : '3px 10px'
        }}
      >
        <div style={{ flex: 1, minWidth: 0 }}>
          {selectedColName ? (
            <ColumnProfileBar
              result={result}
              columnName={selectedColName}
              onClose={() => setSelectedColName(null)}
            />
          ) : (
            <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
              {result.rows.length} 行 × {result.columns.length} 列
            </Typography.Text>
          )}
        </div>
        <Space size={4} style={{ marginRight: selectedColName ? 6 : 0 }}>
          {frozenCols.length > 0 && (
            <Button size="small" type="text" onClick={() => setFrozenCols([])} style={{ fontSize: 11.5 }}>
              解冻 ({frozenCols.length})
            </Button>
          )}
          <Button
            size="small"
            type={showMiniBars ? 'primary' : 'text'}
            ghost={showMiniBars}
            onClick={() => setShowMiniBars((v) => !v)}
            style={{ fontSize: 12 }}
          >
            列分布条
          </Button>
          <Button
            size="small"
            type="text"
            icon={<TableOutlined />}
            onClick={() => setPivotOpen(true)}
            style={{ fontSize: 12 }}
          >
            即时透视
          </Button>
          <Button
            size="small"
            type="text"
            icon={<BarChartOutlined />}
            onClick={() => setProfileDrawerOpen(true)}
            style={{ fontSize: 12 }}
          >
            数据画像
          </Button>
        </Space>
      </div>
      <QuickPivotModal open={pivotOpen} result={result} onClose={() => setPivotOpen(false)} />
      <DatasetProfileDrawer
        open={profileDrawerOpen}
        result={result}
        onClose={() => setProfileDrawerOpen(false)}
        onFilterByValue={onFilterByValue}
      />
      <div
        ref={parentRef}
        style={{
          flex: 1,
          minHeight: 0,
          width: '100%',
          overflow: 'auto',
          background: 'var(--qs-bgSurface)',
          borderTop: '1px solid var(--qs-borderSubtle)',
          userSelect: selStats ? 'none' : undefined
        }}
      >
        <table className="qs-vgrid-table">
          <thead style={{ position: 'sticky', top: 0, zIndex: 2 }}>
            {table.getHeaderGroups().map((hg) => {
              const stickyMap = computeStickyLeftOffsets(frozenCols, hg.headers);
              return (
              <tr key={hg.id}>
                <th className="qs-vgrid-th" style={{ width: 54, textAlign: 'center', position: 'sticky', left: 0, zIndex: 4, background: 'var(--qs-bgPanelHeader)' }} title="点击行号可固定/取消固定该行">
                  #
                </th>
                {hg.headers.map((header) => {
                  const stickyLeft = stickyMap.get(header.column.id);
                  return (
                  <th
                    key={header.id}
                    className="qs-vgrid-th"
                    style={{
                      width: header.getSize(),
                      position: stickyLeft !== undefined ? 'sticky' : undefined,
                      left: stickyLeft,
                      zIndex: stickyLeft !== undefined ? 3 : undefined,
                      background: header.column.id === selectedColName ? 'var(--qs-accentSoft)' : stickyLeft !== undefined ? 'var(--qs-bgPanelHeader)' : undefined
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
                  );
                })}
              </tr>
              );
            })}
          </thead>
          <tbody style={{ position: 'relative', height: totalHeight }}>
            {virtualRows.length > 0 && virtualRows[0].start > 0 && (
              <tr style={{ height: virtualRows[0].start }}>
                <td colSpan={columns.length + 1} />
              </tr>
            )}
            {virtualRows.map((vRow) => {
              const row = orderedRows[vRow.index];
              const isPinned = pinnedSet.has(row.original.__srcIdx);
              return (
                <tr key={row.id} className="qs-vgrid-tr" style={{ height: vRow.size }}>
                  <td
                    className="qs-vgrid-td"
                    style={{
                      width: 54,
                      textAlign: 'center',
                      cursor: 'pointer',
                      position: 'sticky',
                      left: 0,
                      zIndex: 2,
                      color: isPinned ? 'var(--qs-accent)' : 'var(--qs-textMuted)',
                      background: isPinned ? 'var(--qs-accentSoft)' : 'var(--qs-bgSubtle)',
                      fontWeight: isPinned ? 600 : 400
                    }}
                    title={isPinned ? '点击取消固定该行' : '点击固定该行至顶部（Shift+点击选择整行）'}
                    onClick={(e) => {
                      if (e.shiftKey && selAnchor) {
                        setSelFocus({ row: vRow.index, col: result.columns.length - 1 });
                        setSelAnchor({ row: selAnchor.row, col: 0 });
                      } else {
                        togglePinRow(row.original.__srcIdx);
                      }
                    }}
                  >
                    {isPinned ? <PushpinOutlined style={{ fontSize: 10, marginRight: 2 }} /> : null}
                    {row.original.__srcIdx + 1}
                  </td>
                  {(() => {
                    const rowSticky = computeStickyLeftOffsets(
                      frozenCols,
                      table.getFlatHeaders().map((h) => ({ id: h.column.id, getSize: () => h.getSize() }))
                    );
                    return row.getVisibleCells().map((cell, colIdx) => {
                    const raw = cell.getValue();
                    const colName = result.columns[colIdx] || cell.column.id;
                    const colType = result.columnTypes[colIdx] || 'TEXT';
                    const stickyLeft = rowSticky.get(cell.column.id);
                    const inSel =
                      selBounds !== null &&
                      vRow.index >= selBounds.r1 &&
                      vRow.index <= selBounds.r2 &&
                      colIdx >= selBounds.c1 &&
                      colIdx <= selBounds.c2;
                    return (
                      <td
                        key={cell.id}
                        className="qs-vgrid-td"
                        style={{
                          maxWidth: cell.column.getSize(),
                          width: cell.column.getSize(),
                          position: stickyLeft !== undefined ? 'sticky' : undefined,
                          left: stickyLeft,
                          zIndex: stickyLeft !== undefined ? 1 : undefined,
                          background: inSel ? 'var(--qs-accentSoft)' : isPinned || stickyLeft !== undefined ? 'var(--qs-bgSubtle)' : undefined,
                          boxShadow: inSel ? 'inset 0 0 0 1px var(--qs-accentBorder)' : undefined
                        }}
                        title={raw === null ? 'NULL' : String(raw)}
                        onMouseDown={(e) => {
                          if (e.button !== 0) return;
                          if (e.shiftKey && selAnchor) {
                            setSelFocus({ row: vRow.index, col: colIdx });
                            return;
                          }
                          isDraggingRef.current = true;
                          setSelAnchor({ row: vRow.index, col: colIdx });
                          setSelFocus({ row: vRow.index, col: colIdx });
                        }}
                        onMouseEnter={() => {
                          if (isDraggingRef.current) {
                            setSelFocus({ row: vRow.index, col: colIdx });
                          }
                        }}
                        onClick={(e) => {
                          const fkEntry = fkMap?.[colName];
                          if ((e.metaKey || e.ctrlKey) && fkEntry && raw !== null && raw !== undefined) {
                            fkEntry.onJump();
                            return;
                          }
                          if (!selStats) {
                            onInspectCell?.({
                              column: colName,
                              columnType: colType,
                              value: raw === null || raw === undefined ? '' : String(raw),
                              rowIndex: row.original.__srcIdx
                            });
                          }
                        }}
                      >
                        <div style={{ display: 'inline-flex', alignItems: 'center', gap: 4, maxWidth: '100%' }}>
                          {flexRender(cell.column.columnDef.cell, cell.getContext())}
                          {fkMap?.[colName] && raw !== null && raw !== undefined && (
                            <FkPreviewPopover
                              asset={fkMap[colName].asset}
                              database={fkMap[colName].database}
                              schema={fkMap[colName].schema}
                              fk={fkMap[colName].fk}
                              refCol={fkMap[colName].refCol}
                              value={String(raw)}
                              onJumpFullTable={fkMap[colName].onJump}
                            />
                          )}
                        </div>
                      </td>
                    );
                  });
                  })()}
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

      {/* Multi-Cell Selection Aggregate Bar */}
      {selStats && (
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
          <Space size={6} wrap>
            <Tag color="geekblue" style={{ margin: 0 }}>
              已选 {selStats.cellCount} 格 ({selStats.rowCount}×{selStats.colCount})
            </Tag>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              非空 {selStats.nonNull} · 去重 {selStats.distinctCount}
            </Typography.Text>
            {selStats.numericCount > 0 && selStats.sumStr && selStats.avgStr && selStats.minStr && selStats.maxStr && (
              <Space size={4} wrap>
                {(
                  [
                    ['Sum', selStats.sumStr],
                    ['Avg', selStats.avgStr],
                    ['Min', selStats.minStr],
                    ['Max', selStats.maxStr]
                  ] as const
                ).map(([lbl, val]) => (
                  <Tooltip key={lbl} title={`点击复制 ${lbl}`}>
                    <Tag
                      style={{ margin: 0, cursor: 'pointer', fontVariantNumeric: 'tabular-nums' }}
                      onClick={() => void copyStatChip(lbl, val)}
                    >
                      {lbl} {val}
                    </Tag>
                  </Tooltip>
                ))}
              </Space>
            )}
          </Space>
          <Space size={4}>
            <Button size="small" icon={<CopyOutlined />} onClick={() => void copySelectedRangeTsv()}>
              复制选区
            </Button>
            <Button
              size="small"
              type="text"
              icon={<CloseOutlined style={{ fontSize: 11 }} />}
              onClick={() => {
                setSelAnchor(null);
                setSelFocus(null);
              }}
              style={{ width: 22, height: 22, padding: 0 }}
            />
          </Space>
        </div>
      )}

      {/* Pinned Rows Notice Bar */}
      {pinnedRowIndices.length > 0 && !selStats && (
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            padding: '3px 10px',
            background: 'var(--qs-bgPanelHeader)',
            borderTop: '1px solid var(--qs-borderSubtle)',
            flexShrink: 0,
            fontSize: 11.5
          }}
        >
          <Space size={6}>
            <PushpinOutlined style={{ color: 'var(--qs-accent)', fontSize: 11 }} />
            <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
              已固定 {pinnedRowIndices.length} 行在顶部（点击行号可取消）
            </Typography.Text>
          </Space>
          <Button size="small" type="link" onClick={() => setPinnedRowIndices([])} style={{ padding: 0, height: 'auto', fontSize: 11.5 }}>
            清除固定
          </Button>
        </div>
      )}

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
