import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ApartmentOutlined,
  ApiOutlined,
  ClusterOutlined,
  CodeOutlined,
  CopyOutlined,
  DatabaseOutlined,
  DeploymentUnitOutlined,
  EditOutlined,
  EyeOutlined,
  FieldNumberOutlined,
  FileSearchOutlined,
  FileTextOutlined,
  FolderOutlined,
  FolderOpenOutlined,
  FunctionOutlined,
  ImportOutlined,
  KeyOutlined,
  LineChartOutlined,
  MinusSquareOutlined,
  NumberOutlined,
  PlusOutlined,
  ReloadOutlined,
  SafetyCertificateOutlined,
  ScheduleOutlined,
  SearchOutlined,
  SendOutlined,
  TableOutlined,
  ThunderboltOutlined,
  ToolOutlined,
  UnorderedListOutlined,
  UserOutlined,
  WarningOutlined
} from '@ant-design/icons';
import { Badge, Button, Dropdown, Empty, Input, Space, Spin, Tag, Tooltip, Tree, Typography, message } from 'antd';
import type { MenuProps } from 'antd';
import type { DataNode, EventDataNode } from 'antd/es/tree';
import { useNavigate } from 'react-router-dom';
import { api, isAuthExpiredError } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, CatalogNode, CatalogNodeKind, ProjectItem } from '../../types/api';
import { getGrantedDatabases, resolvePreferredDatabase } from '../../utils/assetScope';
import { DbDriverIcon } from '../DbDriverIcon';
import { EnvBadge } from '../EnvBadge';
import { showErrorModal } from '../ErrorDialog';
import { resolveEngineFamily } from '../../utils/engineProfiles';

export interface CatalogTreeActions {
  onOpenTableData: (node: CatalogNode, asset?: AssetItem) => void;
  onOpenTableDesign: (node: CatalogNode, asset?: AssetItem) => void;
  onOpenObjectSource: (node: CatalogNode, asset?: AssetItem) => void;
  onOpenObjectsList: (node: CatalogNode, objects: CatalogNode[], asset?: AssetItem) => void;
  onNewQuery: (sql?: string, title?: string, assetId?: string, database?: string) => void;
  onGenerateSelect: (node: CatalogNode, asset?: AssetItem) => void;
  onSubmitTicket: (sql: string, title?: string, assetId?: string, database?: string, schema?: string) => void;
  onOpenSshOps?: (asset: AssetItem) => void;
  onOpenRedis?: (asset: AssetItem) => void;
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
  actions: CatalogTreeActions;
  onSchemaMapChange?: (assetId: string, database: string, map: Record<string, string[]>) => void;
  onCatalogObjectsChange?: (nodes: CatalogNode[]) => void;
}

type TreeNodeType = 'group' | 'connection' | 'catalog';

interface CatalogTreeDataNode extends DataNode {
  nodeType: TreeNodeType;
  asset?: AssetItem;
  rawNode?: CatalogNode;
  children?: CatalogTreeDataNode[];
}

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
  actions,
  onSchemaMapChange,
  onCatalogObjectsChange
}) => {
  const { themeSpec, preferences, refreshAssets, refreshProjects, setImportModalOpen, setAccessRequestModalOpen, hasCapability, canAccessAdmin } = useApp();
  const canManageAssets = hasCapability('assets:manage');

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

  // Build project groups + fallback "默认分组"
  const groupedSections = useMemo(() => {
    const projectIds = new Set(projects.map((p) => p.id));
    const map = new Map<string, { id: string; name: string; items: AssetItem[] }>();

    for (const p of projects) {
      map.set(p.id, { id: p.id, name: p.projName, items: [] });
    }

    const defaultItems: AssetItem[] = [];
    for (const a of assets) {
      if (a.projectId && projectIds.has(a.projectId)) {
        map.get(a.projectId)!.items.push(a);
      } else {
        defaultItems.push(a);
      }
    }

    const result = Array.from(map.values());
    if (defaultItems.length > 0 || result.length === 0) {
      result.push({ id: '__default__', name: '默认分组', items: defaultItems });
    }
    return result;
  }, [assets, projects]);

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
    [canAccessAdmin, canManageAssets, catalogByAsset, navigate, onSchemaMapChange, onSelectDb, selectedAsset?.id, selectedDb]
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

  const buildConnectionContextMenu = useCallback(
    (asset: AssetItem): MenuProps['items'] => {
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

      if (isRedisDriver(asset.driverKey) || family === 'redis') {
        items.push({
          key: 'conn_open_redis',
          icon: <ThunderboltOutlined />,
          label: '打开 Redis 浏览器',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenRedis?.(asset);
          }
        });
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

      return items;
    },
    [actions, canAccessAdmin, canManageAssets, loadConnectionCatalog, navigate, onSelectAsset]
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
        items.push({
          key: 'mongo_db_open_wb',
          icon: <DatabaseOutlined />,
          label: '打开 MongoDB 工作台',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenMongo?.(asset, dbName, undefined, 'documents');
          }
        });
        items.push({
          key: 'mongo_db_open_cmd',
          icon: <CodeOutlined />,
          label: '打开 Mongo 命令控制台',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onOpenMongo?.(asset, dbName, undefined, 'command');
          }
        });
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

      if (!isMongoAsset && !isRedisDriver(asset.driverKey)) {
        items.push({
          key: 'new_query',
          icon: <PlusOutlined />,
          label: '新建查询',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onNewQuery(undefined, undefined, asset.id, node.database || asset.dbName);
          }
        });
      }

      if (isDataObj) {
        items.push({
          key: 'gen_select',
          icon: <CodeOutlined />,
          label: '生成 SELECT 语句',
          onClick: () => {
            onSelectAsset(asset.id);
            actions.onGenerateSelect(node, asset);
          }
        });
      }

      items.push({
        key: 'submit_ticket',
        icon: <SendOutlined />,
        label: '提交变更工单',
        onClick: () => {
          const defaultTicketPayload = isMongoCol
            ? JSON.stringify({ insert: node.table || node.name, documents: [{}] }, null, 2)
            : isDataObj
            ? `-- 针对 ${fullName} 的变更 SQL\nALTER TABLE ${fullName} ;`
            : `-- 变更 ${fullName}`;
          actions.onSubmitTicket(
            defaultTicketPayload,
            `变更对象 ${fullName}`,
            asset.id,
            node.database || asset.dbName,
            node.schema
          );
        }
      });

      return items;
    },
    [actions, handleCopyDdl, handleOpenObjectsList, onSelectAsset]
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
                      fontWeight: isNodeSelected || node.kind === 'database' || node.kind === 'schema' ? 600 : 400,
                      color: isNodeSelected ? themeSpec.colors.accentText : undefined
                    }}
                  >
                    {node.name}
                  </span>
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
    for (const grp of groupedSections) {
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
        const scopeHint =
          asset.grantedScopes && asset.grantedScopes.length > 0
            ? ` · 已授权: ${asset.grantedScopes
                .map((sc) => `${sc.databaseName}.${sc.schemaName}(${sc.accessMode === 'write' ? '读写' : '只读'})`)
                .join(', ')}`
            : '';

        connNodes.push({
          key: connKey,
          nodeType: 'connection',
          asset,
          isLeaf: isSsh,
          icon: isLoading ? (
            <Spin size="small" />
          ) : (
            <DbDriverIcon driverKey={asset.driverKey} assetKind={asset.assetKind} size={15} />
          ),
          children: isSsh ? undefined : childTree,
          title: (
            <Dropdown menu={{ items: buildConnectionContextMenu(asset) }} trigger={['contextMenu']}>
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
                </div>
                <EnvBadge env={asset.envTier} style={{ fontSize: 10, lineHeight: '14px', padding: '0 4px', flexShrink: 0 }} />
              </div>
            </Dropdown>
          )
        });
      }

      if (q && connNodes.length === 0 && !groupMatch) {
        continue;
      }

      const groupKey = `group:${grp.id}`;
      const isGroupSelected = selectedNodeKey === groupKey;

      result.push({
        key: groupKey,
        nodeType: 'group',
        isLeaf: connNodes.length === 0,
        icon: <FolderOutlined style={{ color: themeSpec.colors.accent }} />,
        children: connNodes,
        title: (
          <div className="qs-tree-node-wrap">
            <span
              style={{
                fontWeight: 600,
                fontSize: 12.5,
                color: isGroupSelected ? themeSpec.colors.accentText : themeSpec.colors.textPrimary
              }}
            >
              {grp.name} ({grp.items.length})
            </span>
          </div>
        )
      });
    }

    return result;
  }, [
    treeSearch,
    groupedSections,
    catalogByAsset,
    selectedAsset?.id,
    selectedNodeKey,
    loadingAssetIds,
    themeSpec,
    iconForNode,
    buildObjectContextMenu,
    buildConnectionContextMenu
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

  return (
    <div
      className="qs-flat-pane"
    >
      {/* Compact Qt-style Panel Header */}
      <div
        style={{
          height: 30,
          padding: '0 10px',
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
        <Typography.Text type="secondary" style={{ fontSize: 11 }}>
          {assets.length} 个连接
        </Typography.Text>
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
            }}
            onRightClick={({ node }) => {
              setSelectedNodeKey(node.key);
            }}
            onDoubleClick={(_, treeNode) => {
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
                if (fam === 'redis') {
                  actions.onOpenRedis?.(asset);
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
                if (raw.kind === 'mongoCollection') {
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
    </div>
  );
};
