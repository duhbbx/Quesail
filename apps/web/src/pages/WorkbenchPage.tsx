import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import { Alert, Button, Space, Tabs, Tag, Typography } from 'antd';
import {
  CodeOutlined,
  FileTextOutlined,
  HistoryOutlined,
  PlusOutlined,
  SearchOutlined,
  TableOutlined,
  ToolOutlined,
  UnorderedListOutlined
} from '@ant-design/icons';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type { CatalogNode } from '../types/api';
import { ProdWatermarkGuard } from '../components/ProdWatermarkGuard';
import { EnvBadge } from '../components/EnvBadge';
import { SplitPane } from '../components/workbench/SplitPane';
import { CatalogTreePane, type CatalogTreeActions } from '../components/workbench/CatalogTreePane';
import { QueryTabView } from '../components/workbench/QueryTabView';
import { TableDataTabView } from '../components/workbench/TableDataTabView';
import { TableDesignTabView } from '../components/workbench/TableDesignTabView';
import { ObjectSourceTabView } from '../components/workbench/ObjectSourceTabView';
import { ObjectsListTabView } from '../components/workbench/ObjectsListTabView';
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
    default:
      return <CodeOutlined />;
  }
}

export const WorkbenchPage: React.FC = () => {
  const navigate = useNavigate();
  const { assets, activeAssetId, setActiveAssetId, themeSpec } = useApp();
  const { t } = useI18n();

  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);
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
    (initialSql?: string, title?: string) => {
      const queryCount = tabs.filter((tb) => tb.kind === 'query').length + 1;
      const nextKey = `query-${Date.now()}`;
      const newTab: WorkspaceTab = {
        key: nextKey,
        kind: 'query',
        title: title || `查询 ${queryCount}`,
        assetId: selectedAsset?.id || '',
        database: selectedDb,
        sql: initialSql ?? 'SELECT 1;'
      };
      setTabs((prev) => [...prev, newTab]);
      setActiveTabKey(nextKey);
    },
    [tabs, selectedAsset, selectedDb]
  );

  const treeActions = useMemo<CatalogTreeActions>(
    () => ({
      onOpenTableData: (node) => {
        if (!selectedAsset) return;
        const sc = node.schema || 'public';
        const tbl = node.table || node.name;
        const db = node.database || selectedDb;
        openOrFocusTab({
          key: `data:${selectedAsset.id}:${db || ''}:${sc}.${tbl}`,
          kind: 'table_data',
          title: `${sc}.${tbl} [数据]`,
          assetId: selectedAsset.id,
          database: db,
          schema: sc,
          table: tbl,
          node
        });
      },
      onOpenTableDesign: (node) => {
        if (!selectedAsset) return;
        const sc = node.schema || 'public';
        const tbl = node.table || node.name;
        const db = node.database || selectedDb;
        openOrFocusTab({
          key: `design:${selectedAsset.id}:${db || ''}:${sc}.${tbl}`,
          kind: 'table_design',
          title: `${sc}.${tbl} [结构]`,
          assetId: selectedAsset.id,
          database: db,
          schema: sc,
          table: tbl,
          node
        });
      },
      onOpenObjectSource: (node) => {
        if (!selectedAsset) return;
        const sc = node.schema || 'public';
        const name = node.table || node.name;
        const db = node.database || selectedDb;
        openOrFocusTab({
          key: `source:${selectedAsset.id}:${db || ''}:${node.kind}:${sc}.${name}`,
          kind: 'object_source',
          title: `${name} [源码]`,
          assetId: selectedAsset.id,
          database: db,
          schema: sc,
          objectName: name,
          objectKind: node.kind,
          node
        });
      },
      onOpenObjectsList: (node, objects) => {
        if (!selectedAsset) return;
        const db = node.database || selectedDb;
        const label = node.schema ? `${node.schema} · ${node.name}` : node.name;
        openOrFocusTab({
          key: `list:${selectedAsset.id}:${node.id}`,
          kind: 'objects_list',
          title: `${label} [对象]`,
          assetId: selectedAsset.id,
          database: db,
          schema: node.schema,
          folderKind: node.folderKind,
          node,
          objects
        });
      },
      onNewQuery: (sql, title) => handleNewQuery(sql, title),
      onGenerateSelect: (node) => {
        const fullName = node.schema ? `${node.schema}.${node.table || node.name}` : node.table || node.name;
        const stmt = `SELECT *\nFROM ${fullName}\nLIMIT 100;`;
        if (activeTab && activeTab.kind === 'query') {
          setTabs((prev) =>
            prev.map((tb) =>
              tb.key === activeTab.key
                ? { ...tb, sql: tb.sql?.trim() ? `${tb.sql.trimEnd()}\n\n${stmt}` : stmt }
                : tb
            )
          );
          setActiveTabKey(activeTab.key);
        } else {
          handleNewQuery(stmt, `SELECT ${node.name}`);
        }
      },
      onSubmitTicket: (sql, title) => {
        navigate('/tickets', {
          state: {
            prefillSql: sql,
            assetId: selectedAsset?.id,
            kind: 'sql_change',
            title
          }
        });
      }
    }),
    [selectedAsset, selectedDb, openOrFocusTab, handleNewQuery, activeTab, navigate]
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
      <div style={{ display: 'flex', flexDirection: 'column', gap: 8, flex: 1, minHeight: 0, height: '100%' }}>
        {/* Compact Top Workspace Strip */}
        <div
          className="qs-panel-card"
          style={{
            padding: '6px 10px',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            flexWrap: 'wrap',
            gap: 8,
            flexShrink: 0
          }}
        >
          <Space wrap size={8}>
            {selectedAsset && <EnvBadge env={selectedAsset.envTier} />}
            <Typography.Text strong>{selectedAsset?.assetName || '未选择数据库资产'}</Typography.Text>
            {selectedAsset && (
              <Tag className="qs-mono" style={{ margin: 0 }}>
                {selectedAsset.driverKey} · {selectedAsset.host}:{selectedAsset.port}
              </Tag>
            )}
            {selectedDb && (
              <Tag color="blue" style={{ margin: 0 }}>
                DB: {selectedDb}
              </Tag>
            )}
            {selectedAsset && (selectedAsset.readOnly || selectedAsset.envTier === 'prod') && (
              <Alert
                type="info"
                showIcon
                message={t('workbench.readOnlyNotice')}
                style={{ padding: '2px 10px', fontSize: 12 }}
              />
            )}
          </Space>

          <Space size={6}>
            <Button size="small" icon={<PlusOutlined />} onClick={() => handleNewQuery()}>
              {t('workbench.newTab')}
            </Button>
            <Button size="small" icon={<HistoryOutlined />} onClick={() => setHistoryOpen(true)}>
              {t('workbench.history')}
            </Button>
            <Button
              size="small"
              icon={<SearchOutlined />}
              onClick={() => setPaletteOpen(true)}
              style={{
                borderColor: themeSpec.colors.accentBorder,
                color: themeSpec.colors.accentText
              }}
            >
              {t('workbench.commandPalette')} (⌘K)
            </Button>
          </Space>
        </div>

        {/* Main SplitPane: Left CatalogTreePane / Right Multi-Type Workspace Tabs */}
        <div style={{ flex: 1, minHeight: 0 }}>
          <SplitPane
            direction="horizontal"
            storageKey="quesail_wb_main_split_v1"
            defaultRatio={0.23}
            minFirstPx={220}
            minSecondPx={420}
            first={
              <CatalogTreePane
                assets={dbAssets}
                selectedAsset={selectedAsset}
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
                    const tabDb = tb.database || selectedDb;
                    let content: React.ReactNode = null;

                    if (tb.kind === 'query') {
                      content = (
                        <QueryTabView
                          tabKey={tb.key}
                          asset={tabAsset}
                          database={tabDb}
                          sql={tb.sql || ''}
                          onChangeSql={(nextSql) =>
                            setTabs((prev) =>
                              prev.map((item) => (item.key === tb.key ? { ...item, sql: nextSql } : item))
                            )
                          }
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
