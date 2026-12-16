import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  ApartmentOutlined,
  CodeOutlined,
  DatabaseOutlined,
  EditOutlined,
  EyeOutlined,
  FieldNumberOutlined,
  FileTextOutlined,
  FolderOpenOutlined,
  FunctionOutlined,
  KeyOutlined,
  NumberOutlined,
  ReloadOutlined,
  ScheduleOutlined,
  SearchOutlined,
  SendOutlined,
  TableOutlined,
  ThunderboltOutlined,
  ToolOutlined,
  UnorderedListOutlined,
  UserOutlined,
  WarningOutlined,
  CopyOutlined,
  PlusOutlined
} from '@ant-design/icons';
import { Badge, Button, Dropdown, Input, Select, Space, Spin, Tag, Tooltip, Tree, Typography, message } from 'antd';
import type { MenuProps } from 'antd';
import type { DataNode, EventDataNode } from 'antd/es/tree';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type { AssetItem, CatalogNode, CatalogNodeKind } from '../../types/api';
import { EnvBadge } from '../EnvBadge';

export interface CatalogTreeActions {
  onOpenTableData: (node: CatalogNode) => void;
  onOpenTableDesign: (node: CatalogNode) => void;
  onOpenObjectSource: (node: CatalogNode) => void;
  onOpenObjectsList: (node: CatalogNode, objects: CatalogNode[]) => void;
  onNewQuery: (sql?: string, title?: string) => void;
  onGenerateSelect: (node: CatalogNode) => void;
  onSubmitTicket: (sql: string, title?: string) => void;
}

interface CatalogTreePaneProps {
  assets: AssetItem[];
  selectedAsset: AssetItem | null;
  onSelectAsset: (assetId: string) => void;
  selectedDb?: string;
  onSelectDb: (db: string) => void;
  actions: CatalogTreeActions;
  onSchemaMapChange?: (map: Record<string, string[]>) => void;
  onCatalogObjectsChange?: (nodes: CatalogNode[]) => void;
}

interface CatalogTreeDataNode extends DataNode {
  rawNode: CatalogNode;
  children?: CatalogTreeDataNode[];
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

function findNodeById(nodes: CatalogNode[], id: string): CatalogNode | null {
  for (const n of nodes) {
    if (n.id === id) return n;
    if (n.children) {
      const hit = findNodeById(n.children, id);
      if (hit) return hit;
    }
  }
  return null;
}

export const CatalogTreePane: React.FC<CatalogTreePaneProps> = ({
  assets,
  selectedAsset,
  onSelectAsset,
  selectedDb,
  onSelectDb,
  actions,
  onSchemaMapChange,
  onCatalogObjectsChange
}) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();

  const [databases, setDatabases] = useState<string[]>([]);
  const [rootNodes, setRootNodes] = useState<CatalogNode[]>([]);
  const [loadedKeys, setLoadedKeys] = useState<string[]>([]);
  const [expandedKeys, setExpandedKeys] = useState<React.Key[]>([]);
  const [loadingRoot, setLoadingRoot] = useState(false);
  const [treeSearch, setTreeSearch] = useState('');

  const schemaMapRef = useRef<Record<string, string[]>>({});

  const iconForNode = useCallback(
    (kind: CatalogNodeKind, folderKind?: string) => {
      const c = themeSpec.colors;
      switch (kind) {
        case 'connection':
        case 'database':
          return <DatabaseOutlined style={{ color: c.accent }} />;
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
        case 'table':
          return <TableOutlined style={{ color: c.accent }} />;
        case 'view':
        case 'materialized_view':
          return <EyeOutlined style={{ color: c.success }} />;
        case 'function':
          return <FunctionOutlined style={{ color: c.warning }} />;
        case 'procedure':
        case 'package':
          return <CodeOutlined style={{ color: c.accentText }} />;
        case 'trigger':
          return <ThunderboltOutlined style={{ color: c.warning }} />;
        case 'sequence':
          return <FieldNumberOutlined style={{ color: c.textSecondary }} />;
        case 'event':
          return <ScheduleOutlined style={{ color: c.textSecondary }} />;
        case 'user':
          return <UserOutlined style={{ color: c.textSecondary }} />;
        case 'column':
          return <UnorderedListOutlined style={{ color: c.textMuted }} />;
        case 'index':
          return <NumberOutlined style={{ color: c.accentText }} />;
        case 'foreign_key':
          return <KeyOutlined style={{ color: c.warning }} />;
        default:
          return <FileTextOutlined />;
      }
    },
    [themeSpec]
  );

  const loadRootCatalog = useCallback(async () => {
    if (!selectedAsset) return;
    setLoadingRoot(true);
    try {
      const connNode: CatalogNode = {
        id: `conn:${selectedAsset.id}`,
        name: selectedAsset.assetName,
        kind: 'connection',
        database: selectedDb || selectedAsset.dbName
      };
      const res = await api.getWorkbenchCatalog(selectedAsset.id, connNode);
      const dbList = res.databases && res.databases.length > 0 ? res.databases : selectedAsset.dbName ? [selectedAsset.dbName] : [];
      setDatabases(dbList);

      const activeDb = selectedDb && dbList.includes(selectedDb) ? selectedDb : res.currentDatabase || dbList[0];
      if (activeDb && activeDb !== selectedDb) {
        onSelectDb(activeDb);
      }

      // If backend returned databases at root, auto-expand the active database's schemas for crisp desktop UX
      let nodes = res.nodes || [];
      const initialExpanded: string[] = [];
      const initialLoaded: string[] = [];

      const dbNode = nodes.find((n) => n.kind === 'database' && (!activeDb || n.name === activeDb || n.database === activeDb));
      if (dbNode) {
        try {
          const scRes = await api.getWorkbenchCatalog(selectedAsset.id, dbNode);
          nodes = updateNodeChildren(nodes, dbNode.id, scRes.nodes);
          initialLoaded.push(dbNode.id);
          initialExpanded.push(dbNode.id);
          const firstSchema = scRes.nodes.find((s) => s.kind === 'schema');
          if (firstSchema) {
            const folderRes = await api.getWorkbenchCatalog(selectedAsset.id, firstSchema);
            nodes = updateNodeChildren(nodes, firstSchema.id, folderRes.nodes);
            initialLoaded.push(firstSchema.id);
            initialExpanded.push(firstSchema.id);
            const tablesFolder = folderRes.nodes.find((f) => f.kind === 'folder' && f.folderKind === 'tables');
            if (tablesFolder) {
              const tblRes = await api.getWorkbenchCatalog(selectedAsset.id, tablesFolder);
              nodes = updateNodeChildren(nodes, tablesFolder.id, tblRes.nodes);
              initialLoaded.push(tablesFolder.id);
              initialExpanded.push(tablesFolder.id);
            }
          }
        } catch {
          // ignore lazy auto-expand failure
        }
      }

      setRootNodes(nodes);
      setLoadedKeys(initialLoaded);
      setExpandedKeys(initialExpanded);

      // Seed schema completion map via schema endpoint as well
      try {
        const sc = await api.getWorkbenchSchema(selectedAsset.id, activeDb);
        const map: Record<string, string[]> = {};
        sc.tables.forEach((tb) => {
          const cols = tb.columns.map((c) => c.name);
          map[`${tb.schema}.${tb.name}`] = cols;
          map[tb.name] = cols;
        });
        schemaMapRef.current = map;
        onSchemaMapChange?.(map);
      } catch {
        // ignore optional completion seed
      }
    } catch (err) {
      message.error(err instanceof Error ? err.message : '加载对象目录失败');
    } finally {
      setLoadingRoot(false);
    }
  }, [selectedAsset, selectedDb, onSelectDb, onSchemaMapChange]);

  useEffect(() => {
    void loadRootCatalog();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selectedAsset?.id]);

  useEffect(() => {
    onCatalogObjectsChange?.(collectLoadedObjects(rootNodes));
  }, [rootNodes, onCatalogObjectsChange]);

  const handleLoadData = async (treeNode: EventDataNode<CatalogTreeDataNode>) => {
    if (!selectedAsset) return;
    const rawNode = treeNode.rawNode;
    if (rawNode.children && rawNode.children.length > 0) return;
    try {
      const res = await api.getWorkbenchCatalog(selectedAsset.id, rawNode);
      const children = res.nodes || [];
      setRootNodes((prev) => updateNodeChildren(prev, rawNode.id, children));
      setLoadedKeys((prev) => (prev.includes(rawNode.id) ? prev : [...prev, rawNode.id]));

      if (rawNode.kind === 'folder' && rawNode.folderKind === 'columns' && rawNode.table) {
        const colNames = children.map((c) => c.name);
        const nextMap = { ...schemaMapRef.current };
        if (rawNode.schema) {
          nextMap[`${rawNode.schema}.${rawNode.table}`] = colNames;
        }
        nextMap[rawNode.table] = colNames;
        schemaMapRef.current = nextMap;
        onSchemaMapChange?.(nextMap);
      }
    } catch (err) {
      message.error(err instanceof Error ? err.message : '加载子节点失败');
    }
  };

  const handleCopyDdl = useCallback(
    async (node: CatalogNode) => {
      if (!selectedAsset) return;
      try {
        if (node.kind === 'table') {
          const detail = await api.getTableDetail(selectedAsset.id, {
            database: node.database || selectedDb,
            schema: node.schema || 'public',
            table: node.table || node.name
          });
          const preview = await api.previewTableDdl(selectedAsset.id, {
            database: node.database || selectedDb,
            schema: node.schema || 'public',
            table: node.table || node.name,
            draft: detail
          });
          await navigator.clipboard?.writeText(preview.ddl);
          message.success(`已复制 ${node.name} DDL`);
          return;
        }
        const src = await api.getObjectSource(selectedAsset.id, node);
        await navigator.clipboard?.writeText(src.ddl || src.sourceSql);
        message.success(`已复制 ${node.name} DDL`);
      } catch (err) {
        message.error(err instanceof Error ? err.message : '获取 DDL 失败');
      }
    },
    [selectedAsset, selectedDb]
  );

  const handleOpenObjectsList = useCallback(
    async (node: CatalogNode) => {
      if (!selectedAsset) return;
      let objects = node.children || [];
      if (objects.length === 0) {
        try {
          const res = await api.getWorkbenchCatalog(selectedAsset.id, node);
          objects = res.nodes || [];
          setRootNodes((prev) => updateNodeChildren(prev, node.id, objects));
        } catch {
          objects = [];
        }
      }
      // Flatten if schema node (collect objects from its folders or direct children)
      if (node.kind === 'schema') {
        const collected: CatalogNode[] = [];
        for (const ch of objects) {
          if (ch.kind === 'folder') {
            if (ch.children && ch.children.length > 0) {
              collected.push(...ch.children);
            } else {
              try {
                const subRes = await api.getWorkbenchCatalog(selectedAsset.id, ch);
                collected.push(...(subRes.nodes || []));
              } catch {
                // ignore
              }
            }
          } else {
            collected.push(ch);
          }
        }
        actions.onOpenObjectsList(node, collected);
        return;
      }
      actions.onOpenObjectsList(node, objects);
    },
    [selectedAsset, actions]
  );

  const buildContextMenuItems = useCallback(
    (node: CatalogNode): MenuProps['items'] => {
      const fullName = node.schema ? `${node.schema}.${node.table || node.name}` : node.table || node.name;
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
      const isContainer = node.kind === 'schema' || node.kind === 'folder';

      const items: MenuProps['items'] = [];

      if (isDataObj) {
        items.push({
          key: 'open_data',
          icon: <TableOutlined />,
          label: '打开表数据',
          onClick: () => actions.onOpenTableData(node)
        });
      }
      if (isTable) {
        items.push({
          key: 'design_table',
          icon: <ToolOutlined />,
          label: '设计表 / 查看结构',
          onClick: () => actions.onOpenTableDesign(node)
        });
      }
      if (isContainer) {
        items.push({
          key: 'objects_list',
          icon: <UnorderedListOutlined />,
          label: '查看对象列表',
          onClick: () => void handleOpenObjectsList(node)
        });
      }
      if (isSourceObj) {
        items.push({
          key: 'view_source',
          icon: <EditOutlined />,
          label: '查看源码 / DDL',
          onClick: () => actions.onOpenObjectSource(node)
        });
        items.push({
          key: 'copy_ddl',
          icon: <CopyOutlined />,
          label: '复制 DDL',
          onClick: () => void handleCopyDdl(node)
        });
      }

      if (items.length > 0) {
        items.push({ type: 'divider' });
      }

      items.push({
        key: 'new_query',
        icon: <PlusOutlined />,
        label: '新建查询',
        onClick: () => actions.onNewQuery()
      });

      if (isDataObj) {
        items.push({
          key: 'gen_select',
          icon: <CodeOutlined />,
          label: '生成 SELECT 语句',
          onClick: () => actions.onGenerateSelect(node)
        });
      }

      items.push({
        key: 'submit_ticket',
        icon: <SendOutlined />,
        label: '提交变更工单',
        onClick: () =>
          actions.onSubmitTicket(
            isDataObj ? `-- 针对 ${fullName} 的变更 SQL\nALTER TABLE ${fullName} ...;` : `-- 变更 ${fullName}`,
            `变更对象 ${fullName}`
          )
      });

      return items;
    },
    [actions, handleCopyDdl, handleOpenObjectsList]
  );

  const filteredTreeData = useMemo<CatalogTreeDataNode[]>(() => {
    const q = treeSearch.trim().toLowerCase();

    const convert = (nodes: CatalogNode[]): CatalogTreeDataNode[] => {
      const out: CatalogTreeDataNode[] = [];
      for (const node of nodes) {
        const mappedChildren = node.children ? convert(node.children) : undefined;
        const selfMatch =
          !q ||
          node.name.toLowerCase().includes(q) ||
          (node.comment || '').toLowerCase().includes(q) ||
          (node.typeInfo || '').toLowerCase().includes(q);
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

        out.push({
          key: node.id,
          rawNode: node,
          isLeaf,
          icon: iconForNode(node.kind, node.folderKind),
          children: mappedChildren,
          title: (
            <Dropdown menu={{ items: buildContextMenuItems(node) }} trigger={['contextMenu']}>
              <div className="qs-tree-node-wrap">
                <Space size={5} style={{ minWidth: 0, overflow: 'hidden' }}>
                  <span
                    className={node.kind === 'column' || node.kind === 'index' ? 'qs-mono' : undefined}
                    style={{
                      fontSize: node.kind === 'column' ? 12 : 12.5,
                      fontWeight: node.kind === 'database' || node.kind === 'schema' ? 600 : 400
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
                  {node.comment && (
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

    return convert(rootNodes);
  }, [rootNodes, treeSearch, iconForNode, buildContextMenuItems, themeSpec]);

  const invalidCount = useMemo(() => {
    const objs = collectLoadedObjects(rootNodes);
    return objs.filter((o) => o.health === 'invalid' || o.health === 'warning').length;
  }, [rootNodes]);

  return (
    <div
      className="qs-panel-card"
      style={{
        display: 'flex',
        flexDirection: 'column',
        height: '100%',
        padding: 10,
        minHeight: 0,
        overflow: 'hidden'
      }}
    >
      <Space direction="vertical" style={{ width: '100%', marginBottom: 8 }} size={6}>
        <Space style={{ width: '100%', justifyContent: 'space-between' }}>
          <Space size={6}>
            <Typography.Text strong>{t('workbench.schemaTree')}</Typography.Text>
            {invalidCount > 0 && (
              <Tooltip title={`已加载对象中存在 ${invalidCount} 个失效/告警对象`}>
                <Badge count={invalidCount} size="small" color={themeSpec.colors.warning} />
              </Tooltip>
            )}
          </Space>
          <Space size={6}>
            {selectedAsset && <EnvBadge env={selectedAsset.envTier} />}
            <Tooltip title="刷新对象目录">
              <Button
                size="small"
                type="text"
                icon={<ReloadOutlined spin={loadingRoot} />}
                onClick={() => void loadRootCatalog()}
              />
            </Tooltip>
          </Space>
        </Space>

        <Select
          size="small"
          style={{ width: '100%' }}
          value={selectedAsset?.id}
          onChange={onSelectAsset}
          placeholder="选择数据库资产"
          options={assets.map((a) => ({
            value: a.id,
            label: `${a.assetName} (${a.driverKey})`
          }))}
        />

        {databases.length > 0 && (
          <Select
            size="small"
            style={{ width: '100%' }}
            value={selectedDb}
            onChange={(db) => {
              onSelectDb(db);
              const target = findNodeById(rootNodes, `db:${db}`);
              if (target && !expandedKeys.includes(target.id)) {
                setExpandedKeys((prev) => [...prev, target.id]);
              }
            }}
            prefix={<DatabaseOutlined />}
            options={databases.map((d) => ({ value: d, label: d }))}
          />
        )}

        <Input
          size="small"
          prefix={<SearchOutlined style={{ color: themeSpec.colors.textMuted }} />}
          placeholder="过滤对象、表或列名"
          value={treeSearch}
          onChange={(e) => setTreeSearch(e.target.value)}
          allowClear
        />
      </Space>

      <div style={{ flex: 1, overflow: 'auto', minHeight: 0 }}>
        {loadingRoot && rootNodes.length === 0 ? (
          <div style={{ padding: 28, textAlign: 'center' }}>
            <Spin size="small" />
          </div>
        ) : (
          <Tree<CatalogTreeDataNode>
            showIcon
            blockNode
            treeData={filteredTreeData}
            loadedKeys={loadedKeys}
            expandedKeys={expandedKeys}
            onExpand={(keys) => setExpandedKeys(keys)}
            loadData={handleLoadData}
            onDoubleClick={(_, treeNode) => {
              const raw = treeNode.rawNode;
              if (raw.kind === 'table' || raw.kind === 'view' || raw.kind === 'materialized_view') {
                actions.onOpenTableData(raw);
              } else if (
                raw.kind === 'function' ||
                raw.kind === 'procedure' ||
                raw.kind === 'package' ||
                raw.kind === 'trigger' ||
                raw.kind === 'sequence' ||
                raw.kind === 'event'
              ) {
                actions.onOpenObjectSource(raw);
              } else if (raw.kind === 'schema' || raw.kind === 'folder') {
                const k = raw.id;
                setExpandedKeys((prev) =>
                  prev.includes(k) ? prev.filter((x) => x !== k) : [...prev, k]
                );
              }
            }}
          />
        )}
      </div>
    </div>
  );
};
