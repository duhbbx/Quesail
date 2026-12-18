import React, { useMemo, useState } from 'react';
import { Alert, Button, Empty, Input, Segmented, Select, Space, Table, Tag, Typography, message } from 'antd';
import {
  CodeOutlined,
  DiffOutlined,
  PlayCircleOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, TableColumnDef, TableDetailResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';
import { discoverAssetTableDetails } from './tableMetadataHelper';
import { showErrorModal } from '../ErrorDialog';
import { formatQualifiedSqlName, quoteSqlIdentifier } from '../../utils/sqlIdentifiers';

type DiffKind = 'only_source' | 'only_target' | 'modified' | 'identical';

interface ColumnDiffRow {
  column: string;
  sourceType: string;
  targetType: string;
  status: DiffKind;
}

interface TableDiffItem {
  key: string;
  schema: string;
  table: string;
  status: DiffKind;
  source?: TableDetailResponse;
  target?: TableDetailResponse;
  columnDiffs: ColumnDiffRow[];
  syncSql: string;
}

interface SchemaCompareTabViewProps {
  dbAssets: AssetItem[];
  defaultSourceAssetId?: string;
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

function buildCreateTableSql(d: TableDetailResponse, dialect?: string): string {
  const fullName = formatQualifiedSqlName([d.schema, d.table], dialect);
  const colLines = d.columns.map((col) => {
    const nullPart = col.nullable ? '' : ' NOT NULL';
    const defPart = col.defaultValue ? ` DEFAULT ${col.defaultValue}` : '';
    return `  ${quoteSqlIdentifier(col.name, dialect)} ${col.type}${nullPart}${defPart}`;
  });
  const pks = d.columns.filter((c) => c.primaryKey).map((c) => quoteSqlIdentifier(c.name, dialect));
  if (pks.length > 0) {
    colLines.push(`  PRIMARY KEY (${pks.join(', ')})`);
  }
  const idxLines = (d.indexes || []).map((idx) => {
    const uq = idx.unique ? 'UNIQUE ' : '';
    const idxName = quoteSqlIdentifier(idx.name, dialect);
    const idxCols = idx.columns.map((c) => quoteSqlIdentifier(c, dialect)).join(', ');
    return `CREATE ${uq}INDEX ${idxName} ON ${fullName} (${idxCols});`;
  });
  return [`CREATE TABLE ${fullName} (\n${colLines.join(',\n')}\n);`, ...idxLines].join('\n');
}

function buildSyncSqlForTable(
  source: TableDetailResponse | undefined,
  target: TableDetailResponse | undefined,
  dialect?: string
): { status: DiffKind; columnDiffs: ColumnDiffRow[]; syncSql: string } {
  if (source && !target) {
    return {
      status: 'only_source',
      columnDiffs: source.columns.map((c) => ({
        column: c.name,
        sourceType: c.type,
        targetType: '(缺失)',
        status: 'only_source'
      })),
      syncSql: buildCreateTableSql(source, dialect)
    };
  }
  if (!source && target) {
    const fullName = formatQualifiedSqlName([target.schema, target.table], dialect);
    return {
      status: 'only_target',
      columnDiffs: target.columns.map((c) => ({
        column: c.name,
        sourceType: '(缺失)',
        targetType: c.type,
        status: 'only_target'
      })),
      syncSql: `-- 仅目标库存在表 ${fullName}，按安全策略默认不自动生成 DROP TABLE\n-- DROP TABLE ${fullName};`
    };
  }
  if (!source || !target) {
    return { status: 'identical', columnDiffs: [], syncSql: '' };
  }

  const srcCols = new Map<string, TableColumnDef>();
  source.columns.forEach((c) => srcCols.set(c.name.toLowerCase(), c));
  const tgtCols = new Map<string, TableColumnDef>();
  target.columns.forEach((c) => tgtCols.set(c.name.toLowerCase(), c));

  const allColNames = Array.from(new Set([...srcCols.keys(), ...tgtCols.keys()]));
  const columnDiffs: ColumnDiffRow[] = [];
  const alterStmts: string[] = [];
  const fullName = formatQualifiedSqlName([target.schema, target.table], dialect);
  let hasDiff = false;

  for (const key of allColNames) {
    const sc = srcCols.get(key);
    const tc = tgtCols.get(key);
    if (sc && !tc) {
      hasDiff = true;
      columnDiffs.push({
        column: sc.name,
        sourceType: `${sc.type}${sc.nullable ? '' : ' NOT NULL'}`,
        targetType: '(缺失)',
        status: 'only_source'
      });
      alterStmts.push(
        `ALTER TABLE ${fullName} ADD COLUMN ${quoteSqlIdentifier(sc.name, dialect)} ${sc.type}${sc.nullable ? '' : ' NOT NULL'}${sc.defaultValue ? ` DEFAULT ${sc.defaultValue}` : ''};`
      );
    } else if (!sc && tc) {
      hasDiff = true;
      columnDiffs.push({
        column: tc.name,
        sourceType: '(缺失)',
        targetType: `${tc.type}${tc.nullable ? '' : ' NOT NULL'}`,
        status: 'only_target'
      });
      alterStmts.push(`-- 目标库多出列: ALTER TABLE ${fullName} DROP COLUMN ${quoteSqlIdentifier(tc.name, dialect)};`);
    } else if (sc && tc) {
      const sigS = `${sc.type.toUpperCase()} ${sc.nullable ? 'NULL' : 'NOT NULL'}`;
      const sigT = `${tc.type.toUpperCase()} ${tc.nullable ? 'NULL' : 'NOT NULL'}`;
      if (sigS !== sigT) {
        hasDiff = true;
        columnDiffs.push({ column: sc.name, sourceType: sigS, targetType: sigT, status: 'modified' });
        alterStmts.push(`ALTER TABLE ${fullName} MODIFY COLUMN ${quoteSqlIdentifier(sc.name, dialect)} ${sc.type}${sc.nullable ? '' : ' NOT NULL'};`);
      } else {
        columnDiffs.push({ column: sc.name, sourceType: sigS, targetType: sigT, status: 'identical' });
      }
    }
  }

  // Index diff comparison
  const srcIndexes = new Map<string, { name: string; unique?: boolean; columns: string[] }>();
  (source.indexes || []).forEach((ix) => srcIndexes.set(ix.name.toLowerCase(), ix));
  const tgtIndexes = new Map<string, { name: string; unique?: boolean; columns: string[] }>();
  (target.indexes || []).forEach((ix) => tgtIndexes.set(ix.name.toLowerCase(), ix));
  const allIdxKeys = Array.from(new Set([...srcIndexes.keys(), ...tgtIndexes.keys()]));
  for (const ixKey of allIdxKeys) {
    const si = srcIndexes.get(ixKey);
    const ti = tgtIndexes.get(ixKey);
    if (si && !ti) {
      hasDiff = true;
      columnDiffs.push({
        column: `[INDEX] ${si.name}`,
        sourceType: `${si.unique ? 'UNIQUE ' : ''}(${si.columns.join(', ')})`,
        targetType: '(缺失)',
        status: 'only_source'
      });
      alterStmts.push(
        `CREATE ${si.unique ? 'UNIQUE ' : ''}INDEX ${quoteSqlIdentifier(si.name, dialect)} ON ${fullName} (${si.columns.map((cn) => quoteSqlIdentifier(cn, dialect)).join(', ')});`
      );
    } else if (!si && ti) {
      hasDiff = true;
      columnDiffs.push({
        column: `[INDEX] ${ti.name}`,
        sourceType: '(缺失)',
        targetType: `${ti.unique ? 'UNIQUE ' : ''}(${ti.columns.join(', ')})`,
        status: 'only_target'
      });
      alterStmts.push(`-- 目标库多出索引: DROP INDEX ${quoteSqlIdentifier(ti.name, dialect)};`);
    } else if (si && ti) {
      const sigS = `${si.unique ? 'UNIQUE' : ''} (${si.columns.join(',')})`.toLowerCase();
      const sigT = `${ti.unique ? 'UNIQUE' : ''} (${ti.columns.join(',')})`.toLowerCase();
      if (sigS !== sigT) {
        hasDiff = true;
        columnDiffs.push({ column: `[INDEX] ${si.name}`, sourceType: sigS, targetType: sigT, status: 'modified' });
        alterStmts.push(
          `-- 重建索引 ${si.name}\nDROP INDEX ${quoteSqlIdentifier(ti.name, dialect)};\nCREATE ${si.unique ? 'UNIQUE ' : ''}INDEX ${quoteSqlIdentifier(si.name, dialect)} ON ${fullName} (${si.columns.map((cn) => quoteSqlIdentifier(cn, dialect)).join(', ')});`
        );
      }
    }
  }

  return {
    status: hasDiff ? 'modified' : 'identical',
    columnDiffs,
    syncSql: alterStmts.join('\n') || `-- ${fullName} 结构完全一致`
  };
}

export const SchemaCompareTabView: React.FC<SchemaCompareTabViewProps> = ({
  dbAssets,
  defaultSourceAssetId,
  onOpenInQuery
}) => {
  const { themeSpec, openTicketModal } = useApp();
  const c = themeSpec.colors;

  const [sourceAssetId, setSourceAssetId] = useState<string>(defaultSourceAssetId || dbAssets[0]?.id || '');
  const [targetAssetId, setTargetAssetId] = useState<string>(dbAssets[1]?.id || dbAssets[0]?.id || '');
  const [sourceDb, setSourceDb] = useState<string>('');
  const [targetDb, setTargetDb] = useState<string>('');
  const [sourceDbList, setSourceDbList] = useState<string[]>([]);
  const [targetDbList, setTargetDbList] = useState<string[]>([]);
  const [sourceSchema, setSourceSchema] = useState<string>('');
  const [targetSchema, setTargetSchema] = useState<string>('');
  const [comparing, setComparing] = useState(false);
  const [diffs, setDiffs] = useState<TableDiffItem[]>([]);
  const [selectedKey, setSelectedKey] = useState<string>('');
  const [checkedKeys, setCheckedKeys] = useState<string[]>([]);
  const [statusFilter, setStatusFilter] = useState<'all' | DiffKind>('all');

  const sourceAsset = useMemo(() => dbAssets.find((a) => a.id === sourceAssetId) || null, [dbAssets, sourceAssetId]);
  const targetAsset = useMemo(() => dbAssets.find((a) => a.id === targetAssetId) || null, [dbAssets, targetAssetId]);

  React.useEffect(() => {
    if (!sourceAsset) return;
    setSourceDb(sourceAsset.dbName || '');
    api.getWorkbenchSchema(sourceAsset.id, sourceAsset.dbName || undefined).then((res) => {
      if (Array.isArray(res.databases)) setSourceDbList(res.databases);
    }).catch(() => setSourceDbList([]));
  }, [sourceAsset]);

  React.useEffect(() => {
    if (!targetAsset) return;
    setTargetDb(targetAsset.dbName || '');
    api.getWorkbenchSchema(targetAsset.id, targetAsset.dbName || undefined).then((res) => {
      if (Array.isArray(res.databases)) setTargetDbList(res.databases);
    }).catch(() => setTargetDbList([]));
  }, [targetAsset]);

  const handleCompare = async () => {
    if (!sourceAsset || !targetAsset) return;
    setComparing(true);
    try {
      const [srcRes, tgtRes] = await Promise.all([
        discoverAssetTableDetails(sourceAsset, sourceDb || sourceAsset.dbName, 40),
        discoverAssetTableDetails(targetAsset, targetDb || targetAsset.dbName, 40)
      ]);
      const srcFiltered = sourceSchema.trim()
        ? srcRes.details.filter((d) => (d.schema || '').toLowerCase() === sourceSchema.trim().toLowerCase())
        : srcRes.details;
      const tgtFiltered = targetSchema.trim()
        ? tgtRes.details.filter((d) => (d.schema || '').toLowerCase() === targetSchema.trim().toLowerCase())
        : tgtRes.details;

      const srcMap = new Map<string, TableDetailResponse>();
      srcFiltered.forEach((d) => srcMap.set(d.table.toLowerCase(), d));
      const tgtMap = new Map<string, TableDetailResponse>();
      tgtFiltered.forEach((d) => tgtMap.set(d.table.toLowerCase(), d));

      const allNames = Array.from(new Set([...srcMap.keys(), ...tgtMap.keys()])).sort();
      const computed: TableDiffItem[] = allNames.map((nameKey) => {
        const s = srcMap.get(nameKey);
        const t = tgtMap.get(nameKey);
        const ref = s || t!;
        const { status, columnDiffs, syncSql } = buildSyncSqlForTable(s, t, targetAsset?.driverKey);
        return {
          key: `${ref.schema}.${ref.table}`,
          schema: ref.schema,
          table: ref.table,
          status,
          source: s,
          target: t,
          columnDiffs,
          syncSql
        };
      });
      setDiffs(computed);
      setCheckedKeys(computed.filter((d) => d.status === 'only_source' || d.status === 'modified').map((d) => d.key));
      const firstNonIdentical = computed.find((d) => d.status !== 'identical') || computed[0];
      setSelectedKey(firstNonIdentical?.key || '');
      message.success(`对比完成：共 ${computed.length} 张表`);
    } catch (err) {
      showErrorModal({ key: 'schema-compare', title: '数据库结构对比失败', error: err });
    } finally {
      setComparing(false);
    }
  };

  const counts = useMemo(() => {
    const res = { only_source: 0, only_target: 0, modified: 0, identical: 0 };
    diffs.forEach((d) => {
      res[d.status] += 1;
    });
    return res;
  }, [diffs]);

  const filteredDiffs = useMemo(
    () => (statusFilter === 'all' ? diffs : diffs.filter((d) => d.status === statusFilter)),
    [diffs, statusFilter]
  );

  const selectedDiff = useMemo(
    () => diffs.find((d) => d.key === selectedKey) || filteredDiffs[0] || null,
    [diffs, selectedKey, filteredDiffs]
  );

  const checkedSet = useMemo(() => new Set(checkedKeys), [checkedKeys]);

  const fullSyncScript = useMemo(
    () =>
      diffs
        .filter((d) => checkedSet.has(d.key) && (d.status === 'only_source' || d.status === 'modified' || d.status === 'only_target'))
        .map((d) => `-- [${d.status}] ${d.key}\n${d.syncSql}`)
        .join('\n\n') || '-- 未勾选需同步的表或两侧结构一致',
    [diffs, checkedSet]
  );

  const statusTag = (st: DiffKind) => {
    if (st === 'only_source') return <Tag color="green">源库新增</Tag>;
    if (st === 'only_target') return <Tag color="orange">仅目标库</Tag>;
    if (st === 'modified') return <Tag color="red">结构差异</Tag>;
    return <Tag>一致</Tag>;
  };

  return (
    <div className="qs-flat-pane">
      <div
        style={{
          padding: '6px 10px',
          background: c.bgPanelHeader,
          borderBottom: `1px solid ${c.borderSubtle}`,
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 8,
          flexShrink: 0
        }}
      >
        <Space wrap size={8}>
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              源库 (基准):
            </Typography.Text>
            <Select
              size="small"
              style={{ width: 190 }}
              value={sourceAssetId}
              onChange={setSourceAssetId}
              options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))}
            />
            {sourceDbList.length > 0 && (
              <Select
                size="small"
                style={{ width: 120 }}
                value={sourceDb || undefined}
                onChange={setSourceDb}
                placeholder="源库名"
                options={sourceDbList.map((d) => ({ value: d, label: d }))}
              />
            )}
            <Input
              size="small"
              style={{ width: 100 }}
              value={sourceSchema}
              onChange={(e) => setSourceSchema(e.target.value)}
              placeholder="源 Schema"
              allowClear
            />
          </Space>
          <DiffOutlined style={{ color: c.accent }} />
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              目标库 (待同步):
            </Typography.Text>
            <Select
              size="small"
              style={{ width: 190 }}
              value={targetAssetId}
              onChange={setTargetAssetId}
              options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))}
            />
            {targetDbList.length > 0 && (
              <Select
                size="small"
                style={{ width: 120 }}
                value={targetDb || undefined}
                onChange={setTargetDb}
                placeholder="目标库名"
                options={targetDbList.map((d) => ({ value: d, label: d }))}
              />
            )}
            <Input
              size="small"
              style={{ width: 100 }}
              value={targetSchema}
              onChange={(e) => setTargetSchema(e.target.value)}
              placeholder="目标 Schema"
              allowClear
            />
          </Space>
          <Button
            size="small"
            type="primary"
            icon={<PlayCircleOutlined />}
            loading={comparing}
            onClick={() => void handleCompare()}
          >
            开始结构对比
          </Button>
        </Space>

        <Space size={6}>
          <Button
            size="small"
            icon={<CodeOutlined />}
            disabled={diffs.length === 0}
            onClick={() => onOpenInQuery(fullSyncScript, `结构同步脚本 (${targetAsset?.assetName || ''})`, targetAsset?.id)}
          >
            打开全量同步 SQL
          </Button>
          <Button
            size="small"
            icon={<SendOutlined />}
            disabled={diffs.length === 0}
            onClick={() =>
              openTicketModal({
                sql: fullSyncScript,
                assetId: targetAsset?.id,
                database: targetAsset?.dbName,
                kind: 'ddl_change',
                title: `结构同步: ${sourceAsset?.assetName || ''} -> ${targetAsset?.assetName || ''}`
              })
            }
          >
            同步转工单审批
          </Button>
        </Space>
      </div>

      {diffs.length === 0 ? (
        <div style={{ flex: 1, display: 'flex', alignItems: 'center', justifyContent: 'center', padding: 24 }}>
          <Empty description="选择源库与目标库后，点击「开始结构对比」分析表与列差异并生成同步 DDL" />
        </div>
      ) : (
        <SplitPane
          direction="horizontal"
          storageKey="quesail_wb_schema_compare_split_v1"
          defaultRatio={0.38}
          minFirstPx={260}
          minSecondPx={400}
          first={
            <div className="qs-flat-pane" style={{ borderRight: `1px solid ${c.borderSubtle}` }}>
              <div style={{ padding: 8, borderBottom: `1px solid ${c.borderSubtle}` }}>
                <Segmented
                  size="small"
                  block
                  value={statusFilter}
                  onChange={(v) => setStatusFilter(v as 'all' | DiffKind)}
                  options={[
                    { value: 'all', label: `全部 (${diffs.length})` },
                    { value: 'only_source', label: `新增 (${counts.only_source})` },
                    { value: 'modified', label: `差异 (${counts.modified})` },
                    { value: 'only_target', label: `多余 (${counts.only_target})` },
                    { value: 'identical', label: `一致 (${counts.identical})` }
                  ]}
                />
              </div>
              <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
                <Table
                  size="small"
                  rowKey="key"
                  pagination={false}
                  dataSource={filteredDiffs}
                  rowSelection={{
                    selectedRowKeys: checkedKeys,
                    onChange: (keys) => setCheckedKeys(keys.map(String))
                  }}
                  onRow={(row) => ({
                    onClick: () => setSelectedKey(row.key),
                    style: {
                      cursor: 'pointer',
                      background: row.key === selectedDiff?.key ? c.bgSelected : undefined
                    }
                  })}
                  columns={[
                    { title: '表对象', dataIndex: 'table', render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '状态', dataIndex: 'status', width: 96, render: (st: DiffKind) => statusTag(st) }
                  ]}
                />
              </div>
            </div>
          }
          second={
            selectedDiff ? (
              <div className="qs-flat-pane" style={{ padding: 10, gap: 10, overflow: 'auto' }}>
                <Alert
                  type={selectedDiff.status === 'identical' ? 'success' : selectedDiff.status === 'modified' ? 'warning' : 'info'}
                  showIcon
                  message={`${selectedDiff.key} · 差异详情`}
                />
                <Table
                  size="small"
                  rowKey="column"
                  pagination={false}
                  dataSource={selectedDiff.columnDiffs}
                  columns={[
                    { title: '列名', dataIndex: 'column', render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '源库类型', dataIndex: 'sourceType', render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '目标库类型', dataIndex: 'targetType', render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '差异', dataIndex: 'status', width: 96, render: (st: DiffKind) => statusTag(st) }
                  ]}
                />
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
                  <Typography.Text strong style={{ fontSize: 12.5 }}>
                    增量同步 DDL 预览
                  </Typography.Text>
                  <Button
                    size="small"
                    icon={<CodeOutlined />}
                    onClick={() => onOpenInQuery(selectedDiff.syncSql, `同步 ${selectedDiff.table}`, targetAsset?.id)}
                  >
                    在查询页打开该表 DDL
                  </Button>
                </div>
                <div style={{ minHeight: 180, flex: '1 1 0', display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  <CodeMirrorEditor
                    value={selectedDiff.syncSql}
                    language="sql"
                    dialect={targetAsset?.driverKey}
                    readOnly
                  />
                </div>
              </div>
            ) : (
              <Empty />
            )
          }
        />
      )}
    </div>
  );
};
