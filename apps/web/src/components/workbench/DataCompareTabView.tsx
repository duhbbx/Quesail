import React, { useEffect, useMemo, useState } from 'react';
import { Alert, Button, Empty, Segmented, Select, Space, Table, Tag, Typography, message } from 'antd';
import { CodeOutlined, DiffOutlined, PlayCircleOutlined, SendOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, TableDetailResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';
import { discoverAssetTableDetails } from './tableMetadataHelper';
import { showErrorModal } from '../ErrorDialog';
import { formatQualifiedSqlName, quoteSqlIdentifier } from '../../utils/sqlIdentifiers';

type RowDiffStatus = 'only_source' | 'only_target' | 'modified' | 'identical';

interface DataDiffRow {
  rowId: string;
  keyDisplay: string;
  status: RowDiffStatus;
  sourceVals: Record<string, unknown> | null;
  targetVals: Record<string, unknown> | null;
  changedCols: string[];
  syncSql: string;
}

interface DataCompareTabViewProps {
  dbAssets: AssetItem[];
  defaultSourceAssetId?: string;
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

function sqlLiteral(v: unknown): string {
  if (v === null || v === undefined) return 'NULL';
  if (typeof v === 'number' || typeof v === 'boolean') return String(v);
  return `'${String(v).replace(/'/g, "''")}'`;
}

export const DataCompareTabView: React.FC<DataCompareTabViewProps> = ({
  dbAssets,
  defaultSourceAssetId,
  onOpenInQuery
}) => {
  const { themeSpec, openTicketModal } = useApp();
  const c = themeSpec.colors;

  const [sourceAssetId, setSourceAssetId] = useState<string>(defaultSourceAssetId || dbAssets[0]?.id || '');
  const [targetAssetId, setTargetAssetId] = useState<string>(dbAssets[1]?.id || dbAssets[0]?.id || '');

  const [srcTables, setSrcTables] = useState<TableDetailResponse[]>([]);
  const [tgtTables, setTgtTables] = useState<TableDetailResponse[]>([]);
  const [srcTableName, setSrcTableName] = useState<string>('');
  const [tgtTableName, setTgtTableName] = useState<string>('');
  const [keyColumn, setKeyColumn] = useState<string>('');

  const [comparing, setComparing] = useState(false);
  const [diffRows, setDiffRows] = useState<DataDiffRow[]>([]);
  const [statusFilter, setStatusFilter] = useState<'all' | RowDiffStatus>('all');
  const [selectedRowId, setSelectedRowId] = useState<string>('');

  const srcAsset = useMemo(() => dbAssets.find((a) => a.id === sourceAssetId) || null, [dbAssets, sourceAssetId]);
  const tgtAsset = useMemo(() => dbAssets.find((a) => a.id === targetAssetId) || null, [dbAssets, targetAssetId]);

  useEffect(() => {
    if (!srcAsset) return;
    let active = true;
    discoverAssetTableDetails(srcAsset, srcAsset.dbName, 30)
      .then((res) => {
        if (!active) return;
        setSrcTables(res.details);
        if (res.details[0]) setSrcTableName(res.details[0].table);
      })
      .catch(() => {
        if (active) setSrcTables([]);
      });
    return () => {
      active = false;
    };
  }, [srcAsset]);

  useEffect(() => {
    if (!tgtAsset) return;
    let active = true;
    discoverAssetTableDetails(tgtAsset, tgtAsset.dbName, 30)
      .then((res) => {
        if (!active) return;
        setTgtTables(res.details);
        if (res.details[0]) setTgtTableName(res.details[0].table);
      })
      .catch(() => {
        if (active) setTgtTables([]);
      });
    return () => {
      active = false;
    };
  }, [tgtAsset]);

  const activeSrcDetail = useMemo(
    () => srcTables.find((t) => t.table === srcTableName) || srcTables[0] || null,
    [srcTables, srcTableName]
  );

  useEffect(() => {
    if (activeSrcDetail) {
      const pk = activeSrcDetail.columns.find((col) => col.primaryKey)?.name || activeSrcDetail.columns[0]?.name || '';
      setKeyColumn(pk);
    }
  }, [activeSrcDetail]);

  const handleCompare = async () => {
    if (!srcAsset || !tgtAsset || !srcTableName || !tgtTableName) return;
    setComparing(true);
    try {
      const srcDetail = srcTables.find((t) => t.table === srcTableName);
      const tgtDetail = tgtTables.find((t) => t.table === tgtTableName);
      const srcSchema = srcDetail?.schema || 'public';
      const tgtSchema = tgtDetail?.schema || 'public';
      const targetDialect = tgtAsset?.driverKey;
      const fullTarget = formatQualifiedSqlName([tgtSchema, tgtTableName], targetDialect);

      const [sData, tData] = await Promise.all([
        api.getTableData(srcAsset.id, { database: srcAsset.dbName, schema: srcSchema, table: srcTableName, page: 1, pageSize: 500 }),
        api.getTableData(tgtAsset.id, { database: tgtAsset.dbName, schema: tgtSchema, table: tgtTableName, page: 1, pageSize: 500 })
      ]);

      const matchKey = keyColumn || sData.primaryKeyColumns[0] || sData.columns[0];
      const quotedMatchKey = quoteSqlIdentifier(matchKey, targetDialect);
      const sKeyIdx = sData.columns.indexOf(matchKey);
      const tKeyIdx = tData.columns.indexOf(matchKey);
      if (sKeyIdx < 0 || tKeyIdx < 0) {
        message.warning(`双方表均需包含对比主键列 "${matchKey}"`);
        setComparing(false);
        return;
      }

      const toRecord = (cols: string[], row: unknown[]) => {
        const rec: Record<string, unknown> = {};
        cols.forEach((cn, i) => {
          rec[cn] = row[i];
        });
        return rec;
      };

      const sMap = new Map<string, Record<string, unknown>>();
      sData.rows.forEach((r) => {
        const kv = String(r[sKeyIdx] ?? '');
        sMap.set(kv, toRecord(sData.columns, r));
      });
      const tMap = new Map<string, Record<string, unknown>>();
      tData.rows.forEach((r) => {
        const kv = String(r[tKeyIdx] ?? '');
        tMap.set(kv, toRecord(tData.columns, r));
      });

      const allKeys = Array.from(new Set([...sMap.keys(), ...tMap.keys()]));
      const sharedCols = sData.columns.filter((cn) => tData.columns.includes(cn));

      const diffs: DataDiffRow[] = allKeys.map((kVal, idx) => {
        const sv = sMap.get(kVal) || null;
        const tv = tMap.get(kVal) || null;
        if (sv && !tv) {
          const cols = Object.keys(sv);
          const quotedCols = cols.map((cn) => quoteSqlIdentifier(cn, targetDialect));
          const vals = cols.map((cn) => sqlLiteral(sv[cn]));
          return {
            rowId: `r-${idx}`,
            keyDisplay: kVal,
            status: 'only_source',
            sourceVals: sv,
            targetVals: null,
            changedCols: cols,
            syncSql: `INSERT INTO ${fullTarget} (${quotedCols.join(', ')}) VALUES (${vals.join(', ')});`
          };
        }
        if (!sv && tv) {
          return {
            rowId: `r-${idx}`,
            keyDisplay: kVal,
            status: 'only_target',
            sourceVals: null,
            targetVals: tv,
            changedCols: Object.keys(tv),
            syncSql: `DELETE FROM ${fullTarget} WHERE ${quotedMatchKey} = ${sqlLiteral(tv[matchKey])};`
          };
        }
        const changed = sharedCols.filter((cn) => String(sv?.[cn] ?? 'NULL') !== String(tv?.[cn] ?? 'NULL'));
        if (changed.length > 0 && sv) {
          const setClause = changed
            .map((cn) => `${quoteSqlIdentifier(cn, targetDialect)} = ${sqlLiteral(sv[cn])}`)
            .join(', ');
          return {
            rowId: `r-${idx}`,
            keyDisplay: kVal,
            status: 'modified',
            sourceVals: sv,
            targetVals: tv,
            changedCols: changed,
            syncSql: `UPDATE ${fullTarget} SET ${setClause} WHERE ${quotedMatchKey} = ${sqlLiteral(sv[matchKey])};`
          };
        }
        return {
          rowId: `r-${idx}`,
          keyDisplay: kVal,
          status: 'identical',
          sourceVals: sv,
          targetVals: tv,
          changedCols: [],
          syncSql: ''
        };
      });

      setDiffRows(diffs);
      const firstDiff = diffs.find((d) => d.status !== 'identical') || diffs[0];
      setSelectedRowId(firstDiff?.rowId || '');
      message.success(`数据行级对比完成：共扫描 ${diffs.length} 个主键记录`);
    } catch (err) {
      showErrorModal({ key: 'data-compare', title: '数据行级对比失败', error: err });
    } finally {
      setComparing(false);
    }
  };

  const counts = useMemo(() => {
    const out = { only_source: 0, only_target: 0, modified: 0, identical: 0 };
    diffRows.forEach((d) => {
      out[d.status] += 1;
    });
    return out;
  }, [diffRows]);

  const filteredRows = useMemo(
    () => (statusFilter === 'all' ? diffRows : diffRows.filter((d) => d.status === statusFilter)),
    [diffRows, statusFilter]
  );

  const selectedDiff = useMemo(
    () => diffRows.find((d) => d.rowId === selectedRowId) || filteredRows[0] || null,
    [diffRows, selectedRowId, filteredRows]
  );

  const fullSyncSql = useMemo(
    () => diffRows.filter((d) => d.syncSql).map((d) => d.syncSql).join('\n') || '-- 两侧数据完全一致',
    [diffRows]
  );

  const renderStatus = (st: RowDiffStatus) => {
    if (st === 'only_source') return <Tag color="green">源库新增行</Tag>;
    if (st === 'only_target') return <Tag color="orange">仅目标库存在</Tag>;
    if (st === 'modified') return <Tag color="red">字段差异</Tag>;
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
        <Space wrap size={6}>
          <Select
            size="small"
            style={{ width: 170 }}
            value={sourceAssetId}
            onChange={setSourceAssetId}
            options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))}
          />
          <Select
            size="small"
            style={{ width: 140 }}
            value={srcTableName}
            onChange={(t) => {
              setSrcTableName(t);
              if (tgtTables.some((x) => x.table === t)) setTgtTableName(t);
            }}
            options={srcTables.map((t) => ({ value: t.table, label: t.table }))}
          />
          <DiffOutlined style={{ color: c.accent }} />
          <Select
            size="small"
            style={{ width: 170 }}
            value={targetAssetId}
            onChange={setTargetAssetId}
            options={dbAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.envTier})` }))}
          />
          <Select
            size="small"
            style={{ width: 140 }}
            value={tgtTableName}
            onChange={setTgtTableName}
            options={tgtTables.map((t) => ({ value: t.table, label: t.table }))}
          />
          <Select
            size="small"
            style={{ width: 120 }}
            placeholder="关联主键"
            value={keyColumn}
            onChange={setKeyColumn}
            options={(activeSrcDetail?.columns || []).map((col) => ({ value: col.name, label: `Key: ${col.name}` }))}
          />
          <Button size="small" type="primary" icon={<PlayCircleOutlined />} loading={comparing} onClick={() => void handleCompare()}>
            开始对比
          </Button>
        </Space>

        <Space size={6}>
          <Button
            size="small"
            icon={<CodeOutlined />}
            disabled={diffRows.length === 0}
            onClick={() => onOpenInQuery(fullSyncSql, `数据同步 SQL (${tgtTableName})`, tgtAsset?.id)}
          >
            打开同步 SQL
          </Button>
          <Button
            size="small"
            icon={<SendOutlined />}
            disabled={diffRows.length === 0}
            onClick={() =>
              openTicketModal({
                sql: fullSyncSql,
                assetId: tgtAsset?.id,
                database: tgtAsset?.dbName,
                kind: 'dml_change',
                title: `数据同步: ${srcTableName} -> ${tgtTableName}`
              })
            }
          >
            转审批工单
          </Button>
        </Space>
      </div>

      {diffRows.length === 0 ? (
        <div style={{ flex: 1, display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
          <Empty description="选择源表与目标表及关联主键列后，点击「开始对比」进行行级差异核对（每侧最多拉取 500 行）" />
        </div>
      ) : (
        <SplitPane
          direction="horizontal"
          storageKey="quesail_wb_data_compare_split_v1"
          defaultRatio={0.42}
          minFirstPx={280}
          minSecondPx={380}
          first={
            <div className="qs-flat-pane" style={{ borderRight: `1px solid ${c.borderSubtle}` }}>
              <div style={{ padding: 8, borderBottom: `1px solid ${c.borderSubtle}` }}>
                <Segmented
                  size="small"
                  block
                  value={statusFilter}
                  onChange={(v) => setStatusFilter(v as 'all' | RowDiffStatus)}
                  options={[
                    { value: 'all', label: `全部 (${diffRows.length})` },
                    { value: 'only_source', label: `新增 (${counts.only_source})` },
                    { value: 'modified', label: `修改 (${counts.modified})` },
                    { value: 'only_target', label: `多出 (${counts.only_target})` },
                    { value: 'identical', label: `一致 (${counts.identical})` }
                  ]}
                />
              </div>
              <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
                <Table
                  size="small"
                  rowKey="rowId"
                  pagination={{ pageSize: 50, size: 'small' }}
                  dataSource={filteredRows}
                  onRow={(row) => ({
                    onClick: () => setSelectedRowId(row.rowId),
                    style: {
                      cursor: 'pointer',
                      background: row.rowId === selectedDiff?.rowId ? c.bgSelected : undefined
                    }
                  })}
                  columns={[
                    { title: `主键 (${keyColumn})`, dataIndex: 'keyDisplay', render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '状态', dataIndex: 'status', width: 105, render: (st: RowDiffStatus) => renderStatus(st) },
                    {
                      title: '差异列数',
                      width: 80,
                      render: (_, r) => <Typography.Text type="secondary">{r.changedCols.length}</Typography.Text>
                    }
                  ]}
                />
              </div>
            </div>
          }
          second={
            selectedDiff ? (
              <div className="qs-flat-pane" style={{ padding: 10, gap: 10, overflow: 'auto' }}>
                <Alert
                  type={selectedDiff.status === 'identical' ? 'success' : 'info'}
                  showIcon
                  message={`主键 ${keyColumn} = ${selectedDiff.keyDisplay}`}
                />
                <Table
                  size="small"
                  pagination={false}
                  rowKey="col"
                  dataSource={Array.from(
                    new Set([
                      ...Object.keys(selectedDiff.sourceVals || {}),
                      ...Object.keys(selectedDiff.targetVals || {})
                    ])
                  ).map((cn) => ({
                    col: cn,
                    src: selectedDiff.sourceVals ? selectedDiff.sourceVals[cn] : undefined,
                    tgt: selectedDiff.targetVals ? selectedDiff.targetVals[cn] : undefined,
                    diff: selectedDiff.changedCols.includes(cn)
                  }))}
                  columns={[
                    { title: '字段', dataIndex: 'col', width: 150, render: (v: string) => <span className="qs-mono">{v}</span> },
                    {
                      title: '源库值',
                      dataIndex: 'src',
                      render: (val: unknown, row) => (
                        <span className="qs-mono" style={{ color: row.diff ? c.success : c.textPrimary }}>
                          {val === undefined ? '(无行)' : val === null ? 'NULL' : String(val)}
                        </span>
                      )
                    },
                    {
                      title: '目标库值',
                      dataIndex: 'tgt',
                      render: (val: unknown, row) => (
                        <span className="qs-mono" style={{ color: row.diff ? c.danger : c.textPrimary }}>
                          {val === undefined ? '(无行)' : val === null ? 'NULL' : String(val)}
                        </span>
                      )
                    }
                  ]}
                />
                <Typography.Text strong style={{ fontSize: 12 }}>
                  单行同步 DML 预览
                </Typography.Text>
                <div style={{ height: 150, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  <CodeMirrorEditor
                    value={selectedDiff.syncSql || '-- 无需变更'}
                    language="sql"
                    dialect={tgtAsset?.driverKey}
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
