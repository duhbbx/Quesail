import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ReactFlow,
  Background,
  Controls,
  Handle,
  MarkerType,
  MiniMap,
  Position,
  type Edge,
  type Node,
  type NodeProps,
  type OnNodesChange,
  type ReactFlowInstance
} from '@xyflow/react';
import '@xyflow/react/dist/style.css';
import { Button, Empty, Input, Modal, Select, Space, Switch, Tag, Tooltip, Typography, message } from 'antd';
import {
  ApartmentOutlined,
  CopyOutlined,
  DownloadOutlined,
  ReloadOutlined,
  SearchOutlined,
  TableOutlined,
  ToolOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, CatalogNode, TableDetailResponse } from '../../types/api';
import { AssetSelect, filterTextOption } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { ErModelProjectDrawer } from './ErModelProjectDrawer';
import { discoverAssetTableDetails } from './tableMetadataHelper';
import { showErrorModal } from '../ErrorDialog';

interface ErEntityData extends Record<string, unknown> {
  detail: TableDetailResponse;
  fkColumnSet: string[];
  piiColumnSet: string[];
  showTypes: boolean;
  onOpenData: () => void;
  onOpenDesign: () => void;
}

const ErEntityNode: React.FC<NodeProps<Node<ErEntityData>>> = ({ data, selected }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const fkSet = useMemo(() => new Set(data.fkColumnSet), [data.fkColumnSet]);
  const piiSet = useMemo(() => new Set(data.piiColumnSet || []), [data.piiColumnSet]);

  return (
    <div
      style={{
        minWidth: 230,
        maxWidth: 300,
        background: c.bgSurface,
        border: `1.5px solid ${selected ? c.accent : c.border}`,
        borderRadius: 6,
        overflow: 'hidden',
        color: c.textPrimary
      }}
      onDoubleClick={(e) => {
        e.stopPropagation();
        data.onOpenDesign();
      }}
    >
      <Handle type="target" position={Position.Left} style={{ background: c.accent, width: 7, height: 7 }} />
      <Handle type="source" position={Position.Right} style={{ background: c.accent, width: 7, height: 7 }} />

      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          gap: 6,
          padding: '6px 10px',
          background: selected ? c.accentSoft : c.bgPanelHeader,
          borderBottom: `1px solid ${c.borderSubtle}`
        }}
      >
        <div style={{ minWidth: 0 }}>
          <div style={{ fontWeight: 700, fontSize: 12.5, color: c.textPrimary, overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }}>
            {data.detail.schema ? `${data.detail.schema}.${data.detail.table}` : data.detail.table}
          </div>
          {data.detail.comment && (
            <div style={{ fontSize: 10.5, color: c.textMuted, overflow: 'hidden', textOverflow: 'ellipsis', whiteSpace: 'nowrap' }}>
              {data.detail.comment}
            </div>
          )}
        </div>
        <Space size={2} onClick={(e) => e.stopPropagation()}>
          <Tooltip title="打开表数据">
            <Button size="small" type="text" icon={<TableOutlined />} onClick={data.onOpenData} />
          </Tooltip>
          <Tooltip title="表结构设计">
            <Button size="small" type="text" icon={<ToolOutlined />} onClick={data.onOpenDesign} />
          </Tooltip>
        </Space>
      </div>

      <div style={{ maxHeight: 220, overflow: 'auto', padding: '4px 0' }}>
        {data.detail.columns.map((col) => {
          const isFk = fkSet.has(col.name);
          const isPii = piiSet.has(col.name.toLowerCase());
          return (
            <div
              key={col.name}
              style={{
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'space-between',
                gap: 8,
                padding: '2px 10px',
                fontSize: 11.5
              }}
            >
              <Space size={4} style={{ minWidth: 0 }}>
                {col.primaryKey && (
                  <Tag style={{ margin: 0, fontSize: 9.5, lineHeight: '13px', padding: '0 3px', borderColor: c.accentBorder, color: c.accentText, background: c.accentSoft }}>
                    PK
                  </Tag>
                )}
                {isFk && (
                  <Tag style={{ margin: 0, fontSize: 9.5, lineHeight: '13px', padding: '0 3px' }} color="gold">
                    FK
                  </Tag>
                )}
                {isPii && (
                  <Tag style={{ margin: 0, fontSize: 9.5, lineHeight: '13px', padding: '0 3px' }} color="red">
                    PII
                  </Tag>
                )}
                <span className="qs-mono" style={{ fontWeight: col.primaryKey ? 600 : 400 }}>
                  {col.name}
                </span>
              </Space>
              {data.showTypes && (
                <span className="qs-mono" style={{ fontSize: 10.5, color: c.textMuted }}>
                  {col.type}
                </span>
              )}
            </div>
          );
        })}
      </div>
    </div>
  );
};

const erNodeTypes = { erEntity: ErEntityNode };

interface ErDiagramTabViewProps {
  asset: AssetItem | null;
  dbAssets: AssetItem[];
  database?: string;
  onOpenTableData: (node: CatalogNode, assetOverride?: AssetItem) => void;
  onOpenTableDesign: (node: CatalogNode, assetOverride?: AssetItem) => void;
  onOpenInQuery?: (sql: string, title: string, assetId?: string) => void;
}

interface ErEdgeSpec {
  id: string;
  sourceTable: string;
  targetTable: string;
  label: string;
  inferred: boolean;
}

export const ErDiagramTabView: React.FC<ErDiagramTabViewProps> = ({
  asset,
  dbAssets,
  database,
  onOpenTableData,
  onOpenTableDesign,
  onOpenInQuery
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(asset?.id || dbAssets[0]?.id || '');
  const targetAsset = useMemo(
    () => dbAssets.find((a) => a.id === selectedAssetId) || asset || dbAssets[0] || null,
    [dbAssets, selectedAssetId, asset]
  );

  const [loading, setLoading] = useState(false);
  const [details, setDetails] = useState<TableDetailResponse[]>([]);
  const [piiMap, setPiiMap] = useState<Record<string, string[]>>({});
  const [selectedSchemaFilter, setSelectedSchemaFilter] = useState<string>('');
  const [filterText, setFilterText] = useState('');
  const [showTypes, setShowTypes] = useState(true);
  const [layoutMode, setLayoutMode] = useState<'layered' | 'grid'>('layered');
  const [mermaidModal, setMermaidModal] = useState<string | null>(null);
  const [qmodelDrawerOpen, setQmodelDrawerOpen] = useState(false);

  const rfRef = useRef<ReactFlowInstance<Node<ErEntityData>, Edge> | null>(null);
  const initialFittedRef = useRef(false);
  const [positions, setPositions] = useState<Record<string, { x: number; y: number }>>({});
  const [nodeMeta, setNodeMeta] = useState<
    Record<string, Pick<Node<ErEntityData>, 'measured' | 'selected' | 'dragging'>>
  >({});

  const computeAutoLayout = useCallback(
    (list: TableDetailResponse[], edges: ErEdgeSpec[], mode: 'layered' | 'grid') => {
      const next: Record<string, { x: number; y: number }> = {};
      if (mode === 'grid' || edges.length === 0) {
        const cols = Math.max(2, Math.min(4, Math.ceil(Math.sqrt(list.length))));
        list.forEach((d, idx) => {
          const col = idx % cols;
          const row = Math.floor(idx / cols);
          next[d.table] = { x: 40 + col * 320, y: 40 + row * 280 };
        });
      } else {
        const outCount = new Map<string, number>();
        list.forEach((d) => outCount.set(d.table, 0));
        edges.forEach((e) => outCount.set(e.sourceTable, (outCount.get(e.sourceTable) || 0) + 1));
        const sorted = [...list].sort((a, b) => (outCount.get(b.table) || 0) - (outCount.get(a.table) || 0));
        const cols = Math.max(2, Math.min(4, Math.ceil(Math.sqrt(sorted.length))));
        sorted.forEach((d, idx) => {
          const col = idx % cols;
          const row = Math.floor(idx / cols);
          next[d.table] = { x: 40 + col * 330, y: 40 + row * 290 };
        });
      }
      return next;
    },
    []
  );

  const edgeSpecs = useMemo<ErEdgeSpec[]>(() => {
    const out: ErEdgeSpec[] = [];
    const seenPairs = new Set<string>();
    const tableLookup = new Map<string, TableDetailResponse>();
    details.forEach((d) => tableLookup.set(d.table.toLowerCase(), d));

    for (const d of details) {
      for (const fk of d.foreignKeys || []) {
        const target = tableLookup.get((fk.refTable || '').toLowerCase());
        if (!target) continue;
        const id = `fk:${d.table}:${fk.columns.join(',')}->${target.table}`;
        if (!seenPairs.has(id)) {
          seenPairs.add(id);
          out.push({
            id,
            sourceTable: d.table,
            targetTable: target.table,
            label: `${fk.columns.join(',')} → ${fk.refColumns.join(',') || 'id'}`,
            inferred: false
          });
        }
      }
    }

    // Infer naming-convention FK relations (<entity>_id -> <entity> / <entities>)
    for (const d of details) {
      for (const col of d.columns) {
        const colLower = col.name.toLowerCase();
        if (!colLower.endsWith('_id')) continue;
        const stem = colLower.slice(0, -3);
        const match =
          tableLookup.get(stem) ||
          tableLookup.get(`${stem}s`) ||
          tableLookup.get(`${stem}es`) ||
          (stem === 'user' ? tableLookup.get('customers') : undefined);
        if (!match || match.table === d.table) continue;
        const alreadyExplicit = out.some(
          (e) => e.sourceTable === d.table && e.targetTable === match.table
        );
        if (alreadyExplicit) continue;
        const id = `inf:${d.table}:${col.name}->${match.table}`;
        if (!seenPairs.has(id)) {
          seenPairs.add(id);
          out.push({
            id,
            sourceTable: d.table,
            targetTable: match.table,
            label: `${col.name} (推断)`,
            inferred: true
          });
        }
      }
    }
    return out;
  }, [details]);

  const loadEr = useCallback(async () => {
    if (!targetAsset) return;
    setLoading(true);
    initialFittedRef.current = false;
    try {
      const targetDb = targetAsset.id === asset?.id ? database : targetAsset.dbName;
      const [{ details: loaded }, piiRes] = await Promise.all([
        discoverAssetTableDetails(targetAsset, targetDb, 40),
        api.listSensitiveColumns({ assetId: targetAsset.id }).catch(() => ({ items: [] }))
      ]);
      const pMap: Record<string, string[]> = {};
      (piiRes.items || []).forEach((col) => {
        if (!col.enabled) return;
        const tKey = (col.tableName || '').toLowerCase();
        if (!pMap[tKey]) pMap[tKey] = [];
        pMap[tKey].push((col.columnName || '').toLowerCase());
      });
      setPiiMap(pMap);
      setDetails(loaded);
      setPositions(computeAutoLayout(loaded, [], layoutMode));
    } catch (err) {
      showErrorModal({
        key: `er-diagram:${targetAsset.id}`,
        title: `${targetAsset.assetName} 加载 ER 图元信息失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  }, [targetAsset, asset?.id, database, computeAutoLayout, layoutMode]);

  useEffect(() => {
    void loadEr();
  }, [loadEr]);

  const schemaOptions = useMemo(() => {
    const set = new Set<string>();
    details.forEach((d) => {
      if (d.schema) set.add(d.schema);
    });
    return Array.from(set).sort();
  }, [details]);

  const visibleDetails = useMemo(() => {
    const q = filterText.trim().toLowerCase();
    return details.filter((d) => {
      if (selectedSchemaFilter && d.schema !== selectedSchemaFilter) return false;
      if (!q) return true;
      return (
        d.table.toLowerCase().includes(q) ||
        (d.comment || '').toLowerCase().includes(q) ||
        d.columns.some((col) => col.name.toLowerCase().includes(q))
      );
    });
  }, [details, filterText, selectedSchemaFilter]);

  const fkColsByTable = useMemo(() => {
    const map = new Map<string, string[]>();
    for (const d of details) {
      const cols = new Set<string>();
      (d.foreignKeys || []).forEach((fk) => fk.columns.forEach((cn) => cols.add(cn)));
      edgeSpecs
        .filter((e) => e.sourceTable === d.table && e.inferred)
        .forEach((e) => {
          const col = e.label.split(' ')[0];
          if (col) cols.add(col);
        });
      map.set(d.table, Array.from(cols));
    }
    return map;
  }, [details, edgeSpecs]);

  const rfNodes = useMemo<Node<ErEntityData>[]>(
    () =>
      visibleDetails.map((d, idx) => {
        const makeNode = (): CatalogNode => ({
          id: `er:${d.schema}.${d.table}`,
          name: d.table,
          kind: 'table',
          database: d.database || targetAsset?.dbName,
          schema: d.schema,
          table: d.table,
          comment: d.comment
        });
        return {
          id: d.table,
          type: 'erEntity',
          position: positions[d.table] || { x: 40 + (idx % 3) * 320, y: 40 + Math.floor(idx / 3) * 280 },
          measured: nodeMeta[d.table]?.measured,
          selected: nodeMeta[d.table]?.selected,
          dragging: nodeMeta[d.table]?.dragging,
          data: {
            detail: d,
            fkColumnSet: fkColsByTable.get(d.table) || [],
            piiColumnSet: piiMap[d.table.toLowerCase()] || [],
            showTypes,
            onOpenData: () => onOpenTableData(makeNode(), targetAsset || undefined),
            onOpenDesign: () => onOpenTableDesign(makeNode(), targetAsset || undefined)
          }
        };
      }),
    [visibleDetails, positions, nodeMeta, fkColsByTable, showTypes, onOpenTableData, onOpenTableDesign, targetAsset]
  );

  const visibleTableNames = useMemo(() => new Set(visibleDetails.map((d) => d.table)), [visibleDetails]);

  const rfEdges = useMemo<Edge[]>(
    () =>
      edgeSpecs
        .filter((e) => visibleTableNames.has(e.sourceTable) && visibleTableNames.has(e.targetTable))
        .map((e) => ({
          id: e.id,
          source: e.sourceTable,
          target: e.targetTable,
          label: e.label,
          animated: e.inferred,
          markerEnd: { type: MarkerType.ArrowClosed, color: e.inferred ? c.warning : c.accent },
          style: {
            stroke: e.inferred ? c.warning : c.accent,
            strokeWidth: 1.6,
            strokeDasharray: e.inferred ? '5 4' : undefined
          }
        })),
    [edgeSpecs, visibleTableNames, c.accent, c.warning]
  );

  useEffect(() => {
    if (
      visibleDetails.length > 0 &&
      !initialFittedRef.current &&
      rfRef.current &&
      visibleDetails.every((d) => Boolean(nodeMeta[d.table]?.measured?.width))
    ) {
      initialFittedRef.current = true;
      requestAnimationFrame(() => rfRef.current?.fitView({ padding: 0.14, maxZoom: 1 }));
    }
  }, [visibleDetails, nodeMeta]);

  const handleNodesChange: OnNodesChange<Node<ErEntityData>> = useCallback(
    (changes) => {
      const applied = changes.applyTo(rfNodes);
      const nextMeta: Record<string, Pick<Node<ErEntityData>, 'measured' | 'selected' | 'dragging'>> = {};
      const nextPos: Record<string, { x: number; y: number }> = { ...positions };
      let posChanged = false;
      for (const n of applied) {
        if (n.measured || n.selected || n.dragging) {
          nextMeta[n.id] = { measured: n.measured, selected: n.selected, dragging: n.dragging };
        }
        const prev = positions[n.id];
        if (!prev || prev.x !== n.position.x || prev.y !== n.position.y) {
          nextPos[n.id] = n.position;
          posChanged = true;
        }
      }
      setNodeMeta(nextMeta);
      if (posChanged) setPositions(nextPos);
    },
    [rfNodes, positions]
  );

  const exportMermaid = () => {
    const lines = ['erDiagram'];
    for (const d of details) {
      lines.push(`  ${d.table} {`);
      for (const col of d.columns) {
        const safeType = (col.type || 'string').replace(/\s+/g, '_');
        const pkTag = col.primaryKey ? ' PK' : '';
        lines.push(`    ${safeType} ${col.name}${pkTag}`);
      }
      lines.push('  }');
    }
    for (const e of edgeSpecs) {
      lines.push(`  ${e.sourceTable} }o--|| ${e.targetTable} : "${e.label}"`);
    }
    setMermaidModal(lines.join('\n'));
  };

  const downloadDictionary = (format: 'md' | 'html') => {
    if (!targetAsset || visibleDetails.length === 0) return;
    const escHtml = (s: string) =>
      s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
    let content = '';
    let mime = 'text/markdown;charset=utf-8';
    const filePrefix = `${targetAsset.assetName}-data-dictionary`;
    if (format === 'md') {
      const md: string[] = [
        `# ${targetAsset.assetName} 数据字典`,
        '',
        `- 驱动：\`${targetAsset.driverKey}\` · 环境：\`${targetAsset.envTier}\` · 生成时间：${new Date().toLocaleString()}`,
        ''
      ];
      for (const d of visibleDetails) {
        const piiCols = new Set(piiMap[d.table.toLowerCase()] || []);
        const fkCols = new Set(fkColsByTable.get(d.table) || []);
        md.push(`## ${d.schema ? `${d.schema}.` : ''}${d.table}${d.comment ? ` — ${d.comment}` : ''}`, '');
        md.push('| 列名 | 类型 | 可空 | 键/标记 | 默认值 | 说明 |');
        md.push('| --- | --- | --- | --- | --- | --- |');
        for (const col of d.columns) {
          const badges: string[] = [];
          if (col.primaryKey) badges.push('PK');
          if (fkCols.has(col.name)) badges.push('FK');
          if (piiCols.has(col.name.toLowerCase())) badges.push('PII');
          md.push(
            `| \`${col.name}\` | \`${col.type}\` | ${col.nullable ? 'YES' : 'NO'} | ${badges.join(', ') || '-'} | ${col.defaultValue || '-'} | ${col.comment || '-'} |`
          );
        }
        if ((d.indexes || []).length > 0) {
          md.push('', '**索引**：' + (d.indexes || []).map((ix) => `\`${ix.name}(${ix.columns.join(',')})\``).join('、'));
        }
        md.push('');
      }
      content = md.join('\n');
    } else {
      mime = 'text/html;charset=utf-8';
      const sections = visibleDetails
        .map((d) => {
          const piiCols = new Set(piiMap[d.table.toLowerCase()] || []);
          const fkCols = new Set(fkColsByTable.get(d.table) || []);
          const rows = d.columns
            .map((col) => {
              const badges = [
                col.primaryKey ? 'PK' : '',
                fkCols.has(col.name) ? 'FK' : '',
                piiCols.has(col.name.toLowerCase()) ? 'PII' : ''
              ]
                .filter(Boolean)
                .join(' ');
              return `<tr><td><code>${escHtml(col.name)}</code></td><td><code>${escHtml(col.type)}</code></td><td>${col.nullable ? 'YES' : 'NO'}</td><td>${escHtml(badges || '-')}</td><td>${escHtml(col.comment || '-')}</td></tr>`;
            })
            .join('');
          return `<section><h2>${escHtml((d.schema ? `${d.schema}.` : '') + d.table)}</h2>${d.comment ? `<p>${escHtml(d.comment)}</p>` : ''}<table><thead><tr><th>列名</th><th>类型</th><th>可空</th><th>标记</th><th>注释</th></tr></thead><tbody>${rows}</tbody></table></section>`;
        })
        .join('\n');
      content = `<!doctype html><html><head><meta charset="utf-8"><title>${escHtml(targetAsset.assetName)} 数据字典</title><style>body{font-family:system-ui,sans-serif;max-width:1080px;margin:24px auto;padding:0 16px}table{width:100%;border-collapse:collapse;margin-bottom:24px}th,td{border:1px solid #d9d9d9;padding:6px 10px;text-align:left;font-size:13px}th{background:#f5f7fa}</style></head><body><h1>${escHtml(targetAsset.assetName)} 数据字典 (${escHtml(targetAsset.driverKey)})</h1>${sections}</body></html>`;
    }
    const blob = new Blob([content], { type: mime });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `${filePrefix}.${format}`;
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
    URL.revokeObjectURL(url);
    message.success(`已导出 ${visibleDetails.length} 张表的数据字典 (.${format})`);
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
          <AssetSelect
            assets={dbAssets}
            showEnv={false}
            size="small"
            style={{ width: 220 }}
            value={targetAsset?.id}
            onChange={(id) => {
              setSelectedAssetId(id);
              setSelectedSchemaFilter('');
            }}
          />
          {schemaOptions.length > 0 && (
            <Select
              size="small"
              showSearch
              filterOption={filterTextOption}
              allowClear
              placeholder="全部 Schema"
              style={{ width: 140 }}
              value={selectedSchemaFilter || undefined}
              onChange={(v) => setSelectedSchemaFilter(v || '')}
              options={schemaOptions.map((s) => ({ value: s, label: s }))}
            />
          )}
          <Input
            size="small"
            prefix={<SearchOutlined style={{ color: c.textMuted }} />}
            placeholder="过滤表名或列名..."
            value={filterText}
            onChange={(e) => setFilterText(e.target.value)}
            style={{ width: 180 }}
            allowClear
          />
          <Select
            size="small"
            style={{ width: 120 }}
            value={layoutMode}
            onChange={(v) => {
              const mode = v as 'layered' | 'grid';
              setLayoutMode(mode);
              setPositions(computeAutoLayout(details, edgeSpecs, mode));
              requestAnimationFrame(() => rfRef.current?.fitView({ padding: 0.14, maxZoom: 1 }));
            }}
            options={[
              { value: 'layered', label: '关系关联布局' },
              { value: 'grid', label: '规整网格布局' }
            ]}
          />
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              显示类型:
            </Typography.Text>
            <Switch size="small" checked={showTypes} onChange={setShowTypes} />
          </Space>
        </Space>

        <Space size={6}>
          <Tag style={{ margin: 0 }}>{visibleDetails.length} 张表 · {rfEdges.length} 条关系</Tag>
          <Button size="small" icon={<DownloadOutlined />} disabled={visibleDetails.length === 0} onClick={() => downloadDictionary('md')}>
            导出 Markdown 字典
          </Button>
          <Button size="small" icon={<DownloadOutlined />} disabled={visibleDetails.length === 0} onClick={() => downloadDictionary('html')}>
            导出 HTML 字典
          </Button>
          <Button size="small" icon={<ApartmentOutlined />} onClick={() => setQmodelDrawerOpen(true)}>
            离线模型 (.qmodel)
          </Button>
          <Button size="small" icon={<ApartmentOutlined />} onClick={exportMermaid}>
            导出 Mermaid ER
          </Button>
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadEr()}>
            刷新模型
          </Button>
        </Space>
      </div>

      <div style={{ flex: 1, minHeight: 0, position: 'relative' }}>
        {visibleDetails.length === 0 && !loading ? (
          <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
            <Empty description="当前数据源未发现表对象" />
          </div>
        ) : (
          <ReactFlow
            nodes={rfNodes}
            edges={rfEdges}
            nodeTypes={erNodeTypes}
            onInit={(inst) => {
              rfRef.current = inst;
            }}
            onNodesChange={handleNodesChange}
            fitViewOptions={{ padding: 0.14, maxZoom: 1 }}
            className={themeSpec.isDark ? 'dark' : 'light'}
          >
            <Background color={c.borderSubtle} gap={18} />
            <Controls showInteractive={false} />
            <MiniMap
              pannable
              zoomable
              nodeColor={c.accentBorder}
              maskColor={c.accentSoft}
              style={{
                width: 120,
                height: 74,
                background: c.bgSurface,
                border: `1px solid ${c.borderSubtle}`,
                borderRadius: 4
              }}
            />
          </ReactFlow>
        )}
      </div>

      <Modal
        title="Mermaid ER 图代码"
        open={Boolean(mermaidModal)}
        onCancel={() => setMermaidModal(null)}
        width={640}
        footer={[
          <Button
            key="copy"
            type="primary"
            icon={<CopyOutlined />}
            onClick={() => {
              if (mermaidModal) navigator.clipboard?.writeText(mermaidModal);
              message.success('已复制 Mermaid ER 定义');
            }}
          >
            复制 Mermaid
          </Button>
        ]}
      >
        <div style={{ height: 340 }}>
          <CodeMirrorEditor value={mermaidModal || ''} language="text" readOnly />
        </div>
      </Modal>

      <ErModelProjectDrawer
        open={qmodelDrawerOpen}
        onClose={() => setQmodelDrawerOpen(false)}
        asset={targetAsset}
        dbAssets={dbAssets}
        currentTables={visibleDetails}
        onOpenInQuery={onOpenInQuery}
      />
    </div>
  );
};
