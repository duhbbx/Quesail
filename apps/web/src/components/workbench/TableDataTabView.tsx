import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Checkbox,
  Drawer,
  Dropdown,
  Empty,
  Input,
  Modal,
  Popover,
  Select,
  Space,
  Table,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import type { MenuProps } from 'antd';
import {
  CheckOutlined,
  CodeOutlined,
  CopyOutlined,
  DeleteOutlined,
  DownloadOutlined,
  EyeOutlined,
  FileSearchOutlined,
  FilterOutlined,
  LeftOutlined,
  LinkOutlined,
  PlusOutlined,
  ReloadOutlined,
  RightOutlined,
  SendOutlined,
  SortAscendingOutlined,
  SortDescendingOutlined,
  SwapOutlined,
  UndoOutlined,
  UploadOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  TableDataChangeOp,
  TableDataResponse,
  TableDetailResponse,
  TableForeignKeyDef
} from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { CellInspectorDrawer } from './CellInspectorDrawer';
import type { InspectedCellPayload } from './workbenchTypes';
import { showErrorModal } from '../ErrorDialog';

interface TableDataTabViewProps {
  asset: AssetItem | null;
  database?: string;
  schema: string;
  table: string;
  initialWhereClause?: string;
  onOpenInQuery?: (sql: string, title?: string) => void;
  onOpenRelatedTable?: (target: { schema: string; table: string; whereClause: string }) => void;
}

type CellVal = string | number | boolean | null;

interface DraftRow {
  rowKey: string;
  isNew: boolean;
  isDeleted: boolean;
  original: CellVal[];
  values: CellVal[];
}

export const TableDataTabView: React.FC<TableDataTabViewProps> = ({
  asset,
  database,
  schema,
  table,
  initialWhereClause,
  onOpenInQuery,
  onOpenRelatedTable
}) => {
  const navigate = useNavigate();
  const { envPolicies, themeSpec, hasCapability, canAccessAdmin, openTicketModal } = useApp();
  const canManageAssets = hasCapability('assets:manage');

  const [loading, setLoading] = useState(false);
  const [data, setData] = useState<TableDataResponse | null>(null);
  const [tableDetail, setTableDetail] = useState<TableDetailResponse | null>(null);
  const [rows, setRows] = useState<DraftRow[]>([]);
  const [selectedRowKeys, setSelectedRowKeys] = useState<Set<string>>(new Set());
  const [selectedCell, setSelectedCell] = useState<{ rowKey: string; colIdx: number } | null>(null);

  const [page, setPage] = useState(1);
  const [pageSize, setPageSize] = useState<50 | 100 | 200 | 500>(50);
  const [whereInput, setWhereInput] = useState(initialWhereClause || '');
  const [appliedWhere, setAppliedWhere] = useState(initialWhereClause || '');
  const [orderBy, setOrderBy] = useState<string | undefined>(undefined);
  const [orderDir, setOrderDir] = useState<'ASC' | 'DESC'>('ASC');
  const [hiddenCols, setHiddenCols] = useState<Set<string>>(new Set());

  const [editingCell, setEditingCell] = useState<{ rowKey: string; colIdx: number } | null>(null);
  const [editingText, setEditingText] = useState('');

  const [previewSqlModal, setPreviewSqlModal] = useState<{ open: boolean; sql: string; title: string }>({
    open: false,
    sql: '',
    title: '变更 SQL 预览'
  });
  const [inspectedCell, setInspectedCell] = useState<InspectedCellPayload | null>(null);
  const [committing, setCommitting] = useState(false);
  const [rowDrawerOpen, setRowDrawerOpen] = useState(false);
  const [rowDrawerIdx, setRowDrawerIdx] = useState(0);
  const [importModalOpen, setImportModalOpen] = useState(false);
  const [importRawText, setImportRawText] = useState('');

  const loadData = useCallback(async () => {
    if (!asset) return;
    setLoading(true);
    try {
      const res = await api.getTableData(asset.id, {
        database,
        schema,
        table,
        page,
        pageSize,
        whereClause: appliedWhere || undefined,
        orderBy,
        orderDir
      });
      setData(res);
      setRows(
        res.rows.map((r, idx) => ({
          rowKey: `row-${page}-${idx}`,
          isNew: false,
          isDeleted: false,
          original: [...r],
          values: [...r]
        }))
      );
      setSelectedRowKeys(new Set());
      setEditingCell(null);
    } catch (err) {
      showErrorModal({
        key: `table-data-load:${asset.id}:${schema}:${table}`,
        title: `加载表 ${table} 数据失败`,
        error: err,
        asset,
        canManageAssets,
        onEditAsset: canManageAssets
          ? (targetAsset) => navigate('/admin', { state: { tab: 'assets', editAssetId: targetAsset.id } })
          : undefined,
        onOpenDrivers: canAccessAdmin
          ? (drvKey) => navigate('/admin', { state: { tab: 'drivers', driverKey: drvKey || asset.driverKey } })
          : undefined
      });
    } finally {
      setLoading(false);
    }
  }, [asset, database, schema, table, page, pageSize, appliedWhere, orderBy, orderDir]);

  useEffect(() => {
    void loadData();
  }, [loadData]);

  useEffect(() => {
    if (initialWhereClause !== undefined) {
      setWhereInput(initialWhereClause);
      setAppliedWhere(initialWhereClause);
      setPage(1);
    }
  }, [initialWhereClause]);

  useEffect(() => {
    if (!asset) {
      setTableDetail(null);
      return;
    }
    let active = true;
    void api
      .getTableDetail(asset.id, { database, schema, table })
      .then((det) => {
        if (active) setTableDetail(det);
      })
      .catch(() => {
        if (active) setTableDetail(null);
      });
    return () => {
      active = false;
    };
  }, [asset, database, schema, table]);

  const fkByColumn = useMemo(() => {
    const map = new Map<string, { fk: TableForeignKeyDef; refCol: string }>();
    for (const fk of tableDetail?.foreignKeys || []) {
      fk.columns.forEach((col, idx) => {
        const refCol = fk.refColumns[idx] || fk.refColumns[0] || 'id';
        map.set(col.toLowerCase(), { fk, refCol });
      });
    }
    return map;
  }, [tableDetail]);

  const handleNavigateForeignKey = useCallback(
    (fkInfo: { fk: TableForeignKeyDef; refCol: string }, val: CellVal) => {
      if (val === null || val === undefined) return;
      const targetSchema = fkInfo.fk.refSchema || schema;
      const targetTable = fkInfo.fk.refTable;
      const literal =
        typeof val === 'number' || typeof val === 'boolean'
          ? String(val)
          : `'${String(val).replace(/'/g, "''")}'`;
      const whereClause = `${fkInfo.refCol} = ${literal}`;
      if (onOpenRelatedTable) {
        onOpenRelatedTable({ schema: targetSchema, table: targetTable, whereClause });
      } else if (onOpenInQuery) {
        const qualified = targetSchema ? `${targetSchema}.${targetTable}` : targetTable;
        onOpenInQuery(
          `SELECT *\nFROM ${qualified}\nWHERE ${whereClause}\nLIMIT 100;`,
          `FK: ${targetTable}`
        );
      }
    },
    [onOpenInQuery, onOpenRelatedTable, schema]
  );

  const selectedFkJump = useMemo(() => {
    if (!selectedCell || !data) return null;
    const colName = data.columns[selectedCell.colIdx];
    if (!colName) return null;
    const fkInfo = fkByColumn.get(colName.toLowerCase());
    if (!fkInfo) return null;
    const row = rows.find((r) => r.rowKey === selectedCell.rowKey);
    if (!row) return null;
    const val = row.values[selectedCell.colIdx];
    if (val === null || val === undefined) return null;
    return { fkInfo, val };
  }, [selectedCell, data, fkByColumn, rows]);

  const activeEnvPolicy = useMemo(
    () => envPolicies.find((p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier)),
    [envPolicies, asset]
  );

  const isWriteRestricted = Boolean(
    !asset ||
      asset.readOnly ||
      asset.envTier === 'prod' ||
      activeEnvPolicy?.requireTicket ||
      (data && !data.editable)
  );

  const visibleColIndices = useMemo(() => {
    if (!data) return [];
    return data.columns.map((_, i) => i).filter((i) => !hiddenCols.has(data.columns[i]));
  }, [data, hiddenCols]);

  const changes = useMemo<TableDataChangeOp[]>(() => {
    if (!data) return [];
    const pkCols = data.primaryKeyColumns.length > 0 ? data.primaryKeyColumns : [data.columns[0]].filter(Boolean);
    const ops: TableDataChangeOp[] = [];

    const buildPkObj = (rowVals: CellVal[]): Record<string, CellVal> => {
      const pk: Record<string, CellVal> = {};
      pkCols.forEach((colName) => {
        const idx = data.columns.indexOf(colName);
        if (idx >= 0) pk[colName] = rowVals[idx] ?? null;
      });
      return pk;
    };

    for (const r of rows) {
      if (r.isNew && r.isDeleted) continue;
      if (r.isNew) {
        const values: Record<string, CellVal> = {};
        data.columns.forEach((col, i) => {
          values[col] = r.values[i] ?? null;
        });
        ops.push({ op: 'insert', values });
      } else if (r.isDeleted) {
        ops.push({ op: 'delete', primaryKey: buildPkObj(r.original) });
      } else {
        const changedValues: Record<string, CellVal> = {};
        let hasChange = false;
        data.columns.forEach((col, i) => {
          if (r.values[i] !== r.original[i]) {
            changedValues[col] = r.values[i] ?? null;
            hasChange = true;
          }
        });
        if (hasChange) {
          ops.push({
            op: 'update',
            primaryKey: buildPkObj(r.original),
            values: changedValues
          });
        }
      }
    }
    return ops;
  }, [data, rows]);

  const hasDirtyChanges = changes.length > 0;

  const commitCellEdit = () => {
    if (!editingCell) return;
    const { rowKey, colIdx } = editingCell;
    const colType = (data?.columnTypes[colIdx] || '').toLowerCase();
    let parsed: CellVal = editingText;
    if (editingText.trim().toUpperCase() === 'NULL') {
      parsed = null;
    } else if (
      (colType.includes('int') || colType.includes('numeric') || colType.includes('decimal')) &&
      editingText.trim() !== '' &&
      Number.isFinite(Number(editingText))
    ) {
      parsed = Number(editingText);
    } else if (colType.includes('bool')) {
      if (editingText.trim().toLowerCase() === 'true') parsed = true;
      else if (editingText.trim().toLowerCase() === 'false') parsed = false;
    }

    setRows((prev) =>
      prev.map((r) => {
        if (r.rowKey !== rowKey) return r;
        const nextVals = [...r.values];
        nextVals[colIdx] = parsed;
        return { ...r, values: nextVals };
      })
    );
    setEditingCell(null);
  };

  const handleAddRow = () => {
    if (!data) return;
    const newRow: DraftRow = {
      rowKey: `new-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`,
      isNew: true,
      isDeleted: false,
      original: data.columns.map(() => null),
      values: data.columns.map(() => null)
    };
    setRows((prev) => [newRow, ...prev]);
  };

  const handleDuplicateSelected = () => {
    if (!data || selectedRowKeys.size === 0) {
      message.warning('请先勾选至少一行再复制');
      return;
    }
    const targetRows = rows.filter((r) => selectedRowKeys.has(r.rowKey));
    const clones: DraftRow[] = targetRows.map((src, idx) => ({
      rowKey: `dup-${Date.now()}-${idx}-${Math.random().toString(36).slice(2, 5)}`,
      isNew: true,
      isDeleted: false,
      original: data.columns.map(() => null),
      values: [...src.values]
    }));
    setRows((prev) => [...clones, ...prev]);
    setSelectedRowKeys(new Set());
    message.success(`已复制 ${clones.length} 行为新草稿行`);
  };

  const handleExportTable = (fmt: 'csv' | 'json' | 'sql_insert' | 'markdown') => {
    if (!data || rows.length === 0) {
      message.warning('当前页无数据可导出');
      return;
    }
    const exportRows = rows.filter((r) => !r.isDeleted);
    const fullName = schema ? `${schema}.${table}` : table;
    if (fmt === 'markdown') {
      const cols = visibleColIndices.map((ci) => data.columns[ci]);
      const head = `| ${cols.join(' | ')} |`;
      const sep = `| ${cols.map(() => '---').join(' | ')} |`;
      const body = exportRows.map(
        (r) => `| ${visibleColIndices.map((ci) => String(r.values[ci] ?? 'NULL').replace(/\|/g, '\\|')).join(' | ')} |`
      );
      navigator.clipboard?.writeText([head, sep, ...body].join('\n'));
      message.success('已复制 Markdown 表格到剪贴板');
      return;
    }
    let content = '';
    const ext = fmt === 'sql_insert' ? 'sql' : fmt;
    let mime = 'text/plain;charset=utf-8';
    if (fmt === 'json') {
      const objs = exportRows.map((r) => {
        const obj: Record<string, unknown> = {};
        data.columns.forEach((col, i) => {
          obj[col] = r.values[i];
        });
        return obj;
      });
      content = JSON.stringify(objs, null, 2);
      mime = 'application/json';
    } else if (fmt === 'sql_insert') {
      const cols = data.columns.join(', ');
      content = exportRows
        .map((r) => {
          const vals = r.values
            .map((v) => {
              if (v === null || v === undefined) return 'NULL';
              if (typeof v === 'number' || typeof v === 'boolean') return String(v);
              return `'${String(v).replace(/'/g, "''")}'`;
            })
            .join(', ');
          return `INSERT INTO ${fullName} (${cols}) VALUES (${vals});`;
        })
        .join('\n');
    } else {
      const esc = (v: unknown) => `"${String(v ?? '').replace(/"/g, '""')}"`;
      content = [data.columns.map(esc).join(','), ...exportRows.map((r) => r.values.map(esc).join(','))].join('\n');
      mime = 'text/csv;charset=utf-8';
    }
    const blob = new Blob([content], { type: mime });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `${table}-${Date.now()}.${ext}`;
    a.click();
    URL.revokeObjectURL(url);
    message.success(`已导出 ${exportRows.length} 行`);
  };

  const parsedImport = useMemo(() => {
    const raw = importRawText.trim();
    if (!raw || !data) return { rows: [] as CellVal[][], sql: '' };
    const colLowerMap = new Map<string, number>();
    data.columns.forEach((c, idx) => colLowerMap.set(c.toLowerCase(), idx));
    const mappedRows: CellVal[][] = [];
    try {
      if (raw.startsWith('[')) {
        const arr = JSON.parse(raw);
        if (Array.isArray(arr)) {
          for (const rec of arr.slice(0, 200)) {
            if (!rec || typeof rec !== 'object') continue;
            const rowVals: CellVal[] = data.columns.map(() => null);
            Object.entries(rec as Record<string, unknown>).forEach(([k, v]) => {
              const ci = colLowerMap.get(k.toLowerCase());
              if (ci !== undefined) {
                rowVals[ci] = v === undefined || v === null ? null : typeof v === 'object' ? JSON.stringify(v) : (v as CellVal);
              }
            });
            mappedRows.push(rowVals);
          }
        }
      } else {
        const lines = raw.split(/\r?\n/).filter((l) => l.trim() !== '');
        if (lines.length > 0) {
          const splitCsv = (line: string) => line.split(',').map((s) => s.trim().replace(/^"|"$/g, ''));
          const firstCols = splitCsv(lines[0]);
          const hasHeader = firstCols.some((h) => colLowerMap.has(h.toLowerCase()));
          const startIdx = hasHeader ? 1 : 0;
          const headerMapping = hasHeader
            ? firstCols.map((h) => colLowerMap.get(h.toLowerCase()) ?? -1)
            : data.columns.map((_, i) => i);
          for (let li = startIdx; li < Math.min(lines.length, startIdx + 200); li++) {
            const parts = splitCsv(lines[li]);
            const rowVals: CellVal[] = data.columns.map(() => null);
            parts.forEach((p, idx) => {
              const targetIdx = headerMapping[idx];
              if (targetIdx !== undefined && targetIdx >= 0 && targetIdx < rowVals.length) {
                rowVals[targetIdx] = p === '' || p.toUpperCase() === 'NULL' ? null : p;
              }
            });
            mappedRows.push(rowVals);
          }
        }
      }
    } catch {
      return { rows: [] as CellVal[][], sql: '-- 解析失败：请检查 JSON 数组或 CSV 格式' };
    }
    const fullName = schema ? `${schema}.${table}` : table;
    const cols = data.columns.join(', ');
    const sql = mappedRows
      .map((r) => {
        const vals = r
          .map((v) => {
            if (v === null || v === undefined) return 'NULL';
            if (typeof v === 'number' || typeof v === 'boolean') return String(v);
            return `'${String(v).replace(/'/g, "''")}'`;
          })
          .join(', ');
        return `INSERT INTO ${fullName} (${cols}) VALUES (${vals});`;
      })
      .join('\n');
    return { rows: mappedRows, sql };
  }, [importRawText, data, schema, table]);

  const exportMenuItems: MenuProps['items'] = [
    { key: 'csv', label: '导出当前页 CSV', onClick: () => handleExportTable('csv') },
    { key: 'json', label: '导出当前页 JSON', onClick: () => handleExportTable('json') },
    { key: 'sql_insert', label: '导出 INSERT SQL', onClick: () => handleExportTable('sql_insert') },
    { key: 'markdown', label: '复制 Markdown 表格', onClick: () => handleExportTable('markdown') }
  ];

  const handleDeleteSelected = () => {
    if (selectedRowKeys.size === 0) {
      message.warning('请先勾选要删除的行');
      return;
    }
    setRows((prev) =>
      prev
        .filter((r) => !(r.isNew && selectedRowKeys.has(r.rowKey)))
        .map((r) => (selectedRowKeys.has(r.rowKey) ? { ...r, isDeleted: !r.isDeleted } : r))
    );
    setSelectedRowKeys(new Set());
  };

  const handleDiscard = () => {
    setRows((prev) =>
      prev
        .filter((r) => !r.isNew)
        .map((r) => ({ ...r, isDeleted: false, values: [...r.original] }))
    );
    setEditingCell(null);
    setSelectedRowKeys(new Set());
    message.info('已放弃本地未提交修改');
  };

  const handlePreviewSql = async () => {
    if (!asset || changes.length === 0) return;
    try {
      const res = await api.commitTableData(asset.id, {
        database,
        schema,
        table,
        dryRun: true,
        changes
      });
      setPreviewSqlModal({
        open: true,
        sql: res.previewSql || (res.statements || []).join('\n') || '-- 无变更 SQL',
        title: `变更 SQL 预览 (${changes.length} 项变更)`
      });
    } catch (err) {
      showErrorModal({
        key: `table-data-preview:${asset.id}:${table}`,
        title: '生成表数据变更 SQL 预览失败',
        error: err,
        asset,
        canManageAssets,
        onEditAsset: canManageAssets
          ? (targetAsset) => navigate('/admin', { state: { tab: 'assets', editAssetId: targetAsset.id } })
          : undefined
      });
    }
  };

  const handleCommit = async () => {
    if (!asset || changes.length === 0) return;
    setCommitting(true);
    try {
      const res = await api.commitTableData(asset.id, {
        database,
        schema,
        table,
        dryRun: false,
        changes
      });
      const sqlText = res.previewSql || (res.statements || []).join('\n');
      if (res.requiresTicket || !res.committed) {
        Modal.confirm({
          title: '当前环境禁止直接写入表数据',
          content: (
            <Space direction="vertical" style={{ width: '100%' }}>
              <Typography.Text>
                {res.reason || '生产环境或只读策略要求数据变更通过审批工单执行。是否将已生成的变更 SQL 转为工单？'}
              </Typography.Text>
              {sqlText && (
                <div style={{ height: 150, width: '100%' }}>
                  <CodeMirrorEditor value={sqlText} language="sql" readOnly />
                </div>
              )}
            </Space>
          ),
          width: 640,
          okText: '一键转变更工单',
          cancelText: '关闭',
          onOk: () =>
            openTicketModal({
              sql: sqlText,
              assetId: asset.id,
              database: database || asset.dbName,
              schema,
              kind: 'sql_change',
              title: `表数据变更: ${schema}.${table}`
            })
        });
        return;
      }

      message.success(`已成功提交 ${res.affectedRows} 项变更 (${res.elapsedMs} ms)`);
      await loadData();
    } catch (err) {
      showErrorModal({
        key: `table-data-commit:${asset.id}:${table}`,
        title: '提交表数据变更失败',
        error: err,
        asset,
        canManageAssets,
        onEditAsset: canManageAssets
          ? (targetAsset) => navigate('/admin', { state: { tab: 'assets', editAssetId: targetAsset.id } })
          : undefined
      });
    } finally {
      setCommitting(false);
    }
  };

  const columnSettingsContent = (
    <div style={{ width: 280, maxHeight: 340, overflow: 'auto' }}>
      <Space direction="vertical" style={{ width: '100%' }} size={8}>
        <Space style={{ width: '100%', justifyContent: 'space-between' }}>
          <Typography.Text strong>列显隐与排序</Typography.Text>
          <Button
            size="small"
            type="link"
            onClick={() => {
              setHiddenCols(new Set());
              setOrderBy(undefined);
            }}
          >
            重置
          </Button>
        </Space>
        <Select
          size="small"
          style={{ width: '100%' }}
          allowClear
          placeholder="排序列"
          value={orderBy}
          onChange={(col) => {
            setOrderBy(col);
            setPage(1);
          }}
          options={(data?.columns || []).map((c) => ({ value: c, label: c }))}
        />
        {orderBy && (
          <Select
            size="small"
            style={{ width: '100%' }}
            value={orderDir}
            onChange={(d) => setOrderDir(d)}
            options={[
              { value: 'ASC', label: '升序 (ASC)' },
              { value: 'DESC', label: '降序 (DESC)' }
            ]}
          />
        )}
        <div style={{ borderTop: `1px solid ${themeSpec.colors.borderSubtle}`, paddingTop: 6 }}>
          {(data?.columns || []).map((col) => (
            <div key={col} style={{ padding: '2px 0' }}>
              <Checkbox
                checked={!hiddenCols.has(col)}
                onChange={(e) => {
                  setHiddenCols((prev) => {
                    const next = new Set(prev);
                    if (e.target.checked) next.delete(col);
                    else next.add(col);
                    return next;
                  });
                }}
              >
                <span className="qs-mono" style={{ fontSize: 12 }}>{col}</span>
              </Checkbox>
            </div>
          ))}
        </div>
      </Space>
    </div>
  );

  return (
    <div
      className="qs-flat-pane"
      style={{
        padding: 8,
        gap: 6
      }}
    >
      {/* Toolbar */}
      <div style={{ display: 'flex', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8 }}>
        <Space wrap size={6}>
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadData()}>
            刷新
          </Button>
          <Input
            size="small"
            prefix={<FilterOutlined style={{ color: themeSpec.colors.textMuted }} />}
            placeholder="WHERE 条件 (如 status = 'PAID')，回车过滤"
            value={whereInput}
            onChange={(e) => setWhereInput(e.target.value)}
            onPressEnter={() => {
              setPage(1);
              setAppliedWhere(whereInput);
            }}
            allowClear
            onClear={() => {
              setWhereInput('');
              setAppliedWhere('');
              setPage(1);
            }}
            style={{ width: 270 }}
          />
          <Popover content={columnSettingsContent} trigger="click" placement="bottomLeft">
            <Button size="small" icon={<EyeOutlined />}>
              列设置 / 排序
            </Button>
          </Popover>
          <Button size="small" icon={<PlusOutlined />} onClick={handleAddRow}>
            新增行
          </Button>
          <Button size="small" icon={<CopyOutlined />} disabled={selectedRowKeys.size === 0} onClick={handleDuplicateSelected}>
            复制行
          </Button>
          <Button
            size="small"
            icon={<SwapOutlined />}
            disabled={rows.length === 0}
            onClick={() => {
              const firstSelected = rows.findIndex((r) => selectedRowKeys.has(r.rowKey));
              setRowDrawerIdx(firstSelected >= 0 ? firstSelected : 0);
              setRowDrawerOpen(true);
            }}
          >
            行转列
          </Button>
          <Button size="small" icon={<UploadOutlined />} onClick={() => setImportModalOpen(true)}>
            导入数据
          </Button>
          <Dropdown menu={{ items: exportMenuItems }}>
            <Button size="small" icon={<DownloadOutlined />}>
              导出
            </Button>
          </Dropdown>
          <Button size="small" danger icon={<DeleteOutlined />} onClick={handleDeleteSelected}>
            删除选中行
          </Button>
          <Button size="small" icon={<UndoOutlined />} disabled={!hasDirtyChanges} onClick={handleDiscard}>
            放弃修改
          </Button>
          <Button size="small" icon={<CodeOutlined />} disabled={!hasDirtyChanges} onClick={() => void handlePreviewSql()}>
            预览变更 SQL
          </Button>
          <Button
            size="small"
            type="primary"
            icon={isWriteRestricted ? <SendOutlined /> : <CheckOutlined />}
            loading={committing}
            disabled={!hasDirtyChanges}
            onClick={() => void handleCommit()}
          >
            {isWriteRestricted ? '提交修改 (转工单)' : `提交修改 (${changes.length})`}
          </Button>
          {selectedFkJump && (
            <Button
              size="small"
              icon={<LinkOutlined />}
              onClick={() => handleNavigateForeignKey(selectedFkJump.fkInfo, selectedFkJump.val)}
            >
              跳转父表 {selectedFkJump.fkInfo.fk.refTable}
            </Button>
          )}
        </Space>

        <Space size={6}>
          <Select
            size="small"
            value={pageSize}
            style={{ width: 96 }}
            onChange={(ps) => {
              setPageSize(ps);
              setPage(1);
            }}
            options={[
              { value: 50, label: '50 行/页' },
              { value: 100, label: '100 行/页' },
              { value: 200, label: '200 行/页' },
              { value: 500, label: '500 行/页' }
            ]}
          />
          <Button
            size="small"
            icon={<LeftOutlined />}
            disabled={page <= 1}
            onClick={() => setPage((p) => Math.max(1, p - 1))}
          />
          <Typography.Text style={{ fontSize: 12 }}>
            第 {page} 页 {data?.totalRows !== undefined ? `/ 共 ${data.totalRows} 行` : ''}
          </Typography.Text>
          <Button
            size="small"
            icon={<RightOutlined />}
            disabled={!data?.hasMore}
            onClick={() => setPage((p) => p + 1)}
          />
        </Space>
      </div>

      {isWriteRestricted && (
        <Alert
          type="info"
          showIcon
          style={{ padding: '4px 10px' }}
          message={
            data?.readOnlyReason ||
            '当前环境为生产/只读管控模式，支持在网格中编辑或新增行并预览 SQL，点击「提交修改」将一键转入审批工单'
          }
        />
      )}

      {/* Editable Grid */}
      <div
        style={{
          flex: 1,
          minHeight: 0,
          overflow: 'auto',
          border: `1px solid ${themeSpec.colors.borderSubtle}`,
          borderRadius: 6,
          background: themeSpec.colors.bgSurface
        }}
      >
        <table className="qs-vgrid-table">
          <thead style={{ position: 'sticky', top: 0, zIndex: 2 }}>
            <tr>
              <th className="qs-vgrid-th" style={{ width: 40, textAlign: 'center' }}>
                <Checkbox
                  checked={rows.length > 0 && selectedRowKeys.size === rows.length}
                  indeterminate={selectedRowKeys.size > 0 && selectedRowKeys.size < rows.length}
                  onChange={(e) => {
                    if (e.target.checked) setSelectedRowKeys(new Set(rows.map((r) => r.rowKey)));
                    else setSelectedRowKeys(new Set());
                  }}
                />
              </th>
              <th className="qs-vgrid-th" style={{ width: 46, textAlign: 'center' }}>
                #
              </th>
              {data &&
                visibleColIndices.map((ci) => {
                  const colName = data.columns[ci];
                  const colType = data.columnTypes[ci] || 'TEXT';
                  const isPk = data.primaryKeyColumns.includes(colName);
                  const fkInfo = fkByColumn.get(colName.toLowerCase());
                  const isSorted = orderBy === colName;
                  return (
                    <th
                      key={colName}
                      className="qs-vgrid-th"
                      style={{ cursor: 'pointer', minWidth: 130 }}
                      onClick={() => {
                        if (orderBy === colName) {
                          setOrderDir((d) => (d === 'ASC' ? 'DESC' : 'ASC'));
                        } else {
                          setOrderBy(colName);
                          setOrderDir('ASC');
                        }
                        setPage(1);
                      }}
                    >
                      <Space size={4}>
                        <span>{colName}</span>
                        {isPk && (
                          <Tag
                            style={{
                              margin: 0,
                              fontSize: 10,
                              lineHeight: '14px',
                              padding: '0 4px',
                              backgroundColor: themeSpec.colors.accentSoft,
                              color: themeSpec.colors.accentText,
                              borderColor: themeSpec.colors.accentBorder
                            }}
                          >
                            PK
                          </Tag>
                        )}
                        {fkInfo && (
                          <Tooltip title={`外键关联 ${fkInfo.fk.refTable}.${fkInfo.refCol}`}>
                            <Tag color="cyan" style={{ margin: 0, fontSize: 10, lineHeight: '14px', padding: '0 4px' }}>
                              FK-&gt;{fkInfo.fk.refTable}
                            </Tag>
                          </Tooltip>
                        )}
                        <span style={{ fontSize: 10, color: themeSpec.colors.textMuted, fontWeight: 400 }}>
                          {colType}
                        </span>
                        {isSorted && (orderDir === 'ASC' ? <SortAscendingOutlined /> : <SortDescendingOutlined />)}
                      </Space>
                    </th>
                  );
                })}
            </tr>
          </thead>
          <tbody>
            {rows.map((row, rowIdx) => {
              const rowCls = `qs-vgrid-tr ${row.isDeleted ? 'qs-cell-row-deleted' : ''}`;
              return (
                <tr key={row.rowKey} className={rowCls}>
                  <td className="qs-vgrid-td" style={{ textAlign: 'center', background: themeSpec.colors.bgSubtle }}>
                    <Checkbox
                      checked={selectedRowKeys.has(row.rowKey)}
                      onChange={(e) => {
                        setSelectedRowKeys((prev) => {
                          const next = new Set(prev);
                          if (e.target.checked) next.add(row.rowKey);
                          else next.delete(row.rowKey);
                          return next;
                        });
                      }}
                    />
                  </td>
                  <td
                    className="qs-vgrid-td"
                    style={{ textAlign: 'center', color: themeSpec.colors.textMuted, background: themeSpec.colors.bgSubtle }}
                  >
                    {row.isNew ? <Tag color="processing" style={{ margin: 0, fontSize: 10 }}>NEW</Tag> : rowIdx + 1}
                  </td>
                  {data &&
                    visibleColIndices.map((ci) => {
                      const val = row.values[ci];
                      const isDirty = row.isNew || val !== row.original[ci];
                      const isEditing = editingCell?.rowKey === row.rowKey && editingCell?.colIdx === ci;
                      const colName = data.columns[ci];
                      const colType = data.columnTypes[ci] || 'TEXT';
                      const fkInfo = fkByColumn.get(colName.toLowerCase());
                      const isCellSelected = selectedCell?.rowKey === row.rowKey && selectedCell?.colIdx === ci;

                      return (
                        <td
                          key={`${row.rowKey}-${colName}`}
                          className={`qs-vgrid-td ${isDirty ? 'qs-cell-dirty' : ''}`}
                          style={{
                            maxWidth: 280,
                            outline: isCellSelected ? `1.5px solid ${themeSpec.colors.accent}` : undefined
                          }}
                          onClick={() => setSelectedCell({ rowKey: row.rowKey, colIdx: ci })}
                          onDoubleClick={() => {
                            setEditingCell({ rowKey: row.rowKey, colIdx: ci });
                            setEditingText(val === null || val === undefined ? '' : String(val));
                          }}
                        >
                          {isEditing ? (
                            <Input
                              size="small"
                              autoFocus
                              value={editingText}
                              onChange={(e) => setEditingText(e.target.value)}
                              onPressEnter={commitCellEdit}
                              onBlur={commitCellEdit}
                              onKeyDown={(e) => {
                                if (e.key === 'Escape') {
                                  setEditingCell(null);
                                }
                              }}
                            />
                          ) : (
                            <Dropdown
                              trigger={['contextMenu']}
                              menu={{
                                items: [
                                  {
                                    key: 'edit',
                                    label: '编辑单元格',
                                    onClick: () => {
                                      setEditingCell({ rowKey: row.rowKey, colIdx: ci });
                                      setEditingText(val === null || val === undefined ? '' : String(val));
                                    }
                                  },
                                  {
                                    key: 'inspect',
                                    icon: <FileSearchOutlined />,
                                    label: '在检视器中查看 (JSON/XML/YAML/Hex)',
                                    onClick: () =>
                                      setInspectedCell({
                                        column: colName,
                                        columnType: colType,
                                        value: val === null || val === undefined ? '' : String(val),
                                        rowIndex: rowIdx
                                      })
                                  },
                                  {
                                    key: 'set_null',
                                    label: '设为 NULL',
                                    onClick: () =>
                                      setRows((prev) =>
                                        prev.map((r) => {
                                          if (r.rowKey !== row.rowKey) return r;
                                          const nextVals = [...r.values];
                                          nextVals[ci] = null;
                                          return { ...r, values: nextVals };
                                        })
                                      )
                                  },
                                  ...(fkInfo && val !== null && val !== undefined
                                    ? [
                                        {
                                          key: 'fk_jump',
                                          icon: <LinkOutlined />,
                                          label: `跳转关联父表 ${fkInfo.fk.refTable}`,
                                          onClick: () => handleNavigateForeignKey(fkInfo, val)
                                        }
                                      ]
                                    : [])
                                ]
                              }}
                            >
                              <div
                                style={{
                                  display: 'flex',
                                  alignItems: 'center',
                                  justifyContent: 'space-between',
                                  gap: 6,
                                  minWidth: 0
                                }}
                              >
                                <span
                                  style={{
                                    overflow: 'hidden',
                                    textOverflow: 'ellipsis',
                                    flex: 1
                                  }}
                                >
                                  {val === null || val === undefined ? (
                                    <Tag style={{ fontSize: 10, lineHeight: '16px', margin: 0, opacity: 0.7 }}>
                                      NULL
                                    </Tag>
                                  ) : (
                                    <span className="qs-mono">{String(val)}</span>
                                  )}
                                </span>
                                <Space size={4} style={{ flexShrink: 0 }}>
                                  {fkInfo && val !== null && val !== undefined && (
                                    <Tooltip title={`外键跳转 ${fkInfo.fk.refTable} (${fkInfo.refCol} = ${String(val)})`}>
                                      <LinkOutlined
                                        style={{ color: themeSpec.colors.accent, fontSize: 12, cursor: 'pointer' }}
                                        onClick={(e) => {
                                          e.stopPropagation();
                                          handleNavigateForeignKey(fkInfo, val);
                                        }}
                                      />
                                    </Tooltip>
                                  )}
                                  <Tooltip title="结构化检视 (JSON/XML/YAML/Hex)">
                                    <FileSearchOutlined
                                      style={{ color: themeSpec.colors.textMuted, fontSize: 12, flexShrink: 0 }}
                                      onClick={(e) => {
                                        e.stopPropagation();
                                        setInspectedCell({
                                          column: colName,
                                          columnType: colType,
                                          value: val === null || val === undefined ? '' : String(val),
                                          rowIndex: rowIdx
                                        });
                                      }}
                                    />
                                  </Tooltip>
                                </Space>
                              </div>
                            </Dropdown>
                          )}
                        </td>
                      );
                    })}
                </tr>
              );
            })}
          </tbody>
        </table>
      </div>

      {/* Footer Info */}
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
        <Space size={8}>
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            双击单元格直接编辑 · 点击放大镜图标或右键打开 JSON / XML / YAML / Hex 检视器
          </Typography.Text>
          {Boolean(data?.maskedCount) && (
            <Tag color="purple">已动态脱敏 {data?.maskedCount} 处敏感字段</Tag>
          )}
        </Space>
        {data && (
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            耗时 {data.elapsedMs} ms · 主键: {data.primaryKeyColumns.join(', ') || '无'}
          </Typography.Text>
        )}
      </div>

      {/* Preview SQL Modal */}
      <Modal
        title={previewSqlModal.title}
        open={previewSqlModal.open}
        width={720}
        onCancel={() => setPreviewSqlModal((prev) => ({ ...prev, open: false }))}
        footer={[
          <Button key="copy" onClick={() => {
            navigator.clipboard?.writeText(previewSqlModal.sql);
            message.success('已复制 SQL');
          }}>
            复制 SQL
          </Button>,
          <Button
            key="ticket"
            type="primary"
            onClick={() => {
              setPreviewSqlModal((prev) => ({ ...prev, open: false }));
              openTicketModal({
                sql: previewSqlModal.sql,
                assetId: asset?.id,
                database: database || asset?.dbName,
                schema,
                kind: 'sql_change',
                title: `表数据变更: ${schema}.${table}`
              });
            }}
          >
            转工单审批
          </Button>
        ]}
      >
        <div style={{ height: 280 }}>
          <CodeMirrorEditor value={previewSqlModal.sql} language="sql" dialect={asset?.driverKey} readOnly />
        </div>
      </Modal>

      <CellInspectorDrawer cell={inspectedCell} onClose={() => setInspectedCell(null)} />

      {/* Row-to-Column Vertical Drawer */}
      <Drawer
        title={
          <Space>
            <span>行转列检视 ({table})</span>
            {rows.length > 0 && (
              <Tag color="blue" style={{ margin: 0 }}>
                第 {Math.min(rowDrawerIdx + 1, rows.length)} / {rows.length} 行
              </Tag>
            )}
          </Space>
        }
        width={520}
        open={rowDrawerOpen}
        onClose={() => setRowDrawerOpen(false)}
        extra={
          rows.length > 0 && (
            <Space size={6}>
              <Button
                size="small"
                icon={<LeftOutlined />}
                disabled={rowDrawerIdx <= 0}
                onClick={() => setRowDrawerIdx((i) => Math.max(0, i - 1))}
              >
                上一行
              </Button>
              <Button
                size="small"
                icon={<RightOutlined />}
                disabled={rowDrawerIdx >= rows.length - 1}
                onClick={() => setRowDrawerIdx((i) => Math.min(rows.length - 1, i + 1))}
              >
                下一行
              </Button>
            </Space>
          )
        }
      >
        {data && rows.length > 0 ? (
          <Table
            size="small"
            pagination={false}
            rowKey="col"
            dataSource={data.columns.map((col, ci) => {
              const r = rows[Math.min(rowDrawerIdx, rows.length - 1)];
              const val = r?.values[ci];
              return {
                col,
                type: data.columnTypes[ci] || 'TEXT',
                val: val === null || val === undefined ? 'NULL' : String(val),
                rawVal: val
              };
            })}
            onRow={(rec) => ({
              style: { cursor: 'pointer' },
              onClick: () =>
                setInspectedCell({
                  column: rec.col,
                  columnType: rec.type,
                  value: rec.rawVal === null || rec.rawVal === undefined ? '' : String(rec.rawVal),
                  rowIndex: rowDrawerIdx
                })
            })}
            columns={[
              { title: '字段', dataIndex: 'col', width: 150, render: (v: string) => <span className="qs-mono">{v}</span> },
              { title: '类型', dataIndex: 'type', width: 110, render: (v: string) => <Tag>{v}</Tag> },
              {
                title: '值',
                dataIndex: 'val',
                ellipsis: true,
                render: (v: string, rec) =>
                  rec.rawVal === null || rec.rawVal === undefined ? (
                    <Tag style={{ margin: 0, opacity: 0.7 }}>NULL</Tag>
                  ) : (
                    <span className="qs-mono">{v}</span>
                  )
              }
            ]}
          />
        ) : (
          <Empty description="暂无数据行" />
        )}
      </Drawer>

      {/* CSV / JSON Import Wizard Modal */}
      <Modal
        title={`导入数据到 ${schema}.${table}`}
        open={importModalOpen}
        width={700}
        onCancel={() => setImportModalOpen(false)}
        footer={[
          <Button key="close" onClick={() => setImportModalOpen(false)}>
            取消
          </Button>,
          onOpenInQuery && (
            <Button
              key="open-sql"
              icon={<CodeOutlined />}
              disabled={parsedImport.rows.length === 0}
              onClick={() => {
                setImportModalOpen(false);
                onOpenInQuery(parsedImport.sql, `导入 ${table} (${parsedImport.rows.length} 行)`);
              }}
            >
              在查询页打开 INSERT SQL
            </Button>
          ),
          <Button
            key="append"
            type="primary"
            disabled={parsedImport.rows.length === 0}
            onClick={() => {
              if (!data) return;
              const appended: DraftRow[] = parsedImport.rows.map((vals, i) => ({
                rowKey: `imp-${Date.now()}-${i}`,
                isNew: true,
                isDeleted: false,
                original: data.columns.map(() => null),
                values: vals
              }));
              setRows((prev) => [...appended, ...prev]);
              setImportModalOpen(false);
              setImportRawText('');
              message.success(`已向草稿追加 ${appended.length} 行（可通过预览 SQL / 提交修改落库）`);
            }}
          >
            追加到编辑草稿 ({parsedImport.rows.length} 行)
          </Button>
        ].filter(Boolean)}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          <Space style={{ justifyContent: 'space-between', width: '100%' }}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              支持粘贴 CSV（首行含列名自动映射）或 JSON 对象数组；单次最多预览 200 行。
            </Typography.Text>
            <input
              type="file"
              accept=".csv,.json,.txt"
              onChange={async (e) => {
                const f = e.target.files?.[0];
                e.target.value = '';
                if (!f) return;
                setImportRawText(await f.text());
              }}
            />
          </Space>
          <Input.TextArea
            rows={6}
            className="qs-mono"
            placeholder={data ? `${data.columns.slice(0, 4).join(',')}\nval1,val2,val3,val4` : '粘贴 CSV 或 JSON 数组'}
            value={importRawText}
            onChange={(e) => setImportRawText(e.target.value)}
          />
          <div style={{ height: 180, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
            <CodeMirrorEditor
              value={parsedImport.sql || '-- 映射后的 INSERT SQL 预览将在此显示'}
              language="sql"
              dialect={asset?.driverKey}
              readOnly
            />
          </div>
        </Space>
      </Modal>
    </div>
  );
};
