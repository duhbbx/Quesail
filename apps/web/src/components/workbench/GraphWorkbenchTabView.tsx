import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Descriptions,
  Empty,
  Input,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  BranchesOutlined,
  CodeOutlined,
  DeploymentUnitOutlined,
  PlayCircleOutlined,
  ReloadOutlined,
  SendOutlined,
  TableOutlined,
  ZoomInOutlined,
  ZoomOutOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, QueryResultResponse } from '../../types/api';
import { canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { SplitPane } from './SplitPane';

interface GraphWorkbenchTabViewProps {
  initialAssetId?: string;
  initialDatabase?: string;
  assets: AssetItem[];
  onSubmitTicket: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

interface GraphNode {
  id: string;
  label: string;
  caption: string;
  props: Record<string, unknown>;
}

interface GraphEdge {
  id: string;
  source: string;
  target: string;
  label: string;
  props: Record<string, unknown>;
}

function tryParseJson(val: unknown): unknown {
  if (typeof val !== 'string') return val;
  const t = val.trim();
  if (!t.startsWith('{') && !t.startsWith('[')) return val;
  try {
    return JSON.parse(t);
  } catch {
    return val;
  }
}

function extractGraphModel(res: QueryResultResponse | null): {
  nodes: GraphNode[];
  edges: GraphEdge[];
} {
  if (!res || !Array.isArray(res.rows)) return { nodes: [], edges: [] };
  const nodeMap = new Map<string, GraphNode>();
  const edgeMap = new Map<string, GraphEdge>();

  const ensureNode = (rawId: string, label: string, caption: string, props: Record<string, unknown>) => {
    const existing = nodeMap.get(rawId);
    if (!existing) {
      nodeMap.set(rawId, { id: rawId, label, caption, props });
    } else if (Object.keys(props).length > Object.keys(existing.props).length) {
      nodeMap.set(rawId, { id: rawId, label: label || existing.label, caption: caption || existing.caption, props });
    }
  };

  const inspectValue = (val: unknown) => {
    const parsed = tryParseJson(val);
    if (!parsed || typeof parsed !== 'object') return;
    if (Array.isArray(parsed)) {
      parsed.forEach(inspectValue);
      return;
    }
    const obj = parsed as Record<string, unknown>;

    // Path shape { nodes: [...], relationships/edges: [...] }
    if (Array.isArray(obj.nodes)) {
      obj.nodes.forEach(inspectValue);
    }
    if (Array.isArray(obj.relationships)) {
      obj.relationships.forEach(inspectValue);
    }
    if (Array.isArray(obj.edges)) {
      obj.edges.forEach(inspectValue);
    }

    // Neo4j / Nebula Edge object
    const srcVal = obj.start ?? obj.startNode ?? obj.src ?? obj.source;
    const dstVal = obj.end ?? obj.endNode ?? obj.dst ?? obj.target;
    if (srcVal !== undefined && dstVal !== undefined) {
      const sId = String(srcVal);
      const tId = String(dstVal);
      const relLabel = String(obj.type ?? obj.label ?? obj.edgeName ?? 'REL');
      const eId = String(obj.id ?? `${sId}->${relLabel}->${tId}`);
      const props =
        obj.properties && typeof obj.properties === 'object'
          ? (obj.properties as Record<string, unknown>)
          : obj;
      edgeMap.set(eId, { id: eId, source: sId, target: tId, label: relLabel, props });
      ensureNode(sId, 'Vertex', sId, {});
      ensureNode(tId, 'Vertex', tId, {});
      return;
    }

    // Neo4j / Nebula Node object
    if (obj.identity !== undefined || obj.vid !== undefined || Array.isArray(obj.labels) || Array.isArray(obj.tags)) {
      const id = String(obj.identity ?? obj.vid ?? obj.id ?? JSON.stringify(obj).slice(0, 24));
      const labels = Array.isArray(obj.labels)
        ? obj.labels.map(String)
        : Array.isArray(obj.tags)
        ? obj.tags.map(String)
        : typeof obj.label === 'string'
        ? [obj.label]
        : ['Node'];
      const props =
        obj.properties && typeof obj.properties === 'object'
          ? (obj.properties as Record<string, unknown>)
          : obj;
      const caption = String(props.name ?? props.title ?? props.code ?? id);
      ensureNode(id, labels[0] || 'Node', caption, props);
    }
  };

  for (const row of res.rows) {
    for (const cell of row) {
      inspectValue(cell);
    }
    // Also detect simple 3-column (src, rel, dst) scalar tuple if columns suggest edge list
    if (res.columns.length >= 3 && row.length >= 3) {
      const colsLower = res.columns.map((x) => x.toLowerCase());
      const hasTriplet =
        (colsLower[0].includes('src') || colsLower[0].includes('from') || colsLower[0].includes('source')) &&
        (colsLower[2].includes('dst') || colsLower[2].includes('to') || colsLower[2].includes('target'));
      if (hasTriplet && row[0] !== null && row[2] !== null) {
        const s = String(row[0]);
        const r = String(row[1] ?? 'REL');
        const t = String(row[2]);
        ensureNode(s, 'Node', s, {});
        ensureNode(t, 'Node', t, {});
        edgeMap.set(`${s}-${r}-${t}`, { id: `${s}-${r}-${t}`, source: s, target: t, label: r, props: {} });
      }
    }
  }

  return {
    nodes: Array.from(nodeMap.values()).slice(0, 80),
    edges: Array.from(edgeMap.values()).slice(0, 120)
  };
}

function isGraphWriteQuery(q: string): boolean {
  const upper = q.replace(/\/\/.*$/gm, '').replace(/--.*$/gm, '').toUpperCase();
  return /\b(CREATE|MERGE|DELETE|DETACH|SET|REMOVE|DROP|INSERT|UPDATE|UPSERT|ALTER|ADD|CLEAR|SUBMIT|REBUILD)\b/.test(
    upper
  );
}

export const GraphWorkbenchTabView: React.FC<GraphWorkbenchTabViewProps> = ({
  initialAssetId,
  initialDatabase,
  assets,
  onSubmitTicket
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;
  const ed = themeSpec.editor;

  const graphAssets = useMemo(
    () => assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'graph'),
    [assets]
  );
  const candidateAssets = graphAssets.length > 0 ? graphAssets : assets;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(
    initialAssetId || candidateAssets[0]?.id || ''
  );
  useEffect(() => {
    if (initialAssetId) setSelectedAssetId(initialAssetId);
  }, [initialAssetId]);

  const targetAsset = useMemo(
    () => candidateAssets.find((a) => a.id === selectedAssetId) || candidateAssets[0] || null,
    [candidateAssets, selectedAssetId]
  );
  const isNebula = (targetAsset?.driverKey || '').toLowerCase().includes('nebula');

  const [spaceDb, setSpaceDb] = useState(initialDatabase || targetAsset?.dbName || '');
  useEffect(() => {
    setSpaceDb(initialDatabase || targetAsset?.dbName || '');
  }, [initialDatabase, targetAsset?.id, targetAsset?.dbName]);

  const canDirectWrite = useMemo(
    () => canWriteAssetDirectly(targetAsset, hasCapability('query:write_direct'), spaceDb),
    [targetAsset, hasCapability, spaceDb]
  );

  const [queryText, setQueryText] = useState(
    isNebula
      ? 'SHOW SPACES;'
      : 'MATCH (n)-[r]->(m) RETURN n, r, m LIMIT 25;'
  );
  useEffect(() => {
    setQueryText(
      isNebula
        ? 'SHOW TAGS;\nSHOW EDGES;'
        : 'MATCH (n)-[r]->(m) RETURN n, r, m LIMIT 25;'
    );
    setResult(null);
    setSelectedEntity(null);
  }, [targetAsset?.id, isNebula]);

  const [loading, setLoading] = useState(false);
  const [result, setResult] = useState<QueryResultResponse | null>(null);
  const [zoom, setZoom] = useState(1);
  const [selectedEntity, setSelectedEntity] = useState<
    | { kind: 'node'; item: GraphNode }
    | { kind: 'edge'; item: GraphEdge }
    | null
  >(null);

  const runGraphQuery = useCallback(
    async (overrideSql?: string) => {
      if (!targetAsset) return;
      const q = (overrideSql ?? queryText).trim();
      if (!q) return;

      if (isGraphWriteQuery(q) && !canDirectWrite) {
        onSubmitTicket(
          q,
          `${isNebula ? 'NebulaGraph nGQL' : 'Neo4j Cypher'} 变更工单 (${targetAsset.assetName})`,
          targetAsset.id,
          spaceDb
        );
        return;
      }

      setLoading(true);
      try {
        const res = await api.runWorkbenchQuery(targetAsset.id, {
          database: spaceDb || targetAsset.dbName || '',
          sql: q,
          maxRows: 500
        });
        if (res.error) throw new Error(res.error);
        setResult(res);
        setSelectedEntity(null);
        message.success(`查询完成 · 返回 ${res.rows?.length || 0} 行`);
      } catch (err) {
        showErrorModal({
          key: `graph-query:${targetAsset.id}`,
          title: `${targetAsset.assetName} 图查询执行失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoading(false);
      }
    },
    [targetAsset, queryText, spaceDb, canDirectWrite, isNebula, onSubmitTicket]
  );

  const graphModel = useMemo(() => extractGraphModel(result), [result]);

  const labelPalette = useMemo(
    () => [c.accent, c.success, c.warning, ed.keyword, ed.stringLiteral, ed.functionName, ed.number, c.danger],
    [c, ed]
  );

  const colorForLabel = useCallback(
    (label: string) => {
      let hash = 0;
      for (let i = 0; i < label.length; i++) {
        hash = (hash * 31 + label.charCodeAt(i)) >>> 0;
      }
      return labelPalette[hash % labelPalette.length];
    },
    [labelPalette]
  );

  // Circular layout centered at (360, 210)
  const nodePositions = useMemo(() => {
    const pos = new Map<string, { x: number; y: number }>();
    const count = graphModel.nodes.length;
    if (count === 0) return pos;
    if (count === 1) {
      pos.set(graphModel.nodes[0].id, { x: 360, y: 210 });
      return pos;
    }
    const cx = 360;
    const cy = 210;
    const rx = Math.min(280, 120 + count * 10);
    const ry = Math.min(165, 85 + count * 6);
    graphModel.nodes.forEach((n, idx) => {
      const angle = (2 * Math.PI * idx) / count - Math.PI / 2;
      pos.set(n.id, {
        x: cx + rx * Math.cos(angle),
        y: cy + ry * Math.sin(angle)
      });
    });
    return pos;
  }, [graphModel.nodes]);

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无 Neo4j / NebulaGraph 图数据库数据源" />
      </div>
    );
  }

  const rowRecords = (result?.rows || []).map((row, idx) => {
    const rec: Record<string, unknown> = { __rowIndex: idx };
    (result?.columns || []).forEach((col, cIdx) => {
      rec[col] = row[cIdx];
    });
    return rec;
  });

  const isWrite = isGraphWriteQuery(queryText);

  return (
    <ProdWatermarkGuard asset={targetAsset}>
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
            <DeploymentUnitOutlined style={{ color: c.accent }} />
            <Select
              size="small"
              style={{ width: 240 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Tag color="blue" style={{ margin: 0 }}>
              {isNebula ? 'nGQL' : 'Cypher'}
            </Tag>
            <Input
              size="small"
              addonBefore={isNebula ? 'Space' : 'DB'}
              value={spaceDb}
              onChange={(e) => setSpaceDb(e.target.value)}
              style={{ width: 170 }}
            />
          </Space>

          <Space wrap size={6}>
            <Select
              size="small"
              placeholder="常用图查询模板"
              style={{ width: 190 }}
              onChange={(tpl: string) => setQueryText(tpl)}
              options={
                isNebula
                  ? [
                      { value: 'SHOW SPACES;', label: '查看图空间 (SHOW SPACES)' },
                      { value: 'SHOW TAGS;\nSHOW EDGES;', label: '查看 Tag 与 Edge Schema' },
                      { value: 'MATCH (v)-[e]->(v2) RETURN v, e, v2 LIMIT 25;', label: '采样 25 条关系边' },
                      { value: 'SHOW STATS;', label: '查看图统计 (SHOW STATS)' }
                    ]
                  : [
                      { value: 'MATCH (n)-[r]->(m) RETURN n, r, m LIMIT 25;', label: '采样 25 条关系路径' },
                      { value: 'CALL db.labels();', label: '查看全部节点标签 (Labels)' },
                      { value: 'CALL db.relationshipTypes();', label: '查看全部关系类型' },
                      { value: 'MATCH (n) RETURN labels(n) AS labels, count(*) AS total;', label: '节点标签统计' }
                    ]
              }
            />
            <Button
              size="small"
              icon={<BranchesOutlined />}
              onClick={() => void runGraphQuery(isNebula ? 'SHOW TAGS; SHOW EDGES;' : 'CALL db.labels();')}
            >
              检视 Schema
            </Button>
            <Button
              size="small"
              type="primary"
              icon={isWrite && !canDirectWrite ? <SendOutlined /> : <PlayCircleOutlined />}
              loading={loading}
              onClick={() => void runGraphQuery()}
            >
              {isWrite && !canDirectWrite ? '转工单审批' : '执行查询'}
            </Button>
            <Button
              size="small"
              icon={<SendOutlined />}
              onClick={() =>
                onSubmitTicket(
                  queryText,
                  `${isNebula ? 'NebulaGraph' : 'Neo4j'} 变更工单`,
                  targetAsset.id,
                  spaceDb
                )
              }
            >
              转工单
            </Button>
          </Space>
        </div>

        <SplitPane
          direction="vertical"
          defaultRatio={0.32}
          minFirstPx={130}
          minSecondPx={240}
          first={
            <div style={{ height: '100%', display: 'flex', flexDirection: 'column' }}>
              <CodeMirrorEditor value={queryText} onChange={setQueryText} language="sql" />
            </div>
          }
          second={
            <Tabs
              className="qs-workbench-tabs qs-workbench-tabs--inner"
              size="small"
              style={{ height: '100%' }}
              items={[
                {
                  key: 'graph',
                  label: (
                    <span>
                      <DeploymentUnitOutlined /> 图谱画布 ({graphModel.nodes.length} 节点 / {graphModel.edges.length} 边)
                    </span>
                  ),
                  children: (
                    <div style={{ display: 'flex', height: '100%', minHeight: 280, padding: 8, gap: 10 }}>
                      <div
                        style={{
                          flex: 1,
                          border: `1px solid ${c.borderSubtle}`,
                          borderRadius: 6,
                          background: c.bgCanvas,
                          position: 'relative',
                          overflow: 'hidden',
                          display: 'flex',
                          flexDirection: 'column'
                        }}
                      >
                        <div
                          style={{
                            position: 'absolute',
                            top: 8,
                            right: 8,
                            zIndex: 2,
                            display: 'flex',
                            gap: 4
                          }}
                        >
                          <Button size="small" icon={<ZoomInOutlined />} onClick={() => setZoom((z) => Math.min(2, z + 0.2))} />
                          <Button size="small" icon={<ZoomOutOutlined />} onClick={() => setZoom((z) => Math.max(0.5, z - 0.2))} />
                          <Button size="small" icon={<ReloadOutlined />} onClick={() => setZoom(1)} />
                        </div>

                        {graphModel.nodes.length === 0 ? (
                          <div style={{ flex: 1, display: 'flex', alignItems: 'center', justifyContent: 'center', padding: 16 }}>
                            <Alert
                              type="info"
                              showIcon
                              message={
                                result
                                  ? '当前结果集为纯标量统计表，请切换「表格视图」或返回节点/边对象 (RETURN n, r, m)'
                                  : '点击「执行查询」加载图谱节点与关系'
                              }
                            />
                          </div>
                        ) : (
                          <svg
                            viewBox="0 0 720 420"
                            style={{ width: '100%', height: '100%' }}
                          >
                            <defs>
                              <marker
                                id="qs-graph-arrow"
                                viewBox="0 0 10 10"
                                refX="18"
                                refY="5"
                                markerWidth="6"
                                markerHeight="6"
                                orient="auto-start-reverse"
                              >
                                <path d="M 0 0 L 10 5 L 0 10 z" fill={c.border} />
                              </marker>
                            </defs>
                            <g transform={`translate(360 210) scale(${zoom}) translate(-360 -210)`}>
                              {graphModel.edges.map((edge) => {
                                const p1 = nodePositions.get(edge.source);
                                const p2 = nodePositions.get(edge.target);
                                if (!p1 || !p2) return null;
                                const mx = (p1.x + p2.x) / 2;
                                const my = (p1.y + p2.y) / 2;
                                const isSel = selectedEntity?.kind === 'edge' && selectedEntity.item.id === edge.id;
                                return (
                                  <g
                                    key={edge.id}
                                    style={{ cursor: 'pointer' }}
                                    onClick={() => setSelectedEntity({ kind: 'edge', item: edge })}
                                  >
                                    <line
                                      x1={p1.x}
                                      y1={p1.y}
                                      x2={p2.x}
                                      y2={p2.y}
                                      stroke={isSel ? c.accent : c.border}
                                      strokeWidth={isSel ? 2.5 : 1.4}
                                      markerEnd="url(#qs-graph-arrow)"
                                    />
                                    <text
                                      x={mx}
                                      y={my - 4}
                                      textAnchor="middle"
                                      fontSize={10}
                                      fill={isSel ? c.accent : c.textSecondary}
                                    >
                                      {edge.label}
                                    </text>
                                  </g>
                                );
                              })}

                              {graphModel.nodes.map((node) => {
                                const p = nodePositions.get(node.id);
                                if (!p) return null;
                                const fill = colorForLabel(node.label);
                                const isSel = selectedEntity?.kind === 'node' && selectedEntity.item.id === node.id;
                                return (
                                  <g
                                    key={node.id}
                                    style={{ cursor: 'pointer' }}
                                    onClick={() => setSelectedEntity({ kind: 'node', item: node })}
                                  >
                                    <circle
                                      cx={p.x}
                                      cy={p.y}
                                      r={isSel ? 21 : 17}
                                      fill={fill}
                                      stroke={isSel ? c.textPrimary : c.bgSurface}
                                      strokeWidth={isSel ? 3 : 2}
                                    />
                                    <text
                                      x={p.x}
                                      y={p.y + 30}
                                      textAnchor="middle"
                                      fontSize={11}
                                      fill={c.textPrimary}
                                    >
                                      {node.caption.slice(0, 18)}
                                    </text>
                                    <text
                                      x={p.x}
                                      y={p.y + 4}
                                      textAnchor="middle"
                                      fontSize={9}
                                      fill={c.bgSurface}
                                    >
                                      {node.label.slice(0, 6)}
                                    </text>
                                  </g>
                                );
                              })}
                            </g>
                          </svg>
                        )}
                      </div>

                      <Card
                        size="small"
                        title="属性检视器"
                        style={{ width: 290, flexShrink: 0, overflow: 'auto' }}
                      >
                        {!selectedEntity ? (
                          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                            点击画布中的任意节点或关系边查看属性明细
                          </Typography.Text>
                        ) : (
                          <Descriptions size="small" column={1} bordered>
                            <Descriptions.Item label="类型">
                              <Tag color="blue">{selectedEntity.kind === 'node' ? '节点' : '关系边'}</Tag>
                            </Descriptions.Item>
                            <Descriptions.Item label="ID">
                              <span className="qs-mono">{selectedEntity.item.id}</span>
                            </Descriptions.Item>
                            <Descriptions.Item label="标签">
                              {selectedEntity.item.label}
                            </Descriptions.Item>
                            {Object.entries(selectedEntity.item.props).map(([k, v]) => (
                              <Descriptions.Item key={k} label={k}>
                                <span className="qs-mono" style={{ fontSize: 12 }}>
                                  {typeof v === 'object' ? JSON.stringify(v) : String(v ?? '')}
                                </span>
                              </Descriptions.Item>
                            ))}
                          </Descriptions>
                        )}
                      </Card>
                    </div>
                  )
                },
                {
                  key: 'table',
                  label: (
                    <span>
                      <TableOutlined /> 表格视图 ({rowRecords.length})
                    </span>
                  ),
                  children: (
                    <div style={{ padding: 8, overflow: 'auto', height: '100%' }}>
                      <Table
                        size="small"
                        pagination={{ pageSize: 20, size: 'small' }}
                        rowKey={(r) => String(r.__rowIndex)}
                        dataSource={rowRecords}
                        scroll={{ x: 'max-content' }}
                        columns={(result?.columns || []).map((col) => ({
                          title: col,
                          dataIndex: col,
                          ellipsis: true,
                          render: (v: unknown) => (
                            <span className="qs-mono">
                              {v === null || v === undefined
                                ? '-'
                                : typeof v === 'object'
                                ? JSON.stringify(v)
                                : String(v)}
                            </span>
                          )
                        }))}
                      />
                    </div>
                  )
                },
                {
                  key: 'json',
                  label: (
                    <span>
                      <CodeOutlined /> JSON 结果
                    </span>
                  ),
                  children: (
                    <div style={{ padding: 8, height: '100%', display: 'flex', flexDirection: 'column' }}>
                      <CodeMirrorEditor
                        value={result ? JSON.stringify(rowRecords, null, 2) : '// 暂无图查询结果'}
                        language="json"
                        readOnly
                      />
                    </div>
                  )
                }
              ]}
            />
          }
        />
      </div>
    </ProdWatermarkGuard>
  );
};
