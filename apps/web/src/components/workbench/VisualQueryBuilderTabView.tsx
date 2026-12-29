import React, { useMemo, useState } from 'react';
import { Background, Controls, MiniMap, ReactFlow, type Edge, type Node } from '@xyflow/react';
import '@xyflow/react/dist/style.css';
import { Button, Checkbox, Empty, Input, InputNumber, Select, Space, Tag, Typography, message } from 'antd';
import { CodeOutlined, DeleteOutlined, PlusOutlined } from '@ant-design/icons';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';
import type { AssetItem } from '../../types/api';
import {
  generateVisualQuerySql,
  type VisualAggregateItem,
  type VisualFilterItem,
  type VisualJoinEdge,
  type VisualJoinType,
  type VisualTableNode
} from '../../utils/visualQuerySqlGen';

interface VisualQueryBuilderTabViewProps {
  asset: AssetItem | null;
  schemaCompletionMap: Record<string, string[]>;
  onOpenInQuery: (sql: string, title?: string, assetId?: string) => void;
}

export const VisualQueryBuilderTabView: React.FC<VisualQueryBuilderTabViewProps> = ({
  asset,
  schemaCompletionMap,
  onOpenInQuery
}) => {
  const availableTables = useMemo(() => Object.keys(schemaCompletionMap).sort(), [schemaCompletionMap]);
  const [pickTable, setPickTable] = useState<string>('');
  const [tables, setTables] = useState<VisualTableNode[]>([]);
  const [joins, setJoins] = useState<VisualJoinEdge[]>([]);
  const [filters, setFilters] = useState<VisualFilterItem[]>([]);
  const [aggregates, setAggregates] = useState<VisualAggregateItem[]>([]);
  const [orderBy, setOrderBy] = useState('');
  const [orderDir, setOrderDir] = useState<'ASC' | 'DESC'>('DESC');
  const [limit, setLimit] = useState(100);

  const addTable = () => {
    const raw = pickTable || availableTables[0];
    if (!raw) {
      message.info('当前连接尚未加载表结构，请先展开左侧目录');
      return;
    }
    const parts = raw.split('.');
    const tableName = parts[parts.length - 1];
    const schema = parts.length > 1 ? parts[parts.length - 2] : undefined;
    const alias = `t${tables.length + 1}`;
    const cols = schemaCompletionMap[raw] || ['id'];
    setTables((prev) => [
      ...prev,
      { id: `${alias}-${tableName}`, schema, table: tableName, alias, selectedColumns: cols.slice(0, 6), columns: cols }
    ]);
  };

  const addJoin = () => {
    if (tables.length < 2) {
      message.info('至少需要 2 个表节点才能添加 JOIN');
      return;
    }
    const a = tables[tables.length - 2];
    const b = tables[tables.length - 1];
    setJoins((prev) => [
      ...prev,
      {
        id: `j-${Date.now()}`,
        sourceTableId: a.id,
        sourceColumn: a.columns[0] || 'id',
        targetTableId: b.id,
        targetColumn: b.columns[0] || 'id',
        joinType: 'INNER'
      }
    ]);
  };

  const addFilter = () => {
    const t = tables[0];
    setFilters((prev) => [
      ...prev,
      { id: `f-${Date.now()}`, tableAlias: t?.alias || '', column: t?.columns[0] || '', op: '=', value: '' }
    ]);
  };

  const generatedSql = useMemo(
    () =>
      generateVisualQuerySql({
        tables,
        joins,
        filters,
        aggregates,
        groupBy: [],
        orderBy: orderBy || undefined,
        orderDir,
        limit,
        dialect: asset?.driverKey
      }),
    [tables, joins, filters, aggregates, orderBy, orderDir, limit, asset?.driverKey]
  );

  const flowNodes = useMemo<Node[]>(
    () =>
      tables.map((t, idx) => ({
        id: t.id,
        position: { x: 40 + (idx % 3) * 280, y: 40 + Math.floor(idx / 3) * 220 },
        data: {
          label: (
            <div style={{ minWidth: 190, textAlign: 'left', fontSize: 12 }}>
              <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 4 }}>
                <strong className="qs-mono">{t.table} ({t.alias})</strong>
                <Button
                  size="small"
                  type="text"
                  danger
                  icon={<DeleteOutlined style={{ fontSize: 11 }} />}
                  onClick={() => {
                    setTables((prev) => prev.filter((x) => x.id !== t.id));
                    setJoins((prev) => prev.filter((j) => j.sourceTableId !== t.id && j.targetTableId !== t.id));
                  }}
                />
              </div>
              <div style={{ maxHeight: 110, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 2 }}>
                {t.columns.slice(0, 12).map((col) => (
                  <Checkbox
                    key={col}
                    checked={t.selectedColumns.includes(col)}
                    onChange={(e) =>
                      setTables((prev) =>
                        prev.map((x) =>
                          x.id === t.id
                            ? {
                                ...x,
                                selectedColumns: e.target.checked
                                  ? [...x.selectedColumns, col]
                                  : x.selectedColumns.filter((c) => c !== col)
                              }
                            : x
                        )
                      )
                    }
                  >
                    <span className="qs-mono" style={{ fontSize: 11 }}>{col}</span>
                  </Checkbox>
                ))}
              </div>
            </div>
          )
        }
      })),
    [tables]
  );

  const flowEdges = useMemo<Edge[]>(
    () =>
      joins.map((j) => ({
        id: j.id,
        source: j.sourceTableId,
        target: j.targetTableId,
        label: `${j.joinType}: ${j.sourceColumn} = ${j.targetColumn}`
      })),
    [joins]
  );

  return (
    <div style={{ display: 'flex', flexDirection: 'column', height: '100%', padding: 8, gap: 8 }}>
      <Space wrap size={6}>
        <Tag color="geekblue">可视化查询构建器</Tag>
        <Select
          size="small"
          showSearch
          style={{ width: 230 }}
          placeholder="选择表节点"
          value={pickTable || undefined}
          onChange={setPickTable}
          options={availableTables.map((t) => ({ value: t, label: t }))}
        />
        <Button size="small" icon={<PlusOutlined />} onClick={addTable}>添加表</Button>
        <Button size="small" onClick={addJoin} disabled={tables.length < 2}>添加 JOIN</Button>
        <Button size="small" onClick={addFilter} disabled={tables.length === 0}>添加条件</Button>
        <Button
          size="small"
          onClick={() => setAggregates((prev) => [...prev, { fn: 'COUNT', tableAlias: '', column: '*', alias: 'cnt' }])}
          disabled={tables.length === 0}
        >
          + COUNT(*)
        </Button>
        <span>排序:</span>
        <Input size="small" style={{ width: 120 }} placeholder="t1.id" value={orderBy} onChange={(e) => setOrderBy(e.target.value)} />
        <Select size="small" style={{ width: 78 }} value={orderDir} onChange={setOrderDir} options={[{ value: 'ASC', label: 'ASC' }, { value: 'DESC', label: 'DESC' }]} />
        <span>LIMIT</span>
        <InputNumber size="small" min={1} max={10000} value={limit} onChange={(v) => setLimit(Number(v) || 100)} style={{ width: 76 }} />
        <Button
          size="small"
          type="primary"
          icon={<CodeOutlined />}
          disabled={tables.length === 0}
          onClick={() => onOpenInQuery(generatedSql, '可视化构建查询', asset?.id)}
        >
          在查询页执行
        </Button>
      </Space>

      <div style={{ flex: 1, minHeight: 0 }}>
        <SplitPane
          direction="vertical"
          storageKey="quesail_vqb_split_v1"
          defaultRatio={0.62}
          first={
            tables.length === 0 ? (
              <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
                <Empty description="从上方选择表并点击「添加表」，连线配置 JOIN 与筛选条件自动生成 SQL" />
              </div>
            ) : (
              <ReactFlow nodes={flowNodes} edges={flowEdges} fitView>
                <Background />
                <Controls />
                <MiniMap />
              </ReactFlow>
            )
          }
          second={
            <div style={{ display: 'flex', flexDirection: 'column', height: '100%', gap: 6, paddingTop: 6 }}>
              {joins.map((j) => (
                <Space key={j.id} size={4} wrap>
                  <Select
                    size="small"
                    style={{ width: 92 }}
                    value={j.joinType}
                    onChange={(v) => setJoins((prev) => prev.map((x) => (x.id === j.id ? { ...x, joinType: v as VisualJoinType } : x)))}
                    options={['INNER', 'LEFT', 'RIGHT', 'FULL'].map((jt) => ({ value: jt, label: jt }))}
                  />
                  <Typography.Text className="qs-mono" style={{ fontSize: 11.5 }}>{j.sourceColumn} = {j.targetColumn}</Typography.Text>
                  <Button size="small" type="link" danger onClick={() => setJoins((prev) => prev.filter((x) => x.id !== j.id))}>删除</Button>
                </Space>
              ))}
              {filters.map((f) => (
                <Space key={f.id} size={4} wrap>
                  <Input size="small" style={{ width: 64 }} value={f.tableAlias} onChange={(e) => setFilters((prev) => prev.map((x) => (x.id === f.id ? { ...x, tableAlias: e.target.value } : x)))} />
                  <Input size="small" style={{ width: 120 }} placeholder="列名" value={f.column} onChange={(e) => setFilters((prev) => prev.map((x) => (x.id === f.id ? { ...x, column: e.target.value } : x)))} />
                  <Select size="small" style={{ width: 110 }} value={f.op} onChange={(v) => setFilters((prev) => prev.map((x) => (x.id === f.id ? { ...x, op: v } : x)))} options={['=', '!=', '>', '>=', '<', '<=', 'LIKE', 'IS NULL', 'IS NOT NULL'].map((o) => ({ value: o, label: o }))} />
                  {f.op !== 'IS NULL' && f.op !== 'IS NOT NULL' && (
                    <Input size="small" style={{ width: 140 }} placeholder="值" value={f.value} onChange={(e) => setFilters((prev) => prev.map((x) => (x.id === f.id ? { ...x, value: e.target.value } : x)))} />
                  )}
                  <Button size="small" type="link" danger onClick={() => setFilters((prev) => prev.filter((x) => x.id !== f.id))}>删除</Button>
                </Space>
              ))}
              <div style={{ flex: 1, minHeight: 90 }}>
                <CodeMirrorEditor value={generatedSql} language="sql" dialect={asset?.driverKey} readOnly />
              </div>
            </div>
          }
        />
      </div>
    </div>
  );
};
