import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ApartmentOutlined,
  ApiOutlined,
  ArrowDownOutlined,
  ArrowUpOutlined,
  CheckOutlined,
  ClusterOutlined,
  CodeOutlined,
  CopyOutlined,
  DatabaseOutlined,
  DeleteOutlined,
  DeploymentUnitOutlined,
  EditOutlined,
  ExclamationCircleOutlined,
  EyeOutlined,
  FieldNumberOutlined,
  FileSearchOutlined,
  FileTextOutlined,
  FolderAddOutlined,
  FolderOutlined,
  FolderOpenOutlined,
  FunctionOutlined,
  ImportOutlined,
  KeyOutlined,
  LineChartOutlined,
  MinusSquareOutlined,
  NumberOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  PushpinFilled,
  PushpinOutlined,
  ReloadOutlined,
  SafetyCertificateOutlined,
  ScheduleOutlined,
  SearchOutlined,
  SendOutlined,
  SettingOutlined,
  SortAscendingOutlined,
  SwapOutlined,
  TableOutlined,
  ThunderboltOutlined,
  ToolOutlined,
  UndoOutlined,
  UnorderedListOutlined,
  UserOutlined,
  VerticalAlignBottomOutlined,
  VerticalAlignTopOutlined,
  WarningOutlined
} from '@ant-design/icons';
import {
  Badge,
  Button,
  Checkbox,
  Dropdown,
  Empty,
  Input,
  Modal,
  Popover,
  Space,
  Spin,
  Switch,
  Tag,
  Tooltip,
  Tree,
  Typography,
  message
} from 'antd';
import type { MenuProps } from 'antd';
import type { DataNode, EventDataNode } from 'antd/es/tree';
import { useNavigate } from 'react-router-dom';
import { api, isAuthExpiredError } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type {
  AssetItem,
  CatalogNode,
  CatalogNodeKind,
  ConnectionSortMode,
  DependenciesResponse,
  ProjectItem,
  UserConnectionLayout
} from '../../types/api';
import { getGrantedDatabases, resolvePreferredDatabase } from '../../utils/assetScope';
import {
  DEFAULT_CONNECTION_LAYOUT,
  buildGroupedConnectionSections,
  createCustomGroup,
  deleteCustomGroup,
  hasCustomConnectionLayout,
  moveAssetToGroup,
  moveAssetWithinGroup,
  moveGroupByDelta,
  normalizeConnectionLayout,
  renameCustomGroup,
  reorderGroups,
  setLayoutSortMode,
  togglePinAsset,
  type GroupedConnectionSection
} from '../../utils/connectionLayout';
import { DbDriverIcon } from '../DbDriverIcon';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { canDdlAssetDirectly, canWriteAssetDirectly, resolveEngineFamily } from '../../utils/engineProfiles';
import { formatQualifiedSqlName } from '../../utils/sqlIdentifiers';

export interface CatalogTreeActions {
  onOpenTableData: (node: CatalogNode, asset?: AssetItem) => void;
  onOpenTableDesign: (node: CatalogNode, asset?: AssetItem) => void;
  onOpenCreateTable?: (asset: AssetItem, database?: string, schema?: string) => void;
  onOpenObjectSource: (node: CatalogNode, asset?: AssetItem) => void;
  onOpenObjectsList: (node: CatalogNode, objects: CatalogNode[], asset?: AssetItem) => void;
  onNewQuery: (
    sql?: string,
    title?: string,
    assetId?: string,
    database?: string,
    schema?: string
  ) => void;
  onGenerateSelect: (node: CatalogNode, asset?: AssetItem) => void | Promise<void>;
  onSubmitTicket: (sql: string, title?: string, assetId?: string, database?: string, schema?: string) => void;
  onOpenDataGenerator?: (asset: AssetItem, database?: string, schema?: string, table?: string) => void;
  onOpenOnlineDdl?: (asset: AssetItem, database?: string, schema?: string, table?: string, initialSql?: string) => void;
  onOpenErDiagram?: (asset: AssetItem, database?: string) => void;
  onOpenSshOps?: (asset: AssetItem) => void;
  onOpenRedis?: (asset: AssetItem, database?: string, section?: 'keys' | 'cli', createNew?: boolean) => void;
  onOpenMongo?: (
    asset: AssetItem,
    database?: string,
    collection?: string,
    section?: 'documents' | 'aggregation' | 'indexes' | 'command'
  ) => void;
  onOpenNoSql?: (asset: AssetItem) => void;
  onOpenInfra?: (asset: AssetItem) => void;
  onOpenEs?: (asset: AssetItem) => void;
  onOpenMq?: (asset: AssetItem) => void;
  onOpenConfig?: (asset: AssetItem) => void;
  onOpenGraph?: (asset: AssetItem, database?: string) => void;
  onOpenTimeSeries?: (asset: AssetItem, database?: string) => void;
  onEditAsset?: (asset: AssetItem) => void;
}

const isRedisDriver = (driverKey?: string) => (driverKey || '').toLowerCase().includes('redis');
const isMongoDriver = (driverKey?: string) => (driverKey || '').toLowerCase().includes('mongo');
const isNoSqlDriver = (driverKey?: string) => {
  const k = (driverKey || '').toLowerCase();
  return (
    k.includes('mongo') ||
    k.includes('kafka') ||
    k.includes('zookeeper') ||
    k === 'zk' ||
    k.includes('clickhouse') ||
    k === 'ch'
  );
};
const isInfraDriver = (driverKey?: string) => {
  const k = (driverKey || '').toLowerCase();
  return (
    k.includes('elastic') ||
    k.includes('opensearch') ||
    k.includes('nacos') ||
    k.includes('consul') ||
    k.includes('influx') ||
    k.includes('mqtt')
  );
};

interface CatalogTreePaneProps {
  assets: AssetItem[];
  projects: ProjectItem[];
  selectedAsset: AssetItem | null;
  onSelectAsset: (assetId: string) => void;
  selectedDb?: string;
  onSelectDb: (db: string) => void;
  selectedSchema?: string;
  onSelectSchema?: (schema?: string) => void;
  actions: CatalogTreeActions;
  onSchemaMapChange?: (assetId: string, database: string, map: Record<string, string[]>) => void;
  onCatalogObjectsChange?: (nodes: CatalogNode[]) => void;
}

type TreeNodeType = 'group' | 'connection' | 'catalog';

interface CatalogTreeDataNode extends DataNode {
  nodeType: TreeNodeType;
  groupId?: string;
  asset?: AssetItem;
  rawNode?: CatalogNode;
  children?: CatalogTreeDataNode[];
}

const SORT_MODE_LABELS: Record<ConnectionSortMode, string> = {
  custom: '自定义排序（支持拖拽）',
  name_asc: '按名称 A-Z',
  name_desc: '按名称 Z-A',
  env: '按环境（生产优先）',
  driver: '按数据库类型'
};

function catNodeKey(assetId: string, nodeId: string): string {
  return `cat:${assetId}::${nodeId}`;
}

function updateNodeChildren(
  list: CatalogNode[],
  targetId: string,
  children: CatalogNode[]
): CatalogNode[] {
  return list.map((node) => {
    if (node.id === targetId) {
      return { ...node, children };
    }
    if (node.children && node.children.length > 0) {
      return { ...node, children: updateNodeChildren(node.children, targetId, children) };
    }
    return node;
  });
}

function collectLoadedObjects(nodes: CatalogNode[], acc: CatalogNode[] = []): CatalogNode[] {
  for (const n of nodes) {
    if (
      n.kind === 'table' ||
      n.kind === 'view' ||
      n.kind === 'materialized_view' ||
      n.kind === 'mongoCollection' ||
      n.kind === 'function' ||
      n.kind === 'procedure' ||
      n.kind === 'package' ||
      n.kind === 'trigger'
    ) {
      acc.push(n);
    }
    if (n.children) {
      collectLoadedObjects(n.children, acc);
    }
  }
  return acc;
}

const COUNTABLE_FOLDER_KINDS = new Set([
  'tables',
  'views',
  'materializedViews',
  'functions',
  'procedures',
  'packages',
  'triggers',
  'sequences',
  'events'
]);

function isCountableFolderNode(node: CatalogNode): boolean {
  if (COUNTABLE_FOLDER_KINDS.has(node.kind)) return true;
  if (node.kind === 'folder' && node.folderKind && COUNTABLE_FOLDER_KINDS.has(node.folderKind)) {
    return true;
  }
  return false;
}

const CONTAINER_NODE_KINDS = new Set<CatalogNodeKind>([
  'database',
  'schema',
  'folder',
  'tables',
  'views',
  'materializedViews',
  'functions',
  'procedures',
  'packages',
  'triggers',
  'sequences',
  'events',
  'columns',
  'indexes',
  'foreignKeys',
  'checks',
  'tablespaces'
]);

function extractTableRowCount(props?: Record<string, unknown>): number | null {
  if (!props) return null;
  const candidateKeys = [
    'rowCount',
    'rows',
    'table_rows',
    'tableRows',
    'num_rows',
    'numRows',
    'n_live_tup',
    'reltuples',
    'estimatedRows'
  ];
  for (const key of candidateKeys) {
    const raw = props[key];
    if (raw === undefined || raw === null || raw === '') continue;
    const num = typeof raw === 'number' ? raw : Number(String(raw).trim());
    if (Number.isFinite(num) && num >= 0) {
      return Math.round(num);
    }
  }
  return null;
}

function formatCompactRowCount(count: number): string {
  if (count < 1000) return `${count}`;
  if (count < 1_000_000) {
    const v = count / 1000;
    return `${v >= 100 ? v.toFixed(0) : v.toFixed(1).replace(/\.0$/, '')}K`;
  }
  if (count < 1_000_000_000) {
    const v = count / 1_000_000;
    return `${v >= 100 ? v.toFixed(0) : v.toFixed(1).replace(/\.0$/, '')}M`;
  }
  const v = count / 1_000_000_000;
  return `${v.toFixed(1).replace(/\.0$/, '')}B`;
}

function formatTableDisplayName(rawName: string, hiddenPrefixes: string[]): string {
  if (!rawName || hiddenPrefixes.length === 0) return rawName;
  const lower = rawName.toLowerCase();
  for (const prefix of hiddenPrefixes) {
    if (prefix && lower.startsWith(prefix) && rawName.length > prefix.length) {
      return rawName.slice(prefix.length);
    }
  }
  return rawName;
}

const DRIVER_SHORT_LABELS: Array<[string, string]> = [
  ['oceanbase', 'OB'],
  ['dameng', 'DM8'],
  ['dm8', 'DM8'],
  ['elastic', 'ES'],
  ['vastbase', 'Vast'],
  ['highgo', 'HighGo'],
  ['kingbase', 'KingB'],
  ['opengauss', 'OGauss'],
  ['gauss', 'Gauss'],
  ['postgres', 'PG'],
  ['mysql', 'MySQL'],
  ['mariadb', 'Maria'],
  ['oracle', 'Oracle'],
  ['sqlite', 'SQLite'],
  ['mssql', 'MSSQL'],
  ['sqlserver', 'MSSQL'],
  ['clickhouse', 'CH'],
  ['influx', 'Influx'],
  ['redis', 'Redis'],
  ['mongo', 'Mongo'],
  ['tidb', 'TiDB'],
  ['doris', 'Doris'],
  ['starrocks', 'SR'],
  ['duckdb', 'Duck'],
  ['tdengine', 'TD'],
  ['kafka', 'Kafka'],
  ['zookeeper', 'ZK'],
  ['db2', 'Db2'],
  ['ssh', 'SSH']
];

function driverShortLabel(driverKey: string): string {
  const k = (driverKey || '').toLowerCase();
  for (const [needle, label] of DRIVER_SHORT_LABELS) {
    if (k.includes(needle)) return label;
  }
  return driverKey.toUpperCase().slice(0, 5) || 'DB';
}

export const CatalogTreePane: React.FC<CatalogTreePaneProps> = ({
  assets,
  projects,
  selectedAsset,
  onSelectAsset,
  selectedDb,
  onSelectDb,
  selectedSchema: _selectedSchema,
  onSelectSchema,
  actions,
  onSchemaMapChange,
  onCatalogObjectsChange
}) => {
  const {
    user,
    themeSpec,
    preferences,
    hasUserPreferencesOverride,
    updateUserPreferences,
    resetUserPreferences,
    refreshAssets,
    refreshProjects,
    setImportModalOpen,
    setAccessRequestModalOpen,
    hasCapability,
    canAccessAdmin
  } = useApp();
  const canManageAssets = hasCapability('assets:manage');
  const canWriteDirect = hasCapability('query:write_direct');
  const [hiddenPrefixDraft, setHiddenPrefixDraft] = useState(
    preferences.objectNavigation.hiddenTablePrefixes || ''
  );
  useEffect(() => {
    setHiddenPrefixDraft(preferences.objectNavigation.hiddenTablePrefixes || '');
  }, [preferences.objectNavigation.hiddenTablePrefixes]);
  const [depModal, setDepModal] = useState<{
    open: boolean;
    loading: boolean;
    assetName: string;
    objectName: string;
    error?: string;
    data?: DependenciesResponse | null;
  } | null>(null);
  const [tableOpModal, setTableOpModal] = useState<{
    mode: 'copy' | 'rename';
    asset: AssetItem;
    node: CatalogNode;
    newName: string;
    includeData: boolean;
    submitting: boolean;
  } | null>(null);
  const [tableOpPreviewSql, setTableOpPreviewSql] = useState<string>('');
  const [tableOpPreviewLoading, setTableOpPreviewLoading] = useState<boolean>(false);
  const [tableOpPreviewError, setTableOpPreviewError] = useState<string>('');

  useEffect(() => {
    if (!tableOpModal) {
      setTableOpPreviewSql('');
      setTableOpPreviewError('');
      setTableOpPreviewLoading(false);
      return;
    }
    const nextName = tableOpModal.newName.trim();
    const oldName = tableOpModal.node.table || tableOpModal.node.name;
    if (!nextName || nextName === oldName) {
      setTableOpPreviewSql('');
      setTableOpPreviewError('');
      setTableOpPreviewLoading(false);
      return;
    }
    let cancelled = false;
    const timer = window.setTimeout(() => {
      setTableOpPreviewLoading(true);
      setTableOpPreviewError('');
      const targetDb = tableOpModal.node.database || tableOpModal.asset.dbName;
      void api
        .generateTableActionSql(tableOpModal.asset.id, {
          database: targetDb,
          schema: tableOpModal.node.schema,
          table: oldName,
          kind: tableOpModal.node.kind,
          key: tableOpModal.node.rawKey,
          action:
            tableOpModal.mode === 'copy'
              ? tableOpModal.includeData
                ? 'copy_data'
                : 'copy_structure'
              : 'rename',
          targetName: nextName
        })
        .then((res) => {
          if (!cancelled) {
            setTableOpPreviewSql(res.sql.trim());
            setTableOpPreviewLoading(false);
          }
        })
        .catch((err) => {
          if (!cancelled) {
            setTableOpPreviewSql('');
            setTableOpPreviewError(err instanceof Error ? err.message : String(err));
            setTableOpPreviewLoading(false);
          }
        });
    }, 200);
    return () => {
      cancelled = true;
      window.clearTimeout(timer);
    };
  }, [
    tableOpModal?.asset.id,
    tableOpModal?.node.id,
    tableOpModal?.mode,
    tableOpModal?.includeData,
    tableOpModal?.newName
  ]);

  const layoutStorageKey = user?.id ? `quesail_conn_layout_v1:${user.id}` : 'quesail_conn_layout_v1:anon';
  const [connLayout, setConnLayout] = useState<UserConnectionLayout>(() => {
    try {
      const raw = localStorage.getItem(layoutStorageKey);
      if (raw) return normalizeConnectionLayout(JSON.parse(raw) as Partial<UserConnectionLayout>);
    } catch {
      // ignore local cache parse error
    }
    return DEFAULT_CONNECTION_LAYOUT;
  });
  const [groupModal, setGroupModal] = useState<{
    mode: 'create' | 'rename';
    groupId?: string;
    moveAssetId?: string;
    initialName: string;
  } | null>(null);
  const [groupNameInput, setGroupNameInput] = useState('');

  const [catalogByAsset, setCatalogByAsset] = useState<Record<string, CatalogNode[]>>({});
  const [loadingAssetIds, setLoadingAssetIds] = useState<Record<string, boolean>>({});
  const [loadedKeys, setLoadedKeys] = useState<string[]>([]);
  const [expandedKeys, setExpandedKeys] = useState<React.Key[]>([]);
  const [selectedNodeKey, setSelectedNodeKey] = useState<React.Key | null>(
    selectedAsset ? `conn:${selectedAsset.id}` : null
  );
  const [refreshingAll, setRefreshingAll] = useState(false);
  const [treeSearch, setTreeSearch] = useState('');

  useEffect(() => {
    let active = true;
    try {
      const cached = localStorage.getItem(layoutStorageKey);
      if (cached) {
        setConnLayout(normalizeConnectionLayout(JSON.parse(cached) as Partial<UserConnectionLayout>));
      } else {
        setConnLayout(DEFAULT_CONNECTION_LAYOUT);
      }
    } catch {
      setConnLayout(DEFAULT_CONNECTION_LAYOUT);
    }

    if (!user?.id) {
      return () => {
        active = false;
      };
    }

    void api
      .getMyConnectionLayout()
      .then((res) => {
        if (!active || !res?.layout) return;
        const normalized = normalizeConnectionLayout(res.layout);
        setConnLayout(normalized);
        try {
          localStorage.setItem(layoutStorageKey, JSON.stringify(normalized));
        } catch {
          // ignore storage quota errors
        }
      })
      .catch(() => {
        // fallback to localStorage cache silently
      });

    return () => {
      active = false;
    };
  }, [layoutStorageKey, user?.id]);

  const commitLayout = useCallback(
    (next: UserConnectionLayout, toastText?: string) => {
      const normalized = normalizeConnectionLayout(next);
      setConnLayout(normalized);
      try {
        localStorage.setItem(layoutStorageKey, JSON.stringify(normalized));
      } catch {
        // ignore storage quota errors
      }
      if (toastText) {
        message.success(toastText);
      }
      if (!user?.id) return;
      void api.saveMyConnectionLayout(normalized).catch((err) => {
        if (!isAuthExpiredError(err)) {
          message.warning('连接排序与分组保存失败，请稍后重试');
        }
      });
    },
    [layoutStorageKey, user?.id]
  );

  const handleResetLayout = useCallback(() => {
    setConnLayout(DEFAULT_CONNECTION_LAYOUT);
    try {
      localStorage.removeItem(layoutStorageKey);
    } catch {
      // ignore storage errors
    }
    message.success('已恢复默认分组与排序');
    if (!user?.id) return;
    void api.resetMyConnectionLayout().catch((err) => {
      if (!isAuthExpiredError(err)) {
        message.warning('重置服务端连接布局失败');
      }
    });
  }, [layoutStorageKey, user?.id]);

  useEffect(() => {
    const activeId = selectedAsset?.id;
    if (!activeId) {
      setSelectedNodeKey((prev) => {
        const s = prev ? String(prev) : '';
        return s.startsWith('conn:') || s.startsWith('cat:') ? null : prev;
      });
      return;
    }
    setSelectedNodeKey((prev) => {
      const s = prev ? String(prev) : '';
      if (s === `conn:${activeId}` || s.startsWith(`cat:${activeId}::`)) {
        return prev;
      }
      return `conn:${activeId}`;
    });
  }, [selectedAsset?.id]);

  const schemaMapByScopeRef = useRef<Record<string, Record<string, string[]>>>({});
  const groupsInitializedRef = useRef(false);
  const inFlightLoadRef = useRef<Set<string>>(new Set());
  const navigate = useNavigate();

  // Build grouped sections using per-user custom groups, ordering, and sorting
  const groupedSections = useMemo(
    () => buildGroupedConnectionSections(assets, projects, connLayout),
    [assets, projects, connLayout]
  );

  const openCreateGroupModal = useCallback((moveAssetId?: string) => {
    setGroupNameInput('');
    setGroupModal({
      mode: 'create',
      moveAssetId,
      initialName: ''
    });
  }, []);

  const openRenameGroupModal = useCallback((grp: GroupedConnectionSection) => {
    setGroupNameInput(grp.name);
    setGroupModal({
      mode: 'rename',
      groupId: grp.id,
      initialName: grp.name
    });
  }, []);

  const handleSubmitGroupModal = useCallback(() => {
    if (!groupModal) return;
    const trimmed = groupNameInput.trim();
    if (!trimmed) {
      message.warning('请输入分组名称');
      return;
    }
    if (groupModal.mode === 'create') {
      const { layout: next, groupId } = createCustomGroup(connLayout, groupedSections, trimmed, groupModal.moveAssetId);
      setExpandedKeys((prev) => {
        const key = `group:${groupId}`;
        return prev.includes(key) ? prev : [...prev, key];
      });
      commitLayout(next, groupModal.moveAssetId ? `已创建分组「${trimmed}」并移入连接` : `已创建分组「${trimmed}」`);
    } else if (groupModal.groupId) {
      const next = renameCustomGroup(connLayout, groupModal.groupId, trimmed);
      commitLayout(next, `已重命名为「${trimmed}」`);
    }
    setGroupModal(null);
  }, [commitLayout, connLayout, groupModal, groupNameInput, groupedSections]);

  // Expand top-level groups once when projects/assets first load
  useEffect(() => {
    if (!groupsInitializedRef.current && groupedSections.length > 0) {
      groupsInitializedRef.current = true;
      setExpandedKeys(groupedSections.map((g) => `group:${g.id}`));
    }
  }, [groupedSections]);

  // Aggregate loaded objects for CommandPalette
  useEffect(() => {
    const allObjs: CatalogNode[] = [];
    Object.values(catalogByAsset).forEach((nodes) => {
      collectLoadedObjects(nodes, allObjs);
    });
    onCatalogObjectsChange?.(allObjs);
  }, [catalogByAsset, onCatalogObjectsChange]);

  const iconForNode = useCallback(
    (kind: CatalogNodeKind, folderKind?: string, typeInfo?: string) => {
      const c = themeSpec.colors;
      switch (kind) {
        case 'connection':
        case 'database':
        case 'redisDatabase':
        case 'tablespaces':
          return <DatabaseOutlined style={{ color: c.accent }} />;
        case 'mongoCollection':
          return typeInfo === 'view' ? <EyeOutlined style={{ color: c.success }} /> : <TableOutlined style={{ color: c.accent }} />;
        case 'schema':
          return <ApartmentOutlined style={{ color: c.accentText }} />;
        case 'folder':
          if (folderKind === 'tables') return <TableOutlined style={{ color: c.accent }} />;
          if (folderKind === 'views' || folderKind === 'materializedViews') return <EyeOutlined style={{ color: c.success }} />;
          if (folderKind === 'functions' || folderKind === 'procedures') return <FunctionOutlined style={{ color: c.warning }} />;
          if (folderKind === 'triggers') return <ThunderboltOutlined style={{ color: c.warning }} />;
          if (folderKind === 'indexes') return <NumberOutlined style={{ color: c.accentText }} />;
          if (folderKind === 'foreignKeys') return <KeyOutlined style={{ color: c.warning }} />;
          return <FolderOpenOutlined style={{ color: c.textSecondary }} />;
        case 'tables':
        case 'table':
          return <TableOutlined style={{ color: c.accent }} />;
        case 'views':
        case 'materializedViews':
        case 'view':
        case 'materialized_view':
          return <EyeOutlined style={{ color: c.success }} />;
        case 'functions':
        case 'function':
          return <FunctionOutlined style={{ color: c.warning }} />;
        case 'procedures':
        case 'packages':
        case 'procedure':
        case 'package':
          return <CodeOutlined style={{ color: c.accentText }} />;
        case 'triggers':
        case 'trigger':
          return <ThunderboltOutlined style={{ color: c.warning }} />;
        case 'sequences':
        case 'sequence':
          return <FieldNumberOutlined style={{ color: c.textSecondary }} />;
        case 'events':
        case 'event':
          return <ScheduleOutlined style={{ color: c.textSecondary }} />;
        case 'serverAccounts':
        case 'user':
          return <UserOutlined style={{ color: c.textSecondary }} />;
        case 'columns':
        case 'column':
          return <UnorderedListOutlined style={{ color: c.textMuted }} />;
        case 'indexes':
        case 'index':
          return <NumberOutlined style={{ color: c.accentText }} />;
        case 'foreignKeys':
        case 'foreign_key':
          return <KeyOutlined style={{ color: c.warning }} />;
        case 'checks':
          return <SafetyCertificateOutlined style={{ color: c.textSecondary }} />;
        default:
          return <FileTextOutlined />;
      }
    },
    [themeSpec]
  );

  const prefetchFolderCounts = useCallback(
    async (asset: AssetItem, nodes: CatalogNode[], force = false) => {
      if (!preferences.objectNavigation.showCounts || !preferences.objectNavigation.prefetchCounts) {
        return;
      }
      if (isMongoDriver(asset.driverKey) || isRedisDriver(asset.driverKey)) {
        return;
      }
      const targets = nodes.filter(
        (n) => isCountableFolderNode(n) && (force || n.children === undefined)
      );
      if (targets.length === 0) return;

      const queue = [...targets];
      const concurrency = Math.min(4, queue.length);
      const workers = Array.from({ length: concurrency }, async () => {
        while (queue.length > 0) {
          const folderNode = queue.shift();
          if (!folderNode) break;
          const k = catNodeKey(asset.id, folderNode.id);
          if (inFlightLoadRef.current.has(k)) continue;
          inFlightLoadRef.current.add(k);
          try {
            const subRes = await api.getWorkbenchCatalog(asset.id, folderNode, force);
            const subChildren = subRes.nodes || [];
            setCatalogByAsset((prev) => ({
              ...prev,
              [asset.id]: updateNodeChildren(prev[asset.id] || [], folderNode.id, subChildren)
            }));
            setLoadedKeys((prev) => (prev.includes(k) ? prev : [...prev, k]));
          } catch {
            // background folder count prefetch is best-effort
          } finally {
            inFlightLoadRef.current.delete(k);
          }
        }
      });
      await Promise.all(workers);
    },
    [preferences.objectNavigation.prefetchCounts, preferences.objectNavigation.showCounts]
  );

  const loadConnectionCatalog = useCallback(
    async (asset: AssetItem, force = false) => {
      if (asset.assetKind !== 'database') return;
      if (!force && catalogByAsset[asset.id]) return;
      const connKey = `conn:${asset.id}`;
      if (inFlightLoadRef.current.has(connKey)) return;
      inFlightLoadRef.current.add(connKey);

      setLoadingAssetIds((prev) => ({ ...prev, [asset.id]: true }));
      try {
        const connNode: CatalogNode = {
          id: connKey,
          name: asset.assetName,
          kind: 'connection',
          database: asset.dbName
        };
        const res = await api.getWorkbenchCatalog(asset.id, connNode, force);
        const nodes = res.nodes || [];
        setCatalogByAsset((prev) => ({ ...prev, [asset.id]: nodes }));
        setLoadedKeys((prev) => (prev.includes(connKey) ? prev : [...prev, connKey]));
        void prefetchFolderCounts(asset, nodes, force);

        const firstReturnedDb = nodes.find((n) => n.kind === 'database')?.name;
        const activeDb = getGrantedDatabases(asset).restricted
          ? resolvePreferredDatabase(asset, res.currentDatabase || firstReturnedDb) || firstReturnedDb
          : res.currentDatabase || asset.dbName;
        if (activeDb && selectedAsset?.id === asset.id && activeDb !== selectedDb) {
          onSelectDb(activeDb);
        }

        // Seed schema completion map in background scoped by (assetId, database)
        if (!isMongoDriver(asset.driverKey)) {
          try {
            const scopeDb = activeDb || asset.dbName || '';
            const scopeKey = `${asset.id}::${scopeDb}`;
            const sc = await api.getWorkbenchSchema(asset.id, activeDb, force);
            const nextMap = { ...(schemaMapByScopeRef.current[scopeKey] || {}) };
            sc.tables.forEach((tb) => {
              const cols = tb.columns.map((c) => c.name);
              nextMap[`${tb.schema}.${tb.name}`] = cols;
              nextMap[tb.name] = cols;
            });
            schemaMapByScopeRef.current[scopeKey] = nextMap;
            onSchemaMapChange?.(asset.id, scopeDb, nextMap);
          } catch {
            // ignore optional completion error
          }
        }
      } catch (err) {
        setExpandedKeys((prev) => prev.filter((k) => k !== connKey));
        if (isAuthExpiredError(err)) return;
        showErrorModal({
          key: `catalog-err:${asset.id}`,
          title: `连接或加载 ${asset.assetName} 目录失败`,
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
        inFlightLoadRef.current.delete(connKey);
        setLoadingAssetIds((prev) => ({ ...prev, [asset.id]: false }));
      }
    },
    [canAccessAdmin, canManageAssets, catalogByAsset, navigate, onSchemaMapChange, onSelectDb, prefetchFolderCounts, selectedAsset?.id, selectedDb]
  );

  const handleLoadData = async (treeNode: EventDataNode<CatalogTreeDataNode>) => {
    if (treeNode.nodeType === 'group') return;

    if (treeNode.nodeType === 'connection' && treeNode.asset) {
      await loadConnectionCatalog(treeNode.asset, false);
      return;
    }

    if (treeNode.nodeType === 'catalog' && treeNode.asset && treeNode.rawNode) {
      const { asset, rawNode } = treeNode;
      if (rawNode.children && rawNode.children.length > 0) return;
      const k = catNodeKey(asset.id, rawNode.id);
      if (inFlightLoadRef.current.has(k)) return;
      inFlightLoadRef.current.add(k);
      try {
        const res = await api.getWorkbenchCatalog(asset.id, rawNode);
        const children = res.nodes || [];
        setCatalogByAsset((prev) => ({
          ...prev,
          [asset.id]: updateNodeChildren(prev[asset.id] || [], rawNode.id, children)
        }));
        setLoadedKeys((prev) => (prev.includes(k) ? prev : [...prev, k]));
        if (rawNode.kind === 'database' || rawNode.kind === 'schema') {
          void prefetchFolderCounts(asset, children, false);
        }

        if (
          ((rawNode.kind === 'folder' && rawNode.folderKind === 'columns') || rawNode.kind === 'columns') &&
          rawNode.table
        ) {
          const scopeDb = rawNode.database || asset.dbName || '';
          const scopeKey = `${asset.id}::${scopeDb}`;
          const colNames = children.map((c) => c.name);
          const nextMap = { ...(schemaMapByScopeRef.current[scopeKey] || {}) };
          if (rawNode.schema) {
            nextMap[`${rawNode.schema}.${rawNode.table}`] = colNames;
          }
          nextMap[rawNode.table] = colNames;
          schemaMapByScopeRef.current[scopeKey] = nextMap;
          onSchemaMapChange?.(asset.id, scopeDb, nextMap);
        }
      } catch (err) {
        setExpandedKeys((prev) => prev.filter((itemKey) => itemKey !== k));
        if (!isAuthExpiredError(err)) {
          showErrorModal({
            key: `catalog-node-err:${asset.id}`,
            title: `加载 ${asset.assetName} 子节点失败`,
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
        }
      } finally {
        inFlightLoadRef.current.delete(k);
      }
    }
  };

  const handleCopyDdl = useCallback(
    async (asset: AssetItem, node: CatalogNode) => {
      try {
        if (node.kind === 'table') {
          const detail = await api.getTableDetail(asset.id, {
            database: node.database || asset.dbName,
            schema: node.schema || 'public',
            table: node.table || node.name
          });
          const preview = await api.previewTableDdl(asset.id, {
            database: node.database || asset.dbName,
            schema: node.schema || 'public',
            table: node.table || node.name,
            draft: detail
          });
          await navigator.clipboard?.writeText(preview.ddl);
          message.success(`已复制 ${node.name} DDL`);
          return;
        }
        const src = await api.getObjectSource(asset.id, node);
        await navigator.clipboard?.writeText(src.ddl || src.sourceSql);
        message.success(`已复制 ${node.name} DDL`);
      } catch (err) {
        showErrorModal({
          key: `catalog-ddl-err:${asset.id}:${node.name}`,
          title: `获取 ${node.name} DDL 失败`,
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
      }
    },
    [canAccessAdmin, canManageAssets, navigate]
  );

  const handleOpenObjectsList = useCallback(
    async (asset: AssetItem, node: CatalogNode) => {
      let objects = node.children || [];
      if (objects.length === 0) {
        try {
          const res = await api.getWorkbenchCatalog(asset.id, node);
          objects = res.nodes || [];
          setCatalogByAsset((prev) => ({
            ...prev,
            [asset.id]: updateNodeChildren(prev[asset.id] || [], node.id, objects)
          }));
        } catch {
          objects = [];
        }
      }
      if (node.kind === 'schema') {
        const collected: CatalogNode[] = [];
        for (const ch of objects) {
          if (
            ch.kind === 'folder' ||
            ch.kind === 'tables' ||
            ch.kind === 'views' ||
            ch.kind === 'materializedViews' ||
            ch.kind === 'functions' ||
            ch.kind === 'procedures' ||
            ch.kind === 'packages' ||
            ch.kind === 'triggers' ||
            ch.kind === 'sequences' ||
            ch.kind === 'events'
          ) {
            if (ch.children && ch.children.length > 0) {
              collected.push(...ch.children);
            } else {
              try {
                const subRes = await api.getWorkbenchCatalog(asset.id, ch);
                collected.push(...(subRes.nodes || []));
              } catch {
                // ignore
              }
            }
          } else {
            collected.push(ch);
          }
        }
        actions.onOpenObjectsList(node, collected, asset);
        return;
      }
      actions.onOpenObjectsList(node, objects, asset);
    },
    [actions]
  );

  const handleRefreshCatalogNode = useCallback(
    async (asset: AssetItem, node: CatalogNode) => {
      const k = catNodeKey(asset.id, node.id);
      if (inFlightLoadRef.current.has(k)) return;
      inFlightLoadRef.current.add(k);
      try {
        const res = await api.getWorkbenchCatalog(asset.id, node, true);
        const children = res.nodes || [];
        setCatalogByAsset((prev) => ({
          ...prev,
          [asset.id]: updateNodeChildren(prev[asset.id] || [], node.id, children)
        }));
        setLoadedKeys((prev) => (prev.includes(k) ? prev : [...prev, k]));
        if (node.kind === 'database' || node.kind === 'schema') {
          void prefetchFolderCounts(asset, children, true);
        }
        message.success(`已刷新 ${node.name}`);
      } catch (err) {
        if (!isAuthExpiredError(err)) {
          showErrorModal({
            key: `catalog-refresh-err:${asset.id}:${node.id}`,
            title: `刷新 ${node.name} 失败`,
            error: err,
            asset
          });
        }
      } finally {
        inFlightLoadRef.current.delete(k);
      }
    },
    [prefetchFolderCounts]
  );

  const handleViewDependencies = useCallback(
    async (asset: AssetItem, node: CatalogNode) => {
      const objName = node.table || node.name;
      setDepModal({
        open: true,
        loading: true,
        assetName: asset.assetName,
        objectName: node.schema ? `${node.schema}.${objName}` : objName,
        data: null
      });
      try {
        const res = await api.getObjectDependencies(asset.id, node.database || asset.dbName);
        setDepModal((prev) => (prev ? { ...prev, loading: false, data: res } : null));
      } catch (err) {
        setDepModal((prev) =>
          prev
            ? {
                ...prev,
                loading: false,
                error: err instanceof Error ? err.message : String(err)
              }
            : null
        );
      }
    },
    []
  );

  const handleGenerateDmlTemplate = useCallback(
    async (kind: 'count' | 'insert' | 'update' | 'delete', asset: AssetItem, node: CatalogNode) => {
      onSelectAsset(asset.id);
      const objName = node.table || node.name;
      const targetDb = node.database || asset.dbName;
      try {
        const res = await api.generateStatementTemplate(asset.id, {
          database: targetDb,
          schema: node.schema,
          table: objName,
          kind: node.kind === 'materialized_view' ? 'materializedView' : node.kind,
          key: node.rawKey,
          template: kind
        });
        actions.onNewQuery(res.sql.trim(), `${kind.toUpperCase()} ${objName}`, asset.id, targetDb, node.schema);
      } catch (err) {
        if (isAuthExpiredError(err)) return;
        showErrorModal({
          key: `stmt-tpl-${kind}:${asset.id}:${objName}`,
          title: `生成 ${objName} ${kind.toUpperCase()} 模板失败`,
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
      }
    },
    [actions, canAccessAdmin, canManageAssets, navigate, onSelectAsset]
  );

  const handleGenerateCallSql = useCallback(
    async (asset: AssetItem, node: CatalogNode) => {
      onSelectAsset(asset.id);
      const objName = node.table || node.name;
      const targetDb = node.database || asset.dbName;
      try {
        const res = await api.generateTableActionSql(asset.id, {
          database: targetDb,
          schema: node.schema,
          table: objName,
          kind: node.kind === 'materialized_view' ? 'materializedView' : node.kind,
          key: node.rawKey,
          action: 'call'
        });
        actions.onNewQuery(res.sql.trim(), `CALL ${objName}`, asset.id, targetDb, node.schema);
      } catch (err) {
        if (isAuthExpiredError(err)) return;
        showErrorModal({
          key: `stmt-tpl-call:${asset.id}:${objName}`,
          title: `生成 ${objName} 调用语句失败`,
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
      }
    },
    [actions, canAccessAdmin, canManageAssets, navigate, onSelectAsset]
  );

  const handleDangerousObjectAction = useCallback(
    async (action: 'truncate' | 'drop' | 'refresh_mv', asset: AssetItem, node: CatalogNode) => {
      const objName = node.table || node.name;
      const fullName = node.schema ? `${node.schema}.${objName}` : objName;
      const targetDb = node.database || asset.dbName;
      const actionLabel =
        action === 'truncate'
          ? `清空表 ${fullName}`
          : action === 'refresh_mv'
          ? `刷新物化视图 ${fullName}`
          : `删除对象 ${fullName}`;

      let sql = '';
      try {
        const res = await api.generateTableActionSql(asset.id, {
          database: targetDb,
          schema: node.schema,
          table: objName,
          kind: node.kind === 'materialized_view' ? 'materializedView' : node.kind,
          key: node.rawKey,
          action
        });
        sql = res.sql.trim();
      } catch (err) {
        if (!isAuthExpiredError(err)) {
          showErrorModal({
            key: `obj-op-sql-err:${asset.id}:${fullName}`,
            title: `生成${actionLabel} SQL 失败`,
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
        }
        return;
      }

      const directAllowed =
        action === 'truncate' || action === 'refresh_mv'
          ? canWriteAssetDirectly(asset, canWriteDirect, targetDb)
          : canDdlAssetDirectly(asset, canWriteDirect, canManageAssets, targetDb);

      if (!directAllowed) {
        actions.onSubmitTicket(sql, actionLabel, asset.id, targetDb, node.schema);
        return;
      }

      Modal.confirm({
        title: `确认${actionLabel}`,
        icon: <ExclamationCircleOutlined />,
        content: (
          <div style={{ display: 'flex', flexDirection: 'column', gap: 6, marginTop: 6 }}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              将直接在开发环境「{asset.assetName}」执行以下语句，请确认无误：
            </Typography.Text>
            <pre
              className="qs-mono"
              style={{
                margin: 0,
                padding: 8,
                borderRadius: 4,
                fontSize: 12,
                backgroundColor: themeSpec.colors.bgSubtle,
                border: `1px solid ${themeSpec.colors.borderSubtle}`,
                whiteSpace: 'pre-wrap'
              }}
            >
              {sql}
            </pre>
          </div>
        ),
        okText: '确认执行',
        okButtonProps: { danger: action !== 'refresh_mv' },
        cancelText: '取消',
        onOk: async () => {
          try {
            await api.runWorkbenchQuery(asset.id, {
              database: targetDb,
              schema: node.schema,
              sql,
              maxRows: 1
            });
            message.success(`已完成：${actionLabel}`);
            void loadConnectionCatalog(asset, true);
          } catch (err) {
            if (!isAuthExpiredError(err)) {
              showErrorModal({
                key: `obj-op-err:${asset.id}:${fullName}`,
                title: `${actionLabel}失败`,
                error: err,
                asset
              });
            }
          }
        }
      });
    },
    [
      actions,
      canAccessAdmin,
      canManageAssets,
      canWriteDirect,
      loadConnectionCatalog,
      navigate,
      themeSpec.colors.bgSubtle,
      themeSpec.colors.borderSubtle
    ]
  );

  const pinnedSet = useMemo(() => new Set(connLayout.pinnedAssetIds), [connLayout.pinnedAssetIds]);

  const buildGroupContextMenu = useCallback(
    (grp: GroupedConnectionSection, idx: number, total: number): MenuProps['items'] => {
      const items: MenuProps['items'] = [
        {
          key: 'grp_create',
          icon: <FolderAddOutlined />,
          label: '新建自定义分组',
          onClick: () => openCreateGroupModal()
        },
        {
          key: 'grp_move_up',
          icon: <ArrowUpOutlined />,
          label: '上移分组',
          disabled: idx <= 0,
          onClick: () => commitLayout(moveGroupByDelta(connLayout, groupedSections, grp.id, -1))
        },
        {
          key: 'grp_move_down',
          icon: <ArrowDownOutlined />,
          label: '下移分组',
          disabled: idx >= total - 1,
          onClick: () => commitLayout(moveGroupByDelta(connLayout, groupedSections, grp.id, 1))
        }
      ];

      if (grp.isCustom) {
        items.push({ type: 'divider' });
        items.push({
          key: 'grp_rename',
          icon: <EditOutlined />,
          label: '重命名分组',
          onClick: () => openRenameGroupModal(grp)
        });
        items.push({
          key: 'grp_delete',
          icon: <DeleteOutlined />,
          danger: true,
          label: '删除分组',
          onClick: () => {
            Modal.confirm({
              title: `删除自定义分组「${grp.name}」`,
              content: '仅删除个人分组，组内连接将归回原所属分组，不会删除实际资产。',
              okText: '删除',
              okButtonProps: { danger: true },
              cancelText: '取消',
              onOk: () => commitLayout(deleteCustomGroup(connLayout, grp.id), `已删除分组「${grp.name}」`)
            });
          }
        });
      }

      items.push({ type: 'divider' });
      items.push({
        key: 'grp_reset_layout',
        icon: <UndoOutlined />,
        label: '恢复默认分组与排序',
        disabled: !hasCustomConnectionLayout(connLayout),
        onClick: handleResetLayout
      });
      return items;
    },
    [commitLayout, connLayout, groupedSections, handleResetLayout, openCreateGroupModal, openRenameGroupModal]
  );

  const buildConnectionContextMenu = useCallback(
    (asset: AssetItem, groupId: string): MenuProps['items'] => {
      const items: MenuProps['items'] = [];
      const family = resolveEngineFamily(asset.driverKey, asset.assetKind);

      if (asset.assetKind === 'database') {
        if (family === 'mongo') {
          items.push({
            key: 'conn_open_mongo',
            icon: <DatabaseOutlined />,
            label: '打开 MongoDB 工作台',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenMongo?.(asset, asset.dbName, undefined, 'documents');
            }
          });
          items.push({
            key: 'conn_open_mongo_cmd',
            icon: <CodeOutlined />,
            label: '打开 Mongo 命令控制台',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenMongo?.(asset, asset.dbName, undefined, 'command');
            }
          });
        } else if (family === 'graph') {
          items.push({
            key: 'conn_open_graph',
            icon: <DeploymentUnitOutlined />,
            label: '打开图数据库工作台',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenGraph?.(asset, asset.dbName);
            }
          });
        } else if (family === 'timeseries') {
          items.push({
            key: 'conn_open_ts',
            icon: <LineChartOutlined />,
            label: '打开时序监控台',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenTimeSeries?.(asset, asset.dbName);
            }
          });
        } else if (family === 'search') {
          items.push({
            key: 'conn_open_es',
            icon: <FileSearchOutlined />,
            label: '打开 ES 检索控制台',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenEs?.(asset);
            }
          });
        } else if (family === 'mq') {
          items.push({
            key: 'conn_open_mq',
            icon: <ClusterOutlined />,
            label: '打开消息队列控制台',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenMq?.(asset);
            }
          });
        } else if (family === 'config') {
          items.push({
            key: 'conn_open_config',
            icon: <ApartmentOutlined />,
            label: '打开配置与注册中心',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenConfig?.(asset);
            }
          });
        } else if (family === 'sql') {
          items.push({
            key: 'conn_new_query',
            icon: <PlusOutlined />,
            label: '新建查询',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onNewQuery(undefined, undefined, asset.id);
            }
          });
        }
        if (family !== 'redis' && family !== 'search' && family !== 'mq' && family !== 'config') {
          items.push({
            key: 'conn_refresh',
            icon: <ReloadOutlined />,
            label: '刷新目录',
            onClick: () => {
              onSelectAsset(asset.id);
              const connKey = `conn:${asset.id}`;
              setExpandedKeys((prev) => (prev.includes(connKey) ? prev : [...prev, connKey]));
              void loadConnectionCatalog(asset, true);
            }
          });
        }
      }

      if (isNoSqlDriver(asset.driverKey) && family !== 'mongo' && family !== 'mq' && family !== 'config') {
        items.push({
          key: 'conn_open_nosql',
          icon: <DatabaseOutlined />,
          label: '打开 NoSQL 浏览',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenNoSql?.(asset);
          }
        });
      }

      if (
        isInfraDriver(asset.driverKey) &&
        family !== 'search' &&
        family !== 'config' &&
        family !== 'mq' &&
        family !== 'timeseries'
      ) {
        items.push({
          key: 'conn_open_infra',
          icon: <ApiOutlined />,
          label: '打开基础设施面板',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenInfra?.(asset);
          }
        });
      }

      if (asset.assetKind === 'ssh') {
        items.push({
          key: 'conn_open_ssh',
          icon: <CodeOutlined />,
          label: '打开 SSH 终端',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenSshOps?.(asset);
          }
        });
      }

      if (canManageAssets) {
        items.push({
          key: 'conn_edit',
          icon: <EditOutlined />,
          label: '编辑连接 / 填写密码',
          onClick: () => actions.onEditAsset?.(asset)
        });
      }

      items.push({
        key: 'conn_test',
        icon: <ApiOutlined />,
        label: '测试连通性',
        onClick: async () => {
          try {
            const res = await api.testAsset(asset.id);
            if (res.ok) {
              message.success(`${asset.assetName}: ${res.message}${res.latencyMs ? ` (${res.latencyMs}ms)` : ''}`);
            } else {
              showErrorModal({
                key: `catalog-conn-test:${asset.id}`,
                title: `${asset.assetName} 连通性测试未通过`,
                error: res.message || '连通性测试失败',
                asset,
                canManageAssets,
                onEditAsset: canManageAssets
                  ? (targetAsset) => navigate('/admin', { state: { tab: 'assets', editAssetId: targetAsset.id } })
                  : undefined,
                onOpenDrivers: canAccessAdmin
                  ? (drvKey) => navigate('/admin', { state: { tab: 'drivers', driverKey: drvKey || asset.driverKey } })
                  : undefined
              });
            }
          } catch (err) {
              showErrorModal({
                key: `catalog-conn-test:${asset.id}`,
                title: `${asset.assetName} 连通性测试失败`,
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
            }
          }
        });

      const isPinned = pinnedSet.has(asset.id);
      const sec = groupedSections.find((g) => g.id === groupId);
      const idxInGroup = sec ? sec.items.findIndex((item) => item.id === asset.id) : -1;
      const totalInGroup = sec ? sec.items.length : 0;

      items.push({ type: 'divider' });
      items.push({
        key: 'conn_pin_toggle',
        icon: isPinned ? <PushpinFilled /> : <PushpinOutlined />,
        label: isPinned ? '取消置顶' : '置顶此连接',
        onClick: () => {
          const { layout: next, pinned } = togglePinAsset(connLayout, asset.id);
          commitLayout(next, pinned ? `已置顶「${asset.assetName}」` : `已取消置顶「${asset.assetName}」`);
        }
      });
      items.push({
        key: 'conn_move_group',
        icon: <SwapOutlined />,
        label: '移动到分组',
        children: [
          ...groupedSections.map((grp) => ({
            key: `conn_move_to:${grp.id}`,
            icon: grp.id === groupId ? <CheckOutlined /> : grp.isCustom ? <FolderAddOutlined /> : <FolderOutlined />,
            label: grp.isCustom ? `${grp.name}（自定义）` : grp.name,
            disabled: grp.id === groupId,
            onClick: () => {
              const next = moveAssetToGroup(connLayout, groupedSections, asset.id, grp.id);
              const targetKey = `group:${grp.id}`;
              setExpandedKeys((prev) => (prev.includes(targetKey) ? prev : [...prev, targetKey]));
              commitLayout(next, `已移动到「${grp.name}」`);
            }
          })),
          { type: 'divider' as const },
          {
            key: 'conn_move_new_group',
            icon: <PlusOutlined />,
            label: '新建分组并移入',
            onClick: () => openCreateGroupModal(asset.id)
          }
        ]
      });
      items.push({
        key: 'conn_order_submenu',
        icon: <SortAscendingOutlined />,
        label: '调整排序',
        children: [
          {
            key: 'conn_order_top',
            icon: <VerticalAlignTopOutlined />,
            label: '移到分组顶部',
            disabled: idxInGroup <= 0,
            onClick: () => commitLayout(moveAssetWithinGroup(connLayout, groupedSections, asset.id, groupId, 'top'))
          },
          {
            key: 'conn_order_up',
            icon: <ArrowUpOutlined />,
            label: '上移一位',
            disabled: idxInGroup <= 0,
            onClick: () => commitLayout(moveAssetWithinGroup(connLayout, groupedSections, asset.id, groupId, 'up'))
          },
          {
            key: 'conn_order_down',
            icon: <ArrowDownOutlined />,
            label: '下移一位',
            disabled: idxInGroup < 0 || idxInGroup >= totalInGroup - 1,
            onClick: () => commitLayout(moveAssetWithinGroup(connLayout, groupedSections, asset.id, groupId, 'down'))
          },
          {
            key: 'conn_order_bottom',
            icon: <VerticalAlignBottomOutlined />,
            label: '移到分组底部',
            disabled: idxInGroup < 0 || idxInGroup >= totalInGroup - 1,
            onClick: () => commitLayout(moveAssetWithinGroup(connLayout, groupedSections, asset.id, groupId, 'bottom'))
          }
        ]
      });

      return items;
    },
    [
      actions,
      canAccessAdmin,
      canManageAssets,
      commitLayout,
      connLayout,
      groupedSections,
      loadConnectionCatalog,
      navigate,
      onSelectAsset,
      openCreateGroupModal,
      pinnedSet
    ]
  );

  const buildObjectContextMenu = useCallback(
    (asset: AssetItem, node: CatalogNode): MenuProps['items'] => {
      const fullName = node.schema ? `${node.schema}.${node.table || node.name}` : node.table || node.name;
      const isMongoAsset = isMongoDriver(asset.driverKey);
      const isMongoCol = node.kind === 'mongoCollection';
      const isDataObj = node.kind === 'table' || node.kind === 'view' || node.kind === 'materialized_view';
      const isTable = node.kind === 'table';
      const isSourceObj =
        isDataObj ||
        node.kind === 'function' ||
        node.kind === 'procedure' ||
        node.kind === 'package' ||
        node.kind === 'trigger' ||
        node.kind === 'sequence' ||
        node.kind === 'event';
      const isContainer =
        (isMongoAsset && node.kind === 'database') ||
        node.kind === 'schema' ||
        node.kind === 'folder' ||
        node.kind === 'tables' ||
        node.kind === 'views' ||
        node.kind === 'materializedViews' ||
        node.kind === 'functions' ||
        node.kind === 'procedures' ||
        node.kind === 'packages' ||
        node.kind === 'triggers' ||
        node.kind === 'sequences' ||
        node.kind === 'events' ||
        node.kind === 'tablespaces';

      const items: MenuProps['items'] = [];

      if (isMongoCol) {
        const colName = node.table || node.name;
        const dbName = node.database || asset.dbName;
        items.push({
          key: 'mongo_find_docs',
          icon: <TableOutlined />,
          label: '打开文档浏览器',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenMongo?.(asset, dbName, colName, 'documents');
          }
        });
        items.push({
          key: 'mongo_agg',
          icon: <CodeOutlined />,
          label: '打开聚合管道',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenMongo?.(asset, dbName, colName, 'aggregation');
          }
        });
        items.push({
          key: 'mongo_list_indexes',
          icon: <NumberOutlined />,
          label: '查看索引与 Explain',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenMongo?.(asset, dbName, colName, 'indexes');
          }
        });
        items.push({
          key: 'mongo_console',
          icon: <CodeOutlined />,
          label: '打开命令控制台',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenMongo?.(asset, dbName, colName, 'command');
          }
        });
      }

      if (isMongoAsset && node.kind === 'database') {
        const dbName = node.database || node.name;
        items.push({ key: 'mongo_db_open_wb', icon: <DatabaseOutlined />, label: '打开 MongoDB 工作台', onClick: () => { onSelectAsset(asset.id); actions.onOpenMongo?.(asset, dbName, undefined, 'documents'); } });
        items.push({ key: 'mongo_db_open_cmd', icon: <CodeOutlined />, label: '打开 Mongo 命令控制台', onClick: () => { onSelectAsset(asset.id); actions.onOpenMongo?.(asset, dbName, undefined, 'command'); } });
      }
      if (node.kind === 'redisDatabase' || (isRedisDriver(asset.driverKey) && node.kind === 'database')) {
        const dbName = node.database || node.name;
        items.push({ key: 'redis_new_query', icon: <PlusOutlined />, label: '新建查询', onClick: () => { onSelectAsset(asset.id); actions.onOpenRedis?.(asset, dbName, 'keys', true); } });
        items.push({ key: 'redis_open_cli', icon: <CodeOutlined />, label: '打开命令终端', onClick: () => { onSelectAsset(asset.id); actions.onOpenRedis?.(asset, dbName, 'cli', true); } });
      }

      if (isDataObj) {
        items.push({
          key: 'open_data',
          icon: <TableOutlined />,
          label: '打开表数据',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenTableData(node, asset);
          }
        });
      }
      if (isTable) {
        items.push({
          key: 'design_table',
          icon: <ToolOutlined />,
          label: '设计表 / 查看结构',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenTableDesign(node, asset);
          }
        });
      }
      if (isContainer) {
        items.push({
          key: 'refresh_node',
          icon: <ReloadOutlined />,
          label: '刷新目录',
          onClick: () => void handleRefreshCatalogNode(asset, node)
        });
        items.push({
          key: 'objects_list',
          icon: <UnorderedListOutlined />,
          label: '查看对象列表',
          onClick: () => {
            onSelectAsset(asset.id);
            void handleOpenObjectsList(asset, node);
          }
        });
      }
      if (isSourceObj) {
        items.push({
          key: 'view_source',
          icon: <EditOutlined />,
          label: '查看源码 / DDL',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenObjectSource(node, asset);
          }
        });
        items.push({
          key: 'copy_ddl',
          icon: <CopyOutlined />,
          label: '复制 DDL',
          onClick: () => void handleCopyDdl(asset, node)
        });
      }

      if (items.length > 0) {
        items.push({ type: 'divider' });
      }

      const objName = node.table || node.name;
      const targetDb = node.database || asset.dbName;
      const quotedFullName = formatQualifiedSqlName([node.schema, objName], asset.driverKey);

      if (!isMongoAsset && !isRedisDriver(asset.driverKey)) {
        items.push({
          key: 'new_query',
          icon: <PlusOutlined />,
          label: '新建查询',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onNewQuery(undefined, undefined, asset.id, targetDb, node.schema);
          }
        });
        if (
          isContainer &&
          (node.kind === 'tables' ||
            (node.kind === 'folder' && node.folderKind === 'tables') ||
            node.kind === 'schema' ||
            node.kind === 'database')
        ) {
          const schemaPrefix = node.schema ? formatQualifiedSqlName([node.schema], asset.driverKey) + '.' : '';
          if (actions.onOpenCreateTable) {
            items.push({
              key: 'create_table_visual',
              icon: <TableOutlined />,
              label: '图形化新建表',
              onClick: () => {
                onSelectAsset(asset.id);
                actions.onOpenCreateTable?.(asset, targetDb, node.schema);
              }
            });
          }
          items.push({
            key: 'new_table_sql',
            icon: <CodeOutlined />,
            label: '新建表 (SQL 模板)',
            onClick: () => {
              onSelectAsset(asset.id);
              const tpl = `-- 在 ${node.schema || targetDb || asset.assetName} 中新建表\nCREATE TABLE ${schemaPrefix}new_table (\n  id BIGINT PRIMARY KEY,\n  name VARCHAR(128) NOT NULL,\n  created_at TIMESTAMP\n);`;
              actions.onNewQuery(tpl, '新建表 DDL', asset.id, targetDb, node.schema);
            }
          });
          if (actions.onOpenErDiagram) {
            items.push({
              key: 'open_er_diagram',
              icon: <DeploymentUnitOutlined />,
              label: '查看 ER 模型图',
              onClick: () => {
                onSelectAsset(asset.id);
                actions.onOpenErDiagram?.(asset, targetDb);
              }
            });
          }
        }
      }

      if (isDataObj) {
        items.push({
          key: 'gen_sql_submenu',
          icon: <CodeOutlined />,
          label: '生成 SQL',
          children: [
            {
              key: 'gen_select',
              label: 'SELECT 查询',
              onClick: () => {
                onSelectAsset(asset.id);
                void actions.onGenerateSelect(node, asset);
              }
            },
            {
              key: 'gen_count',
              label: 'COUNT 行数统计',
              onClick: () => {
                void handleGenerateDmlTemplate('count', asset, node);
              }
            },
            ...(isTable
              ? [
                  {
                    key: 'gen_insert',
                    label: 'INSERT 模板',
                    onClick: () => {
                      void handleGenerateDmlTemplate('insert', asset, node);
                    }
                  },
                  {
                    key: 'gen_update',
                    label: 'UPDATE 模板',
                    onClick: () => {
                      void handleGenerateDmlTemplate('update', asset, node);
                    }
                  },
                  {
                    key: 'gen_delete',
                    label: 'DELETE 模板',
                    onClick: () => {
                      void handleGenerateDmlTemplate('delete', asset, node);
                    }
                  }
                ]
              : [])
          ]
        });
      } else if (!isMongoAsset && (node.kind === 'function' || node.kind === 'procedure')) {
        items.push({
          key: 'gen_call_sql',
          icon: <PlayCircleOutlined />,
          label: '生成调用语句',
          onClick: () => {
            void handleGenerateCallSql(asset, node);
          }
        });
      }

      if (isTable && !isMongoAsset) {
        items.push({
          key: 'copy_table',
          icon: <CopyOutlined />,
          label: '复制表',
          onClick: () =>
            setTableOpModal({
              mode: 'copy',
              asset,
              node,
              newName: `${objName}_copy`,
              includeData: true,
              submitting: false
            })
        });
        items.push({
          key: 'rename_table',
          icon: <EditOutlined />,
          label: '重命名表',
          onClick: () =>
            setTableOpModal({
              mode: 'rename',
              asset,
              node,
              newName: objName,
              includeData: false,
              submitting: false
            })
        });
        if (actions.onOpenDataGenerator) {
          items.push({
            key: 'gen_test_data',
            icon: <ThunderboltOutlined />,
            label: '生成测试数据',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenDataGenerator?.(asset, targetDb, node.schema, objName);
            }
          });
        }
        if (actions.onOpenOnlineDdl) {
          items.push({
            key: 'open_online_ddl',
            icon: <SwapOutlined />,
            label: '无锁 DDL 变更',
            onClick: () => {
              onSelectAsset(asset.id);
              actions.onOpenOnlineDdl?.(
                asset,
                targetDb,
                node.schema,
                objName,
                `ALTER TABLE ${quotedFullName} ADD COLUMN remark VARCHAR(128);`
              );
            }
          });
        }
      }

      if (isDataObj && !isMongoAsset) {
        items.push({
          key: 'view_dependencies',
          icon: <ClusterOutlined />,
          label: '查看依赖关系',
          onClick: () => void handleViewDependencies(asset, node)
        });
      }

      if (node.kind === 'materialized_view' && !isMongoAsset) {
        items.push({
          key: 'refresh_mv',
          icon: <ReloadOutlined />,
          label: '刷新物化视图',
          onClick: () => handleDangerousObjectAction('refresh_mv', asset, node)
        });
      }

      items.push({
        key: 'copy_name',
        icon: <CopyOutlined />,
        label: '复制名称',
        onClick: () => {
          void navigator.clipboard?.writeText(node.name);
          message.success(`已复制 ${node.name}`);
        }
      });

      if (isSourceObj) {
        items.push({
          key: 'copy_qualified_name',
          icon: <CopyOutlined />,
          label: '复制限定名',
          onClick: () => {
            void navigator.clipboard?.writeText(quotedFullName);
            message.success(`已复制 ${quotedFullName}`);
          }
        });
      }

      if (isTable && !isMongoAsset) {
        items.push({ type: 'divider' });
        items.push({
          key: 'truncate_table',
          icon: <DeleteOutlined />,
          label: '清空表 (TRUNCATE)',
          danger: true,
          onClick: () => handleDangerousObjectAction('truncate', asset, node)
        });
      }

      if (isSourceObj && !isMongoAsset) {
        if (!isTable) {
          items.push({ type: 'divider' });
        }
        items.push({
          key: 'drop_object',
          icon: <DeleteOutlined />,
          label: isTable ? '删除表 (DROP)' : '删除对象 (DROP)',
          danger: true,
          onClick: () => handleDangerousObjectAction('drop', asset, node)
        });
      }

      items.push({
        key: 'submit_ticket',
        icon: <SendOutlined />,
        label: '提交变更工单',
        onClick: () => {
          const defaultTicketPayload = isMongoCol
            ? JSON.stringify({ insert: objName, documents: [{}] }, null, 2)
            : isDataObj
            ? `-- 针对 ${fullName} 的变更 SQL\nALTER TABLE ${quotedFullName} ;`
            : `-- 变更 ${fullName}`;
          actions.onSubmitTicket(
            defaultTicketPayload,
            `变更对象 ${fullName}`,
            asset.id,
            targetDb,
            node.schema
          );
        }
      });

      if (isTable) {
        items.push({
          key: 'refresh_table_node',
          icon: <ReloadOutlined />,
          label: '刷新节点',
          onClick: () => void handleRefreshCatalogNode(asset, node)
        });
      }

      return items;
    },
    [
      actions,
      handleCopyDdl,
      handleDangerousObjectAction,
      handleGenerateCallSql,
      handleGenerateDmlTemplate,
      handleOpenObjectsList,
      handleRefreshCatalogNode,
      handleViewDependencies,
      onSelectAsset
    ]
  );

  const treeData = useMemo<CatalogTreeDataNode[]>(() => {
    const q = treeSearch.trim().toLowerCase();

    const navPrefs = preferences.objectNavigation;
    const systemSchemaNames = new Set([
      'ctisys',
      'sys',
      'sysauditor',
      'syssso',
      'information_schema',
      'pg_catalog',
      'pg_toast',
      'mysql',
      'performance_schema',
      'config',
      'local'
    ]);
    const hiddenPrefixes = (navPrefs.hiddenTablePrefixes || '')
      .split(/[,;\n]+/)
      .map((s) => s.trim().toLowerCase())
      .filter(Boolean);
    const sortableKinds = new Set([
      'table',
      'view',
      'materialized_view',
      'mongoCollection',
      'function',
      'procedure',
      'package',
      'trigger',
      'sequence',
      'event'
    ]);

    const convertCatalog = (asset: AssetItem, nodes: CatalogNode[], forceShowAll: boolean): CatalogTreeDataNode[] => {
      const orderedNodes = navPrefs.sortObjectsAlphabetically
        ? [...nodes].sort((a, b) => {
            if (sortableKinds.has(a.kind) && sortableKinds.has(b.kind)) {
              const an = navPrefs.sortCaseInsensitive ? a.name.toLowerCase() : a.name;
              const bn = navPrefs.sortCaseInsensitive ? b.name.toLowerCase() : b.name;
              return an.localeCompare(bn);
            }
            return 0;
          })
        : nodes;
      const out: CatalogTreeDataNode[] = [];
      for (const node of orderedNodes) {
        if (
          !navPrefs.showColumns &&
          (node.kind === 'columns' ||
            node.kind === 'column' ||
            (node.kind === 'folder' && node.folderKind === 'columns'))
        ) {
          continue;
        }
        if (!navPrefs.showSystemObjects && (node.kind === 'schema' || node.kind === 'database')) {
          if (systemSchemaNames.has(node.name.toLowerCase())) {
            continue;
          }
        }
        if (node.kind === 'table' && hiddenPrefixes.length > 0) {
          const lowerName = node.name.toLowerCase();
          if (hiddenPrefixes.some((p) => lowerName.startsWith(p))) {
            continue;
          }
        }
        const selfMatch =
          !q ||
          forceShowAll ||
          node.name.toLowerCase().includes(q) ||
          (node.comment || '').toLowerCase().includes(q) ||
          (node.typeInfo || '').toLowerCase().includes(q);
        const mappedChildren = node.children ? convertCatalog(asset, node.children, forceShowAll || selfMatch) : undefined;
        const childMatch = Boolean(mappedChildren && mappedChildren.length > 0);
        if (q && !selfMatch && !childMatch) {
          continue;
        }

        const displayTableName =
          node.kind === 'table' ? formatTableDisplayName(node.name, []) : node.name;
        const isContainerNode =
          CONTAINER_NODE_KINDS.has(node.kind) || (isMongoDriver(asset.driverKey) && node.kind === 'database');
        const containerCount =
          navPrefs.showCounts && isContainerNode && mappedChildren !== undefined ? mappedChildren.length : null;
        const tableRowCount =
          navPrefs.showCounts && navPrefs.showTableRowCounts && node.kind === 'table'
            ? extractTableRowCount(node.tableProperties)
            : null;

        const isLeaf =
          node.kind === 'column' ||
          node.kind === 'index' ||
          node.kind === 'foreign_key' ||
          node.kind === 'function' ||
          node.kind === 'procedure' ||
          node.kind === 'package' ||
          node.kind === 'trigger' ||
          node.kind === 'sequence' ||
          node.kind === 'event' ||
          node.kind === 'serverAccounts' ||
          node.kind === 'user' ||
          node.kind === 'redisDatabase' ||
          node.hasChildren === false;

        const healthBadge =
          node.health === 'invalid' ? (
            <Tooltip title="对象无效 / 编译错误">
              <Tag
                style={{
                  margin: 0,
                  fontSize: 10,
                  lineHeight: '14px',
                  padding: '0 4px',
                  backgroundColor: themeSpec.colors.badgeProdBg,
                  color: themeSpec.colors.badgeProdFg,
                  borderColor: 'transparent'
                }}
              >
                失效
              </Tag>
            </Tooltip>
          ) : node.health === 'warning' ? (
            <Tooltip title="对象存在告警">
              <WarningOutlined style={{ color: themeSpec.colors.warning, fontSize: 12 }} />
            </Tooltip>
          ) : null;

        const nodeKey = catNodeKey(asset.id, node.id);
        const isNodeSelected = selectedNodeKey === nodeKey;

        out.push({
          key: nodeKey,
          nodeType: 'catalog',
          asset,
          rawNode: node,
          isLeaf,
          icon: iconForNode(node.kind, node.folderKind, node.typeInfo),
          children: mappedChildren,
          title: (
            <Dropdown menu={{ items: buildObjectContextMenu(asset, node) }} trigger={['contextMenu']}>
              <div className="qs-tree-node-wrap">
                <Space size={5} style={{ minWidth: 0, overflow: 'hidden' }}>
                  <span
                    className={node.kind === 'column' || node.kind === 'index' ? 'qs-mono' : undefined}
                    style={{
                      fontSize: node.kind === 'column' ? 12 : 12.5,
                      fontWeight: isNodeSelected || node.kind === 'database' || node.kind === 'redisDatabase' || node.kind === 'schema' ? 600 : 400,
                      color: isNodeSelected ? themeSpec.colors.accentText : undefined
                    }}
                  >
                    {displayTableName}
                  </span>
                  {containerCount !== null && (
                    <Typography.Text type="secondary" style={{ fontSize: 11, flexShrink: 0 }}>({containerCount})</Typography.Text>
                  )}
                  {node.kind === 'redisDatabase' && node.tableProperties?.REDIS_KEY_COUNT !== undefined && (
                    <Typography.Text type="secondary" style={{ fontSize: 11, flexShrink: 0 }}>({String(node.tableProperties.REDIS_KEY_COUNT)})</Typography.Text>
                  )}
                  {tableRowCount !== null && (
                    <Tooltip title={`估算行数: ${tableRowCount.toLocaleString()} 行`}>
                      <Typography.Text type="secondary" style={{ fontSize: 10.5, flexShrink: 0 }}>
                        ~{formatCompactRowCount(tableRowCount)} 行
                      </Typography.Text>
                    </Tooltip>
                  )}
                  {node.primaryKey && (
                    <Tag
                      style={{
                        margin: 0,
                        fontSize: 10,
                        lineHeight: '14px',
                        padding: '0 4px',
                        backgroundColor: themeSpec.colors.accentSoft,
                        color: themeSpec.colors.accentText,
                        borderColor: themeSpec.colors.accentBorder
                      }}
                    >
                      PK
                    </Tag>
                  )}
                  {node.typeInfo && (
                    <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                      {node.typeInfo}
                    </Typography.Text>
                  )}
                  {navPrefs.showComments && node.comment && (
                    <Typography.Text type="secondary" style={{ fontSize: 11 }} ellipsis>
                      {node.comment}
                    </Typography.Text>
                  )}
                </Space>
                {healthBadge}
              </div>
            </Dropdown>
          )
        });
      }
      return out;
    };

    const result: CatalogTreeDataNode[] = [];
    const totalGroups = groupedSections.length;
    groupedSections.forEach((grp, grpIndex) => {
      const groupMatch = !q || grp.name.toLowerCase().includes(q);
      const connNodes: CatalogTreeDataNode[] = [];

      for (const asset of grp.items) {
        const endpoint =
          asset.endpointHidden || !asset.host
            ? '地址已隐藏'
            : asset.port > 0
            ? `${asset.host}:${asset.port}`
            : asset.host;
        const connSelfMatch =
          groupMatch ||
          asset.assetName.toLowerCase().includes(q) ||
          asset.driverKey.toLowerCase().includes(q) ||
          (!asset.endpointHidden && endpoint.toLowerCase().includes(q));

        const loadedCatalog = catalogByAsset[asset.id];
        const childTree = loadedCatalog ? convertCatalog(asset, loadedCatalog, connSelfMatch) : undefined;
        const hasChildMatch = Boolean(childTree && childTree.length > 0);

        if (q && !connSelfMatch && !hasChildMatch) {
          continue;
        }

        const connKey = `conn:${asset.id}`;
        const isConnSelected = selectedNodeKey === connKey;
        const isActiveAsset = selectedAsset?.id === asset.id;
        const isLoading = Boolean(loadingAssetIds[asset.id]);
        const isSsh = asset.assetKind === 'ssh';
        const isPinned = pinnedSet.has(asset.id);
        const scopeHint =
          asset.grantedScopes && asset.grantedScopes.length > 0
            ? ` · 已授权: ${asset.grantedScopes
                .map(
                  (sc) =>
                    `${sc.databaseName}.${sc.schemaName}(${sc.accessMode === 'ddl' ? '结构变更(DDL)' : sc.accessMode === 'write' ? '读写' : '只读'})`
                )
                .join(', ')}`
            : '';

        connNodes.push({
          key: connKey,
          nodeType: 'connection',
          groupId: grp.id,
          asset,
          isLeaf: isSsh,
          icon: isLoading ? (
            <Spin size="small" />
          ) : (
            <DbDriverIcon driverKey={asset.driverKey} assetKind={asset.assetKind} size={15} />
          ),
          children: isSsh ? undefined : childTree,
          title: (
            <Dropdown menu={{ items: buildConnectionContextMenu(asset, grp.id) }} trigger={['contextMenu']}>
              <div className="qs-tree-node-wrap" title={`${asset.assetName} · ${asset.driverKey} · ${endpoint}${scopeHint}`}>
                <div style={{ display: 'flex', alignItems: 'center', gap: 6, minWidth: 0, overflow: 'hidden', flex: 1 }}>
                  <Tag
                    title={asset.driverKey}
                    style={{
                      margin: 0,
                      width: 48,
                      minWidth: 48,
                      display: 'inline-flex',
                      alignItems: 'center',
                      justifyContent: 'center',
                      textAlign: 'center',
                      fontSize: 10,
                      lineHeight: '14px',
                      padding: '0 2px',
                      boxSizing: 'border-box',
                      overflow: 'hidden',
                      whiteSpace: 'nowrap',
                      flexShrink: 0,
                      backgroundColor: isSsh ? themeSpec.colors.bgSubtle : themeSpec.colors.accentSoft,
                      color: isSsh ? themeSpec.colors.textSecondary : themeSpec.colors.accentText,
                      borderColor: isSsh ? themeSpec.colors.border : themeSpec.colors.accentBorder
                    }}
                  >
                    {driverShortLabel(asset.driverKey)}
                  </Tag>
                  <span
                    style={{
                      fontSize: 12.5,
                      fontWeight: isConnSelected || isActiveAsset ? 600 : 500,
                      color: isConnSelected
                        ? themeSpec.colors.accentText
                        : isActiveAsset
                        ? themeSpec.colors.accent
                        : themeSpec.colors.textPrimary,
                      overflow: 'hidden',
                      textOverflow: 'ellipsis',
                      whiteSpace: 'nowrap'
                    }}
                  >
                    {asset.assetName}
                  </span>
                  {isPinned && (
                    <Tooltip title="已置顶">
                      <PushpinFilled style={{ fontSize: 10, color: themeSpec.colors.accent, flexShrink: 0 }} />
                    </Tooltip>
                  )}
                </div>
                <EnvBadge env={asset.envTier} style={{ fontSize: 10, lineHeight: '14px', padding: '0 4px', flexShrink: 0 }} />
              </div>
            </Dropdown>
          )
        });
      }

      if (q && connNodes.length === 0 && !groupMatch) {
        return;
      }

      const groupKey = `group:${grp.id}`;
      const isGroupSelected = selectedNodeKey === groupKey;

      result.push({
        key: groupKey,
        nodeType: 'group',
        groupId: grp.id,
        isLeaf: connNodes.length === 0,
        icon: grp.isCustom ? (
          <FolderOpenOutlined style={{ color: themeSpec.colors.accent }} />
        ) : (
          <FolderOutlined style={{ color: themeSpec.colors.accent }} />
        ),
        children: connNodes,
        title: (
          <Dropdown menu={{ items: buildGroupContextMenu(grp, grpIndex, totalGroups) }} trigger={['contextMenu']}>
            <div className="qs-tree-node-wrap">
              <div style={{ display: 'flex', alignItems: 'center', gap: 5, minWidth: 0, overflow: 'hidden' }}>
                <span
                  style={{
                    fontWeight: 600,
                    fontSize: 12.5,
                    color: isGroupSelected ? themeSpec.colors.accentText : themeSpec.colors.textPrimary,
                    overflow: 'hidden',
                    textOverflow: 'ellipsis',
                    whiteSpace: 'nowrap'
                  }}
                >
                  {grp.name} ({grp.items.length})
                </span>
                {grp.isCustom && (
                  <Tag
                    style={{
                      margin: 0,
                      fontSize: 10,
                      lineHeight: '14px',
                      padding: '0 4px',
                      flexShrink: 0,
                      backgroundColor: themeSpec.colors.bgSubtle,
                      color: themeSpec.colors.textSecondary,
                      borderColor: themeSpec.colors.borderSubtle
                    }}
                  >
                    自定义
                  </Tag>
                )}
              </div>
            </div>
          </Dropdown>
        )
      });
    });

    return result;
  }, [
    treeSearch,
    groupedSections,
    catalogByAsset,
    selectedAsset?.id,
    selectedNodeKey,
    loadingAssetIds,
    pinnedSet,
    themeSpec,
    preferences.objectNavigation,
    iconForNode,
    buildObjectContextMenu,
    buildConnectionContextMenu,
    buildGroupContextMenu
  ]);

  const invalidCount = useMemo(() => {
    let count = 0;
    Object.values(catalogByAsset).forEach((nodes) => {
      const objs = collectLoadedObjects(nodes);
      count += objs.filter((o) => o.health === 'invalid' || o.health === 'warning').length;
    });
    return count;
  }, [catalogByAsset]);

  const handleRefreshAll = async () => {
    setRefreshingAll(true);
    try {
      await Promise.all([refreshAssets(), refreshProjects()]);
      const loadedAssetIds = Object.keys(catalogByAsset);
      await Promise.all(
        loadedAssetIds.map((id) => {
          const asset = assets.find((a) => a.id === id);
          return asset ? loadConnectionCatalog(asset, true) : Promise.resolve();
        })
      );
      message.success('已刷新连接与目录');
    } finally {
      setRefreshingAll(false);
    }
  };

  const sortMenuItems: MenuProps['items'] = useMemo(
    () => [
      ...(['custom', 'name_asc', 'name_desc', 'env', 'driver'] as ConnectionSortMode[]).map((mode) => ({
        key: `sort:${mode}`,
        icon: connLayout.sortMode === mode ? <CheckOutlined /> : undefined,
        label: SORT_MODE_LABELS[mode],
        onClick: () => commitLayout(setLayoutSortMode(connLayout, mode), `已切换为${SORT_MODE_LABELS[mode]}`)
      })),
      { type: 'divider' as const },
      {
        key: 'sort_new_group',
        icon: <FolderAddOutlined />,
        label: '新建自定义分组',
        onClick: () => openCreateGroupModal()
      },
      {
        key: 'sort_reset_layout',
        icon: <UndoOutlined />,
        label: '恢复默认分组与排序',
        disabled: !hasCustomConnectionLayout(connLayout),
        onClick: handleResetLayout
      }
    ],
    [commitLayout, connLayout, handleResetLayout, openCreateGroupModal]
  );

  return (
    <div
      className="qs-flat-pane"
    >
      {/* Compact Qt-style Panel Header */}
      <div
        style={{
          height: 30,
          padding: '0 8px 0 10px',
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          background: themeSpec.colors.bgPanelHeader,
          borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Space size={6}>
          <Typography.Text strong style={{ fontSize: 12 }}>
            连接与对象导航
          </Typography.Text>
          {invalidCount > 0 && (
            <Tooltip title={`已加载对象中存在 ${invalidCount} 个失效/告警对象`}>
              <Badge count={invalidCount} size="small" color={themeSpec.colors.warning} />
            </Tooltip>
          )}
        </Space>
        <Space size={2} align="center">
          <Typography.Text type="secondary" style={{ fontSize: 11, marginRight: 2 }}>
            {assets.length} 个连接
          </Typography.Text>
          <Tooltip title="新建自定义分组">
            <Button
              size="small"
              type="text"
              icon={<FolderAddOutlined style={{ fontSize: 13 }} />}
              onClick={() => openCreateGroupModal()}
              style={{ width: 22, height: 22, padding: 0 }}
            />
          </Tooltip>
          <Dropdown menu={{ items: sortMenuItems }} trigger={['click']}>
            <Tooltip title={`排序与分组：${SORT_MODE_LABELS[connLayout.sortMode]}`}>
              <Button
                size="small"
                type="text"
                icon={
                  <SortAscendingOutlined
                    style={{
                      fontSize: 13,
                      color: connLayout.sortMode !== 'custom' ? themeSpec.colors.accent : undefined
                    }}
                  />
                }
                style={{ width: 22, height: 22, padding: 0 }}
              />
            </Tooltip>
          </Dropdown>
          <Popover
            trigger="click"
            placement="bottomRight"
            title={
              <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 12 }}>
                <span>个人导航与显示首选项</span>
                <Space size={8}>
                  {hasUserPreferencesOverride && (
                    <Button
                      size="small"
                      type="link"
                      style={{ padding: 0, height: 'auto', fontSize: 12 }}
                      onClick={() => void resetUserPreferences()}
                    >
                      恢复平台默认
                    </Button>
                  )}
                  <Button
                    size="small"
                    type="link"
                    style={{ padding: 0, height: 'auto', fontSize: 12 }}
                    onClick={() => navigate('/preferences')}
                  >
                    完整首选项
                  </Button>
                </Space>
              </div>
            }
            content={
              <div style={{ width: 280, display: 'flex', flexDirection: 'column', gap: 10 }}>
                <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                  仅对当前登录账号生效，实时保存到服务端。
                </Typography.Text>
                {[
                  {
                    label: '显示对象数量',
                    checked: preferences.objectNavigation.showCounts,
                    disabled: false,
                    onChange: (v: boolean) => void updateUserPreferences({ objectNavigation: { showCounts: v } })
                  },
                  {
                    label: '展开库/Schema 时预加载目录数',
                    checked: preferences.objectNavigation.prefetchCounts,
                    disabled: !preferences.objectNavigation.showCounts,
                    onChange: (v: boolean) => void updateUserPreferences({ objectNavigation: { prefetchCounts: v } })
                  },
                  {
                    label: '显示表估算行数',
                    checked: preferences.objectNavigation.showTableRowCounts,
                    disabled: !preferences.objectNavigation.showCounts,
                    onChange: (v: boolean) => void updateUserPreferences({ objectNavigation: { showTableRowCounts: v } })
                  },
                  {
                    label: '显示对象注释',
                    checked: preferences.objectNavigation.showComments,
                    disabled: false,
                    onChange: (v: boolean) => void updateUserPreferences({ objectNavigation: { showComments: v } })
                  },
                  {
                    label: '展示字段子节点',
                    checked: preferences.objectNavigation.showColumns,
                    disabled: false,
                    onChange: (v: boolean) => void updateUserPreferences({ objectNavigation: { showColumns: v } })
                  },
                  {
                    label: '显示系统目录 (sys/pg_catalog)',
                    checked: preferences.objectNavigation.showSystemObjects,
                    disabled: false,
                    onChange: (v: boolean) => void updateUserPreferences({ objectNavigation: { showSystemObjects: v } })
                  },
                  {
                    label: '按名称排序对象',
                    checked: preferences.objectNavigation.sortObjectsAlphabetically,
                    disabled: false,
                    onChange: (v: boolean) =>
                      void updateUserPreferences({ objectNavigation: { sortObjectsAlphabetically: v } })
                  },
                  {
                    label: '数据列头显示字段注释',
                    checked: preferences.queryResult.showGridColumnComments,
                    disabled: false,
                    onChange: (v: boolean) =>
                      void updateUserPreferences({ queryResult: { showGridColumnComments: v } })
                  }
                ].map((item) => (
                  <div
                    key={item.label}
                    style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 8 }}
                  >
                    <Typography.Text style={{ fontSize: 12 }}>{item.label}</Typography.Text>
                    <Switch size="small" checked={item.checked} disabled={item.disabled} onChange={item.onChange} />
                  </div>
                ))}
                <div style={{ display: 'flex', flexDirection: 'column', gap: 4 }}>
                  <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                    隐藏表名前缀（逗号分隔，回车保存）
                  </Typography.Text>
                  <Input
                    size="small"
                    placeholder="例如 tmp_, bak_"
                    value={hiddenPrefixDraft}
                    onChange={(e) => setHiddenPrefixDraft(e.target.value)}
                    onBlur={() => {
                      if (hiddenPrefixDraft !== (preferences.objectNavigation.hiddenTablePrefixes || '')) {
                        void updateUserPreferences({ objectNavigation: { hiddenTablePrefixes: hiddenPrefixDraft } });
                      }
                    }}
                    onPressEnter={() =>
                      void updateUserPreferences({ objectNavigation: { hiddenTablePrefixes: hiddenPrefixDraft } })
                    }
                  />
                </div>
              </div>
            }
          >
            <Tooltip title="导航与显示首选项">
              <Button
                size="small"
                type="text"
                icon={
                  <SettingOutlined
                    style={{
                      fontSize: 13,
                      color: hasUserPreferencesOverride ? themeSpec.colors.accent : undefined
                    }}
                  />
                }
                style={{ width: 22, height: 22, padding: 0 }}
              />
            </Tooltip>
          </Popover>
        </Space>
      </div>

      {/* Multi-Connection Grouped Tree */}
      <div style={{ flex: 1, overflow: 'auto', minHeight: 0, padding: '6px 4px' }}>
        {assets.length === 0 ? (
          <div style={{ padding: 24, textAlign: 'center' }}>
            <Empty
              description={
                canManageAssets
                  ? '暂无连接资产'
                  : '暂无已分配的连接，请联系管理员分配或提交库权限申请'
              }
              image={Empty.PRESENTED_IMAGE_SIMPLE}
            >
              {canManageAssets ? (
                <Button size="small" icon={<ImportOutlined />} onClick={() => setImportModalOpen(true)}>
                  导入本地 Quesail 连接
                </Button>
              ) : (
                <Button
                  size="small"
                  type="primary"
                  icon={<SafetyCertificateOutlined />}
                  onClick={() => setAccessRequestModalOpen(true)}
                >
                  申请数据库权限
                </Button>
              )}
            </Empty>
          </div>
        ) : (
          <Tree<CatalogTreeDataNode>
            className="qs-nav-tree"
            showIcon
            blockNode
            treeData={treeData}
            loadedKeys={loadedKeys}
            expandedKeys={expandedKeys}
            selectedKeys={selectedNodeKey ? [selectedNodeKey] : []}
            draggable={{
              icon: false,
              nodeDraggable: (node) => {
                const n = node as unknown as CatalogTreeDataNode;
                return !treeSearch.trim() && (n.nodeType === 'group' || n.nodeType === 'connection');
              }
            }}
            allowDrop={({ dragNode, dropNode, dropPosition }) => {
              if (treeSearch.trim()) return false;
              const drag = dragNode as unknown as CatalogTreeDataNode;
              const drop = dropNode as unknown as CatalogTreeDataNode;
              if (drag.nodeType === 'group') {
                return drop.nodeType === 'group' && dropPosition !== 0;
              }
              if (drag.nodeType === 'connection') {
                return (
                  (drop.nodeType === 'group' && dropPosition === 0) ||
                  (drop.nodeType === 'connection' && dropPosition !== 0)
                );
              }
              return false;
            }}
            onDrop={(info) => {
              if (treeSearch.trim()) return;
              const drag = info.dragNode as unknown as CatalogTreeDataNode;
              const drop = info.node as unknown as CatalogTreeDataNode;
              const dropPos = String(info.node.pos || '').split('-');
              const relDropPos = info.dropPosition - Number(dropPos[dropPos.length - 1] || 0);
              const switchedToCustom = connLayout.sortMode !== 'custom';

              if (drag.nodeType === 'group' && drop.nodeType === 'group' && info.dropToGap && drag.groupId && drop.groupId) {
                const next = reorderGroups(
                  connLayout,
                  groupedSections,
                  drag.groupId,
                  drop.groupId,
                  relDropPos < 0 ? 'before' : 'after'
                );
                commitLayout(next, switchedToCustom ? '已切换为自定义排序并保存' : undefined);
                return;
              }

              if (drag.nodeType === 'connection' && drag.asset) {
                if (drop.nodeType === 'group' && !info.dropToGap && drop.groupId) {
                  const next = moveAssetToGroup(connLayout, groupedSections, drag.asset.id, drop.groupId);
                  const targetKey = `group:${drop.groupId}`;
                  setExpandedKeys((prev) => (prev.includes(targetKey) ? prev : [...prev, targetKey]));
                  commitLayout(next, switchedToCustom ? '已切换为自定义排序并保存' : undefined);
                  return;
                }
                if (drop.nodeType === 'connection' && drop.asset && drop.groupId && info.dropToGap) {
                  const next = moveAssetToGroup(
                    connLayout,
                    groupedSections,
                    drag.asset.id,
                    drop.groupId,
                    drop.asset.id,
                    relDropPos < 0 ? 'before' : 'after'
                  );
                  const targetKey = `group:${drop.groupId}`;
                  setExpandedKeys((prev) => (prev.includes(targetKey) ? prev : [...prev, targetKey]));
                  commitLayout(next, switchedToCustom ? '已切换为自定义排序并保存' : undefined);
                }
              }
            }}
            onExpand={(keys) => setExpandedKeys(keys)}
            loadData={handleLoadData}
            onSelect={(_, info) => {
              const node = info.node as unknown as CatalogTreeDataNode;
              setSelectedNodeKey(node.key);
              if (node.asset) {
                onSelectAsset(node.asset.id);
              }
              if (node.rawNode?.kind === 'database') {
                onSelectDb(node.rawNode.database || node.rawNode.name);
              } else if (node.rawNode?.database && node.rawNode.database !== selectedDb) {
                onSelectDb(node.rawNode.database);
              }
              if (node.rawNode?.kind === 'schema') {
                onSelectSchema?.(node.rawNode.schema || node.rawNode.name);
              } else if (node.rawNode?.schema) {
                onSelectSchema?.(node.rawNode.schema);
              } else if (node.rawNode?.kind === 'database' || node.nodeType === 'connection') {
                onSelectSchema?.(undefined);
              }
            }}
            onRightClick={({ node }) => {
              setSelectedNodeKey(node.key);
              const tNode = node as unknown as CatalogTreeDataNode;
              if (tNode.rawNode?.kind === 'schema') {
                onSelectSchema?.(tNode.rawNode.schema || tNode.rawNode.name);
              } else if (tNode.rawNode?.schema) {
                onSelectSchema?.(tNode.rawNode.schema);
              }
            }}
            onDoubleClick={(e, treeNode) => {
              e.preventDefault();
              window.getSelection()?.removeAllRanges();
              setSelectedNodeKey(treeNode.key);
              if (treeNode.nodeType === 'group') {
                const k = String(treeNode.key);
                setExpandedKeys((prev) =>
                  prev.includes(k) ? prev.filter((x) => x !== k) : [...prev, k]
                );
                return;
              }
              if (treeNode.nodeType === 'connection' && treeNode.asset) {
                const asset = treeNode.asset;
                onSelectAsset(asset.id);
                const fam = resolveEngineFamily(asset.driverKey, asset.assetKind);
                if (fam === 'ssh') {
                  actions.onOpenSshOps?.(asset);
                  return;
                }
                if (fam === 'search') {
                  actions.onOpenEs?.(asset);
                  return;
                }
                if (fam === 'mq') {
                  actions.onOpenMq?.(asset);
                  return;
                }
                if (fam === 'config') {
                  actions.onOpenConfig?.(asset);
                  return;
                }
                if (fam === 'graph') {
                  actions.onOpenGraph?.(asset, asset.dbName);
                  return;
                }
                if (fam === 'timeseries') {
                  actions.onOpenTimeSeries?.(asset, asset.dbName);
                  return;
                }
                if (isInfraDriver(asset.driverKey)) {
                  actions.onOpenInfra?.(asset);
                  return;
                }
                const k = `conn:${asset.id}`;
                const isExpanded = expandedKeys.includes(k);
                setExpandedKeys((prev) => (isExpanded ? prev.filter((x) => x !== k) : [...prev, k]));
                if (!isExpanded && !catalogByAsset[asset.id]) {
                  void loadConnectionCatalog(asset, false);
                }
                return;
              }
              if (treeNode.nodeType === 'catalog' && treeNode.rawNode && treeNode.asset) {
                const raw = treeNode.rawNode;
                const asset = treeNode.asset;
                onSelectAsset(asset.id);
                if (raw.kind === 'redisDatabase' || (isRedisDriver(asset.driverKey) && raw.kind === 'database')) {
                  actions.onOpenRedis?.(asset, raw.database || raw.name, 'keys', false);
                } else if (raw.kind === 'mongoCollection') {
                  actions.onOpenMongo?.(
                    asset,
                    raw.database || asset.dbName,
                    raw.table || raw.name,
                    'documents'
                  );
                } else if (raw.kind === 'table' || raw.kind === 'view' || raw.kind === 'materialized_view') {
                  actions.onOpenTableData(raw, asset);
                } else if (
                  raw.kind === 'function' ||
                  raw.kind === 'procedure' ||
                  raw.kind === 'package' ||
                  raw.kind === 'trigger' ||
                  raw.kind === 'sequence' ||
                  raw.kind === 'event'
                ) {
                  actions.onOpenObjectSource(raw, asset);
                } else if (
                  raw.kind === 'database' ||
                  raw.kind === 'schema' ||
                  raw.kind === 'folder' ||
                  raw.kind === 'tables' ||
                  raw.kind === 'views' ||
                  raw.kind === 'materializedViews' ||
                  raw.kind === 'functions' ||
                  raw.kind === 'procedures' ||
                  raw.kind === 'packages' ||
                  raw.kind === 'triggers' ||
                  raw.kind === 'sequences' ||
                  raw.kind === 'events' ||
                  raw.kind === 'columns' ||
                  raw.kind === 'indexes' ||
                  raw.kind === 'foreignKeys' ||
                  raw.kind === 'checks' ||
                  raw.kind === 'tablespaces'
                ) {
                  const k = catNodeKey(asset.id, raw.id);
                  setExpandedKeys((prev) =>
                    prev.includes(k) ? prev.filter((x) => x !== k) : [...prev, k]
                  );
                }
              }
            }}
          />
        )}
      </div>

      {/* Compact Qt-style Bottom Bar (Search + Refresh + Collapse All + Import) */}
      <div
        style={{
          padding: '6px 8px',
          display: 'flex',
          alignItems: 'center',
          gap: 4,
          background: themeSpec.colors.bgPanelHeader,
          borderTop: `1px solid ${themeSpec.colors.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Input
          size="small"
          prefix={<SearchOutlined style={{ color: themeSpec.colors.textMuted }} />}
          placeholder="搜索连接、表或对象"
          value={treeSearch}
          onChange={(e) => setTreeSearch(e.target.value)}
          allowClear
          style={{ flex: 1, minWidth: 0 }}
        />
        <Tooltip title="刷新连接与目录">
          <Button
            size="small"
            type="text"
            icon={<ReloadOutlined spin={refreshingAll} />}
            onClick={() => void handleRefreshAll()}
          />
        </Tooltip>
        <Tooltip title="全部折叠">
          <Button
            size="small"
            type="text"
            icon={<MinusSquareOutlined />}
            onClick={() => setExpandedKeys([])}
          />
        </Tooltip>
        {canManageAssets ? (
          <Tooltip title="导入本地 Quesail 连接">
            <Button
              size="small"
              type="text"
              icon={<ImportOutlined />}
              onClick={() => setImportModalOpen(true)}
            />
          </Tooltip>
        ) : (
          <Tooltip title="申请数据库 / Schema 权限">
            <Button
              size="small"
              type="text"
              icon={<SafetyCertificateOutlined />}
              onClick={() => setAccessRequestModalOpen(true)}
            />
          </Tooltip>
        )}
      </div>

      <Modal
        open={Boolean(groupModal)}
        title={groupModal?.mode === 'rename' ? '重命名自定义分组' : '新建自定义分组'}
        okText={groupModal?.mode === 'rename' ? '保存' : '创建'}
        cancelText="取消"
        width={380}
        destroyOnClose
        onOk={handleSubmitGroupModal}
        onCancel={() => setGroupModal(null)}
      >
        <div style={{ display: 'flex', flexDirection: 'column', gap: 8, paddingTop: 6 }}>
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            {groupModal?.mode === 'create' && groupModal.moveAssetId
              ? '仅对你当前登录账号生效，创建后将自动把所选连接移入该分组。'
              : '自定义分组仅保存在当前用户个人视图下，不影响其他用户或服务端项目划分。'}
          </Typography.Text>
          <Input
            maxLength={64}
            placeholder="请输入分组名称（例如：日常高频 / 生产关注）"
            value={groupNameInput}
            onChange={(e) => setGroupNameInput(e.target.value)}
            onPressEnter={handleSubmitGroupModal}
            autoFocus
          />
        </div>
      </Modal>
      <Modal
        open={Boolean(depModal?.open)}
        title={depModal ? `对象依赖关系：${depModal.objectName} (${depModal.assetName})` : '对象依赖关系'}
        width={620}
        footer={[
          <Button key="close" onClick={() => setDepModal(null)}>
            关闭
          </Button>
        ]}
        onCancel={() => setDepModal(null)}
      >
        {depModal?.loading ? (
          <div style={{ padding: 28, textAlign: 'center' }}>
            <Spin />
          </div>
        ) : depModal?.error ? (
          <Typography.Text type="danger">{depModal.error}</Typography.Text>
        ) : (
          (() => {
            const target = depModal?.objectName.toLowerCase() || '';
            const shortTarget = target.includes('.') ? target.split('.').slice(-1)[0] : target;
            const edges = depModal?.data?.edges || [];
            const related = edges.filter((e) => {
              const from = (e.from || '').toLowerCase();
              const to = (e.to || '').toLowerCase();
              return (
                from === target ||
                to === target ||
                from.endsWith(`.${shortTarget}`) ||
                to.endsWith(`.${shortTarget}`) ||
                from === shortTarget ||
                to === shortTarget
              );
            });
            const showEdges = related.length > 0 ? related : edges.slice(0, 50);
            if (showEdges.length === 0) {
              return <Empty description="当前库/Schema 未发现外键或视图依赖关系" image={Empty.PRESENTED_IMAGE_SIMPLE} />;
            }
            return (
              <div style={{ display: 'flex', flexDirection: 'column', gap: 6, maxHeight: 360, overflowY: 'auto' }}>
                <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                  {related.length > 0
                    ? `共找到 ${related.length} 条关联依赖`
                    : `未直接命中 ${depModal?.objectName}，展示库内 ${showEdges.length} 条依赖边`}
                </Typography.Text>
                {showEdges.map((edge, idx) => (
                  <div
                    key={`${edge.from}-${edge.to}-${idx}`}
                    style={{
                      display: 'flex',
                      alignItems: 'center',
                      justifyContent: 'space-between',
                      padding: '6px 10px',
                      borderRadius: 4,
                      border: `1px solid ${themeSpec.colors.borderSubtle}`,
                      backgroundColor: themeSpec.colors.bgSubtle
                    }}
                  >
                    <span className="qs-mono" style={{ fontSize: 12 }}>
                      {edge.from} → {edge.to}
                    </span>
                    <Tag style={{ margin: 0 }}>{edge.relation || 'DEPENDENCY'}</Tag>
                  </div>
                ))}
              </div>
            );
          })()
        )}
      </Modal>

      <Modal
        open={Boolean(tableOpModal)}
        title={
          tableOpModal?.mode === 'copy'
            ? `复制表：${tableOpModal.node.table || tableOpModal.node.name}`
            : `重命名表：${tableOpModal?.node.table || tableOpModal?.node.name || ''}`
        }
        width={460}
        okText={
          tableOpModal &&
          canDdlAssetDirectly(
            tableOpModal.asset,
            canWriteDirect,
            canManageAssets,
            tableOpModal.node.database || tableOpModal.asset.dbName
          )
            ? '立即执行'
            : '提交变更工单'
        }
        cancelText="取消"
        confirmLoading={tableOpModal?.submitting}
        onCancel={() => setTableOpModal(null)}
        onOk={async () => {
          if (!tableOpModal) return;
          const nextName = tableOpModal.newName.trim();
          const oldName = tableOpModal.node.table || tableOpModal.node.name;
          if (!nextName) {
            message.warning('请输入目标表名');
            return;
          }
          if (nextName === oldName) {
            message.warning('目标表名不能与原表名相同');
            return;
          }
          const targetDb = tableOpModal.node.database || tableOpModal.asset.dbName;
          setTableOpModal((prev) => (prev ? { ...prev, submitting: true } : null));
          let ddl = tableOpPreviewSql;
          if (!ddl) {
            try {
              const res = await api.generateTableActionSql(tableOpModal.asset.id, {
                database: targetDb,
                schema: tableOpModal.node.schema,
                table: oldName,
                kind: tableOpModal.node.kind,
                key: tableOpModal.node.rawKey,
                action:
                  tableOpModal.mode === 'copy'
                    ? tableOpModal.includeData
                      ? 'copy_data'
                      : 'copy_structure'
                    : 'rename',
                targetName: nextName
              });
              ddl = res.sql.trim();
            } catch (err) {
              setTableOpModal((prev) => (prev ? { ...prev, submitting: false } : null));
              if (!isAuthExpiredError(err)) {
                showErrorModal({
                  key: `tbl-op-sql-err:${tableOpModal.asset.id}:${oldName}`,
                  title: tableOpModal.mode === 'copy' ? '生成复制表 SQL 失败' : '生成重命名表 SQL 失败',
                  error: err,
                  asset: tableOpModal.asset
                });
              }
              return;
            }
          }

          const directAllowed = canDdlAssetDirectly(
            tableOpModal.asset,
            canWriteDirect,
            canManageAssets,
            targetDb
          );
          if (!directAllowed) {
            const opTitle =
              tableOpModal.mode === 'copy' ? `复制表 ${oldName} -> ${nextName}` : `重命名表 ${oldName} -> ${nextName}`;
            actions.onSubmitTicket(ddl, opTitle, tableOpModal.asset.id, targetDb, tableOpModal.node.schema);
            setTableOpModal(null);
            return;
          }

          try {
            await api.runWorkbenchQuery(tableOpModal.asset.id, {
              database: targetDb,
              schema: tableOpModal.node.schema,
              sql: ddl,
              maxRows: 10
            });
            message.success(
              tableOpModal.mode === 'copy' ? `已复制表 ${nextName}` : `已将表重命名为 ${nextName}`
            );
            setTableOpModal(null);
            void loadConnectionCatalog(tableOpModal.asset, true);
          } catch (err) {
            setTableOpModal((prev) => (prev ? { ...prev, submitting: false } : null));
            if (!isAuthExpiredError(err)) {
              showErrorModal({
                key: `tbl-op-err:${tableOpModal.asset.id}:${oldName}`,
                title: tableOpModal.mode === 'copy' ? '复制表失败' : '重命名表失败',
                error: err,
                asset: tableOpModal.asset
              });
            }
          }
        }}
      >
        {tableOpModal && (
          <div style={{ display: 'flex', flexDirection: 'column', gap: 10, paddingTop: 6 }}>
            <div>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                目标新表名
              </Typography.Text>
              <Input
                size="small"
                style={{ marginTop: 4 }}
                value={tableOpModal.newName}
                onChange={(e) =>
                  setTableOpModal((prev) => (prev ? { ...prev, newName: e.target.value } : null))
                }
              />
            </div>
            {tableOpModal.mode === 'copy' && (
              <Checkbox
                checked={tableOpModal.includeData}
                onChange={(e) =>
                  setTableOpModal((prev) => (prev ? { ...prev, includeData: e.target.checked } : null))
                }
              >
                同时复制表内数据（仅限开发环境直接执行或转工单）
              </Checkbox>
            )}
            <pre
              className="qs-mono"
              style={{
                margin: 0,
                padding: 8,
                borderRadius: 4,
                fontSize: 12,
                backgroundColor: themeSpec.colors.bgSubtle,
                border: `1px solid ${themeSpec.colors.borderSubtle}`,
                whiteSpace: 'pre-wrap'
              }}
            >
              {tableOpPreviewLoading
                ? '-- 正在通过 Quesail 内核生成方言 DDL 预览'
                : tableOpPreviewError
                ? `-- 生成失败: ${tableOpPreviewError}`
                : tableOpPreviewSql || '-- 请输入有效的新表名'}
            </pre>
          </div>
        )}
      </Modal>
    </div>
  );
};
