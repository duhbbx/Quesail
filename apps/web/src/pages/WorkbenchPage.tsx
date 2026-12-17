import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { useLocation, useNavigate } from 'react-router-dom';
import { Button, Dropdown, Space, Tabs } from 'antd';
import type { MenuProps } from 'antd';
import {
  AppstoreOutlined,
  BookOutlined,
  BranchesOutlined,
  CloudServerOutlined,
  CloudSyncOutlined,
  ClusterOutlined,
  CodeOutlined,
  DatabaseOutlined,
  DeploymentUnitOutlined,
  DiffOutlined,
  ExperimentOutlined,
  FileSearchOutlined,
  FileTextOutlined,
  LineChartOutlined,
  PlusOutlined,
  RadarChartOutlined,
  RobotOutlined,
  SearchOutlined,
  SwapOutlined,
  TableOutlined,
  ThunderboltOutlined,
  ToolOutlined,
  UnorderedListOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import type { AssetItem, CatalogNode, CatalogNodeKind, SymbolInfoResponse } from '../types/api';
import { resolvePreferredDatabase } from '../utils/assetScope';
import { resolveEngineFamily } from '../utils/engineProfiles';
import { ProdWatermarkGuard } from '../components/ProdWatermarkGuard';
import { SplitPane } from '../components/workbench/SplitPane';
import { CatalogTreePane, type CatalogTreeActions } from '../components/workbench/CatalogTreePane';
import { QueryTabView } from '../components/workbench/QueryTabView';
import { TableDataTabView } from '../components/workbench/TableDataTabView';
import { TableDesignTabView } from '../components/workbench/TableDesignTabView';
import { ObjectSourceTabView } from '../components/workbench/ObjectSourceTabView';
import { ObjectsListTabView } from '../components/workbench/ObjectsListTabView';
import { SshOpsTabView } from '../components/workbench/SshOpsTabView';
import { QueryLibraryTabView } from '../components/workbench/QueryLibraryTabView';
import { ErDiagramTabView } from '../components/workbench/ErDiagramTabView';
import { SchemaCompareTabView } from '../components/workbench/SchemaCompareTabView';
import { DataGeneratorTabView } from '../components/workbench/DataGeneratorTabView';
import { DataCompareTabView } from '../components/workbench/DataCompareTabView';
import { ObjectSearchTabView } from '../components/workbench/ObjectSearchTabView';
import { RedisBrowserTabView } from '../components/workbench/RedisBrowserTabView';
import { InfraBrowserTabView } from '../components/workbench/InfraBrowserTabView';
import { MigrationTabView } from '../components/workbench/MigrationTabView';
import { DataTasksTabView } from '../components/workbench/DataTasksTabView';
import { NoSqlMqBrowserTabView } from '../components/workbench/NoSqlMqBrowserTabView';
import { MongoWorkbenchTabView } from '../components/workbench/MongoWorkbenchTabView';
import { EsWorkbenchTabView } from '../components/workbench/EsWorkbenchTabView';
import { MqWorkbenchTabView } from '../components/workbench/MqWorkbenchTabView';
import { ConfigWorkbenchTabView } from '../components/workbench/ConfigWorkbenchTabView';
import { GraphWorkbenchTabView } from '../components/workbench/GraphWorkbenchTabView';
import { TimeSeriesWorkbenchTabView } from '../components/workbench/TimeSeriesWorkbenchTabView';
import { AiAssistantDrawer } from '../components/workbench/AiAssistantDrawer';
import { SqlHistoryDrawer } from '../components/workbench/SqlHistoryDrawer';
import { CommandPaletteModal } from '../components/workbench/CommandPaletteModal';
import type { WorkspaceTab, WorkspaceTabKind } from '../components/workbench/workbenchTypes';

export type WorkbenchToolId =
  | 'query_library'
  | 'er_diagram'
  | 'schema_compare'
  | 'data_generator'
  | 'data_compare'
  | 'object_search'
  | 'redis_browser'
  | 'infra_browser'
  | 'migration'
  | 'data_tasks'
  | 'nosql_mq'
  | 'mongo_workbench'
  | 'es_workbench'
  | 'mq_workbench'
  | 'config_workbench'
  | 'graph_workbench'
  | 'timeseries_workbench';

const DRAFT_STORAGE_KEY = 'quesail_workbench_tabs_v1';
const META_CACHE_STORAGE_KEY = 'quesail_meta_cache_v1';
const META_CACHE_TTL_MS = 5 * 60 * 1000;
const EMPTY_SCHEMA_MAP: Record<string, string[]> = {};

type ScopedSchemaMap = Record<string, Record<string, string[]>>;
type ScopedMetaStatus = Record<string, { ready: boolean; objectCount: number; loading: boolean; failed?: boolean }>;

function makeScopeKey(assetId?: string, database?: string): string {
  return `${assetId || ''}::${database || ''}`;
}

function isSqlMetadataAsset(asset?: AssetItem | null): boolean {
  if (!asset || asset.assetKind !== 'database') return false;
  return resolveEngineFamily(asset.driverKey, asset.assetKind) === 'sql';
}

function loadStoredMetaCache(): { schemas: ScopedSchemaMap; status: ScopedMetaStatus } {
  const schemas: ScopedSchemaMap = {};
  const status: ScopedMetaStatus = {};
  try {
    const raw = sessionStorage.getItem(META_CACHE_STORAGE_KEY);
    if (!raw) return { schemas, status };
    const parsed = JSON.parse(raw) as Record<
      string,
      { savedAt?: number; objectCount?: number; tables?: Record<string, string[]> }
    >;
    const now = Date.now();
    for (const [k, entry] of Object.entries(parsed)) {
      if (entry && typeof entry.savedAt === 'number' && now - entry.savedAt < META_CACHE_TTL_MS && entry.tables) {
        schemas[k] = entry.tables;
        status[k] = {
          ready: true,
          objectCount: Number(entry.objectCount || Object.keys(entry.tables).length),
          loading: false
        };
      }
    }
  } catch {
    // ignore corrupt session cache
  }
  return { schemas, status };
}

function persistMetaCacheEntry(scopeKey: string, tables: Record<string, string[]>, objectCount: number): void {
  try {
    const raw = sessionStorage.getItem(META_CACHE_STORAGE_KEY);
    const parsed = raw ? (JSON.parse(raw) as Record<string, unknown>) : {};
    const next: Record<string, unknown> = {
      ...parsed,
      [scopeKey]: { savedAt: Date.now(), objectCount, tables }
    };
    const keys = Object.keys(next);
    if (keys.length > 24) {
      keys.slice(0, keys.length - 24).forEach((oldKey) => {
        delete next[oldKey];
      });
    }
    sessionStorage.setItem(META_CACHE_STORAGE_KEY, JSON.stringify(next));
  } catch {
    // ignore quota errors
  }
}

const DEFAULT_SQL =
  "-- Quesail Web SQL Workbench\nSELECT id, order_no, customer_phone, email, status, amount_cents, meta_json, body_xml, ext_yaml, raw_payload\nFROM public.orders\nORDER BY id DESC\nLIMIT 100;";

function loadInitialTabs(defaultAssetId: string): WorkspaceTab[] {
  try {
    const raw = localStorage.getItem(DRAFT_STORAGE_KEY);
    if (raw) {
      const parsed = JSON.parse(raw) as Array<Partial<WorkspaceTab>>;
      if (Array.isArray(parsed) && parsed.length > 0) {
        return parsed.map((item, idx) => ({
          key: item.key || `tab-${idx + 1}`,
          kind: 'query',
          title: item.title || `查询 ${idx + 1}`,
          assetId: item.assetId || defaultAssetId,
          database: item.database,
          sql: typeof item.sql === 'string' ? item.sql : DEFAULT_SQL
        }));
      }
    }
  } catch {
    // ignore corrupt drafts
  }
  return [
    {
      key: 'tab-1',
      kind: 'query',
      title: '查询 1',
      assetId: defaultAssetId,
      sql: DEFAULT_SQL
    }
  ];
}

function tabIcon(kind: WorkspaceTabKind): React.ReactNode {
  switch (kind) {
    case 'table_data':
      return <TableOutlined />;
    case 'table_design':
      return <ToolOutlined />;
    case 'object_source':
      return <FileTextOutlined />;
    case 'objects_list':
      return <UnorderedListOutlined />;
    case 'ssh_ops':
      return <CloudServerOutlined />;
    case 'query_library':
      return <BookOutlined />;
    case 'er_diagram':
      return <DeploymentUnitOutlined />;
    case 'schema_compare':
      return <DiffOutlined />;
    case 'data_generator':
      return <ExperimentOutlined />;
    case 'data_compare':
      return <SwapOutlined />;
    case 'object_search':
      return <SearchOutlined />;
    case 'redis_browser':
      return <ThunderboltOutlined />;
    case 'infra_browser':
      return <RadarChartOutlined />;
    case 'migration':
      return <CloudSyncOutlined />;
    case 'data_tasks':
      return <BranchesOutlined />;
    case 'nosql_mq':
      return <ClusterOutlined />;
    case 'mongo_workbench':
      return <DatabaseOutlined />;
    case 'es_workbench':
      return <FileSearchOutlined />;
    case 'mq_workbench':
      return <ClusterOutlined />;
    case 'config_workbench':
      return <RadarChartOutlined />;
    case 'graph_workbench':
      return <DeploymentUnitOutlined />;
    case 'timeseries_workbench':
      return <LineChartOutlined />;
    default:
      return <CodeOutlined />;
  }
}

export const WorkbenchPage: React.FC = () => {
  const navigate = useNavigate();
  const location = useLocation();
  const { assets, projects, activeAssetId, setActiveAssetId, openTicketModal } = useApp();

  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);
  const sshAssets = useMemo(() => assets.filter((a) => a.assetKind === 'ssh'), [assets]);
  const selectedAsset = useMemo(
    () => dbAssets.find((a) => a.id === activeAssetId) || dbAssets[0] || null,
    [dbAssets, activeAssetId]
  );

  const [selectedDb, setSelectedDb] = useState<string | undefined>(selectedAsset?.dbName);
  const initialMetaRef = useRef<{ schemas: ScopedSchemaMap; status: ScopedMetaStatus } | null>(null);
  if (!initialMetaRef.current) {
    initialMetaRef.current = loadStoredMetaCache();
  }
  const [schemaMapByScope, setSchemaMapByScope] = useState<ScopedSchemaMap>(initialMetaRef.current.schemas);
  const [metadataStatusByScope, setMetadataStatusByScope] = useState<ScopedMetaStatus>(initialMetaRef.current.status);
  const warmAttemptRef = useRef<Record<string, number>>({});
  const [catalogObjects, setCatalogObjects] = useState<CatalogNode[]>([]);

  const [tabs, setTabs] = useState<WorkspaceTab[]>(() => loadInitialTabs(selectedAsset?.id || ''));
  const [activeTabKey, setActiveTabKey] = useState<string>(() => tabs[0]?.key || 'tab-1');

  const [historyOpen, setHistoryOpen] = useState(false);
  const [paletteOpen, setPaletteOpen] = useState(false);
  const [aiOpen, setAiOpen] = useState(false);

  const activeTab = useMemo(
    () => tabs.find((x) => x.key === activeTabKey) || tabs[0],
    [tabs, activeTabKey]
  );

  const activeScopeKey = useMemo(
    () => makeScopeKey(selectedAsset?.id, activeTab?.database || selectedDb || selectedAsset?.dbName),
    [selectedAsset, activeTab?.database, selectedDb]
  );

  const schemaSummary = useMemo(() => {
    const activeMap = schemaMapByScope[activeScopeKey] ?? EMPTY_SCHEMA_MAP;
    const entries = Object.entries(activeMap).slice(0, 30);
    if (entries.length === 0) return '';
    return entries.map(([tbl, cols]) => `${tbl}(${cols.slice(0, 12).join(', ')})`).join('\n');
  }, [schemaMapByScope, activeScopeKey]);

  const warmScopeMetadata = useCallback(
    async (assetId: string, database?: string, forceRefresh = false) => {
      const targetAsset = assets.find((a) => a.id === assetId);
      if (!isSqlMetadataAsset(targetAsset)) return;
      const dbName = database || targetAsset?.dbName || '';
      const scopeKey = makeScopeKey(assetId, dbName);
      if (!forceRefresh) {
        const lastAttempt = warmAttemptRef.current[scopeKey] || 0;
        if (metadataStatusByScope[scopeKey]?.ready && schemaMapByScope[scopeKey]) return;
        if (metadataStatusByScope[scopeKey]?.failed) return;
        if (Date.now() - lastAttempt < 30000) return;
      }
      warmAttemptRef.current[scopeKey] = Date.now();
      setMetadataStatusByScope((prev) => ({
        ...prev,
        [scopeKey]: {
          ready: prev[scopeKey]?.ready ?? false,
          objectCount: prev[scopeKey]?.objectCount ?? 0,
          loading: true,
          failed: false
        }
      }));
      try {
        const res = await api.warmMetadata(assetId, { database: dbName, forceRefresh });
        const tables = res.tables || {};
        const count = Number(res.objectCount || Object.keys(tables).length);
        setSchemaMapByScope((prev) => ({
          ...prev,
          [scopeKey]: { ...(forceRefresh ? {} : prev[scopeKey] || {}), ...tables }
        }));
        setMetadataStatusByScope((prev) => ({
          ...prev,
          [scopeKey]: { ready: Boolean(res.ready), objectCount: count, loading: false, failed: false }
        }));
        persistMetaCacheEntry(scopeKey, tables, count);
      } catch {
        setMetadataStatusByScope((prev) => ({
          ...prev,
          [scopeKey]: {
            ready: prev[scopeKey]?.ready ?? false,
            objectCount: prev[scopeKey]?.objectCount ?? 0,
            loading: false,
            failed: true
          }
        }));
      }
    },
    [assets, metadataStatusByScope, schemaMapByScope]
  );

  const handleCatalogSchemaChange = useCallback(
    (assetId: string, database: string, map: Record<string, string[]>) => {
      const scopeKey = makeScopeKey(assetId, database);
      const count = Object.keys(map).length;
      setSchemaMapByScope((prev) => {
        const merged = { ...(prev[scopeKey] || {}), ...map };
        persistMetaCacheEntry(scopeKey, merged, count);
        return { ...prev, [scopeKey]: merged };
      });
      setMetadataStatusByScope((prev) => ({
        ...prev,
        [scopeKey]: {
          ready: true,
          objectCount: Math.max(prev[scopeKey]?.objectCount || 0, count),
          loading: false
        }
      }));
    },
    []
  );

  // Sync default database & auto-warm metadata when active asset changes
  useEffect(() => {
    if (selectedAsset) {
      const preferredDb = resolvePreferredDatabase(selectedAsset);
      setSelectedDb(preferredDb);
      if (isSqlMetadataAsset(selectedAsset)) {
        void warmScopeMetadata(selectedAsset.id, preferredDb, false);
      }
    }
  }, [selectedAsset, warmScopeMetadata]);

  // Persist query tab drafts cleanly
  useEffect(() => {
    const queryDrafts = tabs
      .filter((tb) => tb.kind === 'query')
      .map(({ key, title, assetId, database, sql }) => ({ key, title, assetId, database, sql }));
    if (queryDrafts.length > 0) {
      localStorage.setItem(DRAFT_STORAGE_KEY, JSON.stringify(queryDrafts));
    }
  }, [tabs]);

  // Global Cmd+K / Ctrl+K shortcut for Command Palette
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === 'k') {
        e.preventDefault();
        setPaletteOpen((prev) => !prev);
      }
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, []);

  const openOrFocusTab = useCallback((nextTab: WorkspaceTab) => {
    setTabs((prev) => {
      const existing = prev.find((tb) => tb.key === nextTab.key);
      if (existing) {
        return prev.map((tb) =>
          tb.key === nextTab.key
            ? {
                ...tb,
                ...(nextTab.initialWhereClause !== undefined ? { initialWhereClause: nextTab.initialWhereClause } : {}),
                ...(nextTab.database !== undefined ? { database: nextTab.database } : {}),
                ...(nextTab.collection !== undefined ? { collection: nextTab.collection } : {}),
                ...(nextTab.initialSection !== undefined ? { initialSection: nextTab.initialSection } : {})
              }
            : tb
        );
      }
      return [...prev, nextTab];
    });
    setActiveTabKey(nextTab.key);
  }, []);

  const handleOpenMongoWorkbench = useCallback(
    (
      mongoAsset?: AssetItem,
      database?: string,
      collection?: string,
      section?: 'documents' | 'aggregation' | 'indexes' | 'command'
    ) => {
      const mongoCandidates = assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'mongo');
      const target =
        mongoAsset ||
        mongoCandidates.find((a) => a.id === activeAssetId) ||
        mongoCandidates[0];
      if (target) {
        const resolvedDb = resolvePreferredDatabase(target, database);
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `mongo:${target.id}`,
          kind: 'mongo_workbench',
          title: `${target.assetName} [MongoDB]`,
          assetId: target.id,
          database: resolvedDb,
          collection,
          initialSection: section || 'documents'
        });
      } else {
        openOrFocusTab({
          key: 'mongo:default',
          kind: 'mongo_workbench',
          title: 'MongoDB 工作台',
          assetId: '',
          database,
          collection,
          initialSection: section || 'documents'
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenSshOps = useCallback(
    (sshAsset?: AssetItem, sshAssetId?: string) => {
      const target =
        sshAsset ||
        (sshAssetId ? sshAssets.find((a) => a.id === sshAssetId) : null) ||
        sshAssets.find((a) => a.id === activeAssetId) ||
        sshAssets[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `ssh:${target.id}`,
          kind: 'ssh_ops',
          title: `${target.assetName} [SSH]`,
          assetId: target.id
        });
      } else {
        openOrFocusTab({
          key: 'ssh:default',
          kind: 'ssh_ops',
          title: 'SSH 运维',
          assetId: ''
        });
      }
    },
    [sshAssets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenRedis = useCallback(
    (redisAsset?: AssetItem, redisAssetId?: string) => {
      const redisCandidates = assets.filter((a) => (a.driverKey || '').toLowerCase().includes('redis'));
      const target =
        redisAsset ||
        (redisAssetId ? redisCandidates.find((a) => a.id === redisAssetId) : null) ||
        redisCandidates.find((a) => a.id === activeAssetId) ||
        redisCandidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `redis:${target.id}`,
          kind: 'redis_browser',
          title: `${target.assetName} [Redis]`,
          assetId: target.id
        });
      } else {
        openOrFocusTab({
          key: 'redis:default',
          kind: 'redis_browser',
          title: 'Redis 浏览器',
          assetId: ''
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenInfra = useCallback(
    (infraAsset?: AssetItem, infraAssetId?: string) => {
      const isInfra = (a: AssetItem) => {
        const k = (a.driverKey || '').toLowerCase();
        return (
          k.includes('elastic') ||
          k.includes('opensearch') ||
          k.includes('nacos') ||
          k.includes('consul') ||
          k.includes('influx') ||
          k.includes('mqtt')
        );
      };
      const infraCandidates = assets.filter(isInfra);
      const target =
        infraAsset ||
        (infraAssetId ? infraCandidates.find((a) => a.id === infraAssetId) : null) ||
        infraCandidates.find((a) => a.id === activeAssetId) ||
        infraCandidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `infra:${target.id}`,
          kind: 'infra_browser',
          title: `${target.assetName} [基础设施]`,
          assetId: target.id
        });
      } else {
        openOrFocusTab({
          key: 'infra:default',
          kind: 'infra_browser',
          title: '基础设施面板',
          assetId: ''
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenNoSqlMq = useCallback(
    (nosqlAsset?: AssetItem, nosqlAssetId?: string) => {
      const isNoSql = (a: AssetItem) => {
        const k = (a.driverKey || '').toLowerCase();
        return (
          k.includes('mongo') ||
          k.includes('kafka') ||
          k.includes('zookeeper') ||
          k === 'zk' ||
          k.includes('clickhouse') ||
          k === 'ch'
        );
      };
      const candidates = assets.filter(isNoSql);
      const target =
        nosqlAsset ||
        (nosqlAssetId ? candidates.find((a) => a.id === nosqlAssetId) : null) ||
        candidates.find((a) => a.id === activeAssetId) ||
        candidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `nosql:${target.id}`,
          kind: 'nosql_mq',
          title: `${target.assetName} [NoSQL/MQ]`,
          assetId: target.id
        });
      } else {
        openOrFocusTab({
          key: 'nosql:default',
          kind: 'nosql_mq',
          title: 'NoSQL / MQ 浏览器',
          assetId: ''
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenEsWorkbench = useCallback(
    (esAsset?: AssetItem) => {
      const candidates = assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'search');
      const target = esAsset || candidates.find((a) => a.id === activeAssetId) || candidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `es:${target.id}`,
          kind: 'es_workbench',
          title: `${target.assetName} [ES]`,
          assetId: target.id
        });
      } else {
        openOrFocusTab({
          key: 'es:default',
          kind: 'es_workbench',
          title: 'ES 检索控制台',
          assetId: ''
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenMqWorkbench = useCallback(
    (mqAsset?: AssetItem) => {
      const candidates = assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'mq');
      const target = mqAsset || candidates.find((a) => a.id === activeAssetId) || candidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `mq:${target.id}`,
          kind: 'mq_workbench',
          title: `${target.assetName} [MQ]`,
          assetId: target.id
        });
      } else {
        openOrFocusTab({
          key: 'mq:default',
          kind: 'mq_workbench',
          title: 'MQ 控制台',
          assetId: ''
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenConfigWorkbench = useCallback(
    (cfgAsset?: AssetItem) => {
      const candidates = assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'config');
      const target = cfgAsset || candidates.find((a) => a.id === activeAssetId) || candidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `config:${target.id}`,
          kind: 'config_workbench',
          title: `${target.assetName} [配置]`,
          assetId: target.id
        });
      } else {
        openOrFocusTab({
          key: 'config:default',
          kind: 'config_workbench',
          title: '配置与注册中心',
          assetId: ''
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenGraphWorkbench = useCallback(
    (graphAsset?: AssetItem, database?: string) => {
      const candidates = assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'graph');
      const target = graphAsset || candidates.find((a) => a.id === activeAssetId) || candidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `graph:${target.id}`,
          kind: 'graph_workbench',
          title: `${target.assetName} [图谱]`,
          assetId: target.id,
          database: database || target.dbName
        });
      } else {
        openOrFocusTab({
          key: 'graph:default',
          kind: 'graph_workbench',
          title: '图数据库工作台',
          assetId: '',
          database
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenTimeSeriesWorkbench = useCallback(
    (tsAsset?: AssetItem, database?: string) => {
      const candidates = assets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'timeseries');
      const target = tsAsset || candidates.find((a) => a.id === activeAssetId) || candidates[0];
      if (target) {
        setActiveAssetId(target.id);
        openOrFocusTab({
          key: `ts:${target.id}`,
          kind: 'timeseries_workbench',
          title: `${target.assetName} [时序]`,
          assetId: target.id,
          database: database || target.dbName
        });
      } else {
        openOrFocusTab({
          key: 'ts:default',
          kind: 'timeseries_workbench',
          title: '时序监控台',
          assetId: '',
          database
        });
      }
    },
    [assets, activeAssetId, openOrFocusTab, setActiveAssetId]
  );

  const handleOpenEngineWorkbench = useCallback(
    (targetAsset?: AssetItem | null, database?: string) => {
      const resolved = targetAsset || selectedAsset;
      if (!resolved) return;
      const fam = resolveEngineFamily(resolved.driverKey, resolved.assetKind);
      if (fam === 'mongo') {
        handleOpenMongoWorkbench(resolved, database);
        return;
      }
      if (fam === 'redis') {
        handleOpenRedis(resolved);
        return;
      }
      if (fam === 'search') {
        handleOpenEsWorkbench(resolved);
        return;
      }
      if (fam === 'mq') {
        handleOpenMqWorkbench(resolved);
        return;
      }
      if (fam === 'config') {
        handleOpenConfigWorkbench(resolved);
        return;
      }
      if (fam === 'graph') {
        handleOpenGraphWorkbench(resolved, database);
        return;
      }
      if (fam === 'timeseries') {
        handleOpenTimeSeriesWorkbench(resolved, database);
        return;
      }
      if (fam === 'ssh') {
        handleOpenSshOps(resolved);
      }
    },
    [
      selectedAsset,
      handleOpenMongoWorkbench,
      handleOpenRedis,
      handleOpenEsWorkbench,
      handleOpenMqWorkbench,
      handleOpenConfigWorkbench,
      handleOpenGraphWorkbench,
      handleOpenTimeSeriesWorkbench,
      handleOpenSshOps
    ]
  );

  const handleNewQuery = useCallback(
    (initialSql?: string, title?: string, targetAssetId?: string, targetDatabase?: string) => {
      const resolvedAsset =
        (targetAssetId ? assets.find((a) => a.id === targetAssetId) : null) || selectedAsset;
      if (initialSql === undefined && resolvedAsset) {
        const fam = resolveEngineFamily(resolvedAsset.driverKey, resolvedAsset.assetKind);
        if (fam !== 'sql') {
          handleOpenEngineWorkbench(resolvedAsset, targetDatabase);
          return;
        }
      }
      const nextKey = `query-${Date.now()}-${Math.random().toString(36).slice(2, 5)}`;
      setTabs((prev) => {
        const queryCount = prev.filter((tb) => tb.kind === 'query').length + 1;
        const newTab: WorkspaceTab = {
          key: nextKey,
          kind: 'query',
          title: title || `查询 ${queryCount}`,
          assetId: resolvedAsset?.id || '',
          database:
            targetDatabase ||
            resolvePreferredDatabase(
              resolvedAsset,
              resolvedAsset?.id === selectedAsset?.id ? selectedDb : undefined
            ),
          sql: initialSql ?? '-- Quesail Web SQL 查询工作台\nSELECT 1;\n\n'
        };
        return [...prev, newTab];
      });
      setActiveTabKey(nextKey);
    },
    [assets, selectedAsset, selectedDb, handleOpenEngineWorkbench]
  );

  const handleOpenTool = useCallback(
    (tool: WorkbenchToolId) => {
      if (tool === 'mongo_workbench') {
        handleOpenMongoWorkbench();
        return;
      }
      if (tool === 'redis_browser') {
        handleOpenRedis();
        return;
      }
      if (tool === 'infra_browser') {
        handleOpenInfra();
        return;
      }
      if (tool === 'nosql_mq') {
        handleOpenNoSqlMq();
        return;
      }
      if (tool === 'es_workbench') {
        handleOpenEsWorkbench();
        return;
      }
      if (tool === 'mq_workbench') {
        handleOpenMqWorkbench();
        return;
      }
      if (tool === 'config_workbench') {
        handleOpenConfigWorkbench();
        return;
      }
      if (tool === 'graph_workbench') {
        handleOpenGraphWorkbench();
        return;
      }
      if (tool === 'timeseries_workbench') {
        handleOpenTimeSeriesWorkbench();
        return;
      }
      const meta: Record<
        Exclude<
          WorkbenchToolId,
          | 'mongo_workbench'
          | 'redis_browser'
          | 'infra_browser'
          | 'nosql_mq'
          | 'es_workbench'
          | 'mq_workbench'
          | 'config_workbench'
          | 'graph_workbench'
          | 'timeseries_workbench'
        >,
        { key: string; title: string }
      > = {
        query_library: { key: 'tool:query_library', title: '查询库' },
        er_diagram: { key: `tool:er_diagram:${selectedAsset?.id || 'default'}`, title: `${selectedAsset?.assetName || ''} ER 模型` },
        schema_compare: { key: 'tool:schema_compare', title: '结构对比' },
        data_generator: { key: 'tool:data_generator', title: '数据生成' },
        data_compare: { key: 'tool:data_compare', title: '数据对比' },
        object_search: { key: 'tool:object_search', title: '对象搜索' },
        migration: { key: 'tool:migration', title: '跨库迁移' },
        data_tasks: { key: 'tool:data_tasks', title: '数据任务与血缘' }
      };
      openOrFocusTab({
        key: meta[tool].key,
        kind: tool,
        title: meta[tool].title.trim(),
        assetId: selectedAsset?.id || '',
        database: selectedDb
      });
    },
    [
      selectedAsset,
      selectedDb,
      openOrFocusTab,
      handleOpenMongoWorkbench,
      handleOpenRedis,
      handleOpenInfra,
      handleOpenNoSqlMq,
      handleOpenEsWorkbench,
      handleOpenMqWorkbench,
      handleOpenConfigWorkbench,
      handleOpenGraphWorkbench,
      handleOpenTimeSeriesWorkbench
    ]
  );

  // Listen for Top QuickEntryBar & Bottom StatusBar events
  useEffect(() => {
    const onNewQueryEvent = () => {
      handleNewQuery();
    };
    const onOpenPaletteEvent = () => {
      setPaletteOpen(true);
    };
    const onOpenAiEvent = () => {
      setAiOpen(true);
    };
    const onOpenSshOpsEvent = (ev: Event) => {
      const customEv = ev as CustomEvent<{ assetId?: string } | undefined>;
      handleOpenSshOps(undefined, customEv.detail?.assetId);
    };
    const onOpenToolEvent = (ev: Event) => {
      const customEv = ev as CustomEvent<{
        tool?: WorkbenchToolId;
      }>;
      if (customEv.detail?.tool) {
        handleOpenTool(customEv.detail.tool);
      }
    };
    window.addEventListener('quesail:new-query', onNewQueryEvent);
    window.addEventListener('quesail:open-palette', onOpenPaletteEvent);
    window.addEventListener('quesail:open-ai', onOpenAiEvent);
    window.addEventListener('quesail:open-ssh-ops', onOpenSshOpsEvent);
    window.addEventListener('quesail:open-tool', onOpenToolEvent);
    return () => {
      window.removeEventListener('quesail:new-query', onNewQueryEvent);
      window.removeEventListener('quesail:open-palette', onOpenPaletteEvent);
      window.removeEventListener('quesail:open-ai', onOpenAiEvent);
      window.removeEventListener('quesail:open-ssh-ops', onOpenSshOpsEvent);
      window.removeEventListener('quesail:open-tool', onOpenToolEvent);
    };
  }, [handleNewQuery, handleOpenSshOps, handleOpenTool]);

  // Handle cross-route triggers (e.g., clicking "新建查询" / "SSH 运维" / 工具 / AI / "⌘K" from another page)
  useEffect(() => {
    const state = location.state as {
      newQuery?: boolean;
      openPalette?: boolean;
      openAi?: boolean;
      openSshOps?: boolean;
      sshAssetId?: string;
      openTool?: WorkbenchToolId;
    } | null;
    if (state?.newQuery) {
      handleNewQuery();
      navigate('.', { replace: true, state: null });
    } else if (state?.openPalette) {
      setPaletteOpen(true);
      navigate('.', { replace: true, state: null });
    } else if (state?.openAi) {
      setAiOpen(true);
      navigate('.', { replace: true, state: null });
    } else if (state?.openSshOps) {
      handleOpenSshOps(undefined, state.sshAssetId);
      navigate('.', { replace: true, state: null });
    } else if (state?.openTool) {
      handleOpenTool(state.openTool);
      navigate('.', { replace: true, state: null });
    }
  }, [location.state, handleNewQuery, handleOpenSshOps, handleOpenTool, navigate]);

  const treeActions = useMemo<CatalogTreeActions>(
    () => ({
      onOpenTableData: (node, assetOverride) => {
        const targetAsset = assetOverride || selectedAsset;
        if (!targetAsset) return;
        const sc = node.schema || 'public';
        const tbl = node.table || node.name;
        const db = node.database || (targetAsset.id === selectedAsset?.id ? selectedDb : targetAsset.dbName);
        openOrFocusTab({
          key: `data:${targetAsset.id}:${db || ''}:${sc}.${tbl}`,
          kind: 'table_data',
          title: `${sc}.${tbl} [数据]`,
          assetId: targetAsset.id,
          database: db,
          schema: sc,
          table: tbl,
          node
        });
      },
      onOpenTableDesign: (node, assetOverride) => {
        const targetAsset = assetOverride || selectedAsset;
        if (!targetAsset) return;
        const sc = node.schema || 'public';
        const tbl = node.table || node.name;
        const db = node.database || (targetAsset.id === selectedAsset?.id ? selectedDb : targetAsset.dbName);
        openOrFocusTab({
          key: `design:${targetAsset.id}:${db || ''}:${sc}.${tbl}`,
          kind: 'table_design',
          title: `${sc}.${tbl} [结构]`,
          assetId: targetAsset.id,
          database: db,
          schema: sc,
          table: tbl,
          node
        });
      },
      onOpenObjectSource: (node, assetOverride) => {
        const targetAsset = assetOverride || selectedAsset;
        if (!targetAsset) return;
        const sc = node.schema || 'public';
        const name = node.table || node.name;
        const db = node.database || (targetAsset.id === selectedAsset?.id ? selectedDb : targetAsset.dbName);
        openOrFocusTab({
          key: `source:${targetAsset.id}:${db || ''}:${node.kind}:${sc}.${name}`,
          kind: 'object_source',
          title: `${name} [源码]`,
          assetId: targetAsset.id,
          database: db,
          schema: sc,
          objectName: name,
          objectKind: node.kind,
          node
        });
      },
      onOpenObjectsList: (node, objects, assetOverride) => {
        const targetAsset = assetOverride || selectedAsset;
        if (!targetAsset) return;
        const db = node.database || (targetAsset.id === selectedAsset?.id ? selectedDb : targetAsset.dbName);
        const label = node.schema ? `${node.schema} · ${node.name}` : node.name;
        openOrFocusTab({
          key: `list:${targetAsset.id}:${node.id}`,
          kind: 'objects_list',
          title: `${label} [对象]`,
          assetId: targetAsset.id,
          database: db,
          schema: node.schema,
          folderKind: node.folderKind,
          node,
          objects
        });
      },
      onNewQuery: (sql, title, assetId, database) => handleNewQuery(sql, title, assetId, database),
      onGenerateSelect: (node, assetOverride) => {
        const targetAsset = assetOverride || selectedAsset;
        const isMongo =
          node.kind === 'mongoCollection' || (targetAsset?.driverKey || '').toLowerCase().includes('mongo');
        const fullName = node.schema ? `${node.schema}.${node.table || node.name}` : node.table || node.name;
        const stmt = isMongo
          ? JSON.stringify({ find: node.table || node.name, limit: 100 }, null, 2)
          : `SELECT *\nFROM ${fullName}\nLIMIT 100;`;
        const targetDb = node.database || assetOverride?.dbName;
        if (activeTab && activeTab.kind === 'query') {
          setTabs((prev) =>
            prev.map((tb) =>
              tb.key === activeTab.key
                ? {
                    ...tb,
                    assetId: assetOverride?.id || tb.assetId,
                    database: targetDb || tb.database,
                    sql: tb.sql?.trim() ? `${tb.sql.trimEnd()}\n\n${stmt}` : stmt
                  }
                : tb
            )
          );
          setActiveTabKey(activeTab.key);
        } else {
          handleNewQuery(
            stmt,
            isMongo ? `FIND ${node.name}` : `SELECT ${node.name}`,
            assetOverride?.id,
            targetDb
          );
        }
      },
      onSubmitTicket: (sql, title, assetId, database, schema) => {
        openTicketModal({
          sql,
          assetId: assetId || selectedAsset?.id,
          database: database || selectedDb || selectedAsset?.dbName,
          schema,
          kind: 'sql_change',
          title
        });
      },
      onOpenSshOps: (sshAsset: AssetItem) => {
        handleOpenSshOps(sshAsset);
      },
      onOpenRedis: (redisAsset: AssetItem) => {
        handleOpenRedis(redisAsset);
      },
      onOpenMongo: (mongoAsset, database, collection, section) => {
        handleOpenMongoWorkbench(mongoAsset, database, collection, section);
      },
      onOpenNoSql: (nosqlAsset: AssetItem) => {
        handleOpenNoSqlMq(nosqlAsset);
      },
      onOpenInfra: (infraAsset: AssetItem) => {
        handleOpenEngineWorkbench(infraAsset);
      },
      onOpenEs: (esAsset: AssetItem) => {
        handleOpenEsWorkbench(esAsset);
      },
      onOpenMq: (mqAsset: AssetItem) => {
        handleOpenMqWorkbench(mqAsset);
      },
      onOpenConfig: (cfgAsset: AssetItem) => {
        handleOpenConfigWorkbench(cfgAsset);
      },
      onOpenGraph: (graphAsset: AssetItem, database?: string) => {
        handleOpenGraphWorkbench(graphAsset, database);
      },
      onOpenTimeSeries: (tsAsset: AssetItem, database?: string) => {
        handleOpenTimeSeriesWorkbench(tsAsset, database);
      },
      onEditAsset: (targetAsset: AssetItem) => {
        navigate('/admin', {
          state: {
            tab: 'assets',
            editAssetId: targetAsset.id
          }
        });
      }
    }),
    [
      selectedAsset,
      selectedDb,
      openOrFocusTab,
      handleNewQuery,
      handleOpenSshOps,
      handleOpenRedis,
      handleOpenMongoWorkbench,
      handleOpenNoSqlMq,
      handleOpenEngineWorkbench,
      handleOpenEsWorkbench,
      handleOpenMqWorkbench,
      handleOpenConfigWorkbench,
      handleOpenGraphWorkbench,
      handleOpenTimeSeriesWorkbench,
      activeTab,
      navigate,
      openTicketModal,
      setActiveAssetId
    ]
  );

  const handleGotoSymbol = useCallback(
    (info: SymbolInfoResponse, targetAsset?: AssetItem | null, targetDb?: string) => {
      if (!targetAsset || !info.found) return;
      const k = (info.targetKind || info.kind || '').toLowerCase();
      const sc = info.schema || 'public';
      const objName = info.tableName || info.name;
      if (k === 'table') {
        treeActions.onOpenTableDesign(
          { id: `goto:${sc}.${objName}`, name: objName, kind: 'table', schema: sc, table: objName, database: targetDb },
          targetAsset
        );
        return;
      }
      const nodeKind = (
        k === 'materializedview'
          ? 'materialized_view'
          : ['view', 'materialized_view', 'function', 'procedure', 'package', 'trigger', 'sequence', 'event'].includes(k)
          ? k
          : 'function'
      ) as CatalogNodeKind;
      treeActions.onOpenObjectSource(
        {
          id: `goto:${nodeKind}:${sc}.${objName}`,
          name: objName,
          kind: nodeKind,
          schema: sc,
          table: info.tableName,
          database: targetDb
        },
        targetAsset
      );
    },
    [treeActions]
  );

  // Support cross-route "Open in Workbench" object definition jumps (e.g. from TicketsPage)
  useEffect(() => {
    const state = location.state as {
      gotoSymbol?: { assetId: string; database?: string; info: SymbolInfoResponse };
    } | null;
    const gs = state?.gotoSymbol;
    if (!gs?.assetId || !gs.info?.found) return;
    const targetAsset = dbAssets.find((a) => a.id === gs.assetId);
    if (!targetAsset) return;
    setActiveAssetId(targetAsset.id);
    handleGotoSymbol(gs.info, targetAsset, gs.database || targetAsset.dbName);
    navigate('.', { replace: true, state: null });
  }, [location.state, dbAssets, handleGotoSymbol, navigate, setActiveAssetId]);

  const insertHistorySql = (sqlText: string) => {
    if (activeTab && activeTab.kind === 'query') {
      setTabs((prev) =>
        prev.map((tb) =>
          tb.key === activeTab.key
            ? { ...tb, sql: tb.sql?.trim() ? `${tb.sql.trimEnd()}\n\n${sqlText}` : sqlText }
            : tb
        )
      );
    } else {
      handleNewQuery(sqlText);
    }
  };

  return (
    <ProdWatermarkGuard asset={selectedAsset}>
      <div style={{ display: 'flex', flexDirection: 'column', flex: 1, minHeight: 0, minWidth: 0, height: '100%' }}>
        <SplitPane
          direction="horizontal"
          storageKey="quesail_wb_main_split_v1"
          defaultRatio={0.21}
          minFirstPx={220}
          minSecondPx={460}
          first={
            <CatalogTreePane
              assets={assets}
              projects={projects}
              selectedAsset={assets.find((a) => a.id === activeAssetId) || selectedAsset}
              onSelectAsset={(id) => setActiveAssetId(id)}
              selectedDb={selectedDb}
              onSelectDb={setSelectedDb}
              actions={treeActions}
              onSchemaMapChange={handleCatalogSchemaChange}
              onCatalogObjectsChange={setCatalogObjects}
            />
          }
          second={
            <div style={{ flex: 1, display: 'flex', flexDirection: 'column', minWidth: 0, minHeight: 0, height: '100%' }}>
              <Tabs
                className="qs-workbench-tabs"
                type="editable-card"
                size="small"
                activeKey={activeTab?.key}
                onChange={setActiveTabKey}
                tabBarExtraContent={{
                  right: (
                    <Space size={4} style={{ paddingRight: 6 }}>
                      <Button
                        size="small"
                        type={aiOpen ? 'primary' : 'text'}
                        icon={<RobotOutlined />}
                        onClick={() => setAiOpen((v) => !v)}
                      >
                        AI 助手
                      </Button>
                      <Dropdown
                        trigger={['click']}
                        menu={{
                          items: [
                            {
                              key: 'query_library',
                              icon: <BookOutlined />,
                              label: '查询库',
                              onClick: () => handleOpenTool('query_library')
                            },
                            {
                              key: 'object_search',
                              icon: <SearchOutlined />,
                              label: '全局对象搜索',
                              onClick: () => handleOpenTool('object_search')
                            },
                            {
                              key: 'er_diagram',
                              icon: <DeploymentUnitOutlined />,
                              label: 'ER 模型图',
                              onClick: () => handleOpenTool('er_diagram')
                            },
                            {
                              key: 'schema_compare',
                              icon: <DiffOutlined />,
                              label: '结构对比与同步',
                              onClick: () => handleOpenTool('schema_compare')
                            },
                            {
                              key: 'data_compare',
                              icon: <SwapOutlined />,
                              label: '数据对比与同步',
                              onClick: () => handleOpenTool('data_compare')
                            },
                            {
                              key: 'migration',
                              icon: <CloudSyncOutlined />,
                              label: '跨库迁移 (SSE)',
                              onClick: () => handleOpenTool('migration')
                            },
                            {
                              key: 'data_tasks',
                              icon: <BranchesOutlined />,
                              label: '数据任务与血缘',
                              onClick: () => handleOpenTool('data_tasks')
                            },
                            {
                              key: 'data_generator',
                              icon: <ExperimentOutlined />,
                              label: '数据生成器',
                              onClick: () => handleOpenTool('data_generator')
                            },
                            { type: 'divider' },
                            {
                              key: 'mongo_workbench',
                              icon: <DatabaseOutlined />,
                              label: 'MongoDB 文档工作台',
                              onClick: () => handleOpenTool('mongo_workbench')
                            },
                            {
                              key: 'redis_browser',
                              icon: <ThunderboltOutlined />,
                              label: 'Redis 浏览器',
                              onClick: () => handleOpenTool('redis_browser')
                            },
                            {
                              key: 'es_workbench',
                              icon: <FileSearchOutlined />,
                              label: 'Elasticsearch 检索台',
                              onClick: () => handleOpenTool('es_workbench')
                            },
                            {
                              key: 'mq_workbench',
                              icon: <ClusterOutlined />,
                              label: '消息队列 (MQ) 控制台',
                              onClick: () => handleOpenTool('mq_workbench')
                            },
                            {
                              key: 'config_workbench',
                              icon: <RadarChartOutlined />,
                              label: '配置与注册中心',
                              onClick: () => handleOpenTool('config_workbench')
                            },
                            {
                              key: 'graph_workbench',
                              icon: <DeploymentUnitOutlined />,
                              label: '图数据库工作台',
                              onClick: () => handleOpenTool('graph_workbench')
                            },
                            {
                              key: 'timeseries_workbench',
                              icon: <LineChartOutlined />,
                              label: '时序监控台',
                              onClick: () => handleOpenTool('timeseries_workbench')
                            },
                            {
                              key: 'nosql_mq',
                              icon: <ClusterOutlined />,
                              label: '通用 NoSQL / MQ 浏览',
                              onClick: () => handleOpenTool('nosql_mq')
                            },
                            {
                              key: 'infra_browser',
                              icon: <RadarChartOutlined />,
                              label: '基础设施面板',
                              onClick: () => handleOpenTool('infra_browser')
                            },
                            {
                              key: 'ssh_ops',
                              icon: <CloudServerOutlined />,
                              label: 'SSH 运维终端',
                              onClick: () => handleOpenSshOps()
                            },
                            {
                              key: 'palette',
                              icon: <SearchOutlined />,
                              label: '命令面板 (⌘K)',
                              onClick: () => setPaletteOpen(true)
                            }
                          ] as MenuProps['items']
                        }}
                      >
                        <Button size="small" type="text" icon={<AppstoreOutlined />}>
                          工作台工具
                        </Button>
                      </Dropdown>
                    </Space>
                  )
                }}
                onEdit={(targetKey, action) => {
                  if (action === 'add') {
                    handleNewQuery();
                  } else if (action === 'remove' && tabs.length > 1) {
                    const idx = tabs.findIndex((tb) => tb.key === targetKey);
                    const next = tabs.filter((tb) => tb.key !== targetKey);
                    setTabs(next);
                    if (activeTabKey === targetKey) {
                      const fallback = next[Math.max(0, idx - 1)] || next[0];
                      if (fallback) setActiveTabKey(fallback.key);
                    }
                  }
                }}
                addIcon={<PlusOutlined />}
                items={tabs.map((tb) => {
                  const tabAsset = dbAssets.find((a) => a.id === tb.assetId) || selectedAsset;
                  const tabDb = tb.database || (tabAsset?.id === selectedAsset?.id ? selectedDb : tabAsset?.dbName);
                  const tabScopeKey = makeScopeKey(tabAsset?.id, tabDb || tabAsset?.dbName);
                  let content: React.ReactNode = null;

                  if (tb.kind === 'query') {
                    content = (
                      <QueryTabView
                        tabKey={tb.key}
                        asset={tabAsset}
                        dbAssets={dbAssets}
                        database={tabDb}
                        schema={tb.schema}
                        sql={tb.sql || ''}
                        onChangeSql={(nextSql) =>
                          setTabs((prev) =>
                            prev.map((item) => (item.key === tb.key ? { ...item, sql: nextSql } : item))
                          )
                        }
                        onChangeAsset={(nextAssetId) => {
                          const nextAsset = dbAssets.find((a) => a.id === nextAssetId);
                          const nextDb = resolvePreferredDatabase(nextAsset);
                          setActiveAssetId(nextAssetId);
                          setTabs((prev) =>
                            prev.map((item) =>
                              item.key === tb.key
                                ? { ...item, assetId: nextAssetId, database: nextDb }
                                : item
                            )
                          );
                          if (nextAsset) {
                            void warmScopeMetadata(nextAsset.id, nextDb, false);
                          }
                        }}
                        onChangeDatabase={(nextDb) => {
                          setSelectedDb(nextDb);
                          setTabs((prev) =>
                            prev.map((item) => (item.key === tb.key ? { ...item, database: nextDb } : item))
                          );
                          if (tabAsset) {
                            void warmScopeMetadata(tabAsset.id, nextDb, false);
                          }
                        }}
                        schemaCompletionMap={schemaMapByScope[tabScopeKey] ?? EMPTY_SCHEMA_MAP}
                        metadataStatus={metadataStatusByScope[tabScopeKey]}
                        onRefreshMetadata={(force) =>
                          tabAsset ? warmScopeMetadata(tabAsset.id, tabDb, Boolean(force)) : undefined
                        }
                        onOpenHistory={() => setHistoryOpen(true)}
                        onOpenInNewTab={(sqlText, title) => handleNewQuery(sqlText, title, tabAsset?.id)}
                        onGotoSymbol={(info) => handleGotoSymbol(info, tabAsset, tabDb)}
                        onOpenDataTasks={() => handleOpenTool('data_tasks')}
                        onOpenDedicatedWorkbench={(targetAsset, targetDb) =>
                          handleOpenEngineWorkbench(targetAsset, targetDb)
                        }
                      />
                    );
                  } else if (tb.kind === 'table_data') {
                    content = (
                      <TableDataTabView
                        asset={tabAsset}
                        database={tabDb}
                        schema={tb.schema || 'public'}
                        table={tb.table || tb.title}
                        initialWhereClause={tb.initialWhereClause}
                        onOpenInQuery={(sqlText, title) => handleNewQuery(sqlText, title, tabAsset?.id)}
                        onOpenRelatedTable={({ schema: relSchema, table: relTable, whereClause }) => {
                          if (!tabAsset) return;
                          openOrFocusTab({
                            key: `data:${tabAsset.id}:${tabDb || ''}:${relSchema}.${relTable}`,
                            kind: 'table_data',
                            title: `${relSchema}.${relTable} [数据]`,
                            assetId: tabAsset.id,
                            database: tabDb,
                            schema: relSchema,
                            table: relTable,
                            initialWhereClause: whereClause
                          });
                        }}
                      />
                    );
                  } else if (tb.kind === 'table_design') {
                    content = (
                      <TableDesignTabView
                        asset={tabAsset}
                        database={tabDb}
                        schema={tb.schema || 'public'}
                        table={tb.table || tb.title}
                      />
                    );
                  } else if (tb.kind === 'object_source' && tb.node) {
                    content = (
                      <ObjectSourceTabView
                        asset={tabAsset}
                        node={tb.node}
                        onGotoSymbol={(info) => handleGotoSymbol(info, tabAsset, tabDb)}
                      />
                    );
                  } else if (tb.kind === 'ssh_ops') {
                    content = <SshOpsTabView initialAssetId={tb.assetId} />;
                  } else if (tb.kind === 'query_library') {
                    content = (
                      <QueryLibraryTabView
                        dbAssets={dbAssets}
                        onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)}
                      />
                    );
                  } else if (tb.kind === 'er_diagram') {
                    content = (
                      <ErDiagramTabView
                        asset={tabAsset}
                        dbAssets={dbAssets}
                        database={tabDb}
                        onOpenTableData={treeActions.onOpenTableData}
                        onOpenTableDesign={treeActions.onOpenTableDesign}
                      />
                    );
                  } else if (tb.kind === 'schema_compare') {
                    content = (
                      <SchemaCompareTabView
                        dbAssets={dbAssets}
                        defaultSourceAssetId={tabAsset?.id}
                        onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)}
                      />
                    );
                  } else if (tb.kind === 'data_generator') {
                    content = (
                      <DataGeneratorTabView
                        asset={tabAsset}
                        dbAssets={dbAssets}
                        onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)}
                      />
                    );
                  } else if (tb.kind === 'data_compare') {
                    content = (
                      <DataCompareTabView
                        dbAssets={dbAssets}
                        defaultSourceAssetId={tabAsset?.id}
                        onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)}
                      />
                    );
                  } else if (tb.kind === 'object_search') {
                    content = (
                      <ObjectSearchTabView
                        asset={tabAsset}
                        dbAssets={dbAssets}
                        catalogObjects={catalogObjects}
                        onOpenTableData={treeActions.onOpenTableData}
                        onOpenTableDesign={treeActions.onOpenTableDesign}
                        onOpenObjectSource={treeActions.onOpenObjectSource}
                      />
                    );
                  } else if (tb.kind === 'mongo_workbench') {
                    content = (
                      <MongoWorkbenchTabView
                        initialAssetId={tb.assetId}
                        initialDatabase={tb.database}
                        initialCollection={tb.collection}
                        initialSection={tb.initialSection}
                        assets={assets}
                        onSubmitTicket={(payload, title, assetId, database) =>
                          treeActions.onSubmitTicket(payload, title, assetId, database)
                        }
                      />
                    );
                  } else if (tb.kind === 'redis_browser') {
                    content = (
                      <RedisBrowserTabView
                        initialAssetId={tb.assetId}
                        assets={assets}
                        onSubmitTicket={(payload, title, assetId, database) =>
                          treeActions.onSubmitTicket(payload, title, assetId, database)
                        }
                      />
                    );
                  } else if (tb.kind === 'es_workbench') {
                    content = (
                      <EsWorkbenchTabView
                        initialAssetId={tb.assetId}
                        assets={assets}
                        onSubmitTicket={(payload, title, assetId, database) =>
                          treeActions.onSubmitTicket(payload, title, assetId, database)
                        }
                      />
                    );
                  } else if (tb.kind === 'mq_workbench') {
                    content = (
                      <MqWorkbenchTabView
                        initialAssetId={tb.assetId}
                        assets={assets}
                        onSubmitTicket={(payload, title, assetId, database) =>
                          treeActions.onSubmitTicket(payload, title, assetId, database)
                        }
                      />
                    );
                  } else if (tb.kind === 'config_workbench') {
                    content = (
                      <ConfigWorkbenchTabView
                        initialAssetId={tb.assetId}
                        assets={assets}
                        onSubmitTicket={(payload, title, assetId, database) =>
                          treeActions.onSubmitTicket(payload, title, assetId, database)
                        }
                      />
                    );
                  } else if (tb.kind === 'graph_workbench') {
                    content = (
                      <GraphWorkbenchTabView
                        initialAssetId={tb.assetId}
                        initialDatabase={tb.database}
                        assets={assets}
                        onSubmitTicket={(payload, title, assetId, database) =>
                          treeActions.onSubmitTicket(payload, title, assetId, database)
                        }
                      />
                    );
                  } else if (tb.kind === 'timeseries_workbench') {
                    content = (
                      <TimeSeriesWorkbenchTabView
                        initialAssetId={tb.assetId}
                        initialDatabase={tb.database}
                        assets={assets}
                        onSubmitTicket={(payload, title, assetId, database) =>
                          treeActions.onSubmitTicket(payload, title, assetId, database)
                        }
                      />
                    );
                  } else if (tb.kind === 'infra_browser') {
                    content = <InfraBrowserTabView initialAssetId={tb.assetId} assets={assets} />;
                  } else if (tb.kind === 'migration') {
                    content = (
                      <MigrationTabView
                        dbAssets={dbAssets}
                        defaultSourceAssetId={tabAsset?.id}
                        onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)}
                      />
                    );
                  } else if (tb.kind === 'data_tasks') {
                    content = (
                      <DataTasksTabView
                        dbAssets={dbAssets}
                        defaultAssetId={tabAsset?.id}
                        defaultDatabase={tabDb}
                        onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)}
                      />
                    );
                  } else if (tb.kind === 'nosql_mq') {
                    content = <NoSqlMqBrowserTabView initialAssetId={tb.assetId} assets={assets} />;
                  } else if (tb.kind === 'objects_list') {
                    content = (
                      <ObjectsListTabView
                        title={tb.title}
                        objects={tb.objects || []}
                        onOpenTableData={treeActions.onOpenTableData}
                        onOpenTableDesign={treeActions.onOpenTableDesign}
                        onOpenObjectSource={treeActions.onOpenObjectSource}
                        onSubmitTicket={treeActions.onSubmitTicket}
                      />
                    );
                  }

                  return {
                    key: tb.key,
                    label: (
                      <Space size={5}>
                        {tabIcon(tb.kind)}
                        <span>{tb.title}</span>
                      </Space>
                    ),
                    closable: tabs.length > 1,
                    children: content
                  };
                })}
              />
            </div>
          }
        />
      </div>

      <SqlHistoryDrawer
        open={historyOpen}
        assetId={selectedAsset?.id || null}
        onClose={() => setHistoryOpen(false)}
        onInsertSql={insertHistorySql}
        onOpenInNewTab={(sqlText) => handleNewQuery(sqlText)}
      />

      <CommandPaletteModal
        open={paletteOpen}
        onClose={() => setPaletteOpen(false)}
        dbAssets={dbAssets}
        catalogObjects={catalogObjects}
        onSelectAsset={(id) => setActiveAssetId(id)}
        onNewQuery={() => handleNewQuery()}
        onOpenHistory={() => setHistoryOpen(true)}
        onOpenTool={(tool) => handleOpenTool(tool)}
        onOpenSshOps={() => handleOpenSshOps()}
        onOpenAi={() => setAiOpen(true)}
        onOpenObject={(node) => {
          if (node.kind === 'table' || node.kind === 'view' || node.kind === 'materialized_view') {
            treeActions.onOpenTableData(node);
          } else {
            treeActions.onOpenObjectSource(node);
          }
        }}
      />

      <AiAssistantDrawer
        open={aiOpen}
        onClose={() => setAiOpen(false)}
        asset={selectedAsset}
        database={activeTab?.database || selectedDb}
        currentSql={activeTab?.kind === 'query' ? activeTab.sql || '' : ''}
        schemaSummary={schemaSummary}
        onInsertSql={insertHistorySql}
        onOpenInNewTab={(sqlText, title) => handleNewQuery(sqlText, title, selectedAsset?.id)}
      />
    </ProdWatermarkGuard>
  );
};
