import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Checkbox,
  Input,
  Select,
  Space,
  Spin,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ArrowDownOutlined,
  ArrowUpOutlined,
  CheckOutlined,
  CopyOutlined,
  DeleteOutlined,
  PlusOutlined,
  ReloadOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  TableColumnDef,
  TableConstraintDef,
  TableDdlPreviewResponse,
  TableDetailResponse,
  TableForeignKeyDef,
  TableIndexDef,
  TablePartitionDef
} from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { canDdlAssetDirectly } from '../../utils/engineProfiles';

interface TableDesignTabViewProps {
  asset: AssetItem | null;
  database?: string;
  schema: string;
  table: string;
  mode?: 'create' | 'edit';
}

function buildStarterCreateDraft(database?: string, schema = 'public', table = 'new_table'): TableDetailResponse {
  return {
    database,
    schema: schema || 'public',
    table: table || 'new_table',
    comment: '',
    columns: [
      {
        name: 'id',
        type: 'BIGINT',
        nullable: false,
        primaryKey: true,
        autoIncrement: true,
        defaultValue: '',
        comment: '主键 ID'
      },
      {
        name: 'name',
        type: 'VARCHAR(128)',
        nullable: false,
        primaryKey: false,
        autoIncrement: false,
        defaultValue: '',
        comment: '名称'
      },
      {
        name: 'created_at',
        type: 'TIMESTAMP',
        nullable: false,
        primaryKey: false,
        autoIncrement: false,
        defaultValue: 'CURRENT_TIMESTAMP',
        comment: '创建时间'
      }
    ],
    indexes: [],
    foreignKeys: [],
    constraints: [],
    partitions: []
  };
}

export const TableDesignTabView: React.FC<TableDesignTabViewProps> = ({
  asset,
  database,
  schema,
  table,
  mode = 'edit'
}) => {
  const navigate = useNavigate();
  const { envPolicies, hasCapability, canAccessAdmin, openTicketModal } = useApp();
  const canManageAssets = hasCapability('assets:manage');

  const [loading, setLoading] = useState(false);
  const [original, setOriginal] = useState<TableDetailResponse | null>(null);
  const [draft, setDraft] = useState<TableDetailResponse | null>(null);
  const [activeSubTab, setActiveSubTab] = useState('columns');
  const [ddlPreview, setDdlPreview] = useState<TableDdlPreviewResponse | null>(null);
  const [previewLoading, setPreviewLoading] = useState(false);
  const [applying, setApplying] = useState(false);

  const loadDetail = useCallback(async () => {
    if (!asset) return;
    if (mode === 'create') {
      const starter = buildStarterCreateDraft(database || asset.dbName, schema || 'public', table || 'new_table');
      setOriginal(null);
      setDraft(starter);
      setDdlPreview(null);
      setLoading(false);
      return;
    }
    setLoading(true);
    try {
      const res = await api.getTableDetail(asset.id, { database, schema, table });
      setOriginal(JSON.parse(JSON.stringify(res)) as TableDetailResponse);
      setDraft(JSON.parse(JSON.stringify(res)) as TableDetailResponse);
    } catch (err) {
      showErrorModal({
        key: `table-design-load:${asset.id}:${schema}:${table}`,
        title: `加载表 ${table} 结构失败`,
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
  }, [asset, canAccessAdmin, canManageAssets, database, mode, navigate, schema, table]);

  useEffect(() => {
    void loadDetail();
  }, [loadDetail]);

  const refreshDdlPreview = useCallback(async () => {
    if (!asset || !draft) return;
    if (mode === 'create' && !draft.table.trim()) {
      setDdlPreview({ ddl: '', statements: [], isDestructive: false });
      return;
    }
    setPreviewLoading(true);
    try {
      const res = await api.previewTableDdl(asset.id, {
        database,
        schema: draft.schema || schema,
        table: draft.table || table,
        comment: draft.comment,
        original: mode === 'create' ? undefined : (original || undefined),
        draft
      });
      setDdlPreview(res);
    } catch (err) {
      showErrorModal({
        key: `table-design-preview:${asset.id}:${draft.table || table}`,
        title: '生成 DDL 预览失败',
        error: err,
        asset
      });
    } finally {
      setPreviewLoading(false);
    }
  }, [asset, database, draft, mode, original, schema, table]);

  useEffect(() => {
    if (activeSubTab === 'ddl' && draft) {
      void refreshDdlPreview();
    }
  }, [activeSubTab, draft, refreshDdlPreview]);

  const activePolicy = useMemo(
    () => envPolicies.find((p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier)),
    [envPolicies, asset]
  );

  const canDirectApply = Boolean(
    asset &&
      !asset.readOnly &&
      asset.envTier !== 'prod' &&
      !activePolicy?.requireTicket &&
      (activePolicy ? activePolicy.allowDirectDdl : true) &&
      canDdlAssetDirectly(asset, hasCapability('query:write_direct'), hasCapability('assets:manage'), database)
  );

  const updateColumn = (idx: number, patch: Partial<TableColumnDef>) => {
    setDraft((prev) => {
      if (!prev) return prev;
      const nextCols = [...prev.columns];
      nextCols[idx] = { ...nextCols[idx], ...patch };
      return { ...prev, columns: nextCols };
    });
  };

  const moveColumn = (idx: number, delta: -1 | 1) => {
    setDraft((prev) => {
      if (!prev) return prev;
      const target = idx + delta;
      if (target < 0 || target >= prev.columns.length) return prev;
      const nextCols = [...prev.columns];
      const [item] = nextCols.splice(idx, 1);
      nextCols.splice(target, 0, item);
      return { ...prev, columns: nextCols };
    });
  };

  const handleApplyDirect = async () => {
    if (!asset || !draft) return;
    if (mode === 'create' && !draft.table.trim()) {
      message.warning('请输入新表名');
      return;
    }
    let ddlSql = ddlPreview?.ddl;
    if (!ddlSql) {
      try {
        const res = await api.previewTableDdl(asset.id, {
          database,
          schema: draft.schema || schema,
          table: draft.table || table,
          comment: draft.comment,
          original: mode === 'create' ? undefined : (original || undefined),
          draft
        });
        ddlSql = res.ddl;
        setDdlPreview(res);
      } catch (err) {
        showErrorModal({
          key: `table-design-preview-apply:${asset.id}:${draft.table || table}`,
          title: '生成 DDL 预览失败',
          error: err,
          asset
        });
        return;
      }
    }
    if (!ddlSql) return;
    setApplying(true);
    try {
      await api.runWorkbenchQuery(asset.id, {
        database,
        sql: ddlSql,
        maxRows: 100
      });
      message.success(mode === 'create' ? `已成功创建表 ${draft.table}` : 'DDL 已直接应用到目标库');
      if (mode === 'edit') {
        await loadDetail();
      }
    } catch (err) {
      showErrorModal({
        key: `table-design-apply:${asset.id}:${draft.table || table}`,
        title: mode === 'create' ? '执行建表 DDL 失败' : '应用表结构 DDL 失败',
        error: err,
        asset,
        canManageAssets,
        onEditAsset: canManageAssets
          ? (targetAsset) => navigate('/admin', { state: { tab: 'assets', editAssetId: targetAsset.id } })
          : undefined
      });
    } finally {
      setApplying(false);
    }
  };

  const handleSubmitTicket = async () => {
    if (!draft) return;
    if (mode === 'create' && !draft.table.trim()) {
      message.warning('请输入新表名');
      return;
    }
    let sql = ddlPreview?.ddl;
    if (!sql && asset) {
      try {
        const res = await api.previewTableDdl(asset.id, {
          database,
          schema: draft.schema || schema,
          table: draft.table || table,
          comment: draft.comment,
          original: mode === 'create' ? undefined : (original || undefined),
          draft
        });
        sql = res.ddl;
      } catch {
        sql = `-- 表结构变更: ${draft.schema || schema}.${draft.table || table}`;
      }
    }
    const effectiveSchema = draft.schema || schema;
    const effectiveTable = draft.table || table;
    const beforeDdl = mode === 'edit' && original ? original.ddl || '' : '';
    const afterDdl = mode === 'create' ? (sql || '') : (draft.ddl || sql || '');
    const changeSql = sql || `-- 表结构变更: ${effectiveSchema}.${effectiveTable}`;
    openTicketModal({
      sql: changeSql,
      assetId: asset?.id,
      database: database || asset?.dbName,
      schema: effectiveSchema,
      kind: 'ddl_change',
      title: mode === 'create' ? `新建表工单: ${effectiveSchema}.${effectiveTable}` : `表结构设计变更: ${effectiveSchema}.${effectiveTable}`,
      objectHints: [
        {
          objectKind: 'table',
          schema: effectiveSchema,
          objectName: effectiveTable,
          changeType: mode === 'create' ? 'create' : 'alter',
          existedBefore: mode === 'edit',
          beforeDdl,
          afterDdl,
          changeSql,
          addedLines: 0,
          removedLines: 0,
          summary: '',
          hasBreakingChange: false
        }
      ]
    });
  };

  if (loading || !draft) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Spin />
      </div>
    );
  }

  const columnNames = draft.columns.map((c) => c.name).filter(Boolean);

  return (
    <div
      className="qs-flat-pane"
      style={{
        padding: 8,
        gap: 6
      }}
    >
      {/* Header Bar */}
      <div style={{ display: 'flex', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8, alignItems: 'center' }}>
        <Space wrap size={8}>
          {mode === 'create' ? (
            <>
              <Tag color="processing">新建表</Tag>
              <Input
                size="small"
                addonBefore="Schema"
                value={draft.schema}
                onChange={(e) => setDraft((prev) => (prev ? { ...prev, schema: e.target.value } : prev))}
                style={{ width: 170 }}
              />
              <Input
                size="small"
                addonBefore="表名"
                value={draft.table}
                onChange={(e) => setDraft((prev) => (prev ? { ...prev, table: e.target.value } : prev))}
                style={{ width: 200 }}
              />
            </>
          ) : (
            <Typography.Text strong className="qs-mono">
              {schema}.{table}
            </Typography.Text>
          )}
          {draft.engine && <Tag>{draft.engine}</Tag>}
          {draft.charset && <Tag>{draft.charset}</Tag>}
          <Input
            size="small"
            addonBefore="表备注"
            value={draft.comment || ''}
            onChange={(e) => setDraft((prev) => (prev ? { ...prev, comment: e.target.value } : prev))}
            style={{ width: 260 }}
          />
        </Space>

        <Space wrap size={6}>
          <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadDetail()}>
            重置结构
          </Button>
          <Button
            size="small"
            onClick={() => {
              setActiveSubTab('ddl');
              void refreshDdlPreview();
            }}
          >
            预览 DDL
          </Button>
          {canDirectApply && (
            <Button
              size="small"
              type="primary"
              icon={<CheckOutlined />}
              loading={applying}
              onClick={() => void handleApplyDirect()}
            >
              {mode === 'create' ? '直接创建表' : '直接应用 DDL'}
            </Button>
          )}
          <Button
            size="small"
            type={canDirectApply ? 'default' : 'primary'}
            icon={<SendOutlined />}
            onClick={() => void handleSubmitTicket()}
          >
            提交变更工单
          </Button>
        </Space>
      </div>

      <div style={{ flex: 1, minHeight: 0, overflow: 'hidden', display: 'flex', flexDirection: 'column' }}>
        <Tabs
          className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
          size="small"
          activeKey={activeSubTab}
          onChange={setActiveSubTab}
          items={[
            {
              key: 'columns',
              label: `列 (${draft.columns.length})`,
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={8}>
                  <Button
                    size="small"
                    icon={<PlusOutlined />}
                    onClick={() =>
                      setDraft((prev) =>
                        prev
                          ? {
                              ...prev,
                              columns: [
                                ...prev.columns,
                                {
                                  name: `new_col_${prev.columns.length + 1}`,
                                  type: 'varchar(64)',
                                  nullable: true,
                                  primaryKey: false,
                                  autoIncrement: false,
                                  defaultValue: '',
                                  comment: ''
                                }
                              ]
                            }
                          : prev
                      )
                    }
                  >
                    新增列
                  </Button>

                  <Table<TableColumnDef>
                    size="small"
                    pagination={false}
                    rowKey={(_, idx) => `col-${idx}`}
                    dataSource={draft.columns}
                    scroll={{ x: 960 }}
                    columns={[
                      {
                        title: '排序',
                        width: 72,
                        render: (_, __, idx) => (
                          <Space size={2}>
                            <Button size="small" type="text" icon={<ArrowUpOutlined />} disabled={idx === 0} onClick={() => moveColumn(idx, -1)} />
                            <Button
                              size="small"
                              type="text"
                              icon={<ArrowDownOutlined />}
                              disabled={idx === draft.columns.length - 1}
                              onClick={() => moveColumn(idx, 1)}
                            />
                          </Space>
                        )
                      },
                      {
                        title: '列名',
                        width: 170,
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.name}
                            onChange={(e) => updateColumn(idx, { name: e.target.value })}
                          />
                        )
                      },
                      {
                        title: '数据类型',
                        width: 150,
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.type}
                            onChange={(e) => updateColumn(idx, { type: e.target.value })}
                          />
                        )
                      },
                      {
                        title: '允许空',
                        width: 70,
                        align: 'center',
                        render: (_, rec, idx) => (
                          <Checkbox checked={rec.nullable} onChange={(e) => updateColumn(idx, { nullable: e.target.checked })} />
                        )
                      },
                      {
                        title: '主键',
                        width: 60,
                        align: 'center',
                        render: (_, rec, idx) => (
                          <Checkbox checked={rec.primaryKey} onChange={(e) => updateColumn(idx, { primaryKey: e.target.checked })} />
                        )
                      },
                      {
                        title: '自增',
                        width: 60,
                        align: 'center',
                        render: (_, rec, idx) => (
                          <Checkbox
                            checked={Boolean(rec.autoIncrement)}
                            onChange={(e) => updateColumn(idx, { autoIncrement: e.target.checked })}
                          />
                        )
                      },
                      {
                        title: '默认值',
                        width: 140,
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.defaultValue || ''}
                            onChange={(e) => updateColumn(idx, { defaultValue: e.target.value })}
                          />
                        )
                      },
                      {
                        title: '注释',
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            value={rec.comment || ''}
                            onChange={(e) => updateColumn(idx, { comment: e.target.value })}
                          />
                        )
                      },
                      {
                        title: '操作',
                        width: 60,
                        render: (_, __, idx) => (
                          <Button
                            size="small"
                            danger
                            type="text"
                            icon={<DeleteOutlined />}
                            onClick={() =>
                              setDraft((prev) =>
                                prev ? { ...prev, columns: prev.columns.filter((_, i) => i !== idx) } : prev
                              )
                            }
                          />
                        )
                      }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'indexes',
              label: `索引 (${draft.indexes.length})`,
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={8}>
                  <Button
                    size="small"
                    icon={<PlusOutlined />}
                    onClick={() =>
                      setDraft((prev) =>
                        prev
                          ? {
                              ...prev,
                              indexes: [
                                ...prev.indexes,
                                {
                                  name: `idx_${table}_${prev.indexes.length + 1}`,
                                  unique: false,
                                  method: 'btree',
                                  columns: columnNames.slice(0, 1),
                                  predicate: ''
                                }
                              ]
                            }
                          : prev
                      )
                    }
                  >
                    新增索引
                  </Button>
                  <Table<TableIndexDef>
                    size="small"
                    pagination={false}
                    rowKey={(_, idx) => `idx-${idx}`}
                    dataSource={draft.indexes}
                    columns={[
                      {
                        title: '索引名',
                        width: 200,
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.name}
                            onChange={(e) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.indexes];
                                next[idx] = { ...next[idx], name: e.target.value };
                                return { ...prev, indexes: next };
                              })
                            }
                          />
                        )
                      },
                      {
                        title: '唯一',
                        width: 64,
                        align: 'center',
                        render: (_, rec, idx) => (
                          <Checkbox
                            checked={rec.unique}
                            onChange={(e) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.indexes];
                                next[idx] = { ...next[idx], unique: e.target.checked };
                                return { ...prev, indexes: next };
                              })
                            }
                          />
                        )
                      },
                      {
                        title: '方式',
                        width: 120,
                        render: (_, rec, idx) => (
                          <Select
                            size="small"
                            style={{ width: '100%' }}
                            value={rec.method || 'btree'}
                            onChange={(v) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.indexes];
                                next[idx] = { ...next[idx], method: v };
                                return { ...prev, indexes: next };
                              })
                            }
                            options={[
                              { value: 'btree', label: 'BTREE' },
                              { value: 'hash', label: 'HASH' },
                              { value: 'gin', label: 'GIN' },
                              { value: 'gist', label: 'GIST' },
                              { value: 'fulltext', label: 'FULLTEXT' }
                            ]}
                          />
                        )
                      },
                      {
                        title: '包含列',
                        width: 240,
                        render: (_, rec, idx) => (
                          <Select
                            mode="multiple"
                            size="small"
                            style={{ width: '100%' }}
                            value={rec.columns}
                            onChange={(cols) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.indexes];
                                next[idx] = { ...next[idx], columns: cols };
                                return { ...prev, indexes: next };
                              })
                            }
                            options={columnNames.map((c) => ({ value: c, label: c }))}
                          />
                        )
                      },
                      {
                        title: '部分索引条件 (Predicate)',
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.predicate || ''}
                            placeholder="如 status <> 'CANCELLED'"
                            onChange={(e) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.indexes];
                                next[idx] = { ...next[idx], predicate: e.target.value };
                                return { ...prev, indexes: next };
                              })
                            }
                          />
                        )
                      },
                      {
                        title: '操作',
                        width: 60,
                        render: (_, __, idx) => (
                          <Button
                            size="small"
                            danger
                            type="text"
                            icon={<DeleteOutlined />}
                            onClick={() =>
                              setDraft((prev) =>
                                prev ? { ...prev, indexes: prev.indexes.filter((_, i) => i !== idx) } : prev
                              )
                            }
                          />
                        )
                      }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'foreignKeys',
              label: `外键 (${draft.foreignKeys.length})`,
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={8}>
                  <Button
                    size="small"
                    icon={<PlusOutlined />}
                    onClick={() =>
                      setDraft((prev) =>
                        prev
                          ? {
                              ...prev,
                              foreignKeys: [
                                ...prev.foreignKeys,
                                {
                                  name: `fk_${table}_${prev.foreignKeys.length + 1}`,
                                  columns: columnNames.slice(0, 1),
                                  refSchema: schema,
                                  refTable: 'customers',
                                  refColumns: ['id'],
                                  onDelete: 'RESTRICT',
                                  onUpdate: 'CASCADE'
                                }
                              ]
                            }
                          : prev
                      )
                    }
                  >
                    新增外键
                  </Button>
                  <Table<TableForeignKeyDef>
                    size="small"
                    pagination={false}
                    rowKey={(_, idx) => `fk-${idx}`}
                    dataSource={draft.foreignKeys}
                    columns={[
                      {
                        title: '外键名称',
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.name}
                            onChange={(e) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.foreignKeys];
                                next[idx] = { ...next[idx], name: e.target.value };
                                return { ...prev, foreignKeys: next };
                              })
                            }
                          />
                        )
                      },
                      {
                        title: '本表列',
                        render: (_, rec, idx) => (
                          <Select
                            mode="multiple"
                            size="small"
                            style={{ width: 160 }}
                            value={rec.columns}
                            onChange={(cols) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.foreignKeys];
                                next[idx] = { ...next[idx], columns: cols };
                                return { ...prev, foreignKeys: next };
                              })
                            }
                            options={columnNames.map((c) => ({ value: c, label: c }))}
                          />
                        )
                      },
                      {
                        title: '引用表',
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.refTable}
                            onChange={(e) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.foreignKeys];
                                next[idx] = { ...next[idx], refTable: e.target.value };
                                return { ...prev, foreignKeys: next };
                              })
                            }
                          />
                        )
                      },
                      {
                        title: '引用列',
                        render: (_, rec, idx) => (
                          <Input
                            size="small"
                            className="qs-mono"
                            value={rec.refColumns.join(',')}
                            onChange={(e) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.foreignKeys];
                                next[idx] = {
                                  ...next[idx],
                                  refColumns: e.target.value.split(',').map((s) => s.trim()).filter(Boolean)
                                };
                                return { ...prev, foreignKeys: next };
                              })
                            }
                          />
                        )
                      },
                      {
                        title: 'ON DELETE',
                        width: 120,
                        render: (_, rec, idx) => (
                          <Select
                            size="small"
                            style={{ width: '100%' }}
                            value={rec.onDelete || 'RESTRICT'}
                            onChange={(v) =>
                              setDraft((prev) => {
                                if (!prev) return prev;
                                const next = [...prev.foreignKeys];
                                next[idx] = { ...next[idx], onDelete: v };
                                return { ...prev, foreignKeys: next };
                              })
                            }
                            options={['RESTRICT', 'CASCADE', 'SET NULL', 'NO ACTION'].map((o) => ({ value: o, label: o }))}
                          />
                        )
                      },
                      {
                        title: '操作',
                        width: 60,
                        render: (_, __, idx) => (
                          <Button
                            size="small"
                            danger
                            type="text"
                            icon={<DeleteOutlined />}
                            onClick={() =>
                              setDraft((prev) =>
                                prev ? { ...prev, foreignKeys: prev.foreignKeys.filter((_, i) => i !== idx) } : prev
                              )
                            }
                          />
                        )
                      }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'constraints',
              label: `约束/触发器 (${draft.constraints.length + (draft.triggers?.length || 0)})`,
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={12}>
                  <Button
                    size="small"
                    icon={<PlusOutlined />}
                    onClick={() =>
                      setDraft((prev) =>
                        prev
                          ? {
                              ...prev,
                              constraints: [
                                ...prev.constraints,
                                { name: `chk_${table}_${prev.constraints.length + 1}`, kind: 'check', definition: 'CHECK (1 = 1)', enabled: true }
                              ]
                            }
                          : prev
                      )
                    }
                  >
                    新增 CHECK 约束
                  </Button>
                  <Table<TableConstraintDef>
                    size="small"
                    pagination={false}
                    rowKey={(_, idx) => `con-${idx}`}
                    dataSource={[...draft.constraints, ...(draft.triggers || [])]}
                    columns={[
                      { title: '名称', dataIndex: 'name', render: (v: string) => <span className="qs-mono">{v}</span> },
                      { title: '类型', dataIndex: 'kind', width: 110, render: (k: string) => <Tag>{k.toUpperCase()}</Tag> },
                      { title: '定义表达式', dataIndex: 'definition', render: (d: string) => <span className="qs-mono">{d}</span> },
                      {
                        title: '状态',
                        dataIndex: 'enabled',
                        width: 90,
                        render: (en?: boolean) => <Tag color={en === false ? 'default' : 'success'}>{en === false ? '禁用' : '启用'}</Tag>
                      }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'partitions',
              label: `分区 (${draft.partitions.length})`,
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={8}>
                  <Button
                    size="small"
                    icon={<PlusOutlined />}
                    onClick={() =>
                      setDraft((prev) =>
                        prev
                          ? {
                              ...prev,
                              partitions: [
                                ...prev.partitions,
                                {
                                  name: `${table}_p_${prev.partitions.length + 1}`,
                                  method: 'RANGE',
                                  expression: 'created_at',
                                  boundSpec: "FOR VALUES FROM ('2027-01-01') TO ('2027-04-01')"
                                }
                              ]
                            }
                          : prev
                      )
                    }
                  >
                    新增分区
                  </Button>
                  <Table<TablePartitionDef>
                    size="small"
                    pagination={false}
                    rowKey={(_, idx) => `part-${idx}`}
                    dataSource={draft.partitions}
                    columns={[
                      { title: '分区名', dataIndex: 'name', render: (v: string) => <span className="qs-mono">{v}</span> },
                      { title: '策略', dataIndex: 'method', width: 100, render: (v?: string) => <Tag>{v || 'RANGE'}</Tag> },
                      { title: '分区键', dataIndex: 'expression', width: 140, render: (v?: string) => <span className="qs-mono">{v || '-'}</span> },
                      { title: '边界定义', dataIndex: 'boundSpec', render: (v?: string) => <span className="qs-mono">{v || '-'}</span> },
                      { title: '估算行数', dataIndex: 'rowsEstimate', width: 110 }
                    ]}
                  />
                </Space>
              )
            },
            {
              key: 'ddl',
              label: 'DDL 预览',
              children: (
                <Space direction="vertical" style={{ width: '100%' }} size={8}>
                  <Space style={{ width: '100%', justifyContent: 'space-between' }}>
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      根据当前结构变更实时生成 ALTER / CREATE DDL
                    </Typography.Text>
                    <Space size={6}>
                      <Button size="small" icon={<ReloadOutlined spin={previewLoading} />} onClick={() => void refreshDdlPreview()}>
                        刷新预览
                      </Button>
                      <Button
                        size="small"
                        icon={<CopyOutlined />}
                        onClick={() => {
                          navigator.clipboard?.writeText(ddlPreview?.ddl || '');
                          message.success('已复制 DDL');
                        }}
                      >
                        复制 DDL
                      </Button>
                    </Space>
                  </Space>

                  {ddlPreview?.warnings?.map((w, i) => (
                    <Alert key={i} type="warning" showIcon message={w} />
                  ))}

                  <div style={{ height: 340 }}>
                    <CodeMirrorEditor
                      value={ddlPreview?.ddl || '-- 正在生成 DDL 预览...'}
                      language="sql"
                      dialect={asset?.driverKey}
                      readOnly
                    />
                  </div>
                </Space>
              )
            }
          ]}
        />
      </div>
    </div>
  );
};
