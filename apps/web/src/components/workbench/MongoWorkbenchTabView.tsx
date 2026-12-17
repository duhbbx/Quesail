import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Dropdown,
  Empty,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Segmented,
  Select,
  Space,
  Switch,
  Table,
  Tabs,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import type { MenuProps } from 'antd';
import {
  ArrowDownOutlined,
  ArrowUpOutlined,
  BarChartOutlined,
  CodeOutlined,
  CopyOutlined,
  DatabaseOutlined,
  DeleteOutlined,
  DownloadOutlined,
  EditOutlined,
  FormatPainterOutlined,
  FundViewOutlined,
  NumberOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  SendOutlined,
  TableOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, QueryResultResponse } from '../../types/api';
import { getGrantedDatabases, isDatabaseAllowedByGrants, resolvePreferredDatabase } from '../../utils/assetScope';
import { canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { transpileMongoInput } from '../../utils/mongoShellParser';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';

type MongoSection = 'documents' | 'aggregation' | 'indexes' | 'command';

interface MongoWorkbenchTabViewProps {
  initialAssetId?: string;
  initialDatabase?: string;
  initialCollection?: string;
  initialSection?: MongoSection;
  assets: AssetItem[];
  onSubmitTicket: (payload: string, title?: string, assetId?: string, database?: string) => void;
}

interface PipelineStageItem {
  id: string;
  op: string;
  json: string;
  enabled: boolean;
}

interface MongoIndexRow {
  name: string;
  keySpec: string;
  unique: boolean;
  sparse: boolean;
  ttl?: number;
  raw: Record<string, unknown>;
}

const AGG_STAGE_PRESETS: Array<{ op: string; label: string; template: string }> = [
  { op: '$match', label: '$match 条件过滤', template: '{\n  "status": "PAID"\n}' },
  {
    op: '$group',
    label: '$group 分组聚合',
    template: '{\n  "_id": "$status",\n  "count": { "$sum": 1 }\n}'
  },
  { op: '$project', label: '$project 字段投影', template: '{\n  "_id": 1,\n  "status": 1\n}' },
  { op: '$sort', label: '$sort 排序', template: '{\n  "_id": -1\n}' },
  { op: '$limit', label: '$limit 条数限制', template: '50' },
  { op: '$skip', label: '$skip 跳过条数', template: '0' },
  { op: '$unwind', label: '$unwind 数组展开', template: '"$items"' },
  {
    op: '$lookup',
    label: '$lookup 关联集合',
    template:
      '{\n  "from": "users",\n  "localField": "user_id",\n  "foreignField": "_id",\n  "as": "userInfo"\n}'
  },
  { op: '$count', label: '$count 计数', template: '"total"' }
];

function parseQueryDocs(res: QueryResultResponse | null): Array<Record<string, unknown>> {
  if (!res || !Array.isArray(res.rows)) return [];
  const docs: Array<Record<string, unknown>> = [];
  for (const row of res.rows) {
    if (!Array.isArray(row) || row.length === 0) continue;
    if (res.columns.length <= 1 && typeof row[0] === 'string') {
      try {
        const parsed = JSON.parse(row[0]);
        if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) {
          docs.push(parsed as Record<string, unknown>);
          continue;
        }
        docs.push({ value: parsed });
        continue;
      } catch {
        docs.push({ raw: row[0] });
        continue;
      }
    }
    const obj: Record<string, unknown> = {};
    res.columns.forEach((col, i) => {
      obj[col] = row[i];
    });
    docs.push(obj);
  }
  return docs;
}

function formatCellValue(v: unknown): string {
  if (v === null) return 'null';
  if (v === undefined) return '';
  if (typeof v === 'object') {
    const rec = v as Record<string, unknown>;
    if (typeof rec.$oid === 'string') return `ObjectId("${rec.$oid}")`;
    if (typeof rec.$date === 'string') return rec.$date;
    if (typeof rec.$numberLong === 'string') return rec.$numberLong;
    try {
      return JSON.stringify(v);
    } catch {
      return String(v);
    }
  }
  return String(v);
}

function parseLooseJsonObject(raw: string, label: string): Record<string, unknown> {
  const trimmed = raw.trim();
  if (!trimmed) return {};
  const wrapped = `{"__arg": ${trimmed}}`;
  const res = transpileMongoInput(wrapped);
  if (!res.ok || !res.commandObj || !('__arg' in res.commandObj)) {
    throw new Error(`${label} JSON 格式无效: ${res.error || '语法错误'}`);
  }
  const inner = res.commandObj.__arg;
  if (!inner || typeof inner !== 'object' || Array.isArray(inner)) {
    throw new Error(`${label} 必须是 JSON 对象`);
  }
  return inner as Record<string, unknown>;
}

function parseStageValue(op: string, raw: string): unknown {
  const trimmed = raw.trim();
  if (!trimmed) {
    throw new Error(`阶段 ${op} 内容不能为空`);
  }
  const res = transpileMongoInput(`{"${op}": ${trimmed}}`);
  if (!res.ok || !res.commandObj || !(op in res.commandObj)) {
    throw new Error(`阶段 ${op} 格式无效: ${res.error || '语法错误'}`);
  }
  return res.commandObj[op];
}

function extractWinningStage(planNode: unknown): string {
  if (!planNode || typeof planNode !== 'object') return '';
  const rec = planNode as Record<string, unknown>;
  const stage = typeof rec.stage === 'string' ? rec.stage : '';
  if (stage === 'COLLSCAN' || stage === 'IXSCAN' || stage === 'IDHACK' || stage === 'COUNT_SCAN') {
    return stage;
  }
  if (rec.inputStage) {
    const sub = extractWinningStage(rec.inputStage);
    if (sub) return sub;
  }
  if (Array.isArray(rec.inputStages)) {
    for (const s of rec.inputStages) {
      const sub = extractWinningStage(s);
      if (sub) return sub;
    }
  }
  return stage;
}

export const MongoWorkbenchTabView: React.FC<MongoWorkbenchTabViewProps> = ({
  initialAssetId,
  initialDatabase,
  initialCollection,
  initialSection,
  assets,
  onSubmitTicket
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;

  const mongoAssets = useMemo(
    () => assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'mongo'),
    [assets]
  );
  const candidateAssets = mongoAssets.length > 0 ? mongoAssets : assets;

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

  const [databases, setDatabases] = useState<string[]>([]);
  const [activeDb, setActiveDb] = useState<string>(
    resolvePreferredDatabase(targetAsset, initialDatabase) || ''
  );
  const [collections, setCollections] = useState<string[]>([]);
  const [activeCollection, setActiveCollection] = useState<string>(initialCollection || '');
  const [section, setSection] = useState<MongoSection>(initialSection || 'documents');

  useEffect(() => {
    if (initialDatabase) {
      setActiveDb(resolvePreferredDatabase(targetAsset, initialDatabase) || '');
    } else {
      setActiveDb(resolvePreferredDatabase(targetAsset) || '');
    }
  }, [targetAsset, initialDatabase]);

  useEffect(() => {
    if (initialCollection !== undefined) setActiveCollection(initialCollection);
  }, [initialCollection]);

  useEffect(() => {
    if (initialSection) setSection(initialSection);
  }, [initialSection]);

  const canDirectWrite = canWriteAssetDirectly(
    targetAsset,
    hasCapability('query:write_direct'),
    activeDb
  );

  // Load allowed databases & collections via RBAC-filtered catalog endpoint
  const loadCollections = useCallback(
    async (dbOverride?: string, force = false) => {
      if (!targetAsset) return;
      const { restricted, databases: grantedDbs } = getGrantedDatabases(targetAsset);
      let currentDb = dbOverride || activeDb || resolvePreferredDatabase(targetAsset) || '';
      try {
        const root = await api.getWorkbenchCatalog(
          targetAsset.id,
          { id: `conn:${targetAsset.id}`, name: targetAsset.assetName, kind: 'connection' },
          force
        );
        const dbNodes = (root.nodes || [])
          .filter((n) => n.kind === 'database')
          .map((n) => n.database || n.name)
          .filter((d) => !restricted || isDatabaseAllowedByGrants(targetAsset, d));
        const dbSet = new Set<string>(dbNodes);
        if (restricted) {
          grantedDbs.forEach((d) => {
            if (!d.includes('*')) dbSet.add(d);
          });
        } else if (targetAsset.dbName) {
          dbSet.add(targetAsset.dbName);
        }
        const mergedDbs = Array.from(dbSet).filter(Boolean);
        setDatabases(mergedDbs);
        if (!currentDb || (restricted && !isDatabaseAllowedByGrants(targetAsset, currentDb))) {
          currentDb = mergedDbs[0] || '';
          setActiveDb(currentDb);
        }
        if (currentDb) {
          const colRes = await api.getWorkbenchCatalog(
            targetAsset.id,
            {
              id: `mongo-db:${currentDb}`,
              name: currentDb,
              kind: 'database',
              database: currentDb
            },
            force
          );
          const colNames = (colRes.nodes || [])
            .filter((n) => n.kind === 'mongoCollection' || n.kind === 'table' || n.kind === 'view')
            .map((n) => n.table || n.name)
            .filter(Boolean);
          setCollections(colNames);
          setActiveCollection((prev) =>
            prev && colNames.includes(prev) ? prev : initialCollection || colNames[0] || ''
          );
        } else {
          setCollections([]);
        }
      } catch (err) {
        if (restricted && grantedDbs.length > 0) {
          setDatabases(grantedDbs.filter((d) => !d.includes('*')));
        }
        showErrorModal({
          key: `mongo-catalog:${targetAsset.id}`,
          title: `加载 ${targetAsset.assetName} 数据库与集合失败`,
          error: err,
          asset: targetAsset
        });
      }
    },
    [targetAsset, activeDb, initialCollection]
  );

  useEffect(() => {
    void loadCollections();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [targetAsset?.id, activeDb]);

  // ---------------- 1. Documents Browser State ----------------
  const [filterInput, setFilterInput] = useState('{}');
  const [projectionInput, setProjectionInput] = useState('{}');
  const [sortInput, setSortInput] = useState('{}');
  const [skipVal, setSkipVal] = useState<number>(0);
  const [limitVal, setLimitVal] = useState<number>(50);
  const [docViewMode, setDocViewMode] = useState<'table' | 'cards' | 'json'>('table');
  const [docsLoading, setDocsLoading] = useState(false);
  const [docRows, setDocRows] = useState<Array<Record<string, unknown>>>([]);
  const [docsElapsedMs, setDocsElapsedMs] = useState<number>(0);
  const [docsTruncated, setDocsTruncated] = useState(false);
  const [totalCount, setTotalCount] = useState<number | null>(null);

  const [inspectDoc, setInspectDoc] = useState<Record<string, unknown> | null>(null);
  const [docModalOpen, setDocModalOpen] = useState(false);
  const [docModalMode, setDocModalMode] = useState<'insert' | 'update'>('insert');
  const [editingOriginId, setEditingOriginId] = useState<unknown>(null);
  const [docDraftJson, setDocDraftJson] = useState('{\n  \n}');
  const [savingDoc, setSavingDoc] = useState(false);

  const runMongoCommand = useCallback(
    async (commandObj: Record<string, unknown>, dbOverride?: string): Promise<QueryResultResponse> => {
      if (!targetAsset) throw new Error('未选择 MongoDB 连接');
      const targetDatabase = dbOverride || activeDb || resolvePreferredDatabase(targetAsset) || '';
      return api.runWorkbenchQuery(targetAsset.id, {
        database: targetDatabase,
        sql: JSON.stringify(commandObj, null, 2),
        maxRows: 1000
      });
    },
    [targetAsset, activeDb]
  );

  const handleFindDocuments = useCallback(async () => {
    if (!targetAsset || !activeCollection) {
      message.warning('请先选择目标集合');
      return;
    }
    setDocsLoading(true);
    try {
      const filter = parseLooseJsonObject(filterInput, 'Filter');
      const projection = parseLooseJsonObject(projectionInput, 'Projection');
      const sort = parseLooseJsonObject(sortInput, 'Sort');
      const cmd: Record<string, unknown> = {
        find: activeCollection,
        filter,
        skip: Math.max(0, skipVal || 0),
        limit: Math.max(1, Math.min(1000, limitVal || 50))
      };
      if (Object.keys(projection).length > 0) cmd.projection = projection;
      if (Object.keys(sort).length > 0) cmd.sort = sort;

      const res = await runMongoCommand(cmd);
      setDocRows(parseQueryDocs(res));
      setDocsElapsedMs(res.elapsedMs || 0);
      setDocsTruncated(Boolean(res.truncated));
      setTotalCount(null);
    } catch (err) {
      showErrorModal({
        key: `mongo-find:${targetAsset.id}`,
        title: `查询集合 ${activeCollection} 失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setDocsLoading(false);
    }
  }, [targetAsset, activeCollection, filterInput, projectionInput, sortInput, skipVal, limitVal, runMongoCommand]);

  useEffect(() => {
    if (section === 'documents' && targetAsset && activeDb && activeCollection) {
      void handleFindDocuments();
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [targetAsset?.id, activeDb, activeCollection]);

  const handleCountDocuments = async () => {
    if (!targetAsset || !activeCollection) return;
    try {
      const filter = parseLooseJsonObject(filterInput, 'Filter');
      const res = await runMongoCommand({ count: activeCollection, query: filter });
      const parsed = parseQueryDocs(res);
      const n = parsed[0]?.n;
      if (typeof n === 'number') {
        setTotalCount(n);
        message.success(`集合 ${activeCollection} 符合条件的文档数: ${n}`);
      }
    } catch (err) {
      showErrorModal({
        key: `mongo-count:${targetAsset.id}`,
        title: '统计文档总数失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleOpenInsertModal = () => {
    if (!activeCollection) return;
    const sampleKeys = docRows[0]
      ? Object.keys(docRows[0]).filter((k) => k !== '_id').slice(0, 6)
      : [];
    const skeleton: Record<string, unknown> = {};
    sampleKeys.forEach((k) => {
      skeleton[k] = '';
    });
    if (!canDirectWrite) {
      const payload = JSON.stringify(
        { insert: activeCollection, documents: [Object.keys(skeleton).length > 0 ? skeleton : { key: 'value' }] },
        null,
        2
      );
      onSubmitTicket(payload, `MongoDB 插入文档 ${activeDb}.${activeCollection}`, targetAsset?.id, activeDb);
      return;
    }
    setDocModalMode('insert');
    setEditingOriginId(null);
    setDocDraftJson(JSON.stringify(Object.keys(skeleton).length > 0 ? skeleton : { name: '' }, null, 2));
    setDocModalOpen(true);
  };

  const handleOpenEditModal = (doc: Record<string, unknown>) => {
    if (!activeCollection) return;
    if (!canDirectWrite) {
      const editableCopy = { ...doc };
      delete editableCopy._id;
      const payload = JSON.stringify(
        {
          update: activeCollection,
          updates: [{ q: { _id: doc._id }, u: { $set: editableCopy }, multi: false }]
        },
        null,
        2
      );
      onSubmitTicket(payload, `MongoDB 更新文档 ${activeDb}.${activeCollection}`, targetAsset?.id, activeDb);
      return;
    }
    setDocModalMode('update');
    setEditingOriginId(doc._id);
    const copy = { ...doc };
    delete copy._id;
    setDocDraftJson(JSON.stringify(copy, null, 2));
    setDocModalOpen(true);
  };

  const handleSaveDocModal = async () => {
    if (!targetAsset || !activeCollection) return;
    setSavingDoc(true);
    try {
      const body = parseLooseJsonObject(docDraftJson, '文档 JSON');
      if (docModalMode === 'insert') {
        await runMongoCommand({ insert: activeCollection, documents: [body] });
        message.success('文档插入成功（已写入审计日志）');
      } else {
        if (editingOriginId === undefined || editingOriginId === null) {
          throw new Error('当前文档缺少 _id，无法直接更新');
        }
        await runMongoCommand({
          update: activeCollection,
          updates: [{ q: { _id: editingOriginId }, u: { $set: body }, multi: false }]
        });
        message.success('文档更新成功（已写入审计日志）');
      }
      setDocModalOpen(false);
      await handleFindDocuments();
    } catch (err) {
      showErrorModal({
        key: `mongo-save-doc:${targetAsset.id}`,
        title: docModalMode === 'insert' ? '插入文档失败' : '更新文档失败',
        error: err,
        asset: targetAsset
      });
    } finally {
      setSavingDoc(false);
    }
  };

  const handleDeleteDoc = async (doc: Record<string, unknown>) => {
    if (!activeCollection) return;
    const payload = {
      delete: activeCollection,
      deletes: [{ q: doc._id !== undefined ? { _id: doc._id } : doc, limit: 1 }]
    };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(payload, null, 2),
        `MongoDB 删除文档 ${activeDb}.${activeCollection}`,
        targetAsset?.id,
        activeDb
      );
      return;
    }
    try {
      await runMongoCommand(payload);
      message.success('文档删除成功（已写入审计日志）');
      await handleFindDocuments();
    } catch (err) {
      showErrorModal({
        key: `mongo-del-doc:${targetAsset?.id || 'none'}`,
        title: '删除文档失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleExportJson = () => {
    const content = JSON.stringify(docRows, null, 2);
    const blob = new Blob([content], { type: 'application/json;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `${activeDb || 'mongo'}_${activeCollection || 'docs'}.json`;
    a.click();
    URL.revokeObjectURL(url);
  };

  // ---------------- 2. Aggregation Pipeline State ----------------
  const [stages, setStages] = useState<PipelineStageItem[]>([
    { id: 'st-1', op: '$match', json: '{\n  \n}', enabled: true },
    { id: 'st-2', op: '$limit', json: '50', enabled: true }
  ]);
  const [aggRunning, setAggRunning] = useState(false);
  const [aggDocs, setAggDocs] = useState<Array<Record<string, unknown>>>([]);
  const [aggElapsedMs, setAggElapsedMs] = useState(0);
  const [aggView, setAggView] = useState<'table' | 'json'>('json');

  const buildPipelineArray = useCallback((): Array<Record<string, unknown>> => {
    return stages
      .filter((s) => s.enabled)
      .map((s) => ({ [s.op]: parseStageValue(s.op, s.json) }));
  }, [stages]);

  const handleRunAggregation = async () => {
    if (!targetAsset || !activeCollection) {
      message.warning('请先选择目标集合');
      return;
    }
    setAggRunning(true);
    try {
      const pipeline = buildPipelineArray();
      const hasMutateStage = pipeline.some((st) => '$out' in st || '$merge' in st);
      const cmd = { aggregate: activeCollection, pipeline, cursor: {} };
      if (hasMutateStage && !canDirectWrite) {
        onSubmitTicket(
          JSON.stringify(cmd, null, 2),
          `MongoDB 写管道变更 ${activeDb}.${activeCollection}`,
          targetAsset.id,
          activeDb
        );
        return;
      }
      const res = await runMongoCommand(cmd);
      setAggDocs(parseQueryDocs(res));
      setAggElapsedMs(res.elapsedMs || 0);
    } catch (err) {
      showErrorModal({
        key: `mongo-agg:${targetAsset.id}`,
        title: '执行聚合管道失败',
        error: err,
        asset: targetAsset
      });
    } finally {
      setAggRunning(false);
    }
  };

  // ---------------- 3. Indexes & Explain State ----------------
  const [indexesLoading, setIndexesLoading] = useState(false);
  const [indexes, setIndexes] = useState<MongoIndexRow[]>([]);
  const [explainRaw, setExplainRaw] = useState<Record<string, unknown> | null>(null);
  const [explainStage, setExplainStage] = useState<string>('');
  const [createIdxOpen, setCreateIdxOpen] = useState(false);
  const [newIdxKeys, setNewIdxKeys] = useState('{\n  "created_at": -1\n}');
  const [newIdxName, setNewIdxName] = useState('');
  const [newIdxUnique, setNewIdxUnique] = useState(false);

  const loadIndexes = useCallback(async () => {
    if (!targetAsset || !activeCollection) return;
    setIndexesLoading(true);
    try {
      const res = await runMongoCommand({ listIndexes: activeCollection });
      const rows = parseQueryDocs(res);
      setIndexes(
        rows.map((r) => ({
          name: String(r.name || ''),
          keySpec: JSON.stringify(r.key || {}),
          unique: Boolean(r.unique),
          sparse: Boolean(r.sparse),
          ttl: typeof r.expireAfterSeconds === 'number' ? r.expireAfterSeconds : undefined,
          raw: r
        }))
      );
    } catch (err) {
      showErrorModal({
        key: `mongo-idx:${targetAsset.id}`,
        title: `获取 ${activeCollection} 索引失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setIndexesLoading(false);
    }
  }, [targetAsset, activeCollection, runMongoCommand]);

  useEffect(() => {
    if (section === 'indexes' && targetAsset && activeCollection) {
      void loadIndexes();
    }
  }, [section, targetAsset, activeCollection, loadIndexes]);

  const handleExplainCurrentFind = async () => {
    if (!targetAsset || !activeCollection) return;
    setSection('indexes');
    try {
      const filter = parseLooseJsonObject(filterInput, 'Filter');
      const sort = parseLooseJsonObject(sortInput, 'Sort');
      const findCmd: Record<string, unknown> = { find: activeCollection, filter };
      if (Object.keys(sort).length > 0) findCmd.sort = sort;
      const res = await runMongoCommand({
        explain: findCmd,
        verbosity: 'executionStats'
      });
      const parsed = parseQueryDocs(res);
      const doc = parsed[0] || {};
      setExplainRaw(doc);
      const qp = doc.queryPlanner as Record<string, unknown> | undefined;
      setExplainStage(extractWinningStage(qp?.winningPlan));
    } catch (err) {
      showErrorModal({
        key: `mongo-explain:${targetAsset.id}`,
        title: '获取 MongoDB Explain 执行计划失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleCreateIndex = async () => {
    if (!targetAsset || !activeCollection) return;
    try {
      const keyObj = parseLooseJsonObject(newIdxKeys, '索引键');
      const autoName = Object.entries(keyObj)
        .map(([k, v]) => `${k}_${String(v)}`)
        .join('_');
      const cmd = {
        createIndexes: activeCollection,
        indexes: [
          {
            key: keyObj,
            name: newIdxName.trim() || autoName,
            ...(newIdxUnique ? { unique: true } : {})
          }
        ]
      };
      if (!canDirectWrite) {
        setCreateIdxOpen(false);
        onSubmitTicket(
          JSON.stringify(cmd, null, 2),
          `MongoDB 创建索引 ${activeDb}.${activeCollection}`,
          targetAsset.id,
          activeDb
        );
        return;
      }
      await runMongoCommand(cmd);
      message.success('索引创建成功（已写入审计日志）');
      setCreateIdxOpen(false);
      await loadIndexes();
    } catch (err) {
      showErrorModal({
        key: `mongo-create-idx:${targetAsset.id}`,
        title: '创建索引失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  const handleDropIndex = async (idxName: string) => {
    if (!targetAsset || !activeCollection || idxName === '_id_') return;
    const cmd = { dropIndexes: activeCollection, index: idxName };
    if (!canDirectWrite) {
      onSubmitTicket(
        JSON.stringify(cmd, null, 2),
        `MongoDB 删除索引 ${activeDb}.${activeCollection}.${idxName}`,
        targetAsset.id,
        activeDb
      );
      return;
    }
    try {
      await runMongoCommand(cmd);
      message.success(`索引 ${idxName} 已删除`);
      await loadIndexes();
    } catch (err) {
      showErrorModal({
        key: `mongo-drop-idx:${targetAsset.id}`,
        title: '删除索引失败',
        error: err,
        asset: targetAsset
      });
    }
  };

  // ---------------- 4. Command Console (JSON + Shell Transpiler) ----------------
  const [cmdText, setCmdText] = useState<string>(
    initialCollection
      ? `db.${initialCollection}.find({}).limit(20)`
      : '{\n  "listCollections": 1\n}'
  );
  const [cmdRunning, setCmdRunning] = useState(false);
  const [cmdDocs, setCmdDocs] = useState<Array<Record<string, unknown>>>([]);
  const [cmdElapsedMs, setCmdElapsedMs] = useState(0);
  const [cmdViewMode, setCmdViewMode] = useState<'json' | 'table'>('json');
  const [transpilePreviewOpen, setTranspilePreviewOpen] = useState(false);

  const transpileResult = useMemo(() => transpileMongoInput(cmdText), [cmdText]);

  const handleExecuteConsole = async () => {
    if (!targetAsset) return;
    if (!transpileResult.ok || !transpileResult.commandObj) {
      showErrorModal({
        key: `mongo-parse:${targetAsset.id}`,
        title: 'MongoDB 命令语法解析失败',
        error: transpileResult.error || '请检查 JSON 或 Shell 语法',
        asset: targetAsset
      });
      return;
    }
    if (transpileResult.isWrite && !canDirectWrite) {
      onSubmitTicket(
        transpileResult.commandJson || cmdText,
        `MongoDB 变更工单 ${activeDb}.${activeCollection || ''}`,
        targetAsset.id,
        activeDb
      );
      return;
    }
    setCmdRunning(true);
    try {
      const res = await runMongoCommand(transpileResult.commandObj);
      setCmdDocs(parseQueryDocs(res));
      setCmdElapsedMs(res.elapsedMs || 0);
      if (transpileResult.isWrite) {
        message.success(`写入命令执行完成（耗时 ${res.elapsedMs || 0} ms，已审计）`);
        if (transpileResult.isDDL) {
          void loadCollections(activeDb, true);
        }
      }
    } catch (err) {
      showErrorModal({
        key: `mongo-exec:${targetAsset.id}`,
        title: `${targetAsset.assetName} MongoDB 命令执行失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setCmdRunning(false);
    }
  };

  const docTableColumns = useMemo(() => {
    const keys: string[] = [];
    const seen = new Set<string>();
    const addKey = (k: string) => {
      if (!seen.has(k)) {
        seen.add(k);
        keys.push(k);
      }
    };
    docRows.slice(0, 50).forEach((d) => {
      if ('_id' in d) addKey('_id');
      Object.keys(d).forEach(addKey);
    });
    const cols = keys.slice(0, 14).map((k) => ({
      title: <span className="qs-mono">{k}</span>,
      dataIndex: k,
      key: k,
      width: k === '_id' ? 185 : 170,
      ellipsis: true,
      render: (val: unknown) => (
        <span
          className="qs-mono"
          style={{ fontSize: 12, cursor: val && typeof val === 'object' ? 'pointer' : undefined }}
          title={formatCellValue(val)}
        >
          {formatCellValue(val)}
        </span>
      )
    }));
    cols.push({
      title: <span>操作</span>,
      dataIndex: '__actions',
      key: '__actions',
      width: 155,
      ellipsis: false,
      render: (_: unknown, record?: Record<string, unknown>) =>
        record ? (
          <Space size={4}>
            <Button size="small" type="link" onClick={() => setInspectDoc(record)}>
              详情
            </Button>
            <Button size="small" type="link" onClick={() => handleOpenEditModal(record)}>
              {canDirectWrite ? '编辑' : '工单改'}
            </Button>
            <Popconfirm
              title={canDirectWrite ? '确认删除该文档？' : '生产/只读库删除将发起变更工单，是否继续？'}
              onConfirm={() => void handleDeleteDoc(record)}
            >
              <Button size="small" type="link" danger>
                删除
              </Button>
            </Popconfirm>
          </Space>
        ) : null
    } as never);
    return cols;
  }, [docRows, canDirectWrite]);

  const cmdTemplateItems: MenuProps['items'] = useMemo(() => {
    const col = activeCollection || 'orders';
    return [
      {
        key: 'shell_find',
        label: `Shell: db.${col}.find({...}).limit(20)`,
        onClick: () => setCmdText(`db.${col}.find({ /* 条件 */ }).sort({ _id: -1 }).limit(20)`)
      },
      {
        key: 'shell_agg',
        label: `Shell: db.${col}.aggregate([...])`,
        onClick: () =>
          setCmdText(
            `db.${col}.aggregate([\n  { $match: {} },\n  { $group: { _id: "$_id", total: { $sum: 1 } } },\n  { $limit: 20 }\n])`
          )
      },
      {
        key: 'shell_update',
        label: `Shell: db.${col}.updateOne(...)`,
        onClick: () =>
          setCmdText(`db.${col}.updateOne({ _id: ObjectId("...") }, { $set: { status: "PAID" } })`)
      },
      { type: 'divider' },
      {
        key: 'json_find',
        label: `JSON: {"find": "${col}", ...}`,
        onClick: () =>
          setCmdText(JSON.stringify({ find: col, filter: {}, sort: { _id: -1 }, limit: 20 }, null, 2))
      },
      {
        key: 'json_stats',
        label: `JSON: {"collStats": "${col}"}`,
        onClick: () => setCmdText(JSON.stringify({ collStats: col }, null, 2))
      },
      {
        key: 'json_list_col',
        label: 'JSON: {"listCollections": 1}',
        onClick: () => setCmdText(JSON.stringify({ listCollections: 1 }, null, 2))
      }
    ];
  }, [activeCollection]);

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无可用 MongoDB / DocumentDB 连接" />
      </div>
    );
  }

  return (
    <ProdWatermarkGuard asset={targetAsset}>
      <div className="qs-flat-pane">
        {/* Top Context & Security Policy Header */}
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
              style={{ width: 220 }}
              value={targetAsset.id}
              onChange={(id) => setSelectedAssetId(id)}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Select
              size="small"
              style={{ width: 145 }}
              value={activeDb || undefined}
              placeholder="选择数据库"
              prefix={<DatabaseOutlined />}
              onChange={(db) => setActiveDb(db)}
              options={databases.map((d) => ({ value: d, label: d }))}
            />
            <Select
              size="small"
              showSearch
              style={{ width: 185 }}
              value={activeCollection || undefined}
              placeholder="选择集合 (Collection)"
              prefix={<TableOutlined />}
              onChange={(col) => setActiveCollection(col)}
              options={collections.map((col) => ({ value: col, label: col }))}
            />
            <Button
              size="small"
              icon={<ReloadOutlined />}
              onClick={() => void loadCollections(activeDb, true)}
            >
              刷新集合
            </Button>
          </Space>

          <Space size={6}>
            <Tag
              color={canDirectWrite ? 'green' : 'gold'}
              style={{ margin: 0 }}
            >
              {canDirectWrite
                ? '开发/测试可写（变更写入审计）'
                : targetAsset.envTier === 'prod' || targetAsset.readOnly
                ? '生产/只读保护（写操作走工单）'
                : '当前授权仅只读'}
            </Tag>
          </Space>
        </div>

        {/* Dedicated MongoDB 4-Section Sub-Tabs */}
        <Tabs
          className="qs-workbench-tabs qs-workbench-tabs--inner"
          size="small"
          activeKey={section}
          onChange={(k) => setSection(k as MongoSection)}
          style={{ flex: 1, minHeight: 0 }}
          items={[
            {
              key: 'documents',
              label: (
                <Space size={4}>
                  <TableOutlined />
                  <span>文档浏览</span>
                </Space>
              ),
              children: (
                <div className="qs-flat-pane" style={{ padding: 8, gap: 8 }}>
                  {/* Mongo Filter / Projection / Sort Bar */}
                  <div
                    style={{
                      display: 'flex',
                      flexWrap: 'wrap',
                      gap: 6,
                      alignItems: 'center',
                      padding: 6,
                      background: c.bgSubtle,
                      border: `1px solid ${c.borderSubtle}`,
                      flexShrink: 0
                    }}
                  >
                    <Input
                      size="small"
                      className="qs-mono"
                      addonBefore="Filter"
                      value={filterInput}
                      onChange={(e) => setFilterInput(e.target.value)}
                      onPressEnter={() => void handleFindDocuments()}
                      placeholder='{ "status": "PAID" }'
                      style={{ flex: '2 1 220px', minWidth: 200 }}
                    />
                    <Input
                      size="small"
                      className="qs-mono"
                      addonBefore="Project"
                      value={projectionInput}
                      onChange={(e) => setProjectionInput(e.target.value)}
                      placeholder='{ "_id": 1 }'
                      style={{ flex: '1 1 150px', minWidth: 140 }}
                    />
                    <Input
                      size="small"
                      className="qs-mono"
                      addonBefore="Sort"
                      value={sortInput}
                      onChange={(e) => setSortInput(e.target.value)}
                      placeholder='{ "_id": -1 }'
                      style={{ flex: '1 1 140px', minWidth: 130 }}
                    />
                    <InputNumber
                      size="small"
                      min={0}
                      addonBefore="Skip"
                      value={skipVal}
                      onChange={(v) => setSkipVal(Number(v || 0))}
                      style={{ width: 105 }}
                    />
                    <InputNumber
                      size="small"
                      min={1}
                      max={1000}
                      addonBefore="Limit"
                      value={limitVal}
                      onChange={(v) => setLimitVal(Number(v || 50))}
                      style={{ width: 112 }}
                    />
                  </div>

                  {/* Mongo Documents Toolbar */}
                  <div
                    style={{
                      display: 'flex',
                      justifyContent: 'space-between',
                      alignItems: 'center',
                      flexWrap: 'wrap',
                      gap: 6,
                      flexShrink: 0
                    }}
                  >
                    <Space wrap size={6}>
                      <Button
                        size="small"
                        type="primary"
                        icon={<PlayCircleOutlined />}
                        loading={docsLoading}
                        onClick={() => void handleFindDocuments()}
                      >
                        查询文档
                      </Button>
                      <Button size="small" icon={<BarChartOutlined />} onClick={() => void handleCountDocuments()}>
                        统计总数
                      </Button>
                      <Button size="small" icon={<FundViewOutlined />} onClick={() => void handleExplainCurrentFind()}>
                        Explain 计划
                      </Button>
                      <Button size="small" icon={<PlusOutlined />} onClick={handleOpenInsertModal}>
                        {canDirectWrite ? '新建文档' : '工单新增文档'}
                      </Button>
                      <Button
                        size="small"
                        icon={<DownloadOutlined />}
                        disabled={docRows.length === 0}
                        onClick={handleExportJson}
                      >
                        导出 JSON
                      </Button>
                    </Space>

                    <Space size={8}>
                      <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                        返回 {docRows.length} 篇文档
                        {totalCount !== null ? ` · 总计 ${totalCount}` : ''}
                        {docsElapsedMs ? ` · ${docsElapsedMs} ms` : ''}
                        {docsTruncated ? ' (已截断)' : ''}
                      </Typography.Text>
                      <Segmented
                        size="small"
                        value={docViewMode}
                        onChange={(v) => setDocViewMode(v as 'table' | 'cards' | 'json')}
                        options={[
                          { label: '表格视图', value: 'table' },
                          { label: '卡片视图', value: 'cards' },
                          { label: '原始 JSON', value: 'json' }
                        ]}
                      />
                    </Space>
                  </div>

                  {/* Documents Result Area */}
                  <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
                    {docRows.length === 0 && !docsLoading ? (
                      <div style={{ paddingTop: 40 }}>
                        <Empty description={activeCollection ? '未匹配到文档' : '请选择集合开始浏览'} />
                      </div>
                    ) : docViewMode === 'table' ? (
                      <Table
                        size="small"
                        bordered
                        loading={docsLoading}
                        rowKey={(r, i) => String(r._id ? formatCellValue(r._id) : i)}
                        dataSource={docRows}
                        columns={docTableColumns}
                        scroll={{ x: 'max-content' }}
                        pagination={{ pageSize: 50, size: 'small', showSizeChanger: false }}
                      />
                    ) : docViewMode === 'cards' ? (
                      <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
                        {docRows.map((doc, idx) => (
                          <Card
                            key={String(doc._id ? formatCellValue(doc._id) : idx)}
                            size="small"
                            title={
                              <span className="qs-mono" style={{ fontSize: 12 }}>
                                #{idx + 1} · _id: {formatCellValue(doc._id ?? '(none)')}
                              </span>
                            }
                            extra={
                              <Space size={4}>
                                <Button
                                  size="small"
                                  type="text"
                                  icon={<CopyOutlined />}
                                  onClick={() => {
                                    void navigator.clipboard?.writeText(JSON.stringify(doc, null, 2));
                                    message.success('已复制文档 JSON');
                                  }}
                                />
                                <Button
                                  size="small"
                                  type="text"
                                  icon={<EditOutlined />}
                                  onClick={() => handleOpenEditModal(doc)}
                                >
                                  {canDirectWrite ? '编辑' : '工单改'}
                                </Button>
                                <Popconfirm
                                  title="确认删除该文档？"
                                  onConfirm={() => void handleDeleteDoc(doc)}
                                >
                                  <Button size="small" type="text" danger icon={<DeleteOutlined />} />
                                </Popconfirm>
                              </Space>
                            }
                          >
                            <pre className="qs-mono" style={{ margin: 0, fontSize: 12, whiteSpace: 'pre-wrap' }}>
                              {JSON.stringify(doc, null, 2)}
                            </pre>
                          </Card>
                        ))}
                      </div>
                    ) : (
                      <div style={{ height: '100%', minHeight: 220, display: 'flex', flexDirection: 'column' }}>
                        <CodeMirrorEditor
                          value={JSON.stringify(docRows, null, 2)}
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
              key: 'aggregation',
              label: (
                <Space size={4}>
                  <BarChartOutlined />
                  <span>聚合管道</span>
                </Space>
              ),
              children: (
                <div className="qs-flat-pane" style={{ padding: 8, gap: 8, overflow: 'auto' }}>
                  <div
                    style={{
                      display: 'flex',
                      justifyContent: 'space-between',
                      alignItems: 'center',
                      flexWrap: 'wrap',
                      gap: 6
                    }}
                  >
                    <Space wrap size={6}>
                      <Button
                        size="small"
                        type="primary"
                        icon={<PlayCircleOutlined />}
                        loading={aggRunning}
                        onClick={() => void handleRunAggregation()}
                      >
                        运行管道
                      </Button>
                      <Dropdown
                        trigger={['click']}
                        menu={{
                          items: AGG_STAGE_PRESETS.map((p) => ({
                            key: p.op,
                            label: p.label,
                            onClick: () =>
                              setStages((prev) => [
                                ...prev,
                                {
                                  id: `st-${Date.now()}-${Math.random().toString(36).slice(2, 5)}`,
                                  op: p.op,
                                  json: p.template,
                                  enabled: true
                                }
                              ])
                          }))
                        }}
                      >
                        <Button size="small" icon={<PlusOutlined />}>
                          添加 Stage
                        </Button>
                      </Dropdown>
                      <Button
                        size="small"
                        icon={<CodeOutlined />}
                        onClick={() => {
                          try {
                            const pipeline = buildPipelineArray();
                            setCmdText(
                              JSON.stringify(
                                { aggregate: activeCollection || 'orders', pipeline, cursor: {} },
                                null,
                                2
                              )
                            );
                            setSection('command');
                          } catch (err) {
                            showErrorModal({
                              key: 'agg-copy-err',
                              title: '聚合管道格式有误',
                              error: err
                            });
                          }
                        }}
                      >
                        转到命令控制台
                      </Button>
                    </Space>

                    <Space size={8}>
                      <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                        输出 {aggDocs.length} 条{aggElapsedMs ? ` · ${aggElapsedMs} ms` : ''}
                      </Typography.Text>
                      <Segmented
                        size="small"
                        value={aggView}
                        onChange={(v) => setAggView(v as 'table' | 'json')}
                        options={[
                          { label: 'JSON', value: 'json' },
                          { label: '表格', value: 'table' }
                        ]}
                      />
                    </Space>
                  </div>

                  <div style={{ display: 'grid', gridTemplateColumns: 'minmax(320px, 1fr) minmax(320px, 1fr)', gap: 10, flex: 1, minHeight: 260 }}>
                    <div style={{ display: 'flex', flexDirection: 'column', gap: 8, overflow: 'auto' }}>
                      {stages.map((st, idx) => (
                        <Card
                          key={st.id}
                          size="small"
                          title={
                            <Space size={6}>
                              <Switch
                                size="small"
                                checked={st.enabled}
                                onChange={(chk) =>
                                  setStages((prev) =>
                                    prev.map((x) => (x.id === st.id ? { ...x, enabled: chk } : x))
                                  )
                                }
                              />
                              <Select
                                size="small"
                                value={st.op}
                                style={{ width: 120 }}
                                onChange={(op) =>
                                  setStages((prev) =>
                                    prev.map((x) => (x.id === st.id ? { ...x, op } : x))
                                  )
                                }
                                options={AGG_STAGE_PRESETS.map((p) => ({ value: p.op, label: p.op }))}
                              />
                              <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                                Stage {idx + 1}
                              </Typography.Text>
                            </Space>
                          }
                          extra={
                            <Space size={2}>
                              <Button
                                size="small"
                                type="text"
                                icon={<ArrowUpOutlined />}
                                disabled={idx === 0}
                                onClick={() =>
                                  setStages((prev) => {
                                    const copy = [...prev];
                                    [copy[idx - 1], copy[idx]] = [copy[idx], copy[idx - 1]];
                                    return copy;
                                  })
                                }
                              />
                              <Button
                                size="small"
                                type="text"
                                icon={<ArrowDownOutlined />}
                                disabled={idx === stages.length - 1}
                                onClick={() =>
                                  setStages((prev) => {
                                    const copy = [...prev];
                                    [copy[idx + 1], copy[idx]] = [copy[idx], copy[idx + 1]];
                                    return copy;
                                  })
                                }
                              />
                              <Button
                                size="small"
                                type="text"
                                danger
                                icon={<DeleteOutlined />}
                                onClick={() => setStages((prev) => prev.filter((x) => x.id !== st.id))}
                              />
                            </Space>
                          }
                        >
                          <div style={{ height: 105, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                            <CodeMirrorEditor
                              value={st.json}
                              language="json"
                              onChange={(val) =>
                                setStages((prev) =>
                                  prev.map((x) => (x.id === st.id ? { ...x, json: val } : x))
                                )
                              }
                            />
                          </div>
                        </Card>
                      ))}
                    </div>

                    <div
                      style={{
                        border: `1px solid ${c.borderSubtle}`,
                        display: 'flex',
                        flexDirection: 'column',
                        minHeight: 260,
                        overflow: 'auto'
                      }}
                    >
                      {aggView === 'json' ? (
                        <CodeMirrorEditor
                          value={
                            aggDocs.length > 0
                              ? JSON.stringify(aggDocs, null, 2)
                              : '// 点击「运行管道」查看聚合结果'
                          }
                          language="json"
                          readOnly
                        />
                      ) : (
                        <Table
                          size="small"
                          rowKey={(_, i) => String(i)}
                          dataSource={aggDocs}
                          pagination={{ pageSize: 50, size: 'small' }}
                          columns={
                            aggDocs[0]
                              ? Object.keys(aggDocs[0])
                                  .slice(0, 12)
                                  .map((k) => ({
                                    title: <span className="qs-mono">{k}</span>,
                                    dataIndex: k,
                                    key: k,
                                    render: (v: unknown) => (
                                      <span className="qs-mono">{formatCellValue(v)}</span>
                                    )
                                  }))
                              : []
                          }
                        />
                      )}
                    </div>
                  </div>
                </div>
              )
            },
            {
              key: 'indexes',
              label: (
                <Space size={4}>
                  <NumberOutlined />
                  <span>索引与计划</span>
                </Space>
              ),
              children: (
                <div className="qs-flat-pane" style={{ padding: 8, gap: 10, overflow: 'auto' }}>
                  <Space wrap size={8}>
                    <Button
                      size="small"
                      icon={<ReloadOutlined spin={indexesLoading} />}
                      onClick={() => void loadIndexes()}
                    >
                      刷新索引
                    </Button>
                    <Button
                      size="small"
                      type="primary"
                      icon={<PlusOutlined />}
                      onClick={() => setCreateIdxOpen(true)}
                    >
                      {canDirectWrite ? '新建索引' : '工单新建索引'}
                    </Button>
                    <Button size="small" icon={<FundViewOutlined />} onClick={() => void handleExplainCurrentFind()}>
                      Explain 当前 Filter
                    </Button>
                    {explainStage && (
                      <Tag color={explainStage === 'COLLSCAN' ? 'error' : 'success'}>
                        WinningPlan: {explainStage}
                        {explainStage === 'COLLSCAN' ? '（全集合扫描告警）' : ''}
                      </Tag>
                    )}
                  </Space>

                  <Table
                    size="small"
                    bordered
                    loading={indexesLoading}
                    rowKey="name"
                    pagination={false}
                    dataSource={indexes}
                    columns={[
                      {
                        title: '索引名称',
                        dataIndex: 'name',
                        render: (v: string) => <span className="qs-mono">{v}</span>
                      },
                      {
                        title: '索引键 (Key)',
                        dataIndex: 'keySpec',
                        render: (v: string) => <span className="qs-mono">{v}</span>
                      },
                      {
                        title: '唯一索引',
                        dataIndex: 'unique',
                        width: 90,
                        render: (u: boolean) => (u ? <Tag color="blue">UNIQUE</Tag> : '-')
                      },
                      {
                        title: 'TTL(秒)',
                        dataIndex: 'ttl',
                        width: 90,
                        render: (ttl?: number) => (ttl !== undefined ? ttl : '-')
                      },
                      {
                        title: '操作',
                        width: 110,
                        render: (_: unknown, row: MongoIndexRow) =>
                          row.name === '_id_' ? (
                            <Typography.Text type="secondary">主键索引</Typography.Text>
                          ) : (
                            <Popconfirm
                              title={
                                canDirectWrite
                                  ? `确认删除索引 ${row.name}？`
                                  : `生产/只读库将生成删除索引 ${row.name} 的变更工单`
                              }
                              onConfirm={() => void handleDropIndex(row.name)}
                            >
                              <Button size="small" type="link" danger>
                                删除
                              </Button>
                            </Popconfirm>
                          )
                      }
                    ]}
                  />

                  {explainRaw && (
                    <Card size="small" title="Explain 执行计划原始输出">
                      <div style={{ height: 240, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                        <CodeMirrorEditor
                          value={JSON.stringify(explainRaw, null, 2)}
                          language="json"
                          readOnly
                        />
                      </div>
                    </Card>
                  )}
                </div>
              )
            },
            {
              key: 'command',
              label: (
                <Space size={4}>
                  <CodeOutlined />
                  <span>命令控制台 (JSON / Shell)</span>
                </Space>
              ),
              children: (
                <div className="qs-flat-pane" style={{ padding: 8, gap: 8 }}>
                  <div
                    style={{
                      display: 'flex',
                      justifyContent: 'space-between',
                      alignItems: 'center',
                      flexWrap: 'wrap',
                      gap: 6,
                      flexShrink: 0
                    }}
                  >
                    <Space wrap size={6}>
                      <Button
                        size="small"
                        type="primary"
                        icon={<PlayCircleOutlined />}
                        loading={cmdRunning}
                        onClick={() => void handleExecuteConsole()}
                      >
                        {transpileResult.isWrite && !canDirectWrite ? '提交变更工单' : '执行命令'}
                      </Button>
                      <Button
                        size="small"
                        icon={<FormatPainterOutlined />}
                        onClick={() => {
                          if (transpileResult.ok && transpileResult.commandJson) {
                            setCmdText(transpileResult.commandJson);
                          } else {
                            message.warning(transpileResult.error || '当前内容无法格式化为 JSON');
                          }
                        }}
                      >
                        转为格式化 JSON
                      </Button>
                      <Dropdown menu={{ items: cmdTemplateItems }} trigger={['click']}>
                        <Button size="small" icon={<CodeOutlined />}>
                          命令模板
                        </Button>
                      </Dropdown>
                      <Tooltip title="查看转译后的底层 JSON 命令">
                        <Button
                          size="small"
                          onClick={() => setTranspilePreviewOpen((v) => !v)}
                        >
                          {transpilePreviewOpen ? '隐藏转译预览' : '查看转译 JSON'}
                        </Button>
                      </Tooltip>
                      <Button
                        size="small"
                        icon={<SendOutlined />}
                        onClick={() =>
                          onSubmitTicket(
                            transpileResult.commandJson || cmdText,
                            `MongoDB 变更 ${activeDb}.${activeCollection || ''}`,
                            targetAsset.id,
                            activeDb
                          )
                        }
                      >
                        转变更工单
                      </Button>
                    </Space>

                    <Space size={6}>
                      {transpileResult.ok ? (
                        <>
                          <Tag color="blue" style={{ margin: 0 }}>
                            {transpileResult.mode === 'shell' ? 'Shell 自动转译' : 'JSON 命令'}
                          </Tag>
                          <Tag color={transpileResult.isWrite ? 'warning' : 'success'} style={{ margin: 0 }}>
                            {transpileResult.isWrite ? '写入/变更' : '只读'}
                          </Tag>
                        </>
                      ) : (
                        <Tag color="error" style={{ margin: 0 }}>
                          语法待完善
                        </Tag>
                      )}
                    </Space>
                  </div>

                  {!transpileResult.ok && cmdText.trim() && (
                    <Alert type="warning" showIcon message={transpileResult.error} />
                  )}

                  {transpilePreviewOpen && transpileResult.ok && (
                    <Alert
                      type="info"
                      message={
                        <pre className="qs-mono" style={{ margin: 0, fontSize: 12, whiteSpace: 'pre-wrap' }}>
                          {transpileResult.commandJson}
                        </pre>
                      }
                    />
                  )}

                  <div
                    style={{
                      display: 'grid',
                      gridTemplateColumns: 'minmax(280px, 1fr) minmax(280px, 1fr)',
                      gap: 10,
                      flex: 1,
                      minHeight: 220
                    }}
                  >
                    <div
                      style={{
                        border: `1px solid ${c.borderSubtle}`,
                        display: 'flex',
                        flexDirection: 'column',
                        overflow: 'hidden'
                      }}
                    >
                      <CodeMirrorEditor
                        value={cmdText}
                        language="json"
                        onChange={setCmdText}
                      />
                    </div>

                    <div
                      style={{
                        border: `1px solid ${c.borderSubtle}`,
                        display: 'flex',
                        flexDirection: 'column',
                        overflow: 'auto'
                      }}
                    >
                      <div
                        style={{
                          padding: '4px 8px',
                          background: c.bgPanelHeader,
                          borderBottom: `1px solid ${c.borderSubtle}`,
                          display: 'flex',
                          justifyContent: 'space-between',
                          alignItems: 'center'
                        }}
                      >
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                          结果: {cmdDocs.length} 条{cmdElapsedMs ? ` · ${cmdElapsedMs} ms` : ''}
                        </Typography.Text>
                        <Segmented
                          size="small"
                          value={cmdViewMode}
                          onChange={(v) => setCmdViewMode(v as 'json' | 'table')}
                          options={[
                            { label: 'JSON', value: 'json' },
                            { label: '表格', value: 'table' }
                          ]}
                        />
                      </div>
                      <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
                        {cmdViewMode === 'json' ? (
                          <CodeMirrorEditor
                            value={
                              cmdDocs.length > 0
                                ? JSON.stringify(cmdDocs, null, 2)
                                : '// 支持 {"find":"col",...} 与 db.col.find({...}).limit(20)'
                            }
                            language="json"
                            readOnly
                          />
                        ) : (
                          <Table
                            size="small"
                            rowKey={(_, i) => String(i)}
                            dataSource={cmdDocs}
                            pagination={{ pageSize: 50, size: 'small' }}
                            columns={
                              cmdDocs[0]
                                ? Object.keys(cmdDocs[0])
                                    .slice(0, 12)
                                    .map((k) => ({
                                      title: <span className="qs-mono">{k}</span>,
                                      dataIndex: k,
                                      key: k,
                                      render: (v: unknown) => (
                                        <span className="qs-mono">{formatCellValue(v)}</span>
                                      )
                                    }))
                                : []
                            }
                          />
                        )}
                      </div>
                    </div>
                  </div>
                </div>
              )
            }
          ]}
        />

        {/* Inspect Single Document Modal */}
        <Modal
          title="文档详情 (JSON)"
          open={Boolean(inspectDoc)}
          onCancel={() => setInspectDoc(null)}
          footer={[
            <Button
              key="copy"
              icon={<CopyOutlined />}
              onClick={() => {
                if (inspectDoc) {
                  void navigator.clipboard?.writeText(JSON.stringify(inspectDoc, null, 2));
                  message.success('已复制文档 JSON');
                }
              }}
            >
              复制
            </Button>,
            <Button key="close" type="primary" onClick={() => setInspectDoc(null)}>
              关闭
            </Button>
          ]}
          width={680}
        >
          <div style={{ height: 360, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
            <CodeMirrorEditor
              value={inspectDoc ? JSON.stringify(inspectDoc, null, 2) : ''}
              language="json"
              readOnly
            />
          </div>
        </Modal>

        {/* Insert / Edit Document Modal */}
        <Modal
          title={docModalMode === 'insert' ? `新建文档 (${activeCollection})` : `编辑文档 (${activeCollection})`}
          open={docModalOpen}
          onCancel={() => setDocModalOpen(false)}
          onOk={() => void handleSaveDocModal()}
          confirmLoading={savingDoc}
          okText="确认写入"
          cancelText="取消"
          width={680}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <Alert
              type="info"
              showIcon
              message={
                docModalMode === 'insert'
                  ? '输入要插入的 JSON 文档内容，支持单引号或无引号键。'
                  : '修改除 _id 外的字段，将通过 $set 更新到目标文档。'
              }
            />
            <div style={{ height: 320, border: `1px solid ${c.borderSubtle}`, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
              <CodeMirrorEditor value={docDraftJson} language="json" onChange={setDocDraftJson} />
            </div>
          </Space>
        </Modal>

        {/* Create Index Modal */}
        <Modal
          title={`新建索引 (${activeCollection})`}
          open={createIdxOpen}
          onCancel={() => setCreateIdxOpen(false)}
          onOk={() => void handleCreateIndex()}
          okText={canDirectWrite ? '创建索引' : '生成变更工单'}
          cancelText="取消"
          width={520}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={10}>
            <Input
              addonBefore="索引名称"
              placeholder="留空则按字段自动生成"
              value={newIdxName}
              onChange={(e) => setNewIdxName(e.target.value)}
            />
            <Space>
              <span>唯一索引 (unique):</span>
              <Switch checked={newIdxUnique} onChange={setNewIdxUnique} />
            </Space>
            <div style={{ height: 150, border: `1px solid ${c.borderSubtle}`, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
              <CodeMirrorEditor value={newIdxKeys} language="json" onChange={setNewIdxKeys} />
            </div>
          </Space>
        </Modal>
      </div>
    </ProdWatermarkGuard>
  );
};
