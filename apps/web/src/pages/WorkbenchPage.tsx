import React, { Suspense, lazy, useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { createPortal } from 'react-dom';
import { useLocation, useNavigate } from 'react-router-dom';
import { Button, Card, Dropdown, Space, Spin, Tabs, Tag, Typography, message } from 'antd';
import type { MenuProps } from 'antd';
import { AppstoreOutlined, AuditOutlined, BookOutlined, BranchesOutlined, CloudServerOutlined, CloudSyncOutlined, CodeOutlined, DeploymentUnitOutlined, DiffOutlined, ExperimentOutlined, FireOutlined, HistoryOutlined, KeyOutlined, PlusOutlined, RadarChartOutlined, RobotOutlined, RocketOutlined, SafetyCertificateOutlined, SearchOutlined, SendOutlined, SettingOutlined, SwapOutlined, TableOutlined } from '@ant-design/icons';
import { api, isAuthExpiredError } from '../api/client';
import { useApp } from '../contexts/AppContext';
import type { AssetItem, BreakGlassSession, CatalogNode, CatalogNodeKind, SymbolInfoResponse } from '../types/api';
import { resolvePreferredDatabase } from '../utils/assetScope';
import { resolveEngineFamily, resolveEngineProfile } from '../utils/engineProfiles';
import { DbDriverIcon } from '../components/DbDriverIcon';
import { EnvBadge } from '../components/EnvBadge';
import { showErrorModal } from '../components/ErrorDialog';
import { inferChangeTicketKind } from '../utils/ticketKinds';
import { ProdWatermarkGuard } from '../components/ProdWatermarkGuard';
import { SplitPane } from '../components/workbench/SplitPane';
import { CatalogTreePane, type CatalogTreeActions } from '../components/workbench/CatalogTreePane';
import { QueryTabView } from '../components/workbench/QueryTabView';
import { TableDataTabView } from '../components/workbench/TableDataTabView';
import { TableDesignTabView } from '../components/workbench/TableDesignTabView';
import { ObjectSourceTabView } from '../components/workbench/ObjectSourceTabView';
import { loadWorkbenchDraftsIDB, saveWorkbenchDraftsIDB } from '../utils/workbenchDraftDb';
import { ObjectsListTabView } from '../components/workbench/ObjectsListTabView';
const SshOpsTabView = lazy(() => import('../components/workbench/SshOpsTabView').then((m) => ({ default: m.SshOpsTabView })));
const QueryLibraryTabView = lazy(() => import('../components/workbench/QueryLibraryTabView').then((m) => ({ default: m.QueryLibraryTabView })));
const ErDiagramTabView = lazy(() => import('../components/workbench/ErDiagramTabView').then((m) => ({ default: m.ErDiagramTabView })));
const SchemaCompareTabView = lazy(() => import('../components/workbench/SchemaCompareTabView').then((m) => ({ default: m.SchemaCompareTabView })));
const DataGeneratorTabView = lazy(() => import('../components/workbench/DataGeneratorTabView').then((m) => ({ default: m.DataGeneratorTabView })));
const DataCompareTabView = lazy(() => import('../components/workbench/DataCompareTabView').then((m) => ({ default: m.DataCompareTabView })));
const ObjectSearchTabView = lazy(() => import('../components/workbench/ObjectSearchTabView').then((m) => ({ default: m.ObjectSearchTabView })));
const RedisBrowserTabView = lazy(() => import('../components/workbench/RedisBrowserTabView').then((m) => ({ default: m.RedisBrowserTabView })));
const InfraBrowserTabView = lazy(() => import('../components/workbench/InfraBrowserTabView').then((m) => ({ default: m.InfraBrowserTabView })));
const MigrationTabView = lazy(() => import('../components/workbench/MigrationTabView').then((m) => ({ default: m.MigrationTabView })));
const DataTasksTabView = lazy(() => import('../components/workbench/DataTasksTabView').then((m) => ({ default: m.DataTasksTabView })));
const OnlineDdlTabView = lazy(() => import('../components/workbench/OnlineDdlTabView').then((m) => ({ default: m.OnlineDdlTabView })));
const BiReportsTabView = lazy(() => import('../components/workbench/BiReportsTabView').then((m) => ({ default: m.BiReportsTabView })));
const LocalFileAnalyticsTabView = lazy(() => import('../components/workbench/LocalFileAnalyticsTabView').then((m) => ({ default: m.LocalFileAnalyticsTabView })));
const SqlNotebookTabView = lazy(() => import('../components/workbench/SqlNotebookTabView').then((m) => ({ default: m.SqlNotebookTabView })));
const DataLakeTabView = lazy(() => import('../components/workbench/DataLakeTabView').then((m) => ({ default: m.DataLakeTabView })));
const OlapOpsTabView = lazy(() => import('../components/workbench/OlapOpsTabView').then((m) => ({ default: m.OlapOpsTabView })));
const DataCatalogWikiTabView = lazy(() => import('../components/workbench/DataCatalogWikiTabView').then((m) => ({ default: m.DataCatalogWikiTabView })));
const DataQualityTabView = lazy(() => import('../components/workbench/DataQualityTabView').then((m) => ({ default: m.DataQualityTabView })));
const SchemaTimeMachineTabView = lazy(() => import('../components/workbench/SchemaTimeMachineTabView').then((m) => ({ default: m.SchemaTimeMachineTabView })));
import { renderWorkbenchTabIcon } from '../components/workbench/workbenchToolConfig';
import { renderExtendedWorkbenchTab } from '../components/workbench/workbenchNewTabsRenderer';
import { WorkspaceSplitToolbar, WorkspaceSplitHost, type WorkspaceSplitMode } from '../components/workbench/WorkspaceSplitHost';
import { BreakGlassModal } from '../components/workbench/BreakGlassModal';
import { WireProxyConnectModal } from '../components/workbench/WireProxyConnectModal';
import { realtimeEvents } from '../api/realtime';
const NoSqlMqBrowserTabView = lazy(() => import('../components/workbench/NoSqlMqBrowserTabView').then((m) => ({ default: m.NoSqlMqBrowserTabView })));
const MongoWorkbenchTabView = lazy(() => import('../components/workbench/MongoWorkbenchTabView').then((m) => ({ default: m.MongoWorkbenchTabView })));
const EsWorkbenchTabView = lazy(() => import('../components/workbench/EsWorkbenchTabView').then((m) => ({ default: m.EsWorkbenchTabView })));
const MqWorkbenchTabView = lazy(() => import('../components/workbench/MqWorkbenchTabView').then((m) => ({ default: m.MqWorkbenchTabView })));
const ConfigWorkbenchTabView = lazy(() => import('../components/workbench/ConfigWorkbenchTabView').then((m) => ({ default: m.ConfigWorkbenchTabView })));
const GraphWorkbenchTabView = lazy(() => import('../components/workbench/GraphWorkbenchTabView').then((m) => ({ default: m.GraphWorkbenchTabView })));
const TimeSeriesWorkbenchTabView = lazy(() => import('../components/workbench/TimeSeriesWorkbenchTabView').then((m) => ({ default: m.TimeSeriesWorkbenchTabView })));
import { AiAssistantDrawer, type AiPendingAction } from '../components/workbench/AiAssistantDrawer';
import { SqlHistoryDrawer } from '../components/workbench/SqlHistoryDrawer';
import { WorkspaceTabTooltip } from '../components/workbench/WorkspaceTabTooltip';
import { CommandPaletteModal } from '../components/workbench/CommandPaletteModal';
import type { WorkspaceTab } from '../components/workbench/workbenchTypes';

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
  | 'timeseries_workbench'
  | 'online_ddl'
  | 'bi_reports'
  | 'local_file_analytics'
  | 'sql_notebook'
  | 'datalake_browser'
  | 'olap_ops'
  | 'data_catalog'
  | 'data_quality'
  | 'schema_time_machine'
  | 'visual_query_builder'
  | 'object_storage_workbench'
  | 'vector_workbench';

const DRAFT_STORAGE_KEY = 'quesail_workbench_tabs_v1';
const META_CACHE_STORAGE_KEY = 'quesail_meta_cache_v1';
const META_CACHE_TTL_MS = 5 * 60 * 1000;
const EMPTY_SCHEMA_MAP: Record<string, string[]> = {};

type ScopedSchemaMap = Record<string, Record<string, string[]>>;
type ScopedMetaStatus = Record<string, { ready: boolean; objectCount: number; loading: boolean; failed?: boolean }>;

function makeScopeKey(assetId?: string, database?: string, schema?: string): string {
  return `${assetId || ''}::${database || ''}::${schema || ''}`;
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
        const filtered = parsed.filter(
          (item) => !(item.key === 'tab-1' && item.sql === DEFAULT_SQL)
        );
        if (filtered.length > 0) {
          return filtered.map((item, idx) => ({
            key: item.key || `tab-${idx + 1}`,
            kind: 'query',
            title: item.title || `查询 ${idx + 1}`,
            assetId: item.assetId || defaultAssetId,
            database: item.database,
            sql: typeof item.sql === 'string' ? item.sql : ''
          }));
        }
      }
    }
  } catch {
    // ignore corrupt drafts
  }
  return [];
}

const tabIcon = renderWorkbenchTabIcon;

export const WorkbenchPage: React.FC = () => {
  const navigate = useNavigate();
  const location = useLocation();
  const {
    assets,
    projects,
    activeAssetId,
    setActiveAssetId,
    openTicketModal,
    themeSpec,
    user,
    pendingApprovalCount,
    setAccessRequestModalOpen,
    hasCapability,
    canAccessMenu,
    canAccessAdmin
  } = useApp();
  const canManageAssets = hasCapability('assets:manage');

  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);
  const sshAssets = useMemo(() => assets.filter((a) => a.assetKind === 'ssh'), [assets]);
  const selectedAsset = useMemo(
    () => dbAssets.find((a) => a.id === activeAssetId) || dbAssets[0] || null,
    [dbAssets, activeAssetId]
  );

  const [selectedDb, setSelectedDb] = useState<string | undefined>(selectedAsset?.dbName);
  const [selectedSchema, setSelectedSchema] = useState<string | undefined>(undefined);
  const initialMetaRef = useRef<{ schemas: ScopedSchemaMap; status: ScopedMetaStatus } | null>(null);
  if (!initialMetaRef.current) {
    initialMetaRef.current = loadStoredMetaCache();
  }
  const [schemaMapByScope, setSchemaMapByScope] = useState<ScopedSchemaMap>(initialMetaRef.current.schemas);
  const [metadataStatusByScope, setMetadataStatusByScope] = useState<ScopedMetaStatus>(initialMetaRef.current.status);
  const warmAttemptRef = useRef<Record<string, number>>({});
  const [catalogObjects, setCatalogObjects] = useState<CatalogNode[]>([]);

  const [tabs, setTabs] = useState<WorkspaceTab[]>(() => loadInitialTabs(selectedAsset?.id || ''));
  const [activeTabKey, setActiveTabKey] = useState<string>(() => tabs[0]?.key || '');
  const [wsSplitMode, setWsSplitMode] = useState<WorkspaceSplitMode>('none'); const [wsSecondaryKey, setWsSecondaryKey] = useState<string>('');

  const [historyOpen, setHistoryOpen] = useState(false);
  const [paletteOpen, setPaletteOpen] = useState(false);
  const [breakGlassOpen, setBreakGlassOpen] = useState(false);
  const [wireProxyOpen, setWireProxyOpen] = useState(false);
  const [activeBreakGlass, setActiveBreakGlass] = useState<BreakGlassSession[]>([]);
  const [bgMfaRequired, setBgMfaRequired] = useState(false);
  const [bgNowMs, setBgNowMs] = useState(() => Date.now());
  const [aiOpen, setAiOpen] = useState(false);
  const [aiExpanded, setAiExpanded] = useState(false);
  const [aiPendingAction, setAiPendingAction] = useState<AiPendingAction | null>(null);
  const [aiDockHost, setAiDockHost] = useState<HTMLElement | null>(null);
  useEffect(() => {
    setAiDockHost(document.getElementById('qs-ai-dock-host'));
  }, []);

  const loadBreakGlassState = useCallback(async () => {
    try {
      const res = await api.getMyActiveBreakGlass();
      setActiveBreakGlass(res.sessions || []);
      setBgMfaRequired(Boolean(res.mfaRequired));
    } catch {
      // ignore initial auth transition
    }
  }, []);

  useEffect(() => {
    void loadBreakGlassState();
    const unsubBG = realtimeEvents.on('break_glass.updated', () => {
      void loadBreakGlassState();
    });
    return () => {
      unsubBG();
    };
  }, [loadBreakGlassState]);

  useEffect(() => {
    if (activeBreakGlass.length === 0) return;
    setBgNowMs(Date.now());
    const timer = window.setInterval(() => setBgNowMs(Date.now()), 1000);
    return () => window.clearInterval(timer);
  }, [activeBreakGlass.length]);
  const [aiWidth, setAiWidth] = useState<number>(() => {
    try {
      const saved = Number(localStorage.getItem('quesail_wb_ai_width_v1') || '420');
      if (Number.isFinite(saved) && saved >= 360 && saved <= 760) return saved;
    } catch { /* ignore */ }
    return 420;
  });
  const [resizingAi, setResizingAi] = useState(false);

  useEffect(() => {
    if (!resizingAi) return;
    const handleMove = (ev: MouseEvent) => {
      const clamped = Math.min(760, Math.max(360, window.innerWidth - ev.clientX));
      setAiWidth(clamped);
      try { localStorage.setItem('quesail_wb_ai_width_v1', String(Math.round(clamped))); } catch { /* ignore */ }
    };
    const handleUp = () => setResizingAi(false);
    window.addEventListener('mousemove', handleMove);
    window.addEventListener('mouseup', handleUp);
    document.body.style.userSelect = 'none';
    document.body.style.cursor = 'col-resize';
    return () => {
      window.removeEventListener('mousemove', handleMove);
      window.removeEventListener('mouseup', handleUp);
      document.body.style.userSelect = '';
      document.body.style.cursor = '';
    };
  }, [resizingAi]);

  const activeTab = useMemo(
    () => tabs.find((x) => x.key === activeTabKey) || tabs[0],
    [tabs, activeTabKey]
  );

  const activeScopeKey = useMemo(
    () => makeScopeKey(selectedAsset?.id, activeTab?.database || selectedDb || selectedAsset?.dbName, activeTab?.schema || selectedSchema),
    [selectedAsset, activeTab?.database, activeTab?.schema, selectedDb, selectedSchema]
  );

  const schemaSummary = useMemo(() => {
    const fallbackKey = makeScopeKey(selectedAsset?.id, activeTab?.database || selectedDb || selectedAsset?.dbName);
    const activeMap = schemaMapByScope[activeScopeKey] ?? (activeTab?.schema || selectedSchema ? EMPTY_SCHEMA_MAP : schemaMapByScope[fallbackKey] ?? EMPTY_SCHEMA_MAP);
    const entries = Object.entries(activeMap).slice(0, 30);
    if (entries.length === 0) return '';
    return entries.map(([tbl, cols]) => `${tbl}(${cols.slice(0, 12).join(', ')})`).join('\n');
  }, [schemaMapByScope, activeScopeKey, selectedAsset, activeTab?.database, activeTab?.schema, selectedDb, selectedSchema]);

  const warmScopeMetadata = useCallback(
    async (assetId: string, database?: string, forceRefresh = false, schema?: string) => {
      const targetAsset = assets.find((a) => a.id === assetId);
      if (!isSqlMetadataAsset(targetAsset)) return;
      const dbName = database || targetAsset?.dbName || '';
      const schName = (schema || '').trim();
      const scopeKey = makeScopeKey(assetId, dbName, schName);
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
        const res = await api.warmMetadata(assetId, {
          database: dbName,
          schema: schName || undefined,
          forceRefresh
        });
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

  // Sync default database & auto-warm metadata only when an active tab targets selectedAsset
  useEffect(() => {
    if (selectedAsset) {
      const preferredDb = resolvePreferredDatabase(selectedAsset);
      setSelectedDb(preferredDb);
      if (activeTab && activeTab.assetId === selectedAsset.id && isSqlMetadataAsset(selectedAsset)) {
        void warmScopeMetadata(selectedAsset.id, activeTab.database || preferredDb, false, activeTab.schema);
      }
    }
  }, [activeTab, selectedAsset, warmScopeMetadata]);

  // Hydrate larger offline SQL drafts from IndexedDB when available.
  const idbHydratedRef = useRef(false);
  useEffect(() => {
    void loadWorkbenchDraftsIDB().then((stored) => {
      idbHydratedRef.current = true;
      if (!stored || stored.length === 0) return;
      setTabs((prev) => {
        const localSqlLen = prev.reduce((s, tb) => s + (tb.kind === 'query' ? (tb.sql || '').length : 0), 0);
        const idbSqlLen = stored.reduce((s, tb) => s + (tb.sql || '').length, 0);
        if (prev.length === 0 || (prev.length <= 1 && idbSqlLen > localSqlLen)) {
          return stored.map((d) => ({ ...d, assetId: d.assetId || '', kind: 'query' as const }));
        }
        return prev;
      });
    });
  }, []);

  // Persist query tab drafts to localStorage (quick sync) and IndexedDB (large offline guard).
  useEffect(() => {
    const queryDrafts = tabs
      .filter((tb) => tb.kind === 'query')
      .map(({ key, title, assetId, database, schema, sql }) => ({ key, title, assetId, database, schema, sql }));
    try {
      if (queryDrafts.length > 0) localStorage.setItem(DRAFT_STORAGE_KEY, JSON.stringify(queryDrafts));
      else localStorage.removeItem(DRAFT_STORAGE_KEY);
    } catch {
      // Ignore localStorage quota overflow; IndexedDB stores full drafts below.
    }
    if (!idbHydratedRef.current && queryDrafts.length === 0) return;
    const t = window.setTimeout(() => void saveWorkbenchDraftsIDB(queryDrafts), 400);
    return () => window.clearTimeout(t);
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
                ...(nextTab.kind === 'data_generator' || nextTab.kind === 'online_ddl'
                  ? {
                      assetId: nextTab.assetId,
                      database: nextTab.database,
                      schema: nextTab.schema,
                      table: nextTab.table,
                      ...(nextTab.sql !== undefined ? { sql: nextTab.sql } : {})
                    }
                  : {}),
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
    (redisAsset?: AssetItem, database?: string, section: 'keys' | 'cli' = 'keys', createNew = false) => {
      if (!redisAsset || !database) {
        message.info('请在左侧导航展开 Redis 连接，在目标逻辑库（如 db0）上双击或右键「新建查询」');
        return;
      }
      const rawDb = String(database).trim();
      const dbLabel = /^db\d+$/i.test(rawDb) ? rawDb.toLowerCase() : /^\d+$/.test(rawDb) ? `db${rawDb}` : 'db0';
      setActiveAssetId(redisAsset.id);
      const mappedSection = section === 'cli' ? 'command' : 'documents';
      if (createNew) {
        const nextKey = `redis:${redisAsset.id}:${dbLabel}:${Date.now()}`;
        setTabs((prev) => [
          ...prev,
          { key: nextKey, kind: 'redis_browser', title: `${redisAsset.assetName} · ${dbLabel}`, assetId: redisAsset.id, database: dbLabel, initialSection: mappedSection }
        ]);
        setActiveTabKey(nextKey);
      } else {
        openOrFocusTab({ key: `redis:${redisAsset.id}:${dbLabel}`, kind: 'redis_browser', title: `${redisAsset.assetName} · ${dbLabel}`, assetId: redisAsset.id, database: dbLabel, initialSection: mappedSection });
      }
    },
    [openOrFocusTab, setActiveAssetId]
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
        handleOpenRedis(resolved, database);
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
    (
      initialSql?: string,
      title?: string,
      targetAssetId?: string,
      targetDatabase?: string,
      targetSchema?: string
    ) => {
      let resolvedAsset =
        (targetAssetId ? assets.find((a) => a.id === targetAssetId) : null) || selectedAsset;
      if (initialSql === undefined && !targetAssetId && resolvedAsset) {
        const fam = resolveEngineFamily(resolvedAsset.driverKey, resolvedAsset.assetKind);
        if (fam !== 'sql') {
          const firstSqlAsset = dbAssets.find(
            (a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'sql'
          );
          if (firstSqlAsset) {
            resolvedAsset = firstSqlAsset;
          }
        }
      }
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
          schema:
            targetSchema ||
            (resolvedAsset?.id === selectedAsset?.id ? selectedSchema : undefined),
          sql: initialSql ?? ''
        };
        return [...prev, newTab];
      });
      setActiveTabKey(nextKey);
    },
    [assets, dbAssets, selectedAsset, selectedDb, selectedSchema, handleOpenEngineWorkbench]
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
      const meta: Record<Exclude<WorkbenchToolId, 'mongo_workbench' | 'redis_browser' | 'infra_browser' | 'nosql_mq' | 'es_workbench' | 'mq_workbench' | 'config_workbench' | 'graph_workbench' | 'timeseries_workbench'>, { key: string; title: string }> = {
        query_library: { key: 'tool:query_library', title: '查询库' },
        er_diagram: { key: `tool:er_diagram:${selectedAsset?.id || 'default'}`, title: `${selectedAsset?.assetName || ''} ER 模型` },
        schema_compare: { key: 'tool:schema_compare', title: '结构对比' },
        data_generator: { key: 'tool:data_generator', title: '数据生成' },
        data_compare: { key: 'tool:data_compare', title: '数据对比' },
        object_search: { key: 'tool:object_search', title: '对象搜索' },
        migration: { key: 'tool:migration', title: '跨库迁移' },
        data_tasks: { key: 'tool:data_tasks', title: '数据任务与血缘' },
        online_ddl: { key: 'tool:online_ddl', title: '无锁 DDL 变更' },
        bi_reports: { key: 'tool:bi_reports', title: '轻报表看板' },
        local_file_analytics: { key: 'tool:local_file_analytics', title: '本地文件 SQL 分析' },
        sql_notebook: { key: 'tool:sql_notebook', title: 'SQL 笔记本' },
        datalake_browser: { key: 'tool:datalake_browser', title: 'S3 数据湖' },
        olap_ops: { key: 'tool:olap_ops', title: 'OLAP 运维' },
        data_catalog: { key: 'tool:data_catalog', title: '数据资产目录' },
        data_quality: { key: 'tool:data_quality', title: '数据质量监控' },
        schema_time_machine: { key: 'tool:schema_time_machine', title: 'Schema 时光机' },
        visual_query_builder: { key: 'tool:visual_query_builder', title: '可视化查询构建' },
        object_storage_workbench: { key: 'tool:object_storage_workbench', title: '对象存储工作台' },
        vector_workbench: { key: 'tool:vector_workbench', title: '向量数据库工作台' }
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
      setAiOpen((v) => !v);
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
      openOnlineDdl?: { assetId: string; ticketId: string; sql: string };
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
    } else if (state?.openOnlineDdl) {
      setActiveAssetId(state.openOnlineDdl.assetId);
      openOrFocusTab({
        key: 'tool:online_ddl',
        kind: 'online_ddl',
        title: '无锁 DDL 变更',
        assetId: state.openOnlineDdl.assetId,
        ticketId: state.openOnlineDdl.ticketId,
        sql: state.openOnlineDdl.sql
      });
      navigate('.', { replace: true, state: null });
    }
  }, [location.state, handleNewQuery, handleOpenSshOps, handleOpenTool, openOrFocusTab, setActiveAssetId, navigate]);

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
      onNewQuery: (sql, title, assetId, database, schema) =>
        handleNewQuery(sql, title, assetId, database, schema),
      onGenerateSelect: async (node, assetOverride) => {
        const targetAsset = assetOverride || selectedAsset;
        if (!targetAsset) return;
        const objName = node.table || node.name;
        const targetDb = node.database || targetAsset.dbName;
        const isMongo =
          node.kind === 'mongoCollection' || (targetAsset.driverKey || '').toLowerCase().includes('mongo');
        let stmt: string;
        if (isMongo) {
          stmt = JSON.stringify({ find: objName, limit: 100 }, null, 2);
        } else {
          try {
            const res = await api.generateStatementTemplate(targetAsset.id, {
              database: targetDb,
              schema: node.schema,
              table: objName,
              kind: node.kind === 'materialized_view' ? 'materializedView' : node.kind,
              key: node.rawKey,
              template: 'select'
            });
            stmt = res.sql.trim();
          } catch (err) {
            if (isAuthExpiredError(err)) return;
            showErrorModal({
              key: `stmt-tpl-select:${targetAsset.id}:${objName}`,
              title: `生成 ${objName} SELECT 语句失败`,
              error: err,
              asset: targetAsset,
              canManageAssets,
              onEditAsset: canManageAssets
                ? (assetItem) => navigate('/admin', { state: { tab: 'assets', editAssetId: assetItem.id } })
                : undefined,
              onOpenDrivers: canAccessAdmin
                ? (drvKey) => navigate('/admin', { state: { tab: 'drivers', driverKey: drvKey || targetAsset.driverKey } })
                : undefined
            });
            return;
          }
        }
        const activeQueryTabKey = activeTab?.kind === 'query' ? activeTab.key : null;
        if (activeQueryTabKey) {
          setTabs((prev) =>
            prev.map((tb) =>
              tb.key === activeQueryTabKey
                ? {
                    ...tb,
                    assetId: assetOverride?.id || tb.assetId,
                    database: targetDb || tb.database,
                    schema: node.schema || tb.schema,
                    sql: tb.sql?.trim() ? `${tb.sql.trimEnd()}\n\n${stmt}` : stmt
                  }
                : tb
            )
          );
          setActiveTabKey(activeQueryTabKey);
        } else {
          handleNewQuery(
            stmt,
            isMongo ? `FIND ${node.name}` : `SELECT ${node.name}`,
            assetOverride?.id,
            targetDb,
            node.schema
          );
        }
      },
      onSubmitTicket: (sql, title, assetId, database, schema) => {
        const targetAsset = (assetId ? assets.find((a) => a.id === assetId) : undefined) || selectedAsset;
        openTicketModal({
          sql,
          assetId: assetId || selectedAsset?.id,
          database: database || selectedDb || selectedAsset?.dbName,
          schema,
          kind: inferChangeTicketKind(sql, targetAsset?.driverKey),
          title
        });
      },
      onOpenCreateTable: (tblAsset: AssetItem, database?: string, schema?: string) => {
        setActiveAssetId(tblAsset.id);
        openOrFocusTab({
          key: `create-table:${tblAsset.id}:${database || ''}:${schema || 'public'}:${Date.now()}`,
          kind: 'table_design',
          mode: 'create',
          title: `新建表 (${schema || 'public'})`,
          assetId: tblAsset.id,
          database: database || tblAsset.dbName,
          schema: schema || 'public',
          table: 'new_table'
        });
      },
      onOpenDataGenerator: (genAsset: AssetItem, database?: string, schema?: string, table?: string) => {
        setActiveAssetId(genAsset.id);
        openOrFocusTab({
          key: 'tool:data_generator',
          kind: 'data_generator',
          title: '数据生成',
          assetId: genAsset.id,
          database: database || genAsset.dbName,
          schema,
          table
        });
      },
      onOpenOnlineDdl: (
        ddlAsset: AssetItem,
        database?: string,
        schema?: string,
        table?: string,
        initialSql?: string
      ) => {
        setActiveAssetId(ddlAsset.id);
        openOrFocusTab({
          key: 'tool:online_ddl',
          kind: 'online_ddl',
          title: '无锁 DDL 变更',
          assetId: ddlAsset.id,
          database: database || ddlAsset.dbName,
          schema,
          table,
          sql: initialSql
        });
      },
      onOpenErDiagram: (erAsset: AssetItem, database?: string) => {
        setActiveAssetId(erAsset.id);
        openOrFocusTab({
          key: `tool:er_diagram:${erAsset.id}`,
          kind: 'er_diagram',
          title: `${erAsset.assetName} ER 模型`,
          assetId: erAsset.id,
          database: database || erAsset.dbName
        });
      },
      onOpenSshOps: (sshAsset: AssetItem) => {
        handleOpenSshOps(sshAsset);
      },
      onOpenRedis: (redisAsset: AssetItem, database?: string, section?: 'keys' | 'cli', createNew?: boolean) => {
        handleOpenRedis(redisAsset, database, section, createNew);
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

  const aiDockNode = (
    <div
      style={{
        display: aiOpen ? 'flex' : 'none',
        flexShrink: 0,
        width: aiExpanded ? Math.min(760, Math.max(aiWidth, 580)) : aiWidth,
        height: '100%',
        position: 'relative',
        minHeight: 0
      }}
    >
      <div
        role="separator"
        aria-orientation="vertical"
        onMouseDown={(e) => { e.preventDefault(); setResizingAi(true); }}
        style={{ position: 'absolute', left: -2, top: 0, bottom: 0, width: 5, cursor: 'col-resize', zIndex: 5, background: resizingAi ? themeSpec.colors.accent : 'transparent' }}
      />
      <AiAssistantDrawer
        open={aiOpen}
        expanded={aiExpanded}
        onToggleExpand={() => setAiExpanded((v) => !v)}
        onClose={() => setAiOpen(false)}
        asset={selectedAsset}
        database={activeTab?.database || selectedDb}
        schema={activeTab?.schema}
        currentSql={activeTab?.kind === 'query' ? activeTab.sql || '' : ''}
        schemaSummary={schemaSummary}
        pendingAction={aiPendingAction}
        onInsertSql={insertHistorySql}
        onApplyAndRunSql={(sqlText) => window.dispatchEvent(new CustomEvent('quesail:apply-and-run-sql', { detail: { tabKey: activeTabKey, sql: sqlText } }))}
        onOpenInNewTab={(sqlText, title) => handleNewQuery(sqlText, title, selectedAsset?.id)}
        onCreateTicket={(sqlText, title) =>
          openTicketModal({ assetId: selectedAsset?.id, database: activeTab?.database || selectedDb, schema: activeTab?.schema, title: title || 'AI 建议 SQL 变更', sql: sqlText })
        }
      />
    </div>
  );

  return (
    <>
      <div style={{ display: 'flex', flexDirection: 'row', flex: 1, minHeight: 0, minWidth: 0, height: '100%' }}>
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
              onSelectAsset={(id) => {
                if (id !== activeAssetId) setSelectedSchema(undefined);
                setActiveAssetId(id);
              }}
              selectedDb={selectedDb}
              onSelectDb={(db) => {
                if (db !== selectedDb) setSelectedSchema(undefined);
                setSelectedDb(db);
              }}
              selectedSchema={selectedSchema}
              onSelectSchema={setSelectedSchema}
              actions={treeActions}
              onSchemaMapChange={handleCatalogSchemaChange}
              onCatalogObjectsChange={setCatalogObjects}
            />
          }
          second={
            <div style={{ flex: 1, display: 'flex', minWidth: 0, minHeight: 0, height: '100%' }}>
              <div style={{ flex: 1, display: 'flex', flexDirection: 'column', minWidth: 0, minHeight: 0, height: '100%' }}>
              {tabs.length === 0 ? (
                <div
                  style={{
                    flex: 1,
                    overflow: 'auto',
                    background: themeSpec.colors.bgCanvas,
                    padding: '32px 28px',
                    display: 'flex',
                    flexDirection: 'column',
                    alignItems: 'center'
                  }}
                >
                  <div style={{ width: '100%', maxWidth: 920, display: 'flex', flexDirection: 'column', gap: 20 }}>
                    <div>
                      <Typography.Title level={4} style={{ margin: 0, color: themeSpec.colors.textPrimary }}>
                        欢迎使用 Quesail 工作台{user?.displayName || user?.username ? `，${user.displayName || user.username}` : ''}
                      </Typography.Title>
                      <Typography.Text style={{ color: themeSpec.colors.textSecondary, fontSize: 13 }}>
                        双击左侧连接或数据库对象快速打开，或直接从下方快捷入口开始操作；所有打开的标签页均支持自由关闭。
                      </Typography.Text>
                    </div>

                    <div
                      style={{
                        display: 'grid',
                        gridTemplateColumns: 'repeat(auto-fill, minmax(215px, 1fr))',
                        gap: 12
                      }}
                    >
                      <Card
                        size="small"
                        hoverable
                        style={{
                          background: themeSpec.colors.bgSurface,
                          borderColor: themeSpec.colors.border
                        }}
                        onClick={() => {
                          if (!selectedAsset) {
                            setAccessRequestModalOpen(true);
                            return;
                          }
                          const fam = resolveEngineFamily(selectedAsset.driverKey, selectedAsset.assetKind);
                          if (fam === 'sql') {
                            handleNewQuery();
                          } else {
                            handleOpenEngineWorkbench(selectedAsset);
                          }
                        }}
                      >
                        <Space direction="vertical" size={4}>
                          <Space size={8}>
                            <CodeOutlined style={{ fontSize: 16, color: themeSpec.colors.accentText }} />
                            <Typography.Text strong>
                              {selectedAsset && resolveEngineFamily(selectedAsset.driverKey, selectedAsset.assetKind) !== 'sql'
                                ? `打开${resolveEngineProfile(selectedAsset).displayGroup}工作台`
                                : '新建 SQL 查询'}
                            </Typography.Text>
                          </Space>
                          <Typography.Text style={{ fontSize: 12, color: themeSpec.colors.textSecondary }}>
                            {selectedAsset
                              ? `基于 ${selectedAsset.assetName} 打开工作台`
                              : '当前暂无可用数据源，点击先申请访问权限'}
                          </Typography.Text>
                        </Space>
                      </Card>

                      <Card
                        size="small"
                        hoverable
                        style={{
                          background: themeSpec.colors.bgSurface,
                          borderColor: themeSpec.colors.border
                        }}
                        onClick={() => setAccessRequestModalOpen(true)}
                      >
                        <Space direction="vertical" size={4}>
                          <Space size={8}>
                            <SafetyCertificateOutlined style={{ fontSize: 16, color: themeSpec.colors.accentText }} />
                            <Typography.Text strong>申请库 / Schema 权限</Typography.Text>
                          </Space>
                          <Typography.Text style={{ fontSize: 12, color: themeSpec.colors.textSecondary }}>
                            用文字说明需要的数据库与读写需求，提交管理员审批分配
                          </Typography.Text>
                        </Space>
                      </Card>

                      <Card
                        size="small"
                        hoverable
                        style={{
                          background: themeSpec.colors.bgSurface,
                          borderColor: themeSpec.colors.border
                        }}
                        onClick={() => {
                          if (dbAssets.length > 0) {
                            openTicketModal({
                              assetId: selectedAsset?.id,
                              database: selectedDb || selectedAsset?.dbName
                            });
                          } else {
                            navigate('/tickets');
                          }
                        }}
                      >
                        <Space direction="vertical" size={4}>
                          <Space size={8}>
                            <SendOutlined style={{ fontSize: 16, color: themeSpec.colors.accentText }} />
                            <Typography.Text strong>提交变更工单</Typography.Text>
                          </Space>
                          <Typography.Text style={{ fontSize: 12, color: themeSpec.colors.textSecondary }}>
                            发起 DDL 结构变更、数据变更或合规导出审批工单
                          </Typography.Text>
                        </Space>
                      </Card>

                      <Card
                        size="small"
                        hoverable
                        style={{
                          background: themeSpec.colors.bgSurface,
                          borderColor: themeSpec.colors.border
                        }}
                        onClick={() => navigate('/tickets')}
                      >
                        <Space direction="vertical" size={4}>
                          <Space size={8}>
                            <AuditOutlined style={{ fontSize: 16, color: themeSpec.colors.accentText }} />
                            <Typography.Text strong>工单审批中心</Typography.Text>
                            {pendingApprovalCount > 0 && (
                              <Tag color="red" style={{ margin: 0 }}>
                                {pendingApprovalCount} 待办
                              </Tag>
                            )}
                          </Space>
                          <Typography.Text style={{ fontSize: 12, color: themeSpec.colors.textSecondary }}>
                            查看我发起的工单、审批流进度与历史执行结果
                          </Typography.Text>
                        </Space>
                      </Card>

                      {(canAccessMenu('ssh') || sshAssets.length > 0) && (
                        <Card
                          size="small"
                          hoverable
                          style={{
                            background: themeSpec.colors.bgSurface,
                            borderColor: themeSpec.colors.border
                          }}
                          onClick={() => handleOpenSshOps()}
                        >
                          <Space direction="vertical" size={4}>
                            <Space size={8}>
                              <CloudServerOutlined style={{ fontSize: 16, color: themeSpec.colors.accentText }} />
                              <Typography.Text strong>SSH 运维终端</Typography.Text>
                            </Space>
                            <Typography.Text style={{ fontSize: 12, color: themeSpec.colors.textSecondary }}>
                              在工作台标签页打开安全审计 SSH 终端会话
                            </Typography.Text>
                          </Space>
                        </Card>
                      )}

                      {canAccessMenu('diagnostics') && (
                        <Card
                          size="small"
                          hoverable
                          style={{
                            background: themeSpec.colors.bgSurface,
                            borderColor: themeSpec.colors.border
                          }}
                          onClick={() => navigate('/diagnostics')}
                        >
                          <Space direction="vertical" size={4}>
                            <Space size={8}>
                              <RadarChartOutlined style={{ fontSize: 16, color: themeSpec.colors.accentText }} />
                              <Typography.Text strong>巡检与慢 SQL 诊断</Typography.Text>
                            </Space>
                            <Typography.Text style={{ fontSize: 12, color: themeSpec.colors.textSecondary }}>
                              查看实例健康评分、慢 SQL 索引建议与实时会话锁阻塞
                            </Typography.Text>
                          </Space>
                        </Card>
                      )}

                      {canAccessAdmin && (
                        <Card
                          size="small"
                          hoverable
                          style={{
                            background: themeSpec.colors.bgSurface,
                            borderColor: themeSpec.colors.border
                          }}
                          onClick={() => navigate('/admin')}
                        >
                          <Space direction="vertical" size={4}>
                            <Space size={8}>
                              <SettingOutlined style={{ fontSize: 16, color: themeSpec.colors.accentText }} />
                              <Typography.Text strong>系统后台管理</Typography.Text>
                            </Space>
                            <Typography.Text style={{ fontSize: 12, color: themeSpec.colors.textSecondary }}>
                              配置数据源、用户授权、审批流模板与环境安全策略
                            </Typography.Text>
                          </Space>
                        </Card>
                      )}
                    </div>

                    {dbAssets.length > 0 && (
                      <Card
                        size="small"
                        title="快速进入已授权数据源"
                        style={{
                          background: themeSpec.colors.bgSurface,
                          borderColor: themeSpec.colors.border
                        }}
                      >
                        <Space size={[8, 8]} wrap>
                          {dbAssets.slice(0, 8).map((a) => (
                            <Button
                              key={a.id}
                              size="small"
                              onClick={() => {
                                setActiveAssetId(a.id);
                                const fam = resolveEngineFamily(a.driverKey, a.assetKind);
                                const dbName = resolvePreferredDatabase(a);
                                if (fam === 'sql') {
                                  handleNewQuery(undefined, undefined, a.id, dbName);
                                } else {
                                  handleOpenEngineWorkbench(a, dbName);
                                }
                              }}
                            >
                              <Space size={6}>
                                <DbDriverIcon driverKey={a.driverKey} assetKind={a.assetKind} size={14} />
                                <EnvBadge env={a.envTier} />
                                <span>{a.assetName}</span>
                              </Space>
                            </Button>
                          ))}
                        </Space>
                      </Card>
                    )}

                    <Space size={8} wrap>
                      <Button icon={<BookOutlined />} onClick={() => handleOpenTool('query_library')}>
                        查询库
                      </Button>
                      <Button icon={<SearchOutlined />} onClick={() => handleOpenTool('object_search')}>
                        全局对象搜索
                      </Button>
                      <Button icon={<HistoryOutlined />} onClick={() => setHistoryOpen(true)}>
                        SQL 执行历史
                      </Button>
                      <Button icon={<RocketOutlined />} onClick={() => handleOpenTool('online_ddl')}>
                        无锁 DDL 变更
                      </Button>
                      <Button icon={<KeyOutlined />} onClick={() => setWireProxyOpen(true)}>
                        零密码代理
                      </Button>
                      <Button danger icon={<FireOutlined />} onClick={() => setBreakGlassOpen(true)}>
                        紧急通道
                      </Button>
                      <Button icon={<RobotOutlined />} onClick={() => setAiOpen(true)}>
                        AI 助手
                      </Button>
                      <Button icon={<AppstoreOutlined />} onClick={() => setPaletteOpen(true)}>
                        命令面板 (⌘K)
                      </Button>
                    </Space>
                  </div>
                </div>
              ) : (
                <Tabs
                  className="qs-workbench-tabs"
                  type="editable-card"
                  size="small"
                  activeKey={activeTab?.key}
                  onChange={setActiveTabKey}
                  tabBarExtraContent={{
                    right: (
                      <Space size={4} style={{ paddingRight: 6 }}>
                        {activeBreakGlass.length > 0 && (() => { const sess = activeBreakGlass[0]; const remSec = Math.max(0, Math.floor((sess.expireMs - bgNowMs) / 1000)); return (<Tag color="red" style={{ margin: 0, cursor: 'pointer' }} onClick={async () => { await api.revokeBreakGlass(sess.id); await loadBreakGlassState(); }}>{`紧急 ${sess.sessionNo} · ${String(Math.floor(remSec / 60)).padStart(2, '0')}:${String(remSec % 60).padStart(2, '0')} (点击结束)`}</Tag>); })()}
                        <WorkspaceSplitToolbar mode={wsSplitMode} secondaryKey={wsSecondaryKey} tabs={tabs.map((tb) => ({ key: tb.key, title: tb.title }))} onChangeMode={(m) => { setWsSplitMode(m); if (m !== 'none' && !wsSecondaryKey && tabs.length > 1) setWsSecondaryKey(tabs.find((t) => t.key !== activeTabKey)?.key || tabs[0].key); }} onChangeSecondaryKey={setWsSecondaryKey} onSwap={() => { if (wsSecondaryKey) { const prev = activeTabKey; setActiveTabKey(wsSecondaryKey); setWsSecondaryKey(prev); } }} />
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
                              { key: 'query_library', icon: <BookOutlined />, label: '查询库', onClick: () => handleOpenTool('query_library') },
                              { key: 'object_search', icon: <SearchOutlined />, label: '全局对象搜索', onClick: () => handleOpenTool('object_search') },
                              { key: 'er_diagram', icon: <DeploymentUnitOutlined />, label: 'ER 模型图', onClick: () => handleOpenTool('er_diagram') },
                              { key: 'schema_compare', icon: <DiffOutlined />, label: '结构对比与同步', onClick: () => handleOpenTool('schema_compare') },
                              { key: 'data_compare', icon: <SwapOutlined />, label: '数据对比与同步', onClick: () => handleOpenTool('data_compare') },
                              { key: 'migration', icon: <CloudSyncOutlined />, label: '跨库迁移 (SSE)', onClick: () => handleOpenTool('migration') },
                              { key: 'data_tasks', icon: <BranchesOutlined />, label: '数据任务与血缘', onClick: () => handleOpenTool('data_tasks') },
                              { key: 'bi_reports', icon: <RadarChartOutlined />, label: '参数化轻报表 (Mini BI)', onClick: () => handleOpenTool('bi_reports') },
                              { key: 'local_file_analytics', icon: <TableOutlined />, label: '本地文件 SQL 分析', onClick: () => handleOpenTool('local_file_analytics') },
                              { key: 'sql_notebook', icon: <CodeOutlined />, label: 'SQL 笔记本', onClick: () => handleOpenTool('sql_notebook') },
                              { key: 'datalake_browser', icon: <CloudServerOutlined />, label: 'S3 数据湖查询', onClick: () => handleOpenTool('datalake_browser') },
                              { key: 'olap_ops', icon: <RadarChartOutlined />, label: 'OLAP 运维面板', onClick: () => handleOpenTool('olap_ops') },
                              { key: 'data_catalog', icon: <BookOutlined />, label: '数据资产目录与词典', onClick: () => handleOpenTool('data_catalog') },
                              { key: 'data_quality', icon: <ExperimentOutlined />, label: '数据质量监控 (DQC)', onClick: () => handleOpenTool('data_quality') },
                              { key: 'schema_time_machine', icon: <DiffOutlined />, label: 'Schema 变更时光机', onClick: () => handleOpenTool('schema_time_machine') },
                              { key: 'visual_query_builder', icon: <BranchesOutlined />, label: '可视化查询构建器', onClick: () => handleOpenTool('visual_query_builder') },
                              { key: 'object_storage_workbench', icon: <CloudServerOutlined />, label: '对象存储工作台 (S3/OSS/MinIO)', onClick: () => handleOpenTool('object_storage_workbench') },
                              { key: 'vector_workbench', icon: <RadarChartOutlined />, label: '向量数据库工作台 (Milvus/Qdrant)', onClick: () => handleOpenTool('vector_workbench') },
                              { key: 'online_ddl', icon: <RocketOutlined />, label: '无锁 DDL 变更', onClick: () => handleOpenTool('online_ddl') },
                              {
                                key: 'wire_proxy',
                                icon: <KeyOutlined />,
                                label: '零密码代理凭据',
                                onClick: () => setWireProxyOpen(true)
                              },
                              {
                                key: 'break_glass',
                                icon: <FireOutlined />,
                                label: '紧急通道 (Break-Glass)',
                                onClick: () => setBreakGlassOpen(true)
                              },
                              {
                                key: 'data_generator',
                                icon: <ExperimentOutlined />,
                                label: '数据生成器',
                                onClick: () => handleOpenTool('data_generator')
                              },
                              { type: 'divider' },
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
                    } else if (action === 'remove') {
                      const idx = tabs.findIndex((tb) => tb.key === targetKey);
                      const next = tabs.filter((tb) => tb.key !== targetKey);
                      setTabs(next);
                      if (activeTabKey === targetKey) {
                        const fallback = next[Math.max(0, idx - 1)] || next[0];
                        setActiveTabKey(fallback ? fallback.key : '');
                      }
                    }
                  }}
                addIcon={<PlusOutlined />}
                items={tabs.map((tb) => {
                  const boundAsset = tb.assetId ? assets.find((a) => a.id === tb.assetId) || null : null;
                  const tabAsset = dbAssets.find((a) => a.id === tb.assetId) || selectedAsset;
                  const tabDb = tb.database || (tabAsset?.id === selectedAsset?.id ? selectedDb : tabAsset?.dbName);
                  const tabScopeKey = makeScopeKey(tabAsset?.id, tabDb || tabAsset?.dbName, tb.schema);
                  const tabFallbackScopeKey = makeScopeKey(tabAsset?.id, tabDb || tabAsset?.dbName);
                  let content: React.ReactNode = null;

                  if (tb.kind === 'query') {
                    content = (
                      <ProdWatermarkGuard asset={tabAsset}>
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
                                  ? { ...item, assetId: nextAssetId, database: nextDb, schema: undefined }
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
                              prev.map((item) =>
                                item.key === tb.key ? { ...item, database: nextDb, schema: undefined } : item
                              )
                            );
                            if (tabAsset) {
                              void warmScopeMetadata(tabAsset.id, nextDb, false);
                            }
                          }}
                          onChangeSchema={(nextSchema) => {
                            if (tabAsset?.id === selectedAsset?.id) {
                              setSelectedSchema(nextSchema || undefined);
                            }
                            setTabs((prev) =>
                              prev.map((item) => (item.key === tb.key ? { ...item, schema: nextSchema } : item))
                            );
                            if (tabAsset) {
                              void warmScopeMetadata(tabAsset.id, tabDb, false, nextSchema);
                            }
                          }}
                          schemaCompletionMap={
                            schemaMapByScope[tabScopeKey] ??
                            (tb.schema ? EMPTY_SCHEMA_MAP : schemaMapByScope[tabFallbackScopeKey] ?? EMPTY_SCHEMA_MAP)
                          }
                          metadataStatus={metadataStatusByScope[tabScopeKey]}
                          onRefreshMetadata={(force) =>
                            tabAsset ? warmScopeMetadata(tabAsset.id, tabDb, Boolean(force), tb.schema) : undefined
                          }
                          onOpenHistory={() => setHistoryOpen(true)}
                          onOpenInNewTab={(sqlText, title) =>
                            handleNewQuery(sqlText, title, tabAsset?.id, tabDb, tb.schema)
                          }
                          onGotoSymbol={(info) => handleGotoSymbol(info, tabAsset, tabDb)}
                          onOpenDataTasks={() => handleOpenTool('data_tasks')}
                          onOpenDedicatedWorkbench={(targetAsset, targetDb) =>
                            handleOpenEngineWorkbench(targetAsset, targetDb)
                          }
                          onAskAiFix={(errorText, sqlText) => {
                            setAiOpen(true);
                            setAiPendingAction({
                              id: Date.now(),
                              mode: 'fix_error',
                              errorText,
                              sql: sqlText
                            });
                          }}
                        />
                      </ProdWatermarkGuard>
                    );
                  } else if (tb.kind === 'table_data') {
                    content = (
                      <ProdWatermarkGuard asset={tabAsset}>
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
                      </ProdWatermarkGuard>
                    );
                  } else if (tb.kind === 'table_design') {
                    content = (
                      <ProdWatermarkGuard asset={tabAsset}>
                        <TableDesignTabView
                          asset={tabAsset}
                          database={tabDb}
                          schema={tb.schema || 'public'}
                          table={tb.table || tb.title}
                          mode={tb.mode || 'edit'}
                        />
                      </ProdWatermarkGuard>
                    );
                  } else if (tb.kind === 'object_source' && tb.node) {
                    content = (
                      <ProdWatermarkGuard asset={tabAsset}>
                        <ObjectSourceTabView
                          asset={tabAsset}
                          node={tb.node}
                          onGotoSymbol={(info) => handleGotoSymbol(info, tabAsset, tabDb)}
                        />
                      </ProdWatermarkGuard>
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
                      <ProdWatermarkGuard asset={tabAsset}>
                        <ErDiagramTabView asset={tabAsset} dbAssets={dbAssets} database={tabDb} onOpenTableData={treeActions.onOpenTableData} onOpenTableDesign={treeActions.onOpenTableDesign} onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)} />
                      </ProdWatermarkGuard>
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
                        initialDatabase={tb.database}
                        initialSchema={tb.schema}
                        initialTable={tb.table}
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
                      <ProdWatermarkGuard asset={tabAsset}>
                        <ObjectSearchTabView
                          asset={tabAsset}
                          dbAssets={dbAssets}
                          catalogObjects={catalogObjects}
                          onOpenTableData={treeActions.onOpenTableData}
                          onOpenTableDesign={treeActions.onOpenTableDesign}
                          onOpenObjectSource={treeActions.onOpenObjectSource}
                        />
                      </ProdWatermarkGuard>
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
                        initialDatabase={tb.database}
                        initialSection={tb.initialSection === 'command' ? 'cli' : 'keys'}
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
                  } else if (tb.kind === 'bi_reports') {
                    content = (
                      <BiReportsTabView
                        dbAssets={dbAssets}
                        defaultAssetId={tabAsset?.id}
                      />
                    );
                  } else if (tb.kind === 'local_file_analytics') {
                    content = <LocalFileAnalyticsTabView />;
                  } else if (tb.kind === 'sql_notebook') {
                    content = <SqlNotebookTabView dbAssets={dbAssets} defaultAssetId={tabAsset?.id} />;
                  } else if (tb.kind === 'datalake_browser') {
                    content = <DataLakeTabView />;
                  } else if (tb.kind === 'olap_ops') {
                    content = <OlapOpsTabView dbAssets={dbAssets} defaultAssetId={tabAsset?.id} />;
                  } else if (tb.kind === 'data_catalog') {
                    content = <DataCatalogWikiTabView dbAssets={dbAssets} onOpenInQuery={(sqlText, title, assetId) => handleNewQuery(sqlText, title, assetId)} />;
                  } else if (tb.kind === 'data_quality') {
                    content = <DataQualityTabView dbAssets={dbAssets} defaultAssetId={tabAsset?.id} />;
                  } else if (tb.kind === 'schema_time_machine') {
                    content = <SchemaTimeMachineTabView dbAssets={dbAssets} defaultAssetId={tabAsset?.id} />;
                  } else if (tb.kind === 'online_ddl') {
                    content = (
                      <OnlineDdlTabView
                        assets={dbAssets}
                        defaultAssetId={tabAsset?.id}
                        initialSql={tb.sql}
                        initialTicketId={tb.ticketId}
                      />
                    );
                  } else if (tb.kind === 'nosql_mq') {
                    content = <NoSqlMqBrowserTabView initialAssetId={tb.assetId} assets={assets} />;
                  } else if (tb.kind === 'objects_list') {
                    content = (<ProdWatermarkGuard asset={tabAsset}><ObjectsListTabView assetId={tabAsset?.id} title={tb.title} objects={tb.objects || []} onOpenTableData={treeActions.onOpenTableData} onOpenTableDesign={treeActions.onOpenTableDesign} onOpenObjectSource={treeActions.onOpenObjectSource} onSubmitTicket={treeActions.onSubmitTicket} /></ProdWatermarkGuard>);
                  } else {
                    const extNode = renderExtendedWorkbenchTab(tb, tabAsset, schemaMapByScope[tabScopeKey] ?? (tb.schema ? EMPTY_SCHEMA_MAP : schemaMapByScope[tabFallbackScopeKey] ?? EMPTY_SCHEMA_MAP), (s, t, aid) => handleNewQuery(s, t, aid || tabAsset?.id));
                    if (extNode) content = extNode;
                  }

                  const badgeAsset =
                    tb.kind === 'query' ||
                    tb.kind === 'table_data' ||
                    tb.kind === 'table_design' ||
                    tb.kind === 'object_source' ||
                    tb.kind === 'er_diagram' ||
                    tb.kind === 'objects_list'
                      ? tabAsset
                      : boundAsset;
                  const isProdTab = Boolean(
                    badgeAsset && (badgeAsset.envTier === 'prod' || badgeAsset.envTier === 'staging')
                  );

                  return {
                    key: tb.key,
                    label: (
                      <WorkspaceTabTooltip tab={tb} asset={badgeAsset}>
                        <span className={isProdTab ? 'qs-tab-label qs-tab-label--prod' : 'qs-tab-label'}>
                          {tabIcon(tb.kind)}
                          <span>{tb.title}</span>
                          {badgeAsset && (
                            <EnvBadge
                              env={badgeAsset.envTier}
                              style={{ fontSize: 10, lineHeight: '14px', padding: '0 4px' }}
                            />
                          )}
                        </span>
                      </WorkspaceTabTooltip>
                    ),
                    closable: true,
                    children: (
                      <Suspense fallback={<div style={{ padding: 48, textAlign: 'center' }}><Spin /></div>}>
                        <WorkspaceSplitHost mode={wsSplitMode} primary={content} secondary={(() => { const sec = tabs.find((x) => x.key === wsSecondaryKey); if (!sec || sec.key === tb.key) return null; const sa = dbAssets.find((a) => a.id === sec.assetId) || selectedAsset; return sec.kind === 'query' ? <QueryTabView tabKey={sec.key} asset={sa} dbAssets={dbAssets} database={sec.database || sa?.dbName} schema={sec.schema} sql={sec.sql || ''} onChangeSql={(ns) => setTabs((p) => p.map((x) => (x.key === sec.key ? { ...x, sql: ns } : x)))} onChangeAsset={() => {}} onChangeDatabase={() => {}} schemaCompletionMap={EMPTY_SCHEMA_MAP} onOpenHistory={() => setHistoryOpen(true)} onOpenInNewTab={(s, t) => handleNewQuery(s, t, sa?.id)} /> : renderExtendedWorkbenchTab(sec, sa, EMPTY_SCHEMA_MAP, (s, t, aid) => handleNewQuery(s, t, aid || sa?.id)) || <Card size="small" title={sec.title}><Typography.Text type="secondary">请切换为主窗查看此标签页，或选择 SQL 查询 / 构建器作为副窗</Typography.Text></Card>; })()} />
                      </Suspense>
                    )
                  };
                })}
              />
              )}
              </div>
            </div>
          }
        />
        </div>
        {aiDockHost ? createPortal(aiDockNode, aiDockHost) : aiDockNode}
      </div>

      <SqlHistoryDrawer
        open={historyOpen}
        assetId={selectedAsset?.id || null}
        dbAssets={dbAssets}
        onClose={() => setHistoryOpen(false)}
        onInsertSql={insertHistorySql}
        onOpenInNewTab={(sqlText, histAssetId) =>
          handleNewQuery(sqlText, undefined, histAssetId || selectedAsset?.id)
        }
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

      <BreakGlassModal
        open={breakGlassOpen}
        assets={assets}
        defaultAssetId={selectedAsset?.id}
        mfaRequired={bgMfaRequired}
        onClose={() => setBreakGlassOpen(false)}
        onActivated={() => {
          void loadBreakGlassState();
        }}
      />

      <WireProxyConnectModal
        open={wireProxyOpen}
        assets={assets}
        defaultAssetId={selectedAsset?.id}
        onClose={() => setWireProxyOpen(false)}
      />
    </>
  );
};
