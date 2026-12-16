import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Checkbox,
  Dropdown,
  Input,
  Modal,
  Popover,
  Select,
  Space,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import {
  CheckOutlined,
  CodeOutlined,
  DeleteOutlined,
  EyeOutlined,
  FileSearchOutlined,
  FilterOutlined,
  LeftOutlined,
  PlusOutlined,
  ReloadOutlined,
  RightOutlined,
  SendOutlined,
  SortAscendingOutlined,
  SortDescendingOutlined,
  UndoOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  TableDataChangeOp,
  TableDataResponse
} from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { CellInspectorDrawer } from './CellInspectorDrawer';
import type { InspectedCellPayload } from './workbenchTypes';

interface TableDataTabViewProps {
  asset: AssetItem | null;
  database?: string;
  schema: string;
  table: string;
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
  table
}) => {
  const navigate = useNavigate();
  const { envPolicies, themeSpec } = useApp();

  const [loading, setLoading] = useState(false);
  const [data, setData] = useState<TableDataResponse | null>(null);
  const [rows, setRows] = useState<DraftRow[]>([]);
  const [selectedRowKeys, setSelectedRowKeys] = useState<Set<string>>(new Set());

  const [page, setPage] = useState(1);
  const [pageSize, setPageSize] = useState<50 | 100 | 200 | 500>(50);
  const [whereInput, setWhereInput] = useState('');
  const [appliedWhere, setAppliedWhere] = useState('');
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
      message.error(err instanceof Error ? err.message : '加载表数据失败');
    } finally {
      setLoading(false);
    }
  }, [asset, database, schema, table, page, pageSize, appliedWhere, orderBy, orderDir]);

  useEffect(() => {
    void loadData();
  }, [loadData]);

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
      message.error(err instanceof Error ? err.message : '生成 SQL 预览失败');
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
            navigate('/tickets', {
              state: {
                prefillSql: sqlText,
                assetId: asset.id,
                kind: 'sql_change',
                title: `表数据变更: ${schema}.${table}`
              }
            })
        });
        return;
      }

      message.success(`已成功提交 ${res.affectedRows} 项变更 (${res.elapsedMs} ms)`);
      await loadData();
    } catch (err) {
      message.error(err instanceof Error ? err.message : '提交变更失败');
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
      className="qs-panel-card"
      style={{
        padding: 10,
        display: 'flex',
        flexDirection: 'column',
        gap: 8,
        height: '100%',
        minHeight: 0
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

                      return (
                        <td
                          key={`${row.rowKey}-${colName}`}
                          className={`qs-vgrid-td ${isDirty ? 'qs-cell-dirty' : ''}`}
                          style={{ maxWidth: 280 }}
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
                                  }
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
              navigate('/tickets', {
                state: {
                  prefillSql: previewSqlModal.sql,
                  assetId: asset?.id,
                  kind: 'sql_change',
                  title: `表数据变更: ${schema}.${table}`
                }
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
    </div>
  );
};
