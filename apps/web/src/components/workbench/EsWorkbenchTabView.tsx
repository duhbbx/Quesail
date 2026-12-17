import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Badge,
  Button,
  Empty,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Segmented,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ApiOutlined,
  DeleteOutlined,
  EditOutlined,
  FileSearchOutlined,
  FormatPainterOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  SendOutlined,
  TableOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, InfraInspectResponse } from '../../types/api';
import { canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { SplitPane } from './SplitPane';

interface EsWorkbenchTabViewProps {
  initialAssetId?: string;
  assets: AssetItem[];
  onSubmitTicket: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

type SearchMode = 'match_all' | 'match' | 'term' | 'query_string' | 'dsl';

interface EsHitRow {
  _id: string;
  _index: string;
  _score: string | number;
  _source: Record<string, unknown>;
  rawDoc: Record<string, unknown>;
}

interface EsMappingField {
  path: string;
  type: string;
  analyzer?: string;
}

function flattenMappingProps(
  propsObj: Record<string, unknown>,
  prefix: string,
  out: EsMappingField[]
): void {
  for (const [key, rawDef] of Object.entries(propsObj)) {
    if (!rawDef || typeof rawDef !== 'object') continue;
    const def = rawDef as Record<string, unknown>;
    const fullPath = prefix ? `${prefix}.${key}` : key;
    if (typeof def.type === 'string') {
      out.push({
        path: fullPath,
        type: def.type,
        analyzer: typeof def.analyzer === 'string' ? def.analyzer : undefined
      });
    } else if (def.properties && typeof def.properties === 'object') {
      out.push({ path: fullPath, type: 'object' });
    }
    if (def.properties && typeof def.properties === 'object') {
      flattenMappingProps(def.properties as Record<string, unknown>, fullPath, out);
    }
    if (def.fields && typeof def.fields === 'object') {
      flattenMappingProps(def.fields as Record<string, unknown>, fullPath, out);
    }
  }
}

function extractMappingFields(mappingData: unknown): EsMappingField[] {
  if (!mappingData || typeof mappingData !== 'object') return [];
  const fields: EsMappingField[] = [];
  for (const idxObj of Object.values(mappingData as Record<string, unknown>)) {
    if (!idxObj || typeof idxObj !== 'object') continue;
    const mappings = (idxObj as Record<string, unknown>).mappings as Record<string, unknown> | undefined;
    const props = mappings?.properties as Record<string, unknown> | undefined;
    if (props && typeof props === 'object') {
      flattenMappingProps(props, '', fields);
    }
  }
  return fields;
}

function parseSearchHits(rawText: string): { total: string; hits: EsHitRow[] } {
  if (!rawText.trim()) return { total: '0', hits: [] };
  try {
    const parsed = JSON.parse(rawText) as Record<string, unknown>;
    const hitsObj = (parsed.hits || {}) as Record<string, unknown>;
    const totalVal = hitsObj.total;
    let totalLabel = '0';
    if (typeof totalVal === 'number') {
      totalLabel = String(totalVal);
    } else if (totalVal && typeof totalVal === 'object') {
      totalLabel = String((totalVal as Record<string, unknown>).value ?? 0);
    }
    const rawHits = Array.isArray(hitsObj.hits) ? hitsObj.hits : [];
    const rows: EsHitRow[] = rawHits
      .filter((h): h is Record<string, unknown> => Boolean(h && typeof h === 'object'))
      .map((h) => ({
        _id: String(h._id ?? ''),
        _index: String(h._index ?? ''),
        _score: h._score !== null && h._score !== undefined ? Number(h._score) : '-',
        _source:
          h._source && typeof h._source === 'object' && !Array.isArray(h._source)
            ? (h._source as Record<string, unknown>)
            : {},
        rawDoc: h
      }));
    return { total: totalLabel, hits: rows };
  } catch {
    return { total: '0', hits: [] };
  }
}

function isRestWriteRequest(method: string, path: string): boolean {
  const m = method.toUpperCase().trim();
  if (m === 'GET' || m === 'HEAD') return false;
  if (m === 'POST') {
    const clean = path.split('?')[0].toLowerCase().trim();
    if (
      clean.endsWith('/_search') ||
      clean.endsWith('/_count') ||
      clean.endsWith('/_analyze') ||
      clean.endsWith('/_msearch')
    ) {
      return false;
    }
  }
  return true;
}

export const EsWorkbenchTabView: React.FC<EsWorkbenchTabViewProps> = ({
  initialAssetId,
  assets,
  onSubmitTicket
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;

  const esAssets = useMemo(
    () => assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'search'),
    [assets]
  );
  const candidateAssets = esAssets.length > 0 ? esAssets : assets;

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

  const canDirectWrite = useMemo(
    () => canWriteAssetDirectly(targetAsset, hasCapability('query:write_direct')),
    [targetAsset, hasCapability]
  );

  const [loading, setLoading] = useState(false);
  const [overview, setOverview] = useState<InfraInspectResponse | null>(null);
  const [indexFilter, setIndexFilter] = useState('');
  const [selectedIndex, setSelectedIndex] = useState('_all');
  const [activeRightTab, setActiveRightTab] = useState<'docs' | 'mapping' | 'cluster' | 'rest'>('docs');

  // Document Search state
  const [searchMode, setSearchMode] = useState<SearchMode>('match_all');
  const [searchField, setSearchField] = useState('');
  const [searchTerm, setSearchTerm] = useState('');
  const [searchSize, setSearchSize] = useState(20);
  const [dslBody, setDslBody] = useState('{\n  "query": { "match_all": {} },\n  "size": 20\n}');
  const [searchRaw, setSearchRaw] = useState('');
  const [docsViewMode, setDocsViewMode] = useState<'table' | 'json'>('table');

  // Mapping & Settings state
  const [mappingRes, setMappingRes] = useState<InfraInspectResponse | null>(null);
  const [mappingLoading, setMappingLoading] = useState(false);

  // REST Console state
  const [restMethod, setRestMethod] = useState<'GET' | 'POST' | 'PUT' | 'DELETE' | 'HEAD'>('GET');
  const [restPath, setRestPath] = useState('/_cluster/health');
  const [restBody, setRestBody] = useState('{\n  "query": { "match_all": {} }\n}');
  const [restResult, setRestResult] = useState('');

  // Create Index Modal
  const [createIdxOpen, setCreateIdxOpen] = useState(false);
  const [newIndexName, setNewIndexName] = useState('');
  const [newIndexBody, setNewIndexBody] = useState(
    '{\n  "settings": {\n    "number_of_shards": 1,\n    "number_of_replicas": 0\n  }\n}'
  );

  // Upsert Document Modal
  const [docModalOpen, setDocModalOpen] = useState(false);
  const [docModalIndex, setDocModalIndex] = useState('');
  const [docModalId, setDocModalId] = useState('');
  const [docModalBody, setDocModalBody] = useState('{\n  "title": "sample"\n}');

  const loadOverview = useCallback(async () => {
    if (!targetAsset) return;
    setLoading(true);
    try {
      const res = await api.infraInspect(targetAsset.id, { action: 'overview' });
      setOverview(res);
      const list = Array.isArray(res.items) ? (res.items as Array<Record<string, unknown>>) : [];
      if (list.length > 0) {
        const firstIdx = String(list[0].index || '');
        if (firstIdx) {
          setSelectedIndex((prev) => (prev && prev !== '_all' ? prev : firstIdx));
        }
      }
    } catch (err) {
      showErrorModal({
        key: `es-overview:${targetAsset.id}`,
        title: `${targetAsset.assetName} 读取集群概览失败`,
        error: err,
        asset: targetAsset
      });
      setOverview(null);
    } finally {
      setLoading(false);
    }
  }, [targetAsset]);

  useEffect(() => {
    setSelectedIndex('_all');
    setSearchRaw('');
    setMappingRes(null);
    setRestResult('');
    void loadOverview();
  }, [loadOverview]);

  const buildSearchPayload = useCallback((): string => {
    if (searchMode === 'dsl') return dslBody;
    let q: Record<string, unknown> = { match_all: {} };
    if (searchMode === 'match' && searchField.trim()) {
      q = { match: { [searchField.trim()]: searchTerm } };
    } else if (searchMode === 'term' && searchField.trim()) {
      q = { term: { [searchField.trim()]: searchTerm } };
    } else if (searchMode === 'query_string' && searchTerm.trim()) {
      q = { query_string: { query: searchTerm.trim() } };
    }
    return JSON.stringify({ query: q, size: searchSize }, null, 2);
  }, [searchMode, searchField, searchTerm, searchSize, dslBody]);

  const runSearch = useCallback(
    async (overrideIndex?: string) => {
      if (!targetAsset) return;
      const idx = overrideIndex || selectedIndex || '_all';
      const payload = buildSearchPayload();
      setLoading(true);
      try {
        const res = await api.infraInspect(targetAsset.id, {
          action: 'search',
          index: idx,
          query: payload
        });
        const text = res.raw || '';
        try {
          setSearchRaw(JSON.stringify(JSON.parse(text), null, 2));
        } catch {
          setSearchRaw(text);
        }
      } catch (err) {
        showErrorModal({
          key: `es-search:${targetAsset.id}`,
          title: `${targetAsset.assetName} ES 检索失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setLoading(false);
      }
    },
    [targetAsset, selectedIndex, buildSearchPayload]
  );

  const loadMapping = useCallback(
    async (idx: string) => {
      if (!targetAsset || !idx || idx === '_all') {
        setMappingRes(null);
        return;
      }
      setMappingLoading(true);
      try {
        const res = await api.infraInspect(targetAsset.id, { action: 'mapping', index: idx });
        setMappingRes(res);
      } catch (err) {
        showErrorModal({
          key: `es-mapping:${targetAsset.id}:${idx}`,
          title: `读取索引 ${idx} Mapping 失败`,
          error: err,
          asset: targetAsset
        });
      } finally {
        setMappingLoading(false);
      }
    },
    [targetAsset]
  );

  useEffect(() => {
    if (activeRightTab === 'mapping' && selectedIndex && selectedIndex !== '_all') {
      void loadMapping(selectedIndex);
    }
  }, [activeRightTab, selectedIndex, loadMapping]);

  const handleSaveDoc = async () => {
    if (!targetAsset) return;
    const idx = docModalIndex.trim();
    if (!idx) {
      message.warning('请填写目标索引名称');
      return;
    }
    let parsedBody: unknown = docModalBody;
    try {
      parsedBody = JSON.parse(docModalBody);
    } catch {
      message.error('文档内容必须是合法 JSON');
      return;
    }

    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'es_doc_upsert',
            index: idx,
            docId: docModalId.trim() || undefined,
            body: parsedBody
          },
          null,
          2
        ),
        `ES 写入文档: ${idx}${docModalId.trim() ? `/${docModalId.trim()}` : ''}`,
        targetAsset.id,
        idx
      );
      setDocModalOpen(false);
      return;
    }

    try {
      await api.infraInspect(targetAsset.id, {
        action: 'doc_upsert',
        index: idx,
        docId: docModalId.trim() || undefined,
        body: JSON.stringify(parsedBody)
      });
      message.success('文档已写入并记录审计日志');
      setDocModalOpen(false);
      void runSearch(idx);
    } catch (err) {
      showErrorModal({
        key: `es-doc-upsert:${targetAsset.id}`,
        title: '写入 ES 文档失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleDeleteDoc = async (row: EsHitRow) => {
    if (!targetAsset) return;
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'es_doc_delete',
            index: row._index,
            docId: row._id
          },
          null,
          2
        ),
        `ES 删除文档: ${row._index}/${row._id}`,
        targetAsset.id,
        row._index
      );
      return;
    }
    try {
      await api.infraInspect(targetAsset.id, {
        action: 'doc_delete',
        index: row._index,
        docId: row._id
      });
      message.success(`已删除文档 ${row._id}`);
      void runSearch(row._index);
    } catch (err) {
      showErrorModal({
        key: `es-doc-del:${targetAsset.id}`,
        title: '删除 ES 文档失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleCreateIndex = async () => {
    if (!targetAsset) return;
    const idx = newIndexName.trim();
    if (!idx) {
      message.warning('请输入索引名称');
      return;
    }
    let bodyObj: unknown = undefined;
    if (newIndexBody.trim()) {
      try {
        bodyObj = JSON.parse(newIndexBody);
      } catch {
        message.error('索引配置必须是合法 JSON');
        return;
      }
    }
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'es_index_create',
            index: idx,
            body: bodyObj
          },
          null,
          2
        ),
        `ES 新建索引: ${idx}`,
        targetAsset.id,
        idx
      );
      setCreateIdxOpen(false);
      return;
    }
    try {
      await api.infraInspect(targetAsset.id, {
        action: 'index_create',
        index: idx,
        body: bodyObj ? JSON.stringify(bodyObj) : undefined
      });
      message.success(`索引 ${idx} 已创建`);
      setCreateIdxOpen(false);
      setSelectedIndex(idx);
      void loadOverview();
    } catch (err) {
      showErrorModal({
        key: `es-idx-create:${targetAsset.id}`,
        title: '创建 ES 索引失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleDeleteIndex = async (idxName: string) => {
    if (!targetAsset) return;
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'es_index_delete',
            index: idxName
          },
          null,
          2
        ),
        `ES 删除索引: ${idxName}`,
        targetAsset.id,
        idxName
      );
      return;
    }
    try {
      await api.infraInspect(targetAsset.id, { action: 'index_delete', index: idxName });
      message.success(`索引 ${idxName} 已删除`);
      if (selectedIndex === idxName) setSelectedIndex('_all');
      void loadOverview();
    } catch (err) {
      showErrorModal({
        key: `es-idx-del:${targetAsset.id}`,
        title: '删除 ES 索引失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleRunRest = async () => {
    if (!targetAsset) return;
    const isWrite = isRestWriteRequest(restMethod, restPath);
    if (isWrite && !canDirectWrite) {
      let bodyVal: unknown = restBody.trim() || undefined;
      if (typeof bodyVal === 'string') {
        try {
          bodyVal = JSON.parse(bodyVal);
        } catch {
          // keep text
        }
      }
      onSubmitTicket(
        JSON.stringify(
          {
            __quesailAction: 'es_rest',
            method: restMethod,
            path: restPath,
            body: bodyVal
          },
          null,
          2
        ),
        `ES REST 变更: ${restMethod} ${restPath}`,
        targetAsset.id,
        selectedIndex !== '_all' ? selectedIndex : ''
      );
      return;
    }

    setLoading(true);
    try {
      const res = await api.infraInspect(targetAsset.id, {
        action: 'rest',
        method: restMethod,
        path: restPath,
        body: restMethod === 'GET' || restMethod === 'HEAD' ? undefined : restBody
      });
      const raw = res.raw || '';
      try {
        setRestResult(JSON.stringify(JSON.parse(raw), null, 2));
      } catch {
        setRestResult(raw);
      }
    } catch (err) {
      showErrorModal({
        key: `es-rest:${targetAsset.id}`,
        title: '执行 ES REST 请求失败',
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  };

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无 Elasticsearch / OpenSearch 数据源" />
      </div>
    );
  }

  const summaryObj = (overview?.summary || {}) as Record<string, unknown>;
  const clusterStatus = String(summaryObj.status || 'unknown').toLowerCase();
  const statusTagColor =
    clusterStatus === 'green' ? 'success' : clusterStatus === 'yellow' ? 'warning' : 'default';

  const rawIndices = Array.isArray(overview?.items)
    ? (overview.items as Array<Record<string, unknown>>)
    : [];
  const filteredIndices = useMemo(() => {
    const q = indexFilter.trim().toLowerCase();
    return rawIndices.filter((idx) => {
      const name = String(idx.index || '');
      return !q || name.toLowerCase().includes(q);
    });
  }, [rawIndices, indexFilter]);

  const parsedHits = useMemo(() => parseSearchHits(searchRaw), [searchRaw]);
  const dynamicSourceCols = useMemo(() => {
    const keys = new Set<string>();
    for (const row of parsedHits.hits) {
      Object.keys(row._source).forEach((k) => keys.add(k));
    }
    return Array.from(keys).slice(0, 8);
  }, [parsedHits.hits]);

  const mappingFields = useMemo(() => extractMappingFields(mappingRes?.mapping), [mappingRes?.mapping]);
  const nodesArr = Array.isArray(overview?.nodes) ? (overview.nodes as Array<Record<string, unknown>>) : [];
  const aliasesArr = Array.isArray(overview?.aliases) ? (overview.aliases as Array<Record<string, unknown>>) : [];

  const restIsWrite = isRestWriteRequest(restMethod, restPath);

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
            <FileSearchOutlined style={{ color: c.accent }} />
            <Select
              size="small"
              style={{ width: 250 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Tag color={statusTagColor} style={{ margin: 0 }}>
              健康: {clusterStatus.toUpperCase()}
            </Tag>
            {summaryObj.number_of_nodes !== undefined && (
              <Tag style={{ margin: 0 }}>节点 {String(summaryObj.number_of_nodes)}</Tag>
            )}
            {summaryObj.active_shards !== undefined && (
              <Tag style={{ margin: 0 }}>分片 {String(summaryObj.active_shards)}</Tag>
            )}
          </Space>

          <Space wrap size={6}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadOverview()}>
              刷新
            </Button>
            <Button
              size="small"
              icon={<PlusOutlined />}
              onClick={() => {
                setNewIndexName('');
                setCreateIdxOpen(true);
              }}
            >
              新建索引
            </Button>
            {!canDirectWrite && (
              <Tag color="warning" style={{ margin: 0 }}>
                变更需走工单审批
              </Tag>
            )}
          </Space>
        </div>

        <SplitPane
          direction="horizontal"
          defaultRatio={0.28}
          minFirstPx={220}
          minSecondPx={420}
          first={
            <div style={{ height: '100%', display: 'flex', flexDirection: 'column', background: c.bgCanvas }}>
              <div style={{ padding: '8px 8px 4px', borderBottom: `1px solid ${c.borderSubtle}` }}>
                <Input
                  size="small"
                  allowClear
                  placeholder="过滤索引名称"
                  value={indexFilter}
                  onChange={(e) => setIndexFilter(e.target.value)}
                />
              </div>
              <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
                <Table
                  size="small"
                  loading={loading && rawIndices.length === 0}
                  pagination={false}
                  rowKey={(r, i) => String(r.index || i)}
                  dataSource={filteredIndices}
                  onRow={(rec) => {
                    const idxName = String(rec.index || '');
                    return {
                      style: {
                        cursor: 'pointer',
                        background: idxName === selectedIndex ? c.bgSelected : undefined
                      },
                      onClick: () => {
                        setSelectedIndex(idxName);
                        if (activeRightTab === 'docs') {
                          void runSearch(idxName);
                        }
                      }
                    };
                  }}
                  columns={[
                    {
                      title: '索引',
                      dataIndex: 'index',
                      ellipsis: true,
                      render: (val: unknown, rec) => {
                        const h = String(rec.health || '').toLowerCase();
                        const badgeStatus = h === 'green' ? 'success' : h === 'yellow' ? 'warning' : 'error';
                        return (
                          <Space size={4}>
                            <Badge status={badgeStatus} />
                            <span className="qs-mono" style={{ fontSize: 12 }}>
                              {String(val ?? '')}
                            </span>
                          </Space>
                        );
                      }
                    },
                    {
                      title: '文档数',
                      dataIndex: 'docs.count',
                      width: 72,
                      align: 'right',
                      render: (v: unknown) => <span className="qs-mono">{String(v ?? '-')}</span>
                    },
                    {
                      title: '大小',
                      dataIndex: 'store.size',
                      width: 66,
                      align: 'right',
                      render: (v: unknown) => <span className="qs-mono">{String(v ?? '-')}</span>
                    },
                    {
                      title: '操作',
                      width: 52,
                      align: 'center',
                      render: (_: unknown, rec) => {
                        const idxName = String(rec.index || '');
                        if (!idxName) return null;
                        return canDirectWrite ? (
                          <Popconfirm
                            title={`确认删除索引 ${idxName}？`}
                            onConfirm={() => void handleDeleteIndex(idxName)}
                          >
                            <Button
                              size="small"
                              type="text"
                              danger
                              icon={<DeleteOutlined />}
                              onClick={(e) => e.stopPropagation()}
                            />
                          </Popconfirm>
                        ) : (
                          <Button
                            size="small"
                            type="text"
                            icon={<SendOutlined />}
                            title="转工单审批删除索引"
                            onClick={(e) => {
                              e.stopPropagation();
                              void handleDeleteIndex(idxName);
                            }}
                          />
                        );
                      }
                    }
                  ]}
                />
              </div>
            </div>
          }
          second={
            <div style={{ height: '100%', display: 'flex', flexDirection: 'column', minWidth: 0, overflow: 'hidden' }}>
              <Tabs
                className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
                size="small"
                activeKey={activeRightTab}
                onChange={(k) => setActiveRightTab(k as typeof activeRightTab)}
                style={{ flex: 1, minHeight: 0 }}
                items={[
                  {
                    key: 'docs',
                    label: '文档检索',
                    children: (
                      <div style={{ display: 'flex', flexDirection: 'column', gap: 8, height: '100%', padding: 8 }}>
                        <Space wrap size={6}>
                          <Input
                            size="small"
                            addonBefore="索引"
                            value={selectedIndex}
                            onChange={(e) => setSelectedIndex(e.target.value)}
                            style={{ width: 190 }}
                          />
                          <Select
                            size="small"
                            style={{ width: 130 }}
                            value={searchMode}
                            onChange={(v) => setSearchMode(v)}
                            options={[
                              { value: 'match_all', label: '全量匹配' },
                              { value: 'match', label: 'Match 分词' },
                              { value: 'term', label: 'Term 精确' },
                              { value: 'query_string', label: 'QueryString' },
                              { value: 'dsl', label: 'JSON DSL' }
                            ]}
                          />
                          {(searchMode === 'match' || searchMode === 'term') && (
                            <Input
                              size="small"
                              placeholder="字段名"
                              value={searchField}
                              onChange={(e) => setSearchField(e.target.value)}
                              style={{ width: 120 }}
                            />
                          )}
                          {(searchMode === 'match' || searchMode === 'term' || searchMode === 'query_string') && (
                            <Input
                              size="small"
                              placeholder={searchMode === 'query_string' ? 'Lucene 表达式' : '匹配值'}
                              value={searchTerm}
                              onChange={(e) => setSearchTerm(e.target.value)}
                              onPressEnter={() => void runSearch()}
                              style={{ width: 180 }}
                            />
                          )}
                          <InputNumber
                            size="small"
                            min={1}
                            max={500}
                            value={searchSize}
                            onChange={(v) => setSearchSize(v || 20)}
                            style={{ width: 78 }}
                          />
                          <Button
                            size="small"
                            type="primary"
                            icon={<PlayCircleOutlined />}
                            loading={loading}
                            onClick={() => void runSearch()}
                          >
                            检索
                          </Button>
                          <Button
                            size="small"
                            icon={canDirectWrite ? <PlusOutlined /> : <SendOutlined />}
                            onClick={() => {
                              setDocModalIndex(selectedIndex !== '_all' ? selectedIndex : '');
                              setDocModalId('');
                              setDocModalBody('{\n  "title": "new_document"\n}');
                              setDocModalOpen(true);
                            }}
                          >
                            {canDirectWrite ? '写入文档' : '转工单写入文档'}
                          </Button>
                          <Segmented
                            size="small"
                            value={docsViewMode}
                            onChange={(v) => setDocsViewMode(v as 'table' | 'json')}
                            options={[
                              { value: 'table', label: '表格', icon: <TableOutlined /> },
                              { value: 'json', label: 'JSON', icon: <ApiOutlined /> }
                            ]}
                          />
                          {searchRaw && (
                            <Tag style={{ margin: 0 }}>命中总数: {parsedHits.total}</Tag>
                          )}
                        </Space>

                        {searchMode === 'dsl' && (
                          <div style={{ height: 140, display: 'flex', flexDirection: 'column', flexShrink: 0 }}>
                            <CodeMirrorEditor value={dslBody} onChange={setDslBody} language="json" />
                          </div>
                        )}

                        <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
                          {docsViewMode === 'table' ? (
                            <Table
                              size="small"
                              pagination={{ pageSize: 20, size: 'small' }}
                              rowKey={(r, i) => `${r._index}:${r._id}:${i}`}
                              dataSource={parsedHits.hits}
                              scroll={{ x: 'max-content' }}
                              columns={[
                                {
                                  title: '_id',
                                  dataIndex: '_id',
                                  width: 150,
                                  ellipsis: true,
                                  render: (v: string) => <span className="qs-mono">{v}</span>
                                },
                                ...dynamicSourceCols.map((col) => ({
                                  title: col,
                                  key: `src_${col}`,
                                  ellipsis: true,
                                  render: (_: unknown, rec: EsHitRow) => {
                                    const val = rec._source[col];
                                    const txt =
                                      val === null || val === undefined
                                        ? ''
                                        : typeof val === 'object'
                                        ? JSON.stringify(val)
                                        : String(val);
                                    return <span className="qs-mono">{txt}</span>;
                                  }
                                })),
                                {
                                  title: '操作',
                                  width: 110,
                                  fixed: 'right' as const,
                                  render: (_: unknown, rec: EsHitRow) => (
                                    <Space size={4}>
                                      <Button
                                        size="small"
                                        type="link"
                                        icon={<EditOutlined />}
                                        style={{ padding: 0 }}
                                        onClick={() => {
                                          setDocModalIndex(rec._index);
                                          setDocModalId(rec._id);
                                          setDocModalBody(JSON.stringify(rec._source, null, 2));
                                          setDocModalOpen(true);
                                        }}
                                      >
                                        编辑
                                      </Button>
                                      {canDirectWrite ? (
                                        <Popconfirm
                                          title={`删除文档 ${rec._id}？`}
                                          onConfirm={() => void handleDeleteDoc(rec)}
                                        >
                                          <Button
                                            size="small"
                                            type="link"
                                            danger
                                            icon={<DeleteOutlined />}
                                            style={{ padding: 0 }}
                                          >
                                            删除
                                          </Button>
                                        </Popconfirm>
                                      ) : (
                                        <Button
                                          size="small"
                                          type="link"
                                          icon={<SendOutlined />}
                                          style={{ padding: 0 }}
                                          onClick={() => void handleDeleteDoc(rec)}
                                        >
                                          删
                                        </Button>
                                      )}
                                    </Space>
                                  )
                                }
                              ]}
                            />
                          ) : (
                            <div style={{ height: '100%', minHeight: 260, display: 'flex', flexDirection: 'column' }}>
                              <CodeMirrorEditor
                                value={searchRaw || '// 点击「检索」查看 JSON 响应'}
                                language="json"
                                readOnly
                              />
                            </div>
                          )}
                        </div>
                      </div>
                    )
                  },
                  {
                    key: 'mapping',
                    label: 'Mapping 与设置',
                    children: (
                      <div style={{ display: 'flex', flexDirection: 'column', gap: 10, padding: 8, overflow: 'auto', height: '100%' }}>
                        {selectedIndex === '_all' ? (
                          <Alert type="info" showIcon message="请在左侧选择一个具体索引查看 Mapping 与 Settings" />
                        ) : (
                          <>
                            <Space>
                              <Typography.Text strong>当前索引: {selectedIndex}</Typography.Text>
                              <Button
                                size="small"
                                icon={<ReloadOutlined spin={mappingLoading} />}
                                onClick={() => void loadMapping(selectedIndex)}
                              >
                                刷新 Mapping
                              </Button>
                            </Space>
                            <Table
                              size="small"
                              loading={mappingLoading}
                              rowKey={(r) => r.path}
                              pagination={{ pageSize: 15, size: 'small' }}
                              dataSource={mappingFields}
                              columns={[
                                { title: '字段路径', dataIndex: 'path', render: (v: string) => <span className="qs-mono">{v}</span> },
                                { title: '类型', dataIndex: 'type', width: 130, render: (v: string) => <Tag color="blue">{v}</Tag> },
                                { title: '分词器', dataIndex: 'analyzer', width: 140, render: (v?: string) => v || '-' }
                              ]}
                            />
                            <div style={{ height: 220, display: 'flex', flexDirection: 'column' }}>
                              <CodeMirrorEditor
                                value={
                                  mappingRes
                                    ? JSON.stringify(
                                        { mapping: mappingRes.mapping, settings: mappingRes.settings },
                                        null,
                                        2
                                      )
                                    : '// 暂无 Mapping 数据'
                                }
                                language="json"
                                readOnly
                              />
                            </div>
                          </>
                        )}
                      </div>
                    )
                  },
                  {
                    key: 'cluster',
                    label: `别名与节点 (${nodesArr.length})`,
                    children: (
                      <div style={{ display: 'flex', flexDirection: 'column', gap: 12, padding: 8, overflow: 'auto', height: '100%' }}>
                        <Typography.Text strong>集群节点 ({nodesArr.length})</Typography.Text>
                        <Table
                          size="small"
                          pagination={false}
                          rowKey={(r, i) => String(r.name || r.ip || i)}
                          dataSource={nodesArr}
                          columns={
                            nodesArr[0]
                              ? Object.keys(nodesArr[0])
                                  .slice(0, 7)
                                  .map((col) => ({
                                    title: col,
                                    dataIndex: col,
                                    render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                                  }))
                              : []
                          }
                        />
                        <Typography.Text strong>索引别名 ({aliasesArr.length})</Typography.Text>
                        <Table
                          size="small"
                          pagination={{ pageSize: 10, size: 'small' }}
                          rowKey={(r, i) => `${String(r.alias || '')}:${String(r.index || '')}:${i}`}
                          dataSource={aliasesArr}
                          columns={
                            aliasesArr[0]
                              ? Object.keys(aliasesArr[0])
                                  .slice(0, 6)
                                  .map((col) => ({
                                    title: col,
                                    dataIndex: col,
                                    render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                                  }))
                              : []
                          }
                        />
                      </div>
                    )
                  },
                  {
                    key: 'rest',
                    label: 'REST 控制台',
                    children: (
                      <div style={{ display: 'flex', flexDirection: 'column', gap: 8, padding: 8, height: '100%' }}>
                        <Space wrap size={6}>
                          <Select
                            size="small"
                            style={{ width: 100 }}
                            value={restMethod}
                            onChange={(v) => setRestMethod(v)}
                            options={['GET', 'POST', 'PUT', 'DELETE', 'HEAD'].map((m) => ({ value: m, label: m }))}
                          />
                          <Input
                            size="small"
                            value={restPath}
                            onChange={(e) => setRestPath(e.target.value)}
                            placeholder="/_cluster/health"
                            style={{ width: 280 }}
                          />
                          <Select
                            size="small"
                            placeholder="常用请求模板"
                            style={{ width: 190 }}
                            onChange={(preset: string) => {
                              const [m, p] = preset.split(' ');
                              setRestMethod((m || 'GET') as typeof restMethod);
                              const resolvedPath =
                                selectedIndex && selectedIndex !== '_all'
                                  ? p.replace('{index}', selectedIndex)
                                  : p.replace('{index}', '_all');
                              setRestPath(resolvedPath);
                            }}
                            options={[
                              { value: 'GET /_cluster/health', label: 'GET /_cluster/health' },
                              { value: 'GET /_cat/nodes?v', label: 'GET /_cat/nodes?v' },
                              { value: 'GET /_cat/indices?v', label: 'GET /_cat/indices?v' },
                              { value: 'POST /{index}/_search', label: 'POST /{index}/_search' },
                              { value: 'POST /{index}/_count', label: 'POST /{index}/_count' },
                              { value: 'POST /{index}/_analyze', label: 'POST /{index}/_analyze' }
                            ]}
                          />
                          <Button
                            size="small"
                            icon={<FormatPainterOutlined />}
                            onClick={() => {
                              try {
                                setRestBody(JSON.stringify(JSON.parse(restBody), null, 2));
                              } catch {
                                message.info('请求体非标准 JSON');
                              }
                            }}
                          >
                            格式化
                          </Button>
                          <Button
                            size="small"
                            type="primary"
                            icon={restIsWrite && !canDirectWrite ? <SendOutlined /> : <PlayCircleOutlined />}
                            loading={loading}
                            onClick={() => void handleRunRest()}
                          >
                            {restIsWrite && !canDirectWrite ? '转工单审批' : '发送请求'}
                          </Button>
                        </Space>
                        {restMethod !== 'GET' && restMethod !== 'HEAD' && (
                          <div style={{ height: 150, display: 'flex', flexDirection: 'column', flexShrink: 0 }}>
                            <CodeMirrorEditor value={restBody} onChange={setRestBody} language="json" />
                          </div>
                        )}
                        <div style={{ flex: 1, minHeight: 200, display: 'flex', flexDirection: 'column' }}>
                          <CodeMirrorEditor
                            value={restResult || '// REST 响应结果将在此展示'}
                            language="json"
                            readOnly
                          />
                        </div>
                      </div>
                    )
                  }
                ]}
              />
            </div>
          }
        />

        <Modal
          title="新建 Elasticsearch 索引"
          open={createIdxOpen}
          onCancel={() => setCreateIdxOpen(false)}
          onOk={() => void handleCreateIndex()}
          okText={canDirectWrite ? '创建索引' : '转工单审批'}
          width={560}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Input
              addonBefore="索引名称"
              placeholder="例如 orders_v2"
              value={newIndexName}
              onChange={(e) => setNewIndexName(e.target.value)}
            />
            <div style={{ height: 180 }}>
              <CodeMirrorEditor value={newIndexBody} onChange={setNewIndexBody} language="json" />
            </div>
          </Space>
        </Modal>

        <Modal
          title={docModalId ? `编辑文档 (${docModalIndex}/${docModalId})` : `写入文档 (${docModalIndex})`}
          open={docModalOpen}
          onCancel={() => setDocModalOpen(false)}
          onOk={() => void handleSaveDoc()}
          okText={canDirectWrite ? '保存写入' : '转工单审批'}
          width={620}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Space style={{ width: '100%' }}>
              <Input
                addonBefore="索引"
                value={docModalIndex}
                onChange={(e) => setDocModalIndex(e.target.value)}
                style={{ width: 260 }}
              />
              <Input
                addonBefore="文档 ID"
                placeholder="留空自动生成"
                value={docModalId}
                onChange={(e) => setDocModalId(e.target.value)}
                style={{ width: 260 }}
              />
            </Space>
            <div style={{ height: 220 }}>
              <CodeMirrorEditor value={docModalBody} onChange={setDocModalBody} language="json" />
            </div>
          </Space>
        </Modal>
      </div>
    </ProdWatermarkGuard>
  );
};
