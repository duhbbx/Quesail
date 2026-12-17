import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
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
import { TableImportWizardModal } from './TableImportWizardModal';
import type { InspectedCellPayload } from './workbenchTypes';
import { showErrorModal } from '../ErrorDialog';
import { formatQualifiedSqlName, quoteSqlIdentifier } from '../../utils/sqlIdentifiers';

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
  const { envPolicies, themeSpec, preferences, hasCapability, canAccessAdmin, openTicketModal } = useApp();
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
  const [colWidths, setColWidths] = useState<Record<string, number>>({});
  const skipBlurCommitRef = useRef(false);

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
      const quotedRefCol = quoteSqlIdentifier(fkInfo.refCol, asset?.driverKey);
      const whereClause = `${quotedRefCol} = ${literal}`;
      if (onOpenRelatedTable) {
        onOpenRelatedTable({ schema: targetSchema, table: targetTable, whereClause });
      } else if (onOpenInQuery) {
        const qualified = formatQualifiedSqlName([targetSchema, targetTable], asset?.driverKey);
        onOpenInQuery(
          `SELECT *\nFROM ${qualified}\nWHERE ${whereClause}\nLIMIT 100;`,
          `FK: ${targetTable}`
        );
      }
    },
    [asset?.driverKey, onOpenInQuery, onOpenRelatedTable, schema]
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

  const protectedColumns = data?.protectedColumns || {};
  const autoIncrementSet = useMemo(
    () => new Set(data?.autoIncrementColumns || []),
    [data?.autoIncrementColumns]
  );
  const getProtectedReason = useCallback(
    (colName: string) => protectedColumns[colName] || '',
    [protectedColumns]
  );

  useEffect(() => {
    if (!data) return;
    setColWidths((prev) => {
      let changed = false;
      const next = { ...prev };
      const sampleCount = Math.min(data.rows.length, 30);
      data.columns.forEach((colName, ci) => {
        if (typeof next[colName] === 'number' && next[colName] > 0) return;
        const colType = data.columnTypes[ci] || 'TEXT';
        const isPk = data.primaryKeyColumns.includes(colName);
        const hasFk = fkByColumn.has(colName.toLowerCase());
        let est = colName.length * 8 + colType.length * 6 + (isPk ? 36 : 0) + (hasFk ? 64 : 0) + 44;
        for (let r = 0; r < sampleCount; r += 1) {
          const val = data.rows[r]?.[ci];
          const textLen = val === null || val === undefined ? 4 : String(val).length;
          est = Math.max(est, Math.round(textLen * 7.5 + 48));
        }
        next[colName] = Math.min(280, Math.max(130, est));
        changed = true;
      });
      return changed ? next : prev;
    });
  }, [data, fkByColumn]);

  const getColWidth = useCallback((colName: string) => colWidths[colName] ?? 160, [colWidths]);

  const totalGridWidth = useMemo(() => {
    if (!data) return 86;
    return 40 + 46 + visibleColIndices.reduce((sum, ci) => sum + getColWidth(data.columns[ci]), 0);
  }, [data, getColWidth, visibleColIndices]);

  const startResizeCol = useCallback(
    (colName: string, e: React.MouseEvent) => {
      e.preventDefault();
      e.stopPropagation();
      const startX = e.clientX;
      const startWidth = colWidths[colName] ?? 160;
      const onMove = (ev: MouseEvent) => {
        const nextWidth = Math.min(640, Math.max(80, Math.round(startWidth + ev.clientX - startX)));
        setColWidths((prev) => (prev[colName] === nextWidth ? prev : { ...prev, [colName]: nextWidth }));
      };
      const onUp = () => {
        window.removeEventListener('mousemove', onMove);
        window.removeEventListener('mouseup', onUp);
      };
      window.addEventListener('mousemove', onMove);
      window.addEventListener('mouseup', onUp);
    },
    [colWidths]
  );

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

    const buildFullObj = (rowVals: CellVal[]): Record<string, CellVal> => {
      const obj: Record<string, CellVal> = {};
      data.columns.forEach((colName, idx) => {
        obj[colName] = rowVals[idx] ?? null;
      });
      return obj;
    };

    for (const r of rows) {
      if (r.isNew && r.isDeleted) continue;
      if (r.isNew) {
        const nonNullValues: Record<string, CellVal> = {};
        data.columns.forEach((col, i) => {
          if (getProtectedReason(col)) return;
          const v = r.values[i];
          if (v !== null && v !== undefined) {
            nonNullValues[col] = v;
          }
        });
        const buildWritableObj = (): Record<string, CellVal> => {
          const obj: Record<string, CellVal> = {};
          data.columns.forEach((col, i) => {
            if (!getProtectedReason(col)) obj[col] = r.values[i] ?? null;
          });
          return Object.keys(obj).length > 0 ? obj : buildFullObj(r.values);
        };
        const values = Object.keys(nonNullValues).length > 0 ? nonNullValues : buildWritableObj();
        ops.push({ op: 'insert', values });
      } else if (r.isDeleted) {
        ops.push({
          op: 'delete',
          primaryKey: buildPkObj(r.original),
          originalRow: buildFullObj(r.original)
        });
      } else {
        const changedValues: Record<string, CellVal> = {};
        let hasChange = false;
        data.columns.forEach((col, i) => {
          if (getProtectedReason(col)) return;
          if (r.values[i] !== r.original[i]) {
            changedValues[col] = r.values[i] ?? null;
            hasChange = true;
          }
        });
        if (hasChange) {
          ops.push({
            op: 'update',
            primaryKey: buildPkObj(r.original),
            originalRow: buildFullObj(r.original),
            values: changedValues
          });
        }
      }
    }
    return ops;
  }, [data, getProtectedReason, rows]);

  const hasDirtyChanges = changes.length > 0;

  const commitCellEdit = (advanceDirection: 1 | -1 | 0 = 0) => {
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

    const updatedRows = rows.map((r) => {
      if (r.rowKey !== rowKey) return r;
      const nextVals = [...r.values];
      nextVals[colIdx] = parsed;
      return { ...r, values: nextVals };
    });
    setRows(updatedRows);

    if (advanceDirection !== 0 && visibleColIndices.length > 0) {
      const pos = visibleColIndices.indexOf(colIdx);
      let nextPos = pos + advanceDirection;
      while (
        nextPos >= 0 &&
        nextPos < visibleColIndices.length &&
        Boolean(getProtectedReason(data?.columns[visibleColIndices[nextPos]] || ''))
      ) {
        nextPos += advanceDirection;
      }
      if (pos >= 0 && nextPos >= 0 && nextPos < visibleColIndices.length) {
        const nextColIdx = visibleColIndices[nextPos];
        const targetRow = updatedRows.find((r) => r.rowKey === rowKey);
        const nextVal = targetRow?.values[nextColIdx];
        skipBlurCommitRef.current = true;
        setSelectedCell({ rowKey, colIdx: nextColIdx });
        setEditingCell({ rowKey, colIdx: nextColIdx });
        setEditingText(nextVal === null || nextVal === undefined ? '' : String(nextVal));
        window.requestAnimationFrame(() => {
          skipBlurCommitRef.current = false;
        });
        return;
      }
    }

    skipBlurCommitRef.current = true;
    setEditingCell(null);
    window.requestAnimationFrame(() => {
      skipBlurCommitRef.current = false;
    });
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
      values: src.values.map((v, colIdx) => {
        const colName = data.columns[colIdx] || '';
        return getProtectedReason(colName) || autoIncrementSet.has(colName) ? null : v;
      })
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
    const fullName = formatQualifiedSqlName([schema, table], asset?.driverKey);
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
      const cols = data.columns.map((col) => quoteSqlIdentifier(col, asset?.driverKey)).join(', ');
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
              kind: 'dml_change',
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
          <Button
            size="small"
            icon={<FileSearchOutlined />}
            disabled={!selectedCell || !data}
            onClick={() => {
              if (!selectedCell || !data) return;
              const rowIdx = rows.findIndex((r) => r.rowKey === selectedCell.rowKey);
              if (rowIdx < 0) return;
              const colName = data.columns[selectedCell.colIdx];
              const colType = data.columnTypes[selectedCell.colIdx] || 'TEXT';
              const rawVal = rows[rowIdx].values[selectedCell.colIdx];
              setInspectedCell({
                column: colName,
                columnType: colType,
                value: rawVal === null || rawVal === undefined ? '' : String(rawVal),
                rowIndex: rowIdx
              });
            }}
          >
            检视单元格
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
            style={{ minWidth: 112 }}
            onClick={() => void handleCommit()}
          >
            {isWriteRestricted ? '提交修改 (转工单)' : `提交修改 (${changes.length})`}
          </Button>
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
        <table className="qs-vgrid-table qs-vgrid-table--fixed" style={{ width: totalGridWidth }}>
          <colgroup>
            <col style={{ width: 40 }} />
            <col style={{ width: 46 }} />
            {data &&
              visibleColIndices.map((ci) => {
                const colName = data.columns[ci];
                return <col key={`col-${colName}`} style={{ width: getColWidth(colName) }} />;
              })}
          </colgroup>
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
                  const colComment = preferences.queryResult.showGridColumnComments
                    ? tableDetail?.columns?.find((c) => c.name.toLowerCase() === colName.toLowerCase())?.comment
                    : undefined;
                  const isPk = data.primaryKeyColumns.includes(colName);
                  const protectedReason = getProtectedReason(colName);
                  const isAutoInc = autoIncrementSet.has(colName);
                  const fkInfo = fkByColumn.get(colName.toLowerCase());
                  const isSorted = orderBy === colName;
                  return (
                    <th
                      key={colName}
                      className="qs-vgrid-th"
                      title={colComment ? `${colName} (${colType}) — ${colComment}` : `${colName} (${colType})`}
                      style={{ cursor: 'pointer', overflow: 'hidden', textOverflow: 'ellipsis' }}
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
                        {protectedReason ? (
                          <Tooltip title={protectedReason}>
                            <Tag style={{ margin: 0, fontSize: 10, lineHeight: '14px', padding: '0 4px' }}>
                              只读
                            </Tag>
                          </Tooltip>
                        ) : (
                          isAutoInc && (
                            <Tooltip title="自增字段，新增行留空时由数据库自动生成">
                              <Tag style={{ margin: 0, fontSize: 10, lineHeight: '14px', padding: '0 4px' }}>
                                自增
                              </Tag>
                            </Tooltip>
                          )
                        )}
                        <span style={{ fontSize: 10, color: themeSpec.colors.textMuted, fontWeight: 400 }}>
                          {colType}
                        </span>
                        {colComment && (
                          <span
                            style={{
                              fontSize: 10,
                              color: themeSpec.colors.textSecondary,
                              fontWeight: 400,
                              maxWidth: 110,
                              overflow: 'hidden',
                              textOverflow: 'ellipsis',
                              whiteSpace: 'nowrap'
                            }}
                          >
                            {colComment}
                          </span>
                        )}
                        {isSorted && (orderDir === 'ASC' ? <SortAscendingOutlined /> : <SortDescendingOutlined />)}
                      </Space>
                      <div
                        className="qs-vgrid-resizer"
                        onClick={(e) => e.stopPropagation()}
                        onMouseDown={(e) => startResizeCol(colName, e)}
                      />
                    </th>
                  );
                })}
            </tr>
          </thead>
          <tbody>
            {rows.map((row, rowIdx) => {
              const rowCls = `qs-vgrid-tr qs-vgrid-row-fixed ${row.isDeleted ? 'qs-cell-row-deleted' : ''}`;
              return (
                <tr key={row.rowKey} className={rowCls}>
                  <td
                    className="qs-vgrid-td qs-vgrid-td--editable"
                    style={{ textAlign: 'center', padding: '0 6px', background: themeSpec.colors.bgSubtle }}
                  >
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
                    className="qs-vgrid-td qs-vgrid-td--editable"
                    style={{
                      textAlign: 'center',
                      padding: '0 6px',
                      color: themeSpec.colors.textMuted,
                      background: themeSpec.colors.bgSubtle
                    }}
                  >
                    {row.isNew ? (
                      <Tag color="processing" style={{ margin: 0, fontSize: 10, lineHeight: '16px' }}>
                        NEW
                      </Tag>
                    ) : (
                      rowIdx + 1
                    )}
                  </td>
                  {data &&
                    visibleColIndices.map((ci) => {
                      const val = row.values[ci];
                      const isDirty = row.isNew || val !== row.original[ci];
                      const isEditing = editingCell?.rowKey === row.rowKey && editingCell?.colIdx === ci;
                      const colName = data.columns[ci];
                      const colType = data.columnTypes[ci] || 'TEXT';
                      const protectedReason = getProtectedReason(colName);
                      const isAutoInc = autoIncrementSet.has(colName);
                      const fkInfo = fkByColumn.get(colName.toLowerCase());
                      const isCellSelected = selectedCell?.rowKey === row.rowKey && selectedCell?.colIdx === ci;

                      return (
                        <td
                          key={`${row.rowKey}-${colName}`}
                          className={`qs-vgrid-td qs-vgrid-td--editable ${isDirty ? 'qs-cell-dirty' : ''} ${
                            isCellSelected ? 'qs-vgrid-td--selected' : ''
                          }`}
                          onClick={() => setSelectedCell({ rowKey: row.rowKey, colIdx: ci })}
                          onDoubleClick={() => {
                            if (protectedReason) {
                              message.info(`${colName}：${protectedReason}`);
                              return;
                            }
                            skipBlurCommitRef.current = false;
                            setSelectedCell({ rowKey: row.rowKey, colIdx: ci });
                            setEditingCell({ rowKey: row.rowKey, colIdx: ci });
                            setEditingText(val === null || val === undefined ? '' : String(val));
                          }}
                        >
                          <Dropdown
                            trigger={['contextMenu']}
                            menu={{
                              items: [
                                {
                                  key: 'edit',
                                  label: '编辑单元格',
                                  disabled: Boolean(protectedReason),
                                  onClick: () => {
                                    if (protectedReason) {
                                      message.info(`${colName}：${protectedReason}`);
                                      return;
                                    }
                                    skipBlurCommitRef.current = false;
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
                                  disabled: Boolean(protectedReason),
                                  onClick: () => {
                                    if (protectedReason) {
                                      message.info(`${colName}：${protectedReason}`);
                                      return;
                                    }
                                    setRows((prev) =>
                                      prev.map((r) => {
                                        if (r.rowKey !== row.rowKey) return r;
                                        const nextVals = [...r.values];
                                        nextVals[ci] = null;
                                        return { ...r, values: nextVals };
                                      })
                                    );
                                  }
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
                              className="qs-vgrid-cell-display"
                              style={{ visibility: isEditing ? 'hidden' : 'visible' }}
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
                                    {row.isNew && (protectedReason || isAutoInc) ? 'AUTO' : 'NULL'}
                                  </Tag>
                                ) : (
                                  <span className="qs-mono">{String(val)}</span>
                                )}
                              </span>
                              {fkInfo && val !== null && val !== undefined && (
                                <Space size={4} style={{ flexShrink: 0 }}>
                                  <Tooltip title={`外键跳转 ${fkInfo.fk.refTable} (${fkInfo.refCol} = ${String(val)})`}>
                                    <LinkOutlined
                                      style={{ color: themeSpec.colors.accent, fontSize: 12, cursor: 'pointer' }}
                                      onClick={(e) => {
                                        e.stopPropagation();
                                        handleNavigateForeignKey(fkInfo, val);
                                      }}
                                    />
                                  </Tooltip>
                                </Space>
                              )}
                            </div>
                          </Dropdown>
                          {isEditing && (
                            <input
                              className="qs-vgrid-inline-input qs-mono"
                              autoFocus
                              value={editingText}
                              onChange={(e) => setEditingText(e.target.value)}
                              onClick={(e) => e.stopPropagation()}
                              onDoubleClick={(e) => e.stopPropagation()}
                              onBlur={() => {
                                if (!skipBlurCommitRef.current) {
                                  commitCellEdit(0);
                                }
                              }}
                              onKeyDown={(e) => {
                                if (e.key === 'Enter') {
                                  e.preventDefault();
                                  commitCellEdit(0);
                                } else if (e.key === 'Escape') {
                                  e.preventDefault();
                                  skipBlurCommitRef.current = true;
                                  setEditingCell(null);
                                  window.requestAnimationFrame(() => {
                                    skipBlurCommitRef.current = false;
                                  });
                                } else if (e.key === 'Tab') {
                                  e.preventDefault();
                                  commitCellEdit(e.shiftKey ? -1 : 1);
                                }
                              }}
                            />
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
      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8, flexWrap: 'wrap' }}>
        <Space size={8} wrap>
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            双击单元格直接编辑 · Tab / Shift+Tab 切换相邻列 · 选中单元格后可点击工具栏「检视单元格」或右键查看 JSON / XML / YAML / Hex
          </Typography.Text>
          {Boolean(data?.maskedCount) && (
            <Tag color="purple">
              已动态脱敏 {data?.maskedCount} 处敏感字段
              {data?.maskedColumns?.length ? ` (${data.maskedColumns.join(', ')})` : ''}
            </Tag>
          )}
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
                kind: 'dml_change',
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

      <TableImportWizardModal
        open={importModalOpen}
        asset={asset}
        database={database}
        schema={schema}
        table={table}
        tableColumns={data?.columns || []}
        tableColumnTypes={data?.columnTypes || []}
        isWriteRestricted={isWriteRestricted}
        onClose={() => setImportModalOpen(false)}
        onReloadTableData={loadData}
        onOpenInQuery={onOpenInQuery}
        onSubmitTicket={(sql, title) =>
          openTicketModal({
            sql,
            assetId: asset?.id,
            database: database || asset?.dbName,
            schema,
            kind: 'dml_change',
            title
          })
        }
        onAppendDraftRows={(mappedRows) => {
          if (!data) return;
          const appended: DraftRow[] = mappedRows.map((vals, i) => ({
            rowKey: `imp-${Date.now()}-${i}`,
            isNew: true,
            isDeleted: false,
            original: data.columns.map(() => null),
            values: vals
          }));
          setRows((prev) => [...appended, ...prev]);
        }}
      />
    </div>
  );
};
