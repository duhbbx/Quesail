import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { useLocation, useNavigate } from 'react-router-dom';
import { Space, Tabs } from 'antd';
import {
  CloudServerOutlined,
  CodeOutlined,
  FileTextOutlined,
  PlusOutlined,
  TableOutlined,
  ToolOutlined,
  UnorderedListOutlined
} from '@ant-design/icons';
import { useApp } from '../contexts/AppContext';
import type { AssetItem, CatalogNode } from '../types/api';
import { ProdWatermarkGuard } from '../components/ProdWatermarkGuard';
import { SplitPane } from '../components/workbench/SplitPane';
import { CatalogTreePane, type CatalogTreeActions } from '../components/workbench/CatalogTreePane';
import { QueryTabView } from '../components/workbench/QueryTabView';
import { TableDataTabView } from '../components/workbench/TableDataTabView';
import { TableDesignTabView } from '../components/workbench/TableDesignTabView';
import { ObjectSourceTabView } from '../components/workbench/ObjectSourceTabView';
import { ObjectsListTabView } from '../components/workbench/ObjectsListTabView';
import { SshOpsTabView } from '../components/workbench/SshOpsTabView';
import { SqlHistoryDrawer } from '../components/workbench/SqlHistoryDrawer';
import { CommandPaletteModal } from '../components/workbench/CommandPaletteModal';
import type { WorkspaceTab, WorkspaceTabKind } from '../components/workbench/workbenchTypes';

const DRAFT_STORAGE_KEY = 'quesail_workbench_tabs_v1';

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
    default:
      return <CodeOutlined />;
  }
}

export const WorkbenchPage: React.FC = () => {
  const navigate = useNavigate();
  const location = useLocation();
  const { assets, projects, activeAssetId, setActiveAssetId } = useApp();

  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);
  const sshAssets = useMemo(() => assets.filter((a) => a.assetKind === 'ssh'), [assets]);
  const selectedAsset = useMemo(
    () => dbAssets.find((a) => a.id === activeAssetId) || dbAssets[0] || null,
    [dbAssets, activeAssetId]
  );

  const [selectedDb, setSelectedDb] = useState<string | undefined>(selectedAsset?.dbName);
  const [schemaCompletionMap, setSchemaCompletionMap] = useState<Record<string, string[]>>({});
  const [catalogObjects, setCatalogObjects] = useState<CatalogNode[]>([]);

  const [tabs, setTabs] = useState<WorkspaceTab[]>(() => loadInitialTabs(selectedAsset?.id || ''));
  const [activeTabKey, setActiveTabKey] = useState<string>(() => tabs[0]?.key || 'tab-1');

  const [historyOpen, setHistoryOpen] = useState(false);
  const [paletteOpen, setPaletteOpen] = useState(false);

  // Sync default database when active asset changes
  useEffect(() => {
    if (selectedAsset) {
      setSelectedDb(selectedAsset.dbName);
    }
  }, [selectedAsset]);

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

  const activeTab = useMemo(
    () => tabs.find((x) => x.key === activeTabKey) || tabs[0],
    [tabs, activeTabKey]
  );

  const openOrFocusTab = useCallback((nextTab: WorkspaceTab) => {
    setTabs((prev) => {
      const existing = prev.find((tb) => tb.key === nextTab.key);
      if (existing) return prev;
      return [...prev, nextTab];
    });
    setActiveTabKey(nextTab.key);
  }, []);

  const handleNewQuery = useCallback(
    (initialSql?: string, title?: string, targetAssetId?: string) => {
      const resolvedAsset =
        (targetAssetId ? dbAssets.find((a) => a.id === targetAssetId) : null) || selectedAsset;
      const nextKey = `query-${Date.now()}-${Math.random().toString(36).slice(2, 5)}`;
      setTabs((prev) => {
        const queryCount = prev.filter((tb) => tb.kind === 'query').length + 1;
        const newTab: WorkspaceTab = {
          key: nextKey,
          kind: 'query',
          title: title || `查询 ${queryCount}`,
          assetId: resolvedAsset?.id || '',
          database: resolvedAsset?.id === selectedAsset?.id ? selectedDb : resolvedAsset?.dbName,
          sql: initialSql ?? '-- Quesail Web SQL 查询工作台\nSELECT 1;\n\n'
        };
        return [...prev, newTab];
      });
      setActiveTabKey(nextKey);
    },
    [dbAssets, selectedAsset, selectedDb]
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

  // Listen for Top QuickEntryBar & Bottom StatusBar events
  useEffect(() => {
    const onNewQueryEvent = () => {
      handleNewQuery();
    };
    const onOpenPaletteEvent = () => {
      setPaletteOpen(true);
    };
    const onOpenSshOpsEvent = (ev: Event) => {
      const customEv = ev as CustomEvent<{ assetId?: string } | undefined>;
      handleOpenSshOps(undefined, customEv.detail?.assetId);
    };
    window.addEventListener('quesail:new-query', onNewQueryEvent);
    window.addEventListener('quesail:open-palette', onOpenPaletteEvent);
    window.addEventListener('quesail:open-ssh-ops', onOpenSshOpsEvent);
    return () => {
      window.removeEventListener('quesail:new-query', onNewQueryEvent);
      window.removeEventListener('quesail:open-palette', onOpenPaletteEvent);
      window.removeEventListener('quesail:open-ssh-ops', onOpenSshOpsEvent);
    };
  }, [handleNewQuery, handleOpenSshOps]);

  // Handle cross-route triggers (e.g., clicking "新建查询" / "SSH 运维" / "⌘K" from another page)
  useEffect(() => {
    const state = location.state as {
      newQuery?: boolean;
      openPalette?: boolean;
      openSshOps?: boolean;
      sshAssetId?: string;
    } | null;
    if (state?.newQuery) {
      handleNewQuery();
      navigate('.', { replace: true, state: null });
    } else if (state?.openPalette) {
      setPaletteOpen(true);
      navigate('.', { replace: true, state: null });
    } else if (state?.openSshOps) {
      handleOpenSshOps(undefined, state.sshAssetId);
      navigate('.', { replace: true, state: null });
    }
  }, [location.state, handleNewQuery, handleOpenSshOps, navigate]);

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
      onNewQuery: (sql, title, assetId) => handleNewQuery(sql, title, assetId),
      onGenerateSelect: (node, assetOverride) => {
        const fullName = node.schema ? `${node.schema}.${node.table || node.name}` : node.table || node.name;
        const stmt = `SELECT *\nFROM ${fullName}\nLIMIT 100;`;
        if (activeTab && activeTab.kind === 'query') {
          setTabs((prev) =>
            prev.map((tb) =>
              tb.key === activeTab.key
                ? {
                    ...tb,
                    assetId: assetOverride?.id || tb.assetId,
                    database: node.database || tb.database,
                    sql: tb.sql?.trim() ? `${tb.sql.trimEnd()}\n\n${stmt}` : stmt
                  }
                : tb
            )
          );
          setActiveTabKey(activeTab.key);
        } else {
          handleNewQuery(stmt, `SELECT ${node.name}`, assetOverride?.id);
        }
      },
      onSubmitTicket: (sql, title, assetId) => {
        navigate('/tickets', {
          state: {
            prefillSql: sql,
            assetId: assetId || selectedAsset?.id,
            kind: 'sql_change',
            title
          }
        });
      },
      onOpenSshOps: (sshAsset: AssetItem) => {
        handleOpenSshOps(sshAsset);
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
    [selectedAsset, selectedDb, openOrFocusTab, handleNewQuery, handleOpenSshOps, activeTab, navigate, setActiveAssetId]
  );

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
              onSchemaMapChange={setSchemaCompletionMap}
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
                  let content: React.ReactNode = null;

                  if (tb.kind === 'query') {
                    content = (
                      <QueryTabView
                        tabKey={tb.key}
                        asset={tabAsset}
                        dbAssets={dbAssets}
                        database={tabDb}
                        sql={tb.sql || ''}
                        onChangeSql={(nextSql) =>
                          setTabs((prev) =>
                            prev.map((item) => (item.key === tb.key ? { ...item, sql: nextSql } : item))
                          )
                        }
                        onChangeAsset={(nextAssetId) => {
                          const nextAsset = dbAssets.find((a) => a.id === nextAssetId);
                          setActiveAssetId(nextAssetId);
                          setTabs((prev) =>
                            prev.map((item) =>
                              item.key === tb.key
                                ? { ...item, assetId: nextAssetId, database: nextAsset?.dbName }
                                : item
                            )
                          );
                        }}
                        onChangeDatabase={(nextDb) => {
                          setSelectedDb(nextDb);
                          setTabs((prev) =>
                            prev.map((item) => (item.key === tb.key ? { ...item, database: nextDb } : item))
                          );
                        }}
                        schemaCompletionMap={schemaCompletionMap}
                        onOpenHistory={() => setHistoryOpen(true)}
                      />
                    );
                  } else if (tb.kind === 'table_data') {
                    content = (
                      <TableDataTabView
                        asset={tabAsset}
                        database={tabDb}
                        schema={tb.schema || 'public'}
                        table={tb.table || tb.title}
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
                    content = <ObjectSourceTabView asset={tabAsset} node={tb.node} />;
                  } else if (tb.kind === 'ssh_ops') {
                    content = <SshOpsTabView initialAssetId={tb.assetId} />;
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
        onOpenObject={(node) => {
          if (node.kind === 'table' || node.kind === 'view' || node.kind === 'materialized_view') {
            treeActions.onOpenTableData(node);
          } else {
            treeActions.onOpenObjectSource(node);
          }
        }}
      />
    </ProdWatermarkGuard>
  );
};
