import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Checkbox,
  Drawer,
  Dropdown,
  Empty,
  Input,
  Modal,
  Popover,
  Segmented,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import type { MenuProps, TabsProps } from 'antd';
import {
  ApartmentOutlined,
  BarChartOutlined,
  BookOutlined,
  BugOutlined,
  BulbOutlined,
  CaretRightOutlined,
  CloseOutlined,
  CodeOutlined,
  ColumnHeightOutlined,
  ColumnWidthOutlined,
  CompassOutlined,
  CopyOutlined,
  DatabaseOutlined,
  DownloadOutlined,
  ExpandOutlined,
  EyeOutlined,
  FilterOutlined,
  FolderOpenOutlined,
  FormatPainterOutlined,
  HistoryOutlined,
  LeftOutlined,
  PushpinOutlined,
  RetweetOutlined,
  RightOutlined,
  SafetyCertificateOutlined,
  SaveOutlined,
  SendOutlined,
  SnippetsOutlined,
  StopOutlined,
  SwapOutlined,
  SyncOutlined,
  UnorderedListOutlined
} from '@ant-design/icons';
import { Statistic } from 'antd';
import { api } from '../../api/client';
import { sqlLspClient } from '../../api/sqlLspClient';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type {
  AssetItem,
  ConvertSqlResponse,
  ExplainPlanNode,
  ExplainResponse,
  ExportJobItem,
  OptimizeSqlResponse,
  PolicyCheckResponse,
  QueryResultResponse,
  QueryResultSet,
  SqlDiagnosticItem,
  SymbolInfoResponse
} from '../../types/api';
import { CodeMirrorEditor, formatSqlQuick } from '../CodeMirrorEditor';
import { expandStatementStars, findAllStarExpansionsInStatement, findProjectionStarOffsets } from '../../utils/sqlStarExpand';
import { quoteSqlIdentifier, quoteSqlTableRef } from '../../utils/sqlIdentifiers';
import { getGrantedDatabases, getGrantedSchemas, isDatabaseAllowedByGrants, isSchemaAllowedByGrants, resolvePreferredDatabase } from '../../utils/assetScope';
import { pickPreferredSchema, resolveContextSelectorMode, resolveEngineProfile, canWriteAssetDirectly } from '../../utils/engineProfiles';
import {
  loadSavedParamBindings,
  saveParamBindings,
  scanSqlParameters,
  substituteSqlParameters
} from '../../utils/sqlParameters';
import { inferChangeTicketKind } from '../../utils/ticketKinds';
import { DbDriverIcon } from '../DbDriverIcon';
import { EnvBadge } from '../EnvBadge';
import { VirtualResultGrid } from '../VirtualResultGrid';
import { CellInspectorDrawer } from './CellInspectorDrawer';
import { ResultChartView } from './ResultChartView';
import { saveQueryItem } from './queryLibraryStore';
import { SplitPane } from './SplitPane';
import type { InspectedCellPayload } from './workbenchTypes';
import { showErrorModal } from '../ErrorDialog';

interface QueryTabViewProps {
  tabKey: string;
  asset: AssetItem | null;
  dbAssets: AssetItem[];
  database?: string;
  schema?: string;
  sql: string;
  onChangeSql: (sql: string) => void;
  onChangeAsset: (assetId: string) => void;
  onChangeDatabase: (db: string) => void;
  onChangeSchema?: (schema: string) => void;
  schemaCompletionMap: Record<string, string[]>;
  metadataStatus?: { ready: boolean; objectCount: number; loading: boolean; failed?: boolean };
  onRefreshMetadata?: (force?: boolean) => Promise<void> | void;
  onOpenHistory: () => void;
  onOpenInNewTab?: (sql: string, title?: string) => void;
  onGotoSymbol?: (info: SymbolInfoResponse) => void;
  onOpenDataTasks?: () => void;
  onOpenDedicatedWorkbench?: (asset: AssetItem, database?: string) => void;
  onAskAiFix?: (errorText: string, sql: string) => void;
}

function isMutatingSqlStatement(sqlText: string): boolean {
  const stripped = sqlText
    .replace(/^\s*(?:--[^\n]*\n|\/\*[\s\S]*?\*\/\s*)*/g, '')
    .trim();
  return /^(INSERT|UPDATE|DELETE|MERGE|REPLACE|UPSERT|CREATE|ALTER|DROP|TRUNCATE|RENAME)\b/i.test(stripped);
}

function wrapStatementsInTransaction(stmts: string[], driverKey?: string): string {
  const cleaned = stmts.map((s) => s.trim().replace(/;+\s*$/, '') + ';').join('\n');
  const d = (driverKey || '').toLowerCase();
  if (d.includes('mysql') || d.includes('maria') || d.includes('tidb')) {
    return `START TRANSACTION;\n${cleaned}\nCOMMIT;`;
  }
  if (d.includes('sqlserver') || d.includes('mssql')) {
    return `BEGIN TRANSACTION;\n${cleaned}\nCOMMIT TRANSACTION;`;
  }
  if (d.includes('oracle') || d.includes('dameng') || d === 'dm' || d === 'dm8') {
    return `${cleaned}\nCOMMIT;`;
  }
  return `BEGIN;\n${cleaned}\nCOMMIT;`;
}

const SQL_SNIPPETS: Array<{ key: string; label: string; sql: string }> = [
  {
    key: 'select',
    label: 'SELECT 分页查询',
    sql: 'SELECT id, order_no, status, amount_cents, created_at\nFROM public.orders\nWHERE status = \'PAID\'\nORDER BY id DESC\nLIMIT 100;'
  },
  {
    key: 'join',
    label: 'JOIN 关联查询',
    sql: 'SELECT o.id, o.order_no, o.amount_cents, c.full_name, c.phone\nFROM public.orders o\nINNER JOIN public.customers c ON c.id = o.user_id\nORDER BY o.id DESC\nLIMIT 100;'
  },
  {
    key: 'cte',
    label: 'CTE (WITH) 聚合统计',
    sql: 'WITH daily_orders AS (\n  SELECT date_trunc(\'day\', created_at) AS biz_day, status, amount_cents\n  FROM public.orders\n)\nSELECT biz_day, status, COUNT(*) AS cnt, SUM(amount_cents) AS gmv_cents\nFROM daily_orders\nGROUP BY biz_day, status\nORDER BY biz_day DESC;'
  },
  {
    key: 'create_table',
    label: 'CREATE TABLE 建表模板',
    sql: 'CREATE TABLE public.example_audit (\n  id BIGINT PRIMARY KEY,\n  biz_key VARCHAR(64) NOT NULL,\n  payload JSONB,\n  created_at TIMESTAMPTZ NOT NULL DEFAULT now()\n);'
  },
  {
    key: 'explain',
    label: 'EXPLAIN ANALYZE 模板',
    sql: 'EXPLAIN (ANALYZE, BUFFERS)\nSELECT id, order_no, status\nFROM public.orders\nWHERE status = \'PAID\'\nLIMIT 100;'
  }
];

function flattenPlanNodes(nodes: ExplainPlanNode[] | undefined, depth = 0): Array<ExplainPlanNode & { depth: number }> {
  if (!nodes) return [];
  const out: Array<ExplainPlanNode & { depth: number }> = [];
  for (const n of nodes) {
    out.push({ ...n, depth });
    if (n.children && n.children.length > 0) {
      out.push(...flattenPlanNodes(n.children, depth + 1));
    }
  }
  return out;
}

export const QueryTabView: React.FC<QueryTabViewProps> = ({
  tabKey,
  asset,
  dbAssets,
  database,
  schema,
  sql,
  onChangeSql,
  onChangeAsset,
  onChangeDatabase,
  onChangeSchema,
  schemaCompletionMap,
  metadataStatus,
  onRefreshMetadata,
  onOpenHistory,
  onOpenInNewTab,
  onGotoSymbol,
  onOpenDataTasks,
  onOpenDedicatedWorkbench,
  onAskAiFix
}) => {
  const navigate = useNavigate();
  const { envPolicies, themeSpec, preferences, hasCapability, canAccessAdmin, openTicketModal } = useApp();
  const canManageAssets = hasCapability('assets:manage');
  const { t } = useI18n();
  const engineProfile = useMemo(() => resolveEngineProfile(asset), [asset]);

  const [selectedSql, setSelectedSql] = useState('');
  const [cursorOffset, setCursorOffset] = useState(0);
  const [running, setRunning] = useState(false);
  const [activeRequestId, setActiveRequestId] = useState<string | null>(null);
  const cancelledRef = useRef(false);

  const [result, setResult] = useState<QueryResultResponse | null>(null);
  const [explainResult, setExplainResult] = useState<ExplainResponse | null>(null);
  const [diagnostics, setDiagnostics] = useState<SqlDiagnosticItem[]>([]);
  const [diagMetaInfo, setDiagMetaInfo] = useState<{ fresh: boolean; objectCount: number }>({
    fresh: false,
    objectCount: 0
  });
  const [jumpToLine, setJumpToLine] = useState<{ line: number; nonce: number } | null>(null);

  const [policyReport, setPolicyReport] = useState<PolicyCheckResponse | null>(null);
  const [policyModalOpen, setPolicyModalOpen] = useState(false);

  const [resultLayout, setResultLayout] = useState<'vertical' | 'horizontal' | 'editor_only'>(
    preferences?.queryResult?.querySplitLayout === 'horizontal' ? 'horizontal' : 'vertical'
  );
  const [maxRows, setMaxRows] = useState<number>(preferences?.queryResult?.queryRowLimit || 1000);
  const [databases, setDatabases] = useState<string[]>([]);
  const [schemas, setSchemas] = useState<string[]>([]);
  const [loadingContext, setLoadingContext] = useState(false);
  const [contextReloadNonce, setContextReloadNonce] = useState(0);
  const schemaRef = useRef(schema);
  schemaRef.current = schema;
  const onChangeSchemaRef = useRef(onChangeSchema);
  onChangeSchemaRef.current = onChangeSchema;
  const onChangeDatabaseRef = useRef(onChangeDatabase);
  onChangeDatabaseRef.current = onChangeDatabase;
  const onRefreshMetadataRef = useRef(onRefreshMetadata);
  onRefreshMetadataRef.current = onRefreshMetadata;
  const [activeBottomTab, setActiveBottomTab] = useState<string>('result-0');
  const [inspectedCell, setInspectedCell] = useState<InspectedCellPayload | null>(null);

  const sqlFileInputRef = useRef<HTMLInputElement | null>(null);
  const [saveLibOpen, setSaveLibOpen] = useState(false);
  const [libTitle, setLibTitle] = useState('');
  const [libDesc, setLibDesc] = useState('');
  const [libTags, setLibTags] = useState<string[]>(['常用查询']);
  const [libVisibility, setLibVisibility] = useState<'team' | 'private'>('team');
  const [resultFilter, setResultFilter] = useState('');
  const [hiddenCols, setHiddenCols] = useState<Set<string>>(new Set());
  const [pinnedResults, setPinnedResults] = useState<Array<{ id: string; title: string; set: QueryResultSet }>>([]);
  const [rowInspectOpen, setRowInspectOpen] = useState(false);
  const [rowInspectIdx, setRowInspectIdx] = useState(0);

  // SQL Parameter Binding Modal state
  const [paramModal, setParamModal] = useState<{
    open: boolean;
    rawSql: string;
    params: string[];
    values: Record<string, string>;
    autoQuote: boolean;
  }>({ open: false, rawSql: '', params: [], values: {}, autoQuote: true });

  // C++ SQL Optimizer Drawer state
  const [optimizerOpen, setOptimizerOpen] = useState(false);
  const [optimizing, setOptimizing] = useState(false);
  const [optimizeResult, setOptimizeResult] = useState<OptimizeSqlResponse | null>(null);

  // Dialect Converter Modal state
  const [convertOpen, setConvertOpen] = useState(false);
  const [converting, setConverting] = useState(false);
  const [targetDialect, setTargetDialect] = useState<string>('mysql');
  const [convertResult, setConvertResult] = useState<ConvertSqlResponse | null>(null);

  // Manual transaction buffer state (for non-prod writable SQL connections)
  const [txMode, setTxMode] = useState<'auto' | 'manual'>('auto');
  const [txStagedSqls, setTxStagedSqls] = useState<string[]>([]);
  const [txCommitting, setTxCommitting] = useState(false);
  const [txPreviewOpen, setTxPreviewOpen] = useState(false);

  const canUseManualTx = Boolean(
    asset &&
      engineProfile.supportsSqlTools &&
      !asset.readOnly &&
      asset.envTier !== 'prod' &&
      canWriteAssetDirectly(asset, hasCapability('query:write_direct'), database)
  );

  useEffect(() => {
    setTxMode('auto');
    setTxStagedSqls([]);
  }, [asset?.id, database]);

  const detectedSqlParams = useMemo(() => scanSqlParameters(sql).params, [sql]);

  // Server-side Async Masked Export Modal state
  const [maskedExportOpen, setMaskedExportOpen] = useState(false);
  const [maskedFormat, setMaskedFormat] = useState<'csv' | 'jsonl' | 'sql'>('csv');
  const [creatingExport, setCreatingExport] = useState(false);
  const [maskedExportResult, setMaskedExportResult] = useState<ExportJobItem | null>(null);

  const contextMode = useMemo(() => resolveContextSelectorMode(asset?.driverKey), [asset?.driverKey]);

  const dbOptions = useMemo(() => {
    const { restricted, databases: grantedDbs } = getGrantedDatabases(asset);
    if (restricted) {
      const merged = new Set<string>();
      databases.forEach((d) => {
        if (isDatabaseAllowedByGrants(asset, d)) merged.add(d);
      });
      grantedDbs.forEach((d) => {
        if (!d.includes('*')) merged.add(d);
      });
      if (database && isDatabaseAllowedByGrants(asset, database)) {
        merged.add(database);
      }
      return Array.from(merged).filter(Boolean);
    }
    const merged = new Set<string>(databases);
    if (database) merged.add(database);
    if (asset?.dbName) merged.add(asset.dbName);
    return Array.from(merged).filter(Boolean);
  }, [asset, databases, database]);

  const schemaOptions = useMemo(() => {
    const activeDb = resolvePreferredDatabase(asset, database) || dbOptions[0];
    const { restricted, schemas: grantedSchemas } = getGrantedSchemas(asset, activeDb);
    const merged = new Set<string>();
    schemas.forEach((s) => {
      if (!restricted || isSchemaAllowedByGrants(asset, activeDb, s)) merged.add(s);
    });
    if (restricted) {
      grantedSchemas.forEach((s) => {
        if (!s.includes('*')) merged.add(s);
      });
    }
    if (schema && (!restricted || isSchemaAllowedByGrants(asset, activeDb, schema))) {
      merged.add(schema);
    }
    return Array.from(merged).filter(Boolean);
  }, [asset, database, dbOptions, schemas, schema]);

  const showDatabaseSelector = Boolean(
    asset && (contextMode === 'database_only' || contextMode === 'database_and_schema' || dbOptions.length > 1)
  );
  const showSchemaSelector = Boolean(
    asset &&
      (contextMode === 'schema_only' ||
        contextMode === 'database_and_schema' ||
        (contextMode !== 'database_only' && schemaOptions.length > 0))
  );
  const effectiveSchema = schema || (showSchemaSelector ? schemaOptions[0] : undefined);

  // Load database & schema list for the selected connection in Row 2
  useEffect(() => {
    if (!asset) {
      setDatabases([]);
      setSchemas([]);
      setLoadingContext(false);
      return;
    }
    const contextMode = resolveContextSelectorMode(asset.driverKey);
    const { restricted: dbRestricted, databases: grantedDbs } = getGrantedDatabases(asset);
    const effectiveDb = resolvePreferredDatabase(asset, database);
    if (effectiveDb && effectiveDb !== database) {
      onChangeDatabaseRef.current(effectiveDb);
    }
    let active = true;
    setLoadingContext(true);
    (async () => {
      const dbSet = new Set<string>();
      const schemaSet = new Set<string>();
      let schemaConnFailed = false;
      try {
        const res = await api.getWorkbenchSchema(asset.id, effectiveDb);
        if (!active) return;
        (res.databases || []).forEach((d) => {
          if (d) dbSet.add(d);
        });
        (res.schemas || []).forEach((s) => {
          if (s) schemaSet.add(s);
        });
      } catch (err) {
        const msg = err instanceof Error ? err.message : String(err || '');
        if (/502|bad gateway|worker rpc error|can't connect|unknown .* host|refused|no such host|lookup|timeout|timed out|eof|unreachable|denied|password|decrypt|连接|未安装|无法打开|无权访问|无效的用户名/i.test(msg)) {
          schemaConnFailed = true;
        }
      }

      const needMoreDbs =
        (contextMode === 'database_only' || contextMode === 'database_and_schema') && dbSet.size === 0;
      const needMoreSchemas =
        (contextMode === 'schema_only' || contextMode === 'database_and_schema') && schemaSet.size === 0;

      if (!schemaConnFailed && (needMoreDbs || needMoreSchemas)) {
        try {
          const catRes = await api.getWorkbenchCatalog(asset.id, {
            id: `conn:${asset.id}`,
            name: asset.assetName,
            kind: 'connection',
            database: effectiveDb || asset.dbName
          });
          if (!active) return;
          const nodes = catRes.nodes || [];
          const dbNodes = nodes.filter((n) => n.kind === 'database');
          dbNodes.forEach((n) => {
            if (n.name) dbSet.add(n.name);
          });
          nodes
            .filter((n) => n.kind === 'schema')
            .forEach((n) => {
              if (n.name) schemaSet.add(n.name);
            });

          if (contextMode === 'database_and_schema' && schemaSet.size === 0) {
            const targetDbName = effectiveDb || asset.dbName || dbNodes[0]?.name;
            const matchedDbNode = dbNodes.find((n) => n.name === targetDbName) || dbNodes[0];
            if (matchedDbNode) {
              try {
                const subRes = await api.getWorkbenchCatalog(asset.id, matchedDbNode);
                if (!active) return;
                (subRes.nodes || [])
                  .filter((n) => n.kind === 'schema')
                  .forEach((n) => {
                    if (n.name) schemaSet.add(n.name);
                  });
              } catch {
                // ignore child schema fallback failure
              }
            }
          }
        } catch {
          // ignore catalog fallback failure
        }
      }

      if (!active) return;

      if (dbRestricted) {
        grantedDbs.forEach((d) => {
          if (!d.includes('*')) dbSet.add(d);
        });
      }
      if (effectiveDb && (!dbRestricted || isDatabaseAllowedByGrants(asset, effectiveDb))) {
        dbSet.add(effectiveDb);
      } else if (asset.dbName && (!dbRestricted || isDatabaseAllowedByGrants(asset, asset.dbName))) {
        dbSet.add(asset.dbName);
      }

      const { restricted: schRestricted, schemas: grantedSchemas } = getGrantedSchemas(asset, effectiveDb);
      if (schRestricted) {
        grantedSchemas.forEach((s) => {
          if (!s.includes('*')) schemaSet.add(s);
        });
      }

      const finalDbs = Array.from(dbSet).filter((d) => !dbRestricted || isDatabaseAllowedByGrants(asset, d));
      const finalSchemas = Array.from(schemaSet).filter(
        (s) => !schRestricted || isSchemaAllowedByGrants(asset, effectiveDb, s)
      );

      setDatabases(finalDbs);
      setSchemas(finalSchemas);

      if ((contextMode === 'schema_only' || contextMode === 'database_and_schema' || finalSchemas.length > 0) && onChangeSchemaRef.current) {
        const preferred = pickPreferredSchema(finalSchemas, asset.driverKey, asset.username, schemaRef.current);
        if (preferred && preferred !== schemaRef.current) {
          onChangeSchemaRef.current(preferred);
        }
      }
    })().finally(() => {
      if (active) setLoadingContext(false);
    });
    return () => {
      active = false;
    };
  }, [asset, database, contextReloadNonce]);

  // Ensure metadata cache is warmed when a query tab opens or changes asset/database
  useEffect(() => {
    if (asset && !metadataStatus?.ready && !metadataStatus?.loading && !metadataStatus?.failed) {
      void onRefreshMetadataRef.current?.(false);
    }
  }, [asset, database, metadataStatus?.ready, metadataStatus?.loading, metadataStatus?.failed]);

  const docVersionRef = useRef(0);

  // Receive pushed diagnostics from SQL LSP WebSocket when connected
  useEffect(() => {
    return sqlLspClient.onDiagnostics(tabKey, (ev) => {
      if (ev.version !== docVersionRef.current) return;
      setDiagnostics(ev.diagnostics || []);
      setDiagMetaInfo({
        fresh: Boolean(ev.metadataFresh),
        objectCount: Number(ev.catalogObjectCount || 0)
      });
    });
  }, [tabKey]);

  // Notify LSP server when tab unmounts
  useEffect(() => {
    return () => {
      sqlLspClient.closeDoc(tabKey);
    };
  }, [tabKey]);

  // Live C++ SQL diagnostics via SQL LSP WebSocket (or AbortController + docVersion guarded HTTP fallback)
  useEffect(() => {
    const version = ++docVersionRef.current;
    if (!asset) {
      setDiagnostics([]);
      setDiagMetaInfo({ fresh: false, objectCount: 0 });
      return;
    }
    if (!sql.trim()) {
      setDiagnostics([]);
      setDiagMetaInfo({ fresh: false, objectCount: 0 });
      if (sqlLspClient.isConnected()) {
        sqlLspClient.syncDoc({
          tabId: tabKey,
          assetId: asset.id,
          database,
          schema: effectiveSchema,
          version,
          sql
        });
      }
      return;
    }

    if (sqlLspClient.isConnected()) {
      sqlLspClient.syncDoc({
        tabId: tabKey,
        assetId: asset.id,
        database,
        schema: effectiveSchema,
        version,
        sql
      });
      return;
    }

    const ctrl = new AbortController();
    const timer = window.setTimeout(async () => {
      try {
        const res = await api.diagnoseSql(
          asset.id,
          {
            driver: asset.driverKey,
            database,
            schema: effectiveSchema,
            sql
          },
          ctrl.signal
        );
        if (!ctrl.signal.aborted && docVersionRef.current === version) {
          setDiagnostics(res.diagnostics || []);
          setDiagMetaInfo({
            fresh: Boolean(res.metadataFresh),
            objectCount: Number(res.catalogObjectCount || 0)
          });
        }
      } catch {
        // silent for background lint / cancellation
      }
    }, 450);
    return () => {
      ctrl.abort();
      window.clearTimeout(timer);
    };
  }, [asset, database, effectiveSchema, metadataStatus?.objectCount, metadataStatus?.ready, sql, tabKey]);

  const handleRequestCompletions = useCallback(
    async ({
      sql: docSql,
      cursor,
      explicit,
      signal
    }: {
      sql: string;
      cursor: number;
      explicit: boolean;
      signal?: AbortSignal;
    }) => {
      if (!asset) return null;
      return sqlLspClient.requestCompletion(
        tabKey,
        asset.id,
        {
          driver: asset.driverKey,
          database,
          schema: effectiveSchema,
          sql: docSql,
          cursor,
          maxItems: 128,
          automatic: !explicit,
          version: docVersionRef.current
        },
        signal
      );
    },
    [asset, database, effectiveSchema, tabKey]
  );

  const jumpEditorTo = useCallback((line: number) => {
    setJumpToLine({ line, nonce: Date.now() });
  }, []);

  const resultSets = useMemo<QueryResultSet[]>(() => {
    if (!result) return [];
    if (result.resultSets && result.resultSets.length > 0) return result.resultSets;
    if (result.columns && result.columns.length > 0) {
      return [
        {
          title: '结果 1',
          columns: result.columns,
          columnTypes: result.columnTypes,
          rows: result.rows,
          affectedRows: result.affectedRows,
          elapsedMs: result.elapsedMs,
          truncated: result.truncated,
          cellTruncated: result.cellTruncated,
          error: result.error
        }
      ];
    }
    return [];
  }, [result]);

  const activeResultSet = useMemo<QueryResultResponse | null>(() => {
    if (activeBottomTab.startsWith('pinned-')) {
      const pId = activeBottomTab.replace('pinned-', '');
      const found = pinnedResults.find((p) => p.id === pId);
      if (found) {
        return {
          ...found.set,
          elapsedMs: found.set.elapsedMs ?? 0,
          truncated: Boolean(found.set.truncated),
          cellTruncated: Boolean(found.set.cellTruncated)
        };
      }
    }
    if (!activeBottomTab.startsWith('result-')) {
      if (resultSets.length > 0) {
        const rs = resultSets[0];
        return {
          ...rs,
          elapsedMs: rs.elapsedMs ?? result?.elapsedMs ?? 0,
          truncated: Boolean(rs.truncated ?? result?.truncated),
          cellTruncated: Boolean(rs.cellTruncated ?? result?.cellTruncated)
        };
      }
      return result;
    }
    const idx = Number(activeBottomTab.replace('result-', ''));
    const rs = resultSets[idx];
    if (!rs) return result;
    return {
      columns: rs.columns,
      columnTypes: rs.columnTypes,
      rows: rs.rows,
      affectedRows: rs.affectedRows,
      elapsedMs: rs.elapsedMs ?? result?.elapsedMs ?? 0,
      truncated: Boolean(rs.truncated ?? result?.truncated),
      cellTruncated: Boolean(rs.cellTruncated ?? result?.cellTruncated),
      maskedCount: result?.maskedCount,
      maskedColumns: result?.maskedColumns,
      breakGlassNo: result?.breakGlassNo,
      appliedEnvPolicy: result?.appliedEnvPolicy,
      error: rs.error
    };
  }, [activeBottomTab, resultSets, result, pinnedResults]);

  const extractStatementAtOffset = (text: string, offset: number): string => {
    const safeOffset = Math.max(0, Math.min(offset, text.length));
    const splits: number[] = [0];
    let inSingle = false;
    let inDouble = false;
    let inLineComment = false;
    let inBlockComment = false;
    for (let i = 0; i < text.length; i++) {
      const ch = text[i];
      const nxt = text[i + 1] || '';
      if (inLineComment) {
        if (ch === '\n') inLineComment = false;
        continue;
      }
      if (inBlockComment) {
        if (ch === '*' && nxt === '/') {
          inBlockComment = false;
          i++;
        }
        continue;
      }
      if (!inSingle && !inDouble) {
        if (ch === '-' && nxt === '-') {
          inLineComment = true;
          i++;
          continue;
        }
        if (ch === '/' && nxt === '*') {
          inBlockComment = true;
          i++;
          continue;
        }
        if (ch === ';') {
          splits.push(i + 1);
          continue;
        }
      }
      if (ch === "'" && !inDouble) {
        if (inSingle && nxt === "'") {
          i++;
        } else {
          inSingle = !inSingle;
        }
      } else if (ch === '"' && !inSingle) {
        inDouble = !inDouble;
      }
    }
    splits.push(text.length);
    for (let idx = 0; idx < splits.length - 1; idx++) {
      const start = splits[idx];
      const end = splits[idx + 1];
      if (safeOffset >= start && safeOffset <= end) {
        return text.slice(start, end).replace(/;\s*$/, '').trim();
      }
    }
    return text.trim();
  };

  const handleLookupSymbol = useCallback(
    async ({ sql: docSql, cursor }: { sql: string; cursor: number }) => {
      if (!asset) return null;
      return sqlLspClient.requestHover(tabKey, asset.id, {
        driver: asset.driverKey,
        database,
        schema: effectiveSchema,
        sql: docSql,
        cursor,
        version: docVersionRef.current
      });
    },
    [asset, database, effectiveSchema, tabKey]
  );

  const executeSqlDirectly = useCallback(
    async (sqlToRun: string) => {
      if (!asset) return;
      if (txMode === 'manual' && canUseManualTx && isMutatingSqlStatement(sqlToRun)) {
        setTxStagedSqls((prev) => {
          const next = [...prev, sqlToRun.trim()];
          message.info(`已暂存到手动事务缓冲区（共 ${next.length} 条），点击「COMMIT 提交」统一生效`);
          setResult({
            columns: [],
            columnTypes: [],
            rows: [],
            affectedRows: 0,
            elapsedMs: 0,
            truncated: false,
            cellTruncated: false,
            messages: [
              `[手动事务] 已暂存第 ${next.length} 条写入语句：`,
              sqlToRun.trim()
            ]
          });
          setActiveBottomTab('messages');
          return next;
        });
        return;
      }
      const reqId = `req-${Date.now()}`;
      setActiveRequestId(reqId);
      cancelledRef.current = false;
      setRunning(true);
      try {
        const res = await api.runWorkbenchQuery(asset.id, {
          requestId: reqId,
          database,
          schema: effectiveSchema,
          sql: sqlToRun,
          maxRows
        });
        if (cancelledRef.current) return;
        if (res.requestId) setActiveRequestId(res.requestId);
        setResult(res);
        if ((res.resultSets && res.resultSets.length > 0) || res.columns.length > 0) {
          setActiveBottomTab('result-0');
        } else {
          setActiveBottomTab('messages');
        }
        if (!res.error && /(^|;)\s*(CREATE|ALTER|DROP|TRUNCATE|RENAME)\b/i.test(sqlToRun)) {
          void onRefreshMetadata?.(true);
        }
      } catch (err) {
        if (!cancelledRef.current) {
          const msg = err instanceof Error ? err.message : '查询执行失败';
          showErrorModal({
            key: `query-exec:${asset.id}:${tabKey}`,
            title: `${asset.assetName} 查询执行失败`,
            error: err,
            asset,
            canManageAssets,
            onEditAsset: canManageAssets
              ? (targetAsset) => navigate('/admin', { state: { tab: 'assets', editAssetId: targetAsset.id } })
              : undefined,
            onOpenDrivers: canAccessAdmin
              ? (drvKey) => navigate('/admin', { state: { tab: 'drivers', driverKey: drvKey || asset.driverKey } })
              : undefined,
            onAskAiFix: onAskAiFix ? (rawErr) => onAskAiFix(rawErr, sqlToRun) : undefined
          });
          setResult({
            columns: [],
            columnTypes: [],
            rows: [],
            affectedRows: 0,
            elapsedMs: 0,
            truncated: false,
            cellTruncated: false,
            error: msg,
            messages: [msg]
          });
          setActiveBottomTab('messages');
        }
      } finally {
        setRunning(false);
        setActiveRequestId(null);
      }
    },
    [asset, canAccessAdmin, canManageAssets, canUseManualTx, database, effectiveSchema, maxRows, navigate, onAskAiFix, onRefreshMetadata, tabKey, txMode]
  );

  const handleCommitManualTx = useCallback(async () => {
    if (!asset || txStagedSqls.length === 0) return;
    const bundled = wrapStatementsInTransaction(txStagedSqls, asset.driverKey);
    setTxCommitting(true);
    try {
      const res = await api.runWorkbenchQuery(asset.id, {
        requestId: `tx-commit-${Date.now()}`,
        database,
        schema: effectiveSchema,
        sql: bundled,
        maxRows: 100
      });
      setResult(res);
      setActiveBottomTab('messages');
      if (res.error) {
        showErrorModal({
          key: `tx-commit-err:${asset.id}`,
          title: '手动事务 COMMIT 执行失败',
          error: new Error(res.error),
          asset,
          onAskAiFix: onAskAiFix ? (rawErr) => onAskAiFix(rawErr, bundled) : undefined
        });
        return;
      }
      const count = txStagedSqls.length;
      const hadDdl = txStagedSqls.some((s) => /\b(CREATE|ALTER|DROP|TRUNCATE|RENAME)\b/i.test(s));
      setTxStagedSqls([]);
      message.success(`事务 COMMIT 成功，已原子提交 ${count} 条语句`);
      if (hadDdl) {
        void onRefreshMetadata?.(true);
      }
    } catch (err) {
      showErrorModal({
        key: `tx-commit-err:${asset.id}`,
        title: '手动事务 COMMIT 失败',
        error: err,
        asset,
        onAskAiFix: onAskAiFix ? (rawErr) => onAskAiFix(rawErr, bundled) : undefined
      });
    } finally {
      setTxCommitting(false);
    }
  }, [asset, database, effectiveSchema, onRefreshMetadata, txStagedSqls]);

  const handleRollbackManualTx = useCallback(() => {
    const count = txStagedSqls.length;
    setTxStagedSqls([]);
    setResult({
      columns: [],
      columnTypes: [],
      rows: [],
      affectedRows: 0,
      elapsedMs: 0,
      truncated: false,
      cellTruncated: false,
      messages: [`[手动事务] 已执行 ROLLBACK，丢弃 ${count} 条未提交写入语句`]
    });
    setActiveBottomTab('messages');
    message.info(`已回滚并清空 ${count} 条暂存语句`);
  }, [txStagedSqls.length]);

  const handleRun = useCallback(
    async (mode: 'all' | 'selection' | 'current') => {
      if (!asset) return;
      let sqlToRun = sql.trim();
      if (mode === 'selection' && selectedSql.trim()) {
        sqlToRun = selectedSql.trim();
      } else if (mode === 'current') {
        sqlToRun = extractStatementAtOffset(sql, cursorOffset) || sql.trim();
      }
      if (!sqlToRun) {
        message.warning('请输入 SQL 语句');
        return;
      }
      const { params } = scanSqlParameters(sqlToRun);
      if (params.length > 0) {
        const saved = loadSavedParamBindings();
        const values: Record<string, string> = {};
        params.forEach((p) => {
          values[p] = saved[p] ?? '';
        });
        setParamModal({
          open: true,
          rawSql: sqlToRun,
          params,
          values,
          autoQuote: true
        });
        return;
      }
      await executeSqlDirectly(sqlToRun);
    },
    [asset, cursorOffset, executeSqlDirectly, selectedSql, sql]
  );

  const handleStop = async () => {
    cancelledRef.current = true;
    const reqId = activeRequestId;
    setRunning(false);
    setActiveRequestId(null);
    if (reqId) {
      try {
        await api.cancelQuery(reqId);
      } catch {
        // ignore cancel error
      }
    }
    message.info('已发送停止查询请求');
  };

  const handleFormatCpp = async () => {
    if (!sql.trim()) return;
    if (!asset) {
      onChangeSql(formatSqlQuick(sql));
      return;
    }
    try {
      const res = await api.formatSql(asset.id, { driver: asset.driverKey, sql });
      onChangeSql(res.formattedSql || formatSqlQuick(sql));
      message.success('已完成 SQL 格式化');
    } catch {
      onChangeSql(formatSqlQuick(sql));
    }
  };

  const expandableStars = useMemo(
    () => findAllStarExpansionsInStatement(sql, cursorOffset, schemaCompletionMap, asset?.driverKey),
    [sql, cursorOffset, schemaCompletionMap, asset?.driverKey]
  );

  const handleExpandSelectStar = async () => {
    if (!sql.trim()) {
      message.info('当前编辑器为空');
      return;
    }
    let nextSql = sql;
    let expandedCount = 0;
    let totalCols = 0;

    if (asset) {
      const offsets = findProjectionStarOffsets(nextSql, cursorOffset);
      for (let i = offsets.length - 1; i >= 0; i--) {
        const starEnd = offsets[i];
        try {
          const res = await api.completeSql(asset.id, {
            driver: asset.driverKey,
            database,
            schema: effectiveSchema,
            sql: nextSql,
            cursor: starEnd,
            maxItems: 32,
            automatic: false
          });
          const item = res?.items?.find((it) => it.label === '展开全部字段' && it.insertText);
          if (res && item && item.insertText) {
            const from = typeof item.from === 'number' ? item.from : typeof res.from === 'number' ? res.from : starEnd - 1;
            const to = typeof item.to === 'number' ? item.to : typeof res.to === 'number' ? res.to : starEnd;
            if (from >= 0 && to >= from && to <= nextSql.length) {
              nextSql = `${nextSql.slice(0, from)}${item.insertText}${nextSql.slice(to)}`;
              expandedCount += 1;
              const colMatch = item.detail?.match(/(\d+)\s*(?:columns|列)/i);
              totalCols += colMatch ? Number(colMatch[1]) : item.insertText.split(',').length;
            }
          }
        } catch {
          // Fall back to local schema expansion below
        }
      }
    }

    const fallbackCursor = Math.min(cursorOffset, nextSql.length);
    const localExpanded = expandStatementStars(nextSql, fallbackCursor, schemaCompletionMap, asset?.driverKey);
    if (localExpanded && localExpanded.expandedCount > 0) {
      nextSql = localExpanded.sql;
      expandedCount += localExpanded.expandedCount;
      totalCols += localExpanded.columnCount;
    }

    if (expandedCount > 0 && nextSql !== sql) {
      onChangeSql(nextSql);
      message.success(`已展开 SELECT *（${totalCols} 个字段）`);
      return;
    }
    message.info('当前语句未检测到可展开的 SELECT *，或目标表字段尚未加载');
  };

  const handleExplain = async () => {
    if (!asset) return;
    const targetSql = (selectedSql.trim() || sql).trim();
    if (!targetSql) {
      message.warning('请输入要分析执行计划的 SQL');
      return;
    }
    try {
      const res = await api.explainSql(asset.id, { database, schema: effectiveSchema, sql: targetSql });
      setExplainResult(res);
      setActiveBottomTab('explain');
    } catch (err) {
      showErrorModal({
        key: `query-explain:${asset.id}`,
        title: 'EXPLAIN 执行计划分析失败',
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
  };

  const handlePolicyCheck = async () => {
    if (!asset) return;
    const sqlToCheck = (selectedSql.trim() || sql).trim();
    if (!sqlToCheck) return;
    try {
      const rep = await api.policyCheck(asset.id, { database, schema: effectiveSchema, sql: sqlToCheck });
      setPolicyReport(rep);
      setPolicyModalOpen(true);
    } catch (err) {
      showErrorModal({ key: `query-policy:${asset.id}`, title: 'SQL 策略预检失败', error: err, asset });
    }
  };

  const handleOptimizeSql = async () => {
    if (!asset) return;
    const targetSql = (selectedSql.trim() || sql).trim();
    if (!targetSql) {
      message.warning('请输入要分析优化的 SQL');
      return;
    }
    setOptimizerOpen(true);
    setOptimizing(true);
    try {
      const res = await api.optimizeSql(asset.id, {
        driver: asset.driverKey,
        database,
        schema: effectiveSchema,
        sql: targetSql
      });
      setOptimizeResult(res);
    } catch (err) {
      showErrorModal({ key: `query-optimize:${asset.id}`, title: 'SQL 优化建议生成失败', error: err, asset });
    } finally {
      setOptimizing(false);
    }
  };

  const handleOpenConvertModal = () => {
    const targetSql = (selectedSql.trim() || sql).trim();
    if (!targetSql) {
      message.warning('请输入要进行方言转换的 SQL');
      return;
    }
    const curDriver = (asset?.driverKey || '').toLowerCase();
    setTargetDialect(curDriver.includes('mysql') ? 'postgresql' : 'mysql');
    setConvertResult(null);
    setConvertOpen(true);
  };

  const handleRunConvert = async () => {
    if (!asset) return;
    const targetSql = (selectedSql.trim() || sql).trim();
    if (!targetSql) return;
    setConverting(true);
    try {
      const res = await api.convertSql(asset.id, {
        sourceDriver: asset.driverKey,
        targetDriver: targetDialect,
        database,
        sql: targetSql
      });
      setConvertResult(res);
    } catch (err) {
      showErrorModal({ key: `query-convert:${asset.id}`, title: 'SQL 方言转换失败', error: err, asset });
    } finally {
      setConverting(false);
    }
  };

  const handleExport = (fmt: 'csv' | 'json' | 'sql_insert' | 'markdown') => {
    const target = activeResultSet;
    if (!target || target.rows.length === 0) {
      message.warning('暂无可导出的查询结果');
      return;
    }
    const policy = envPolicies.find((p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier));
    if (policy && target.rows.length > policy.exportRowCap) {
      Modal.confirm({
        title: '超出免审导出行数阈值',
        content: `当前环境 (${asset?.envTier}) 直接导出上限为 ${policy.exportRowCap} 行，建议转为「数据导出工单」审批下载。`,
        okText: '转导出工单',
        onOk: () =>
          openTicketModal({
            sql,
            assetId: asset?.id,
            database: database || asset?.dbName,
            schema: effectiveSchema,
            kind: 'data_export'
          })
      });
      return;
    }

    if (fmt === 'markdown') {
      const head = `| ${target.columns.join(' | ')} |`;
      const sep = `| ${target.columns.map(() => '---').join(' | ')} |`;
      const body = target.rows.map((r) => `| ${r.map((cell) => String(cell ?? 'NULL').replace(/\|/g, '\\|')).join(' | ')} |`);
      const md = [head, sep, ...body].join('\n');
      navigator.clipboard?.writeText(md);
      message.success(`已复制 ${target.rows.length} 行 Markdown 表格到剪贴板`);
      return;
    }

    let content = '';
    const ext = fmt === 'sql_insert' ? 'sql' : fmt;
    let mime = 'text/plain;charset=utf-8;';

    if (fmt === 'json') {
      const objects = target.rows.map((r) => {
        const o: Record<string, unknown> = {};
        target.columns.forEach((c, idx) => {
          o[c] = r[idx];
        });
        return o;
      });
      content = JSON.stringify(objects, null, 2);
      mime = 'application/json';
    } else if (fmt === 'sql_insert') {
      const tableMatch = /\bFROM\s+([^\s,;()]+)/i.exec(sql);
      const tblName = tableMatch ? quoteSqlTableRef(tableMatch[1], asset?.driverKey) : 'exported_table';
      const cols = target.columns.map((c) => quoteSqlIdentifier(c, asset?.driverKey)).join(', ');
      content = target.rows
        .map((r) => {
          const vals = r
            .map((cell) => {
              if (cell === null || cell === undefined) return 'NULL';
              if (typeof cell === 'number' || typeof cell === 'boolean') return String(cell);
              return `'${String(cell).replace(/'/g, "''")}'`;
            })
            .join(', ');
          return `INSERT INTO ${tblName} (${cols}) VALUES (${vals});`;
        })
        .join('\n');
    } else {
      const esc = (v: unknown) => `"${String(v ?? '').replace(/"/g, '""')}"`;
      content = [target.columns.map(esc).join(','), ...target.rows.map((r) => r.map(esc).join(','))].join('\n');
      mime = 'text/csv;charset=utf-8;';
    }

    const blob = new Blob([content], { type: mime });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-export-${Date.now()}.${ext}`;
    a.click();
    URL.revokeObjectURL(url);
    message.success(`已导出 ${target.rows.length} 行 (${ext.toUpperCase()})`);
  };

  const handleDownloadSqlFile = () => {
    const blob = new Blob([sql], { type: 'text/sql;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-query-${Date.now()}.sql`;
    a.click();
    URL.revokeObjectURL(url);
    message.success('已保存为本地 .sql 脚本');
  };

  const sqlOutline = useMemo(() => {
    const lines = sql.split('\n');
    const items: Array<{ line: number; keyword: string; preview: string }> = [];
    const kwRe = /^\s*(SELECT|WITH|INSERT|UPDATE|DELETE|CREATE|ALTER|DROP|EXPLAIN|SHOW)\b/i;
    lines.forEach((ln, idx) => {
      const m = kwRe.exec(ln);
      if (m) {
        items.push({
          line: idx + 1,
          keyword: m[1].toUpperCase(),
          preview: ln.trim().slice(0, 72)
        });
      }
    });
    return items;
  }, [sql]);

  const snippetMenuItems: MenuProps['items'] = SQL_SNIPPETS.map((sn) => ({
    key: sn.key,
    label: sn.label,
    onClick: () => {
      onChangeSql(sql.trim() ? `${sql.trimEnd()}\n\n${sn.sql}` : sn.sql);
    }
  }));

  const exportMenuItems: MenuProps['items'] = [
    { key: 'csv', label: '导出 CSV', onClick: () => handleExport('csv') },
    { key: 'json', label: '导出 JSON', onClick: () => handleExport('json') },
    { key: 'sql_insert', label: '导出 SQL INSERT', onClick: () => handleExport('sql_insert') },
    { key: 'markdown', label: '复制 Markdown 表格', onClick: () => handleExport('markdown') },
    { type: 'divider' },
    {
      key: 'server_masked',
      label: '服务端脱敏导出',
      onClick: () => {
        setMaskedExportResult(null);
        setMaskedExportOpen(true);
      }
    }
  ];

  const errorCount = diagnostics.filter((d) => d.severity === 'error').length;
  const warnCount = diagnostics.filter((d) => d.severity === 'warning').length;

  const flatPlanRows = useMemo(() => flattenPlanNodes(explainResult?.planTree), [explainResult]);

  const handlePinResult = (rs: QueryResultSet, idx: number) => {
    const id = `${Date.now()}-${idx}`;
    const snap: QueryResultSet = {
      ...rs,
      columns: [...rs.columns],
      columnTypes: [...rs.columnTypes],
      rows: rs.rows.map((r) => [...r])
    };
    const label = `${rs.title || `结果 ${idx + 1}`} #${pinnedResults.length + 1}`;
    setPinnedResults((prev) => [...prev, { id, title: label, set: snap }]);
    setActiveBottomTab(`pinned-${id}`);
    message.success(`已固定快照 "${label}"`);
  };

  const renderResultSetPane = (rs: QueryResultSet, idx: number, pinnedId?: string) => {
    const kw = resultFilter.trim().toLowerCase();
    const visibleColIndices = rs.columns
      .map((_, ci) => ci)
      .filter((ci) => !hiddenCols.has(rs.columns[ci]));
    const filteredRows = kw
      ? rs.rows.filter((r) => visibleColIndices.some((ci) => String(r[ci] ?? '').toLowerCase().includes(kw)))
      : rs.rows;
    const projectedCols = visibleColIndices.map((ci) => rs.columns[ci]);
    const projectedTypes = visibleColIndices.map((ci) => rs.columnTypes[ci] || '');
    const projectedRows = filteredRows.map((r) => visibleColIndices.map((ci) => r[ci]));

    const columnPopover = (
      <div style={{ width: 220, maxHeight: 280, overflow: 'auto' }}>
        <Space direction="vertical" style={{ width: '100%' }} size={4}>
          <Space style={{ width: '100%', justifyContent: 'space-between' }}>
            <Typography.Text strong style={{ fontSize: 12 }}>
              显示字段 ({projectedCols.length}/{rs.columns.length})
            </Typography.Text>
            <Button size="small" type="link" style={{ padding: 0 }} onClick={() => setHiddenCols(new Set())}>
              全选
            </Button>
          </Space>
          {rs.columns.map((col) => (
            <Checkbox
              key={col}
              checked={!hiddenCols.has(col)}
              onChange={(e) =>
                setHiddenCols((prev) => {
                  const next = new Set(prev);
                  if (e.target.checked) next.delete(col);
                  else next.add(col);
                  return next;
                })
              }
            >
              <span className="qs-mono" style={{ fontSize: 12 }}>
                {col}
              </span>
            </Checkbox>
          ))}
        </Space>
      </div>
    );

    return (
      <div style={{ display: 'flex', flexDirection: 'column', height: '100%', minHeight: 0, overflow: 'hidden' }}>
        <div
          style={{
            display: 'flex',
            justifyContent: 'space-between',
            alignItems: 'center',
            flexWrap: 'wrap',
            gap: 6,
            padding: '4px 10px',
            borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
            flexShrink: 0
          }}
        >
          <Space size={6} wrap>
            <Tag style={{ margin: 0 }}>
              {t('workbench.rowsInfo', { rows: filteredRows.length, ms: rs.elapsedMs ?? result?.elapsedMs ?? 0 })}
            </Tag>
            {kw && filteredRows.length !== rs.rows.length && (
              <Tag color="blue" style={{ margin: 0 }}>
                已筛 {filteredRows.length}/{rs.rows.length}
              </Tag>
            )}
            {Boolean(result?.maskedCount) && (
              <Tooltip
                title={
                  result?.maskedColumns?.length
                    ? `脱敏列: ${result.maskedColumns.join(', ')}`
                    : undefined
                }
              >
                <Tag color="purple" style={{ margin: 0 }}>
                  {t('workbench.maskedInfo', { count: result?.maskedCount || 0 })}
                </Tag>
              </Tooltip>
            )}
            {result?.breakGlassNo && (
              <Tag color="red" style={{ margin: 0 }}>
                {`紧急通道 ${result.breakGlassNo}`}
              </Tag>
            )}
            {result?.appliedEnvPolicy && (
              <Tag color="blue" style={{ margin: 0 }}>
                {result.appliedEnvPolicy}
              </Tag>
            )}
            {rs.truncated && (
              <Tag color="warning" style={{ margin: 0 }}>
                结果已截断 (Bounded)
              </Tag>
            )}
          </Space>

          <Space size={6} wrap>
            <Input
              size="small"
              prefix={<FilterOutlined style={{ color: themeSpec.colors.textMuted }} />}
              placeholder="结果内即时筛选..."
              value={resultFilter}
              onChange={(e) => setResultFilter(e.target.value)}
              style={{ width: 150 }}
              allowClear
            />
            <Popover content={columnPopover} trigger="click" placement="bottomRight">
              <Button size="small" icon={<EyeOutlined />}>
                字段 ({projectedCols.length})
              </Button>
            </Popover>
            <Button
              size="small"
              icon={<SwapOutlined />}
              disabled={projectedRows.length === 0}
              onClick={() => {
                setRowInspectIdx(0);
                setRowInspectOpen(true);
              }}
            >
              行转列
            </Button>
            {pinnedId ? (
              <Button
                size="small"
                icon={<CloseOutlined />}
                onClick={() => {
                  setPinnedResults((prev) => prev.filter((p) => p.id !== pinnedId));
                  setActiveBottomTab('result-0');
                }}
              >
                取消固定
              </Button>
            ) : (
              <Button
                size="small"
                icon={<PushpinOutlined />}
                disabled={rs.rows.length === 0}
                onClick={() => handlePinResult(rs, idx)}
              >
                固定结果
              </Button>
            )}
          </Space>
        </div>
        <div style={{ flex: '1 1 0', height: 0, minHeight: 0, overflow: 'hidden' }}>
          <VirtualResultGrid
            result={{
              columns: projectedCols,
              columnTypes: projectedTypes,
              rows: projectedRows,
              affectedRows: rs.affectedRows,
              elapsedMs: rs.elapsedMs ?? result?.elapsedMs ?? 0,
              truncated: Boolean(rs.truncated),
              cellTruncated: Boolean(rs.cellTruncated),
              error: rs.error
            }}
            onInspectCell={setInspectedCell}
          />
        </div>
      </div>
    );
  };

  const resultTabs = useMemo<NonNullable<TabsProps['items']>>(() => {
    const items: NonNullable<TabsProps['items']> = resultSets.map((rs, idx) => ({
      key: `result-${idx}`,
      label: rs.title || `结果 ${idx + 1}`,
      children: renderResultSetPane(rs, idx)
    }));

    if (items.length === 0) {
      items.push({
        key: 'result-0',
        label: '结果 1',
        children: (
          <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
            <Empty description="执行 SQL 后在此查看查询结果网格" />
          </div>
        )
      });
    }

    pinnedResults.forEach((pin) => {
      items.push({
        key: `pinned-${pin.id}`,
        label: (
          <Space size={4}>
            <PushpinOutlined />
            <span>{pin.title}</span>
          </Space>
        ),
        children: renderResultSetPane(pin.set, 0, pin.id)
      });
    });

    items.push({
      key: 'messages',
      label: result?.error ? '消息 (错误)' : '消息',
      children: (
        <div
          className="qs-mono"
          style={{
            height: '100%',
            overflow: 'auto',
            padding: 12,
            borderRadius: 6,
            border: `1px solid ${themeSpec.colors.borderSubtle}`,
            background: themeSpec.colors.bgSubtle,
            fontSize: 12.5,
            lineHeight: 1.7
          }}
        >
          {!result ? (
            <Typography.Text type="secondary">暂无执行消息</Typography.Text>
          ) : (
            <Space direction="vertical" style={{ width: '100%' }} size={6}>
              {result.error && <Alert type="error" showIcon message={result.error} />}
              <div>影响行数：{result.affectedRows}</div>
              <div>执行耗时：{result.elapsedMs} ms</div>
              {result.appliedEnvPolicy && <div>环境策略：{result.appliedEnvPolicy}</div>}
              {Boolean(result.maskedCount) && <div>动态脱敏字段数：{result.maskedCount}</div>}
              {result.messages?.map((m, i) => (
                <div key={i}>{m}</div>
              ))}
            </Space>
          )}
        </div>
      )
    });

    items.push({
      key: 'explain',
      label: '执行计划',
      children: !explainResult ? (
        <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
          <Empty description="点击工具栏「EXPLAIN 执行计划」生成分析" />
        </div>
      ) : (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 8, height: '100%', overflow: 'auto' }}>
          {explainResult.summary && <Alert type="info" showIcon message={explainResult.summary} />}
          {explainResult.warnings?.map((w, i) => (
            <Alert key={i} type="warning" showIcon message={w} />
          ))}
          {flatPlanRows.length > 0 && (
            <Table
              size="small"
              pagination={false}
              rowKey="id"
              dataSource={flatPlanRows}
              columns={[
                {
                  title: '算子 (Operation)',
                  dataIndex: 'operation',
                  render: (op: string, row) => (
                    <span className="qs-mono" style={{ paddingLeft: row.depth * 18 }}>
                      {row.depth > 0 ? '↳ ' : ''}
                      {op}
                    </span>
                  )
                },
                { title: '对象', dataIndex: 'object', render: (v?: string) => <span className="qs-mono">{v || '-'}</span> },
                { title: 'Cost', dataIndex: 'cost' },
                { title: '预估行数', dataIndex: 'rows' },
                { title: '耗时 (ms)', dataIndex: 'actualTimeMs' }
              ]}
            />
          )}
          <div style={{ height: 180, flexShrink: 0, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
            <CodeMirrorEditor value={explainResult.rawPlan} language="text" readOnly />
          </div>
        </div>
      )
    });

    items.push({
      key: 'diagnostics',
      label: (
        <Space size={4}>
          <span>诊断</span>
          {diagnostics.length > 0 && (
            <Tag color={errorCount > 0 ? 'error' : 'warning'} style={{ margin: 0 }}>
              {diagnostics.length}
            </Tag>
          )}
        </Space>
      ),
      children: (
        <Table
          size="small"
          pagination={false}
          rowKey={(r, idx) => `${r.line}-${r.code || idx}`}
          dataSource={diagnostics}
          locale={{ emptyText: 'C++ SQL 诊断无错误或告警' }}
          onRow={(record) => ({
            style: { cursor: 'pointer' },
            onClick: () => jumpEditorTo(record.line)
          })}
          columns={[
            {
              title: '级别',
              dataIndex: 'severity',
              width: 90,
              render: (s: SqlDiagnosticItem['severity']) => (
                <Tag color={s === 'error' ? 'error' : s === 'warning' ? 'warning' : 'processing'}>
                  {s.toUpperCase()}
                </Tag>
              )
            },
            { title: '行号', dataIndex: 'line', width: 70, render: (l: number) => <span className="qs-mono">L{l}</span> },
            { title: '规则码', dataIndex: 'code', width: 170, render: (c?: string) => <span className="qs-mono">{c || '-'}</span> },
            { title: '说明 (点击跳转)', dataIndex: 'message' }
          ]}
        />
      )
    });

    items.push({
      key: 'chart',
      label: (
        <Space size={4}>
          <BarChartOutlined />
          <span>图表</span>
        </Space>
      ),
      children: <ResultChartView resultSet={activeResultSet} />
    });

    return items;
  }, [resultSets, result, explainResult, flatPlanRows, diagnostics, errorCount, themeSpec, t, jumpEditorTo, pinnedResults, resultFilter, hiddenCols, activeResultSet]);

  const editorSection = (
    <div className="qs-flat-pane">
      {/* Row 1: Tool strip */}
      <input
        ref={sqlFileInputRef}
        type="file"
        accept=".sql,.txt"
        style={{ display: 'none' }}
        onChange={async (e) => {
          const f = e.target.files?.[0];
          e.target.value = '';
          if (!f) return;
          const text = await f.text();
          onChangeSql(text);
          message.success(`已加载脚本 "${f.name}"`);
        }}
      />
      <div
        style={{
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 6,
          padding: '5px 10px',
          background: themeSpec.colors.bgPanelHeader,
          borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Space wrap size={6}>
          <Button size="small" icon={<FolderOpenOutlined />} onClick={() => sqlFileInputRef.current?.click()}>
            打开 SQL
          </Button>
          <Button size="small" icon={<SaveOutlined />} onClick={handleDownloadSqlFile}>
            保存 SQL
          </Button>
          <Button
            size="small"
            icon={<BookOutlined />}
            onClick={() => {
              setLibTitle(`查询 ${new Date().toLocaleTimeString()}`);
              setLibDesc('');
              setSaveLibOpen(true);
            }}
          >
            保存到查询库
          </Button>
          <Dropdown menu={{ items: snippetMenuItems }}>
            <Button size="small" icon={<SnippetsOutlined />}>
              {t('workbench.snippets')}
            </Button>
          </Dropdown>
          {engineProfile.supportsSqlTools && (
            <>
              <Button size="small" icon={<FormatPainterOutlined />} onClick={() => void handleFormatCpp()}>
                {t('workbench.formatSql')}
              </Button>
              <Tooltip title="将当前语句中的 SELECT * 展开为显式列名（也可在 * 后触发补全或悬停 * 展开）">
                <Button size="small" icon={<UnorderedListOutlined />} onClick={() => void handleExpandSelectStar()}>
                  展开 *
                </Button>
              </Tooltip>
            </>
          )}
          <Popover
            trigger="click"
            placement="bottomLeft"
            content={
              <div style={{ width: 320, maxHeight: 280, overflow: 'auto' }}>
                <Typography.Text strong style={{ fontSize: 12, display: 'block', marginBottom: 6 }}>
                  SQL 语句结构导航 ({sqlOutline.length})
                </Typography.Text>
                {sqlOutline.length === 0 ? (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    未识别到顶层 SQL 语句
                  </Typography.Text>
                ) : (
                  sqlOutline.map((st, idx) => (
                    <div
                      key={`${st.line}-${idx}`}
                      onClick={() => jumpEditorTo(st.line)}
                      style={{
                        padding: '4px 6px',
                        cursor: 'pointer',
                        borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`
                      }}
                    >
                      <Space size={6}>
                        <Tag color="blue" style={{ margin: 0, fontSize: 10 }}>
                          L{st.line} · {st.keyword}
                        </Tag>
                        <span className="qs-mono" style={{ fontSize: 11.5 }}>
                          {st.preview}
                        </span>
                      </Space>
                    </div>
                  ))
                )}
              </div>
            }
          >
            <Button size="small" icon={<CompassOutlined />}>
              结构导航
            </Button>
          </Popover>
          <Button size="small" icon={<SafetyCertificateOutlined />} onClick={() => void handlePolicyCheck()}>
            {t('workbench.policyCheck')}
          </Button>
          {engineProfile.supportsSqlTools && (
            <>
              <Button size="small" icon={<ApartmentOutlined />} onClick={() => void handleExplain()}>
                EXPLAIN
              </Button>
              <Button size="small" icon={<BulbOutlined />} disabled={!asset} onClick={() => void handleOptimizeSql()}>
                优化建议
              </Button>
              <Button size="small" icon={<RetweetOutlined />} disabled={!asset} onClick={handleOpenConvertModal}>
                方言转换
              </Button>
            </>
          )}
          <Button size="small" icon={<HistoryOutlined />} onClick={onOpenHistory}>
            {t('workbench.history')}
          </Button>
          <Button
            size="small"
            icon={<SendOutlined />}
            onClick={() =>
              openTicketModal({
                sql,
                assetId: asset?.id,
                database: database || asset?.dbName,
                schema: effectiveSchema,
                kind: inferChangeTicketKind(sql, asset?.driverKey)
              })
            }
          >
            {t('workbench.submitTicket')}
          </Button>
        </Space>

        <Segmented
          size="small"
          value={resultLayout}
          onChange={(val) => setResultLayout(val as 'vertical' | 'horizontal' | 'editor_only')}
          options={[
            { value: 'vertical', icon: <ColumnHeightOutlined />, label: '下方' },
            { value: 'horizontal', icon: <ColumnWidthOutlined />, label: '右侧' },
            { value: 'editor_only', icon: <ExpandOutlined />, label: '专注编辑' }
          ]}
        />
      </div>

      {/* Row 2: Context & Execute strip */}
      <div
        style={{
          display: 'flex',
          justifyContent: 'space-between',
          alignItems: 'center',
          flexWrap: 'wrap',
          gap: 6,
          padding: '5px 10px',
          background: themeSpec.colors.bgSurface,
          borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
          flexShrink: 0
        }}
      >
        <Space wrap size={6}>
          <Select
            size="small"
            showSearch
            popupMatchSelectWidth={false}
            style={{ minWidth: 185, maxWidth: 260 }}
            value={asset?.id}
            onChange={(nextAssetId) => onChangeAsset(nextAssetId)}
            placeholder="搜索并选择数据库连接"
            filterOption={(input, option) =>
              String((option as { searchText?: string } | undefined)?.searchText || '').includes(
                input.trim().toLowerCase()
              )
            }
            options={dbAssets.map((a) => ({
              value: a.id,
              searchText: `${a.assetName} ${a.driverKey} ${a.envTier} ${a.endpointHidden ? '' : a.host || ''}`.toLowerCase(),
              label: (
                <Space size={6} style={{ alignItems: 'center' }}>
                  <DbDriverIcon driverKey={a.driverKey} assetKind={a.assetKind} size={14} />
                  <span>
                    {a.assetName} ({a.driverKey})
                  </span>
                </Space>
              )
            }))}
          />
          {asset && <EnvBadge env={asset.envTier} style={{ fontSize: 11, lineHeight: '16px', padding: '0 6px' }} />}
          {showDatabaseSelector && (
            <Select
              size="small"
              showSearch
              loading={loadingContext}
              popupMatchSelectWidth={false}
              style={{ minWidth: 130, maxWidth: 200 }}
              value={resolvePreferredDatabase(asset, database) || dbOptions[0] || undefined}
              onChange={(nextDb) => onChangeDatabase(nextDb)}
              prefix={<DatabaseOutlined />}
              placeholder="搜索 / 选择数据库"
              filterOption={(input, option) =>
                String(option?.label || '').toLowerCase().includes(input.trim().toLowerCase())
              }
              notFoundContent={loadingContext ? '正在加载数据库列表' : '暂无可选数据库'}
              onOpenChange={(open) => {
                if (open && dbOptions.length === 0 && !loadingContext) {
                  setContextReloadNonce((n) => n + 1);
                }
              }}
              options={dbOptions.map((d) => ({ value: d, label: d }))}
            />
          )}
          {showSchemaSelector && (
            <Select
              size="small"
              showSearch
              loading={loadingContext}
              popupMatchSelectWidth={false}
              style={{ minWidth: 125, maxWidth: 195 }}
              value={effectiveSchema}
              onChange={(nextSchema) => onChangeSchema?.(nextSchema)}
              prefix={<ApartmentOutlined />}
              placeholder="搜索 / 选择 Schema"
              filterOption={(input, option) =>
                String(option?.label || '').toLowerCase().includes(input.trim().toLowerCase())
              }
              notFoundContent={loadingContext ? '正在加载 Schema 列表' : '暂无可选 Schema'}
              onOpenChange={(open) => {
                if (open && schemaOptions.length === 0 && !loadingContext) {
                  setContextReloadNonce((n) => n + 1);
                }
              }}
              options={schemaOptions.map((s) => ({ value: s, label: s }))}
            />
          )}
          <Tooltip title="运行全部 SQL (⌘/Ctrl + Enter)">
            <Button
              size="small"
              type="primary"
              icon={<CaretRightOutlined />}
              loading={running}
              disabled={!asset}
              onClick={() => void handleRun(selectedSql.trim() ? 'selection' : 'all')}
            >
              运行
            </Button>
          </Tooltip>
          <Tooltip title="仅运行当前光标所在的单条 SQL 语句">
            <Button
              size="small"
              icon={<CaretRightOutlined />}
              disabled={!asset || !sql.trim() || running}
              onClick={() => void handleRun('current')}
            >
              运行当前语句
            </Button>
          </Tooltip>
          <Button
            size="small"
            icon={<CodeOutlined />}
            disabled={!asset || !selectedSql.trim() || running}
            onClick={() => void handleRun('selection')}
          >
            运行选中
          </Button>
          <Button
            size="small"
            danger
            icon={<StopOutlined />}
            disabled={!running}
            onClick={() => void handleStop()}
          >
            停止
          </Button>
        </Space>

        <Space size={6}>
          {detectedSqlParams.length > 0 && (
            <Tooltip title={`识别到参数占位符: ${detectedSqlParams.join(', ')}`}>
              <Tag color="purple" style={{ margin: 0 }}>
                参数 {detectedSqlParams.length}
              </Tag>
            </Tooltip>
          )}
          {canUseManualTx && (
            <Segmented
              size="small"
              value={txMode}
              onChange={(v) => setTxMode(v as 'auto' | 'manual')}
              options={[
                { value: 'auto', label: '自动提交' },
                { value: 'manual', label: '手动事务' }
              ]}
            />
          )}
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              缓存上限
            </Typography.Text>
            <Select
              size="small"
              value={maxRows}
              onChange={(val) => setMaxRows(Number(val))}
              style={{ width: 82 }}
              options={[100, 500, 1000, 5000].map((n) => ({ value: n, label: String(n) }))}
            />
          </Space>
          <Dropdown menu={{ items: exportMenuItems }}>
            <Button size="small" icon={<DownloadOutlined />}>
              {t('common.export')}
            </Button>
          </Dropdown>
        </Space>
      </div>

      {/* Active Manual Transaction Bar */}
      {txMode === 'manual' && canUseManualTx && (
        <Alert
          type={txStagedSqls.length > 0 ? 'warning' : 'info'}
          showIcon
          banner
          message={
            <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8 }}>
              <span style={{ fontSize: 12 }}>
                手动事务模式已开启（只读查询立即执行，写入语句先进入暂存缓冲区，共 {txStagedSqls.length} 条）
              </span>
              <Space size={6}>
                <Button
                  size="small"
                  disabled={txStagedSqls.length === 0}
                  onClick={() => setTxPreviewOpen(true)}
                >
                  预览事务脚本
                </Button>
                <Button
                  size="small"
                  type="primary"
                  loading={txCommitting}
                  disabled={txStagedSqls.length === 0}
                  onClick={() => void handleCommitManualTx()}
                >
                  COMMIT 提交
                </Button>
                <Button
                  size="small"
                  danger
                  disabled={txStagedSqls.length === 0 || txCommitting}
                  onClick={handleRollbackManualTx}
                >
                  ROLLBACK 回滚
                </Button>
              </Space>
            </div>
          }
        />
      )}

      {/* Dedicated Workbench Banner when non-SQL engine is selected inside a SQL Query tab */}
      {asset && !engineProfile.supportsSqlTools && engineProfile.family !== 'sql' && onOpenDedicatedWorkbench && (
        <Alert
          type="info"
          showIcon
          banner
          message={
            <Space size={8}>
              <span>
                当前连接属于「{engineProfile.displayGroup}」，建议使用对应引擎的专属操作台与原生语法。
              </span>
              <Button
                size="small"
                type="primary"
                onClick={() => onOpenDedicatedWorkbench(asset, database || asset.dbName)}
              >
                {engineProfile.newTabLabel}
              </Button>
            </Space>
          }
        />
      )}

      {/* Editor */}
      <div
        style={{
          flex: '1 1 0',
          minHeight: 96,
          display: 'flex',
          flexDirection: 'column',
          overflow: 'hidden'
        }}
      >
        <CodeMirrorEditor
          value={sql}
          onChange={onChangeSql}
          onSelectionChange={setSelectedSql}
          onCursorChange={(pos) => setCursorOffset(pos.offset)}
          onRunShortcut={() => void handleRun(selectedSql.trim() ? 'selection' : 'all')}
          onRequestCompletions={handleRequestCompletions}
          onLookupSymbol={handleLookupSymbol}
          onGotoSymbol={onGotoSymbol}
          diagnostics={diagnostics}
          jumpToLine={jumpToLine}
          language="sql"
          dialect={asset?.driverKey}
          schemaTables={schemaCompletionMap}
          flat
        />
      </div>

      {/* Live Diagnostics Status Bar */}
      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          gap: 8,
          padding: '4px 10px',
          background: themeSpec.colors.bgSubtle,
          borderTop: `1px solid ${themeSpec.colors.borderSubtle}`,
          minHeight: 26,
          flexShrink: 0,
          overflowX: 'auto'
        }}
      >
        <Space size={6} style={{ flexWrap: 'nowrap' }}>
          <BugOutlined style={{ color: errorCount > 0 ? themeSpec.colors.danger : warnCount > 0 ? themeSpec.colors.warning : themeSpec.colors.success }} />
          {diagnostics.length === 0 ? (
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              实时 SQL 诊断正常（⌘/Ctrl+Enter 执行）
            </Typography.Text>
          ) : (
            diagnostics.slice(0, 4).map((d, i) => (
              <Tag
                key={`${d.line}-${i}`}
                color={d.severity === 'error' ? 'error' : d.severity === 'warning' ? 'warning' : 'processing'}
                style={{ cursor: 'pointer', margin: 0 }}
                onClick={() => jumpEditorTo(d.line)}
              >
                L{d.line}: {d.message}
              </Tag>
            ))
          )}
          {diagnostics.length > 4 && (
            <Button size="small" type="link" style={{ padding: 0, height: 'auto' }} onClick={() => setActiveBottomTab('diagnostics')}>
              +{diagnostics.length - 4} 更多
            </Button>
          )}
          {expandableStars.length > 0 && diagnostics.some((d) => /SELECT\s*\*/i.test(d.message) || d.code === 'QS-PERF-001') && (
            <Button
              size="small"
              type="link"
              icon={<UnorderedListOutlined />}
              style={{ padding: '0 4px', height: 'auto' }}
              onClick={() => void handleExpandSelectStar()}
            >
              展开全部字段
            </Button>
          )}
        </Space>
        <Space size={6} style={{ flexShrink: 0 }}>
          <Typography.Text type="secondary" style={{ fontSize: 11, whiteSpace: 'nowrap' }}>
            {database || asset?.dbName || '-'} · {asset?.driverKey || 'sql'}
            {metadataStatus?.loading
              ? ' · 元数据预热中'
              : diagMetaInfo.fresh || metadataStatus?.ready
              ? ` · 已关联元数据 (${diagMetaInfo.objectCount || metadataStatus?.objectCount || Object.keys(schemaCompletionMap).length})`
              : ''}
          </Typography.Text>
          {asset && (
            <Tooltip title="刷新后端元数据缓存并重新语义诊断">
              <Button
                size="small"
                type="text"
                icon={<SyncOutlined spin={Boolean(metadataStatus?.loading)} />}
                style={{ padding: '0 4px', height: 20 }}
                onClick={() => void onRefreshMetadata?.(true)}
              />
            </Tooltip>
          )}
        </Space>
      </div>
    </div>
  );

  const resultSection = (
    <div className="qs-flat-pane">
      <Tabs
        className="qs-workbench-tabs qs-workbench-tabs--inner"
        size="small"
        activeKey={activeBottomTab}
        onChange={setActiveBottomTab}
        items={resultTabs}
      />
    </div>
  );

  return (
    <div style={{ display: 'flex', flexDirection: 'column', flex: 1, height: '100%', minHeight: 0, minWidth: 0, overflow: 'hidden' }}>
      {resultLayout === 'editor_only' ? (
        editorSection
      ) : (
        <SplitPane
          direction={resultLayout}
          storageKey={`quesail_wb_query_split_${tabKey}_${resultLayout}`}
          defaultRatio={resultLayout === 'vertical' ? 0.45 : 0.5}
          minFirstPx={190}
          minSecondPx={180}
          first={editorSection}
          second={resultSection}
        />
      )}

      <CellInspectorDrawer cell={inspectedCell} onClose={() => setInspectedCell(null)} />

      {/* Vertical Row Inspector (Transpose / Row-to-Column) Drawer */}
      <Drawer
        title={
          <Space>
            <span>行转列单行检视</span>
            {activeResultSet && activeResultSet.rows.length > 0 && (
              <Tag color="blue" style={{ margin: 0 }}>
                第 {Math.min(rowInspectIdx + 1, activeResultSet.rows.length)} / {activeResultSet.rows.length} 行
              </Tag>
            )}
          </Space>
        }
        width={540}
        open={rowInspectOpen}
        onClose={() => setRowInspectOpen(false)}
        extra={
          activeResultSet &&
          activeResultSet.rows.length > 0 && (
            <Space size={6}>
              <Button
                size="small"
                icon={<LeftOutlined />}
                disabled={rowInspectIdx <= 0}
                onClick={() => setRowInspectIdx((i) => Math.max(0, i - 1))}
              >
                上一行
              </Button>
              <Button
                size="small"
                icon={<RightOutlined />}
                disabled={rowInspectIdx >= activeResultSet.rows.length - 1}
                onClick={() => setRowInspectIdx((i) => Math.min(activeResultSet.rows.length - 1, i + 1))}
              >
                下一行
              </Button>
            </Space>
          )
        }
      >
        {activeResultSet && activeResultSet.rows.length > 0 ? (
          <Table
            size="small"
            pagination={false}
            rowKey="col"
            dataSource={activeResultSet.columns.map((col, ci) => {
              const row = activeResultSet.rows[Math.min(rowInspectIdx, activeResultSet.rows.length - 1)];
              const val = row?.[ci];
              return {
                col,
                type: activeResultSet.columnTypes[ci] || 'TEXT',
                val: val === null || val === undefined ? 'NULL' : String(val),
                rawVal: val
              };
            })}
            onRow={(rec) => ({
              style: { cursor: 'pointer' },
              onClick: () =>
                setInspectedCell({
                  column: rec.col,
                  columnType: rec.type,
                  value: rec.rawVal === null || rec.rawVal === undefined ? '' : String(rec.rawVal),
                  rowIndex: rowInspectIdx
                })
            })}
            columns={[
              { title: '字段', dataIndex: 'col', width: 150, render: (v: string) => <span className="qs-mono">{v}</span> },
              { title: '类型', dataIndex: 'type', width: 110, render: (v: string) => <Tag>{v}</Tag> },
              {
                title: '值 (点击查看格式高亮)',
                dataIndex: 'val',
                ellipsis: true,
                render: (v: string, rec) =>
                  rec.rawVal === null || rec.rawVal === undefined ? (
                    <Tag style={{ margin: 0, opacity: 0.7 }}>NULL</Tag>
                  ) : (
                    <span className="qs-mono">{v}</span>
                  )
              }
            ]}
          />
        ) : (
          <Empty description="当前无可用数据行" />
        )}
      </Drawer>

      {/* Save To Query Library Modal */}
      <Modal
        title="保存到查询库 (支持服务端团队共享)"
        open={saveLibOpen}
        onCancel={() => setSaveLibOpen(false)}
        onOk={async () => {
          const title = libTitle || '未命名查询';
          try {
            await api.upsertSavedQuery({
              title,
              description: libDesc,
              tags: libTags,
              assetId: asset?.id,
              database,
              visibility: libVisibility,
              sql
            });
          } catch {
            // fallback handled cleanly with local cache
          }
          const item = saveQueryItem({
            title,
            description: libDesc,
            tags: libTags,
            assetId: asset?.id,
            database,
            sql
          });
          setSaveLibOpen(false);
          message.success(`已保存 "${item.title}" 到查询库`);
        }}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          <Input addonBefore="名称" value={libTitle} onChange={(e) => setLibTitle(e.target.value)} />
          <Input
            addonBefore="备注"
            placeholder="可选：脚本用途说明"
            value={libDesc}
            onChange={(e) => setLibDesc(e.target.value)}
          />
          <Select
            style={{ width: '100%' }}
            value={libVisibility}
            onChange={(v) => setLibVisibility(v)}
            options={[
              { value: 'team', label: '团队共享（所有成员可在查询库查看与复用）' },
              { value: 'private', label: '仅自己可见（个人私有脚本）' }
            ]}
          />
          <Select
            mode="tags"
            style={{ width: '100%' }}
            placeholder="标签（可输入并回车创建）"
            value={libTags}
            onChange={setLibTags}
          />
        </Space>
      </Modal>

      <Modal
        title="SQL 策略预检与逆向回滚预览 (sql_policy_guard)"
        open={policyModalOpen}
        onCancel={() => setPolicyModalOpen(false)}
        width={720}
        footer={[
          <Button key="close" onClick={() => setPolicyModalOpen(false)}>
            {t('common.close')}
          </Button>,
          <Button
            key="ticket"
            type="primary"
            onClick={() => {
              setPolicyModalOpen(false);
              openTicketModal({
                sql,
                rollbackSql: policyReport?.rollbackPlan?.rollbackSql,
                assetId: asset?.id,
                database: database || asset?.dbName,
                schema: effectiveSchema,
                kind: inferChangeTicketKind(sql, asset?.driverKey)
              });
            }}
          >
            {t('workbench.submitTicket')}
          </Button>
        ]}
      >
        {policyReport && (
          <Space direction="vertical" style={{ width: '100%' }} size={12}>
            <Alert
              type={policyReport.allowed ? (policyReport.violations.length > 0 ? 'warning' : 'success') : 'error'}
              showIcon
              message={`判定结果: ${policyReport.effectiveAction.toUpperCase()} — ${policyReport.summary}`}
            />
            {policyReport.violations.map((v, i) => (
              <div
                key={i}
                style={{
                  padding: 10,
                  borderRadius: 6,
                  border: `1px solid ${themeSpec.colors.border}`,
                  background: themeSpec.colors.bgSubtle
                }}
              >
                <Space>
                  <Tag color={v.action === 'block' ? 'red' : 'orange'}>{v.ruleId}</Tag>
                  <Typography.Text strong>Line {v.line}</Typography.Text>
                </Space>
                <div style={{ marginTop: 4 }}>{v.reason}</div>
                <div className="qs-mono" style={{ fontSize: 12, marginTop: 4, color: themeSpec.colors.textMuted }}>
                  {v.statementPreview}
                </div>
              </div>
            ))}

            {policyReport.rollbackPlan && (
              <div>
                <Typography.Text strong>PreChangeRollbackPlan 逆向回滚脚本预览：</Typography.Text>
                <div style={{ height: 150, marginTop: 6, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  <CodeMirrorEditor value={policyReport.rollbackPlan.rollbackSql} language="sql" readOnly />
                </div>
              </div>
            )}
          </Space>
        )}
      </Modal>

      {/* SQL Parameter Binding Modal */}
      <Modal
        title="SQL 参数绑定与变量替换"
        open={paramModal.open}
        onCancel={() => setParamModal((prev) => ({ ...prev, open: false }))}
        okText="应用参数并运行"
        onOk={() => {
          saveParamBindings(paramModal.values);
          const finalSql = substituteSqlParameters(
            paramModal.rawSql,
            paramModal.values,
            paramModal.autoQuote
          );
          setParamModal((prev) => ({ ...prev, open: false }));
          void executeSqlDirectly(finalSql);
        }}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            检测到 {paramModal.params.length} 个绑定参数（支持 :param / {"{{param}}"} / ${"{param}"}），参数值自动保存以方便复用：
          </Typography.Text>
          {paramModal.params.map((p) => (
            <Input
              key={p}
              className="qs-mono"
              addonBefore={<span className="qs-mono">{p}</span>}
              placeholder={`输入 ${p} 的值 (数值/NULL 自动保留字面量)`}
              value={paramModal.values[p] ?? ''}
              onChange={(e) =>
                setParamModal((prev) => ({
                  ...prev,
                  values: { ...prev.values, [p]: e.target.value }
                }))
              }
            />
          ))}
          <Checkbox
            checked={paramModal.autoQuote}
            onChange={(e) => setParamModal((prev) => ({ ...prev, autoQuote: e.target.checked }))}
          >
            非数值字符串自动包裹单引号并转义
          </Checkbox>
          <div style={{ height: 130, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
            <CodeMirrorEditor
              value={substituteSqlParameters(paramModal.rawSql, paramModal.values, paramModal.autoQuote)}
              language="sql"
              dialect={asset?.driverKey}
              readOnly
            />
          </div>
        </Space>
      </Modal>

      {/* C++ SQL Optimizer Drawer */}
      <Drawer
        title="C++ 代价优化器与执行计划建议"
        width={680}
        open={optimizerOpen}
        onClose={() => setOptimizerOpen(false)}
      >
        {optimizing ? (
          <Typography.Text type="secondary">正在调用 C++ 查询优化器分析逻辑与物理代价</Typography.Text>
        ) : optimizeResult ? (
          <Space direction="vertical" style={{ width: '100%' }} size={14}>
            <Space wrap size={16}>
              <Statistic title="基线代价 (Baseline)" value={optimizeResult.baselineCost} precision={2} />
              <Statistic
                title="优化后代价 (Best)"
                value={optimizeResult.bestCost}
                precision={2}
                valueStyle={{ color: themeSpec.colors.success }}
              />
              <Statistic
                title="优化耗时"
                value={optimizeResult.elapsedMs}
                suffix="ms"
              />
              {optimizeResult.baselineCost > 0 && (
                <Statistic
                  title="代价降幅"
                  value={Math.max(
                    0,
                    ((optimizeResult.baselineCost - optimizeResult.bestCost) / optimizeResult.baselineCost) * 100
                  )}
                  precision={1}
                  suffix="%"
                  valueStyle={{ color: themeSpec.colors.accent }}
                />
              )}
            </Space>

            {optimizeResult.rulesApplied.length > 0 && (
              <div>
                <Typography.Text strong>命中优化规则：</Typography.Text>
                <div style={{ marginTop: 6, display: 'flex', flexWrap: 'wrap', gap: 6 }}>
                  {optimizeResult.rulesApplied.map((r) => (
                    <Tag key={r} color="blue" style={{ margin: 0 }}>
                      {r}
                    </Tag>
                  ))}
                </div>
              </div>
            )}

            <div>
              <Typography.Text strong>优化建议明细 ({optimizeResult.advice.length})</Typography.Text>
              <Space direction="vertical" style={{ width: '100%', marginTop: 6 }} size={8}>
                {optimizeResult.advice.length === 0 ? (
                  <Alert type="success" showIcon message="当前 SQL 逻辑计划已较优，暂无额外改写建议" />
                ) : (
                  optimizeResult.advice.map((adv, idx) => (
                    <div
                      key={idx}
                      style={{
                        padding: 10,
                        borderRadius: 6,
                        border: `1px solid ${themeSpec.colors.borderSubtle}`,
                        background: themeSpec.colors.bgSubtle
                      }}
                    >
                      <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8 }}>
                        <Typography.Text strong>{adv.title}</Typography.Text>
                        {typeof adv.line === 'number' && adv.line > 0 && (
                          <Button
                            size="small"
                            type="link"
                            style={{ padding: 0, height: 'auto' }}
                            onClick={() => {
                              jumpEditorTo(adv.line!);
                              setOptimizerOpen(false);
                            }}
                          >
                            定位 L{adv.line}
                          </Button>
                        )}
                      </div>
                      <Typography.Text type="secondary" style={{ fontSize: 12.5, display: 'block', marginTop: 4 }}>
                        {adv.detail}
                      </Typography.Text>
                    </div>
                  ))
                )}
              </Space>
            </div>

            {optimizeResult.planReport && (
              <div>
                <Typography.Text strong>物理执行计划报告：</Typography.Text>
                <div style={{ height: 210, marginTop: 6, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  <CodeMirrorEditor value={optimizeResult.planReport} language="text" readOnly />
                </div>
              </div>
            )}

            {optimizeResult.diagnostics && optimizeResult.diagnostics.length > 0 && (
              <div>
                <Typography.Text strong>伴随诊断：</Typography.Text>
                <Space direction="vertical" style={{ width: '100%', marginTop: 6 }} size={4}>
                  {optimizeResult.diagnostics.map((d, i) => (
                    <Alert
                      key={i}
                      type={d.severity === 'error' ? 'error' : d.severity === 'warning' ? 'warning' : 'info'}
                      showIcon
                      message={`L${d.line}: ${d.message}`}
                    />
                  ))}
                </Space>
              </div>
            )}
          </Space>
        ) : null}
      </Drawer>

      {/* Dialect Converter Modal */}
      <Modal
        title="跨数据库 SQL 方言转换"
        open={convertOpen}
        width={780}
        onCancel={() => setConvertOpen(false)}
        footer={[
          <Button key="close" onClick={() => setConvertOpen(false)}>
            {t('common.close')}
          </Button>,
          convertResult?.convertedSql && (
            <Button
              key="copy"
              icon={<CopyOutlined />}
              onClick={() => {
                navigator.clipboard?.writeText(convertResult.convertedSql);
                message.success('已复制转换后的 SQL');
              }}
            >
              复制结果
            </Button>
          ),
          convertResult?.convertedSql && (
            <Button
              key="new-tab"
              type="primary"
              onClick={() => {
                const title = `转换(${convertResult.targetDialect.toUpperCase()})`;
                if (onOpenInNewTab) {
                  onOpenInNewTab(convertResult.convertedSql, title);
                } else {
                  onChangeSql(convertResult.convertedSql);
                }
                setConvertOpen(false);
              }}
            >
              新标签打开
            </Button>
          )
        ].filter(Boolean)}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <Space wrap>
            <Typography.Text>源方言：</Typography.Text>
            <Tag className="qs-mono">{(asset?.driverKey || 'sql').toUpperCase()}</Tag>
            <Typography.Text>目标方言：</Typography.Text>
            <Select
              size="small"
              style={{ width: 170 }}
              value={targetDialect}
              onChange={setTargetDialect}
              options={[
                { value: 'mysql', label: 'MySQL' },
                { value: 'postgresql', label: 'PostgreSQL' },
                { value: 'oracle', label: 'Oracle' },
                { value: 'mssql', label: 'SQL Server' },
                { value: 'dameng', label: 'Dameng (达梦)' },
                { value: 'sqlite', label: 'SQLite' }
              ]}
            />
            <Button size="small" type="primary" loading={converting} onClick={() => void handleRunConvert()}>
              开始转换
            </Button>
          </Space>

          {convertResult && (
            <>
              <Space wrap>
                <Tag color={convertResult.ok ? 'success' : 'error'}>
                  {convertResult.ok ? '转换成功' : '转换存在问题'}
                </Tag>
                <Tag color={convertResult.targetValidated ? 'blue' : 'warning'}>
                  {convertResult.targetValidated ? '已通过目标方言校验' : '未通过目标方言校验'}
                </Tag>
                <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                  {convertResult.sourceDialect} -&gt; {convertResult.targetDialect}
                </Typography.Text>
              </Space>

              {convertResult.notes && convertResult.notes.length > 0 && (
                <Alert type="info" showIcon message={convertResult.notes.join('；')} />
              )}

              <div style={{ height: 220, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                <CodeMirrorEditor
                  value={convertResult.convertedSql}
                  language="sql"
                  dialect={targetDialect}
                  readOnly
                />
              </div>

              {convertResult.changes && convertResult.changes.length > 0 && (
                <div>
                  <Typography.Text strong>语法改写对比 ({convertResult.changes.length})</Typography.Text>
                  <Space direction="vertical" style={{ width: '100%', marginTop: 6 }} size={6}>
                    {convertResult.changes.map((chg, idx) => (
                      <div
                        key={idx}
                        style={{
                          padding: 8,
                          borderRadius: 6,
                          border: `1px solid ${themeSpec.colors.borderSubtle}`,
                          background: themeSpec.colors.bgSubtle
                        }}
                      >
                        <div className="qs-mono" style={{ fontSize: 11.5, color: themeSpec.colors.danger }}>
                          - {chg.before}
                        </div>
                        <div className="qs-mono" style={{ fontSize: 11.5, color: themeSpec.colors.success, marginTop: 4 }}>
                          + {chg.after}
                        </div>
                      </div>
                    ))}
                  </Space>
                </div>
              )}
            </>
          )}
        </Space>
      </Modal>

      {/* Server-Side Async Masked Export Modal */}
      <Modal
        title="服务端异步脱敏导出"
        open={maskedExportOpen}
        onCancel={() => setMaskedExportOpen(false)}
        footer={[
          <Button key="close" onClick={() => setMaskedExportOpen(false)}>
            {t('common.close')}
          </Button>,
          maskedExportResult && (
            <Button
              key="download"
              icon={<DownloadOutlined />}
              onClick={async () => {
                try {
                  await api.downloadExportFile(
                    maskedExportResult.id,
                    maskedExportResult.fileName || `export-${maskedExportResult.id}.${maskedExportResult.format}`
                  );
                  message.success('已触发脱敏文件下载');
                } catch (err) {
                  showErrorModal({ key: `query-export-dl:${maskedExportResult.id}`, title: '下载脱敏导出文件失败', error: err });
                }
              }}
            >
              下载文件
            </Button>
          ),
          maskedExportResult && onOpenDataTasks && (
            <Button
              key="open-center"
              onClick={() => {
                setMaskedExportOpen(false);
                onOpenDataTasks();
              }}
            >
              打开导出中心
            </Button>
          ),
          !maskedExportResult && (
            <Button
              key="submit"
              type="primary"
              loading={creatingExport}
              disabled={!asset || !(selectedSql.trim() || sql).trim()}
              onClick={async () => {
                if (!asset) return;
                const targetSql = (selectedSql.trim() || sql).trim();
                setCreatingExport(true);
                try {
                  const job = await api.createExport({
                    assetId: asset.id,
                    database,
                    sql: targetSql,
                    format: maskedFormat
                  });
                  setMaskedExportResult(job);
                  message.success(`脱敏导出任务 ${job.id} 已创建 (${job.status})`);
                } catch (err) {
                  showErrorModal({ key: `query-export-create:${asset.id}`, title: '创建异步脱敏导出任务失败', error: err, asset });
                } finally {
                  setCreatingExport(false);
                }
              }}
            >
              提交脱敏导出任务
            </Button>
          )
        ].filter(Boolean)}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <Typography.Text type="secondary" style={{ fontSize: 12.5 }}>
            由服务端 Worker 执行 SQL 并按角色 RBAC 脱敏策略实时掩码后生成文件。
          </Typography.Text>
          <Space>
            <Typography.Text>导出格式：</Typography.Text>
            <Select
              size="small"
              style={{ width: 160 }}
              value={maskedFormat}
              onChange={(v) => setMaskedFormat(v)}
              options={[
                { value: 'csv', label: 'CSV (.csv)' },
                { value: 'jsonl', label: 'JSON Lines (.jsonl)' },
                { value: 'sql', label: 'SQL INSERT (.sql)' }
              ]}
            />
          </Space>
          <div style={{ height: 140, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
            <CodeMirrorEditor value={(selectedSql.trim() || sql).trim()} language="sql" dialect={asset?.driverKey} readOnly />
          </div>
          {maskedExportResult && (
            <Alert
              type="success"
              showIcon
              message={`任务 ${maskedExportResult.id} · 状态: ${maskedExportResult.status.toUpperCase()}`}
              description={`输出格式: ${maskedExportResult.format.toUpperCase()} · 行数: ${maskedExportResult.rowCount ?? '-'}`}
            />
          )}
        </Space>
      </Modal>

      <Modal
        title={`手动事务脚本预览 (${txStagedSqls.length} 条写入语句)`}
        open={txPreviewOpen}
        width={720}
        onCancel={() => setTxPreviewOpen(false)}
        footer={[
          <Button key="close" onClick={() => setTxPreviewOpen(false)}>
            关闭
          </Button>,
          <Button
            key="rollback"
            danger
            onClick={() => {
              setTxPreviewOpen(false);
              handleRollbackManualTx();
            }}
          >
            ROLLBACK 回滚
          </Button>,
          <Button
            key="commit"
            type="primary"
            loading={txCommitting}
            onClick={() => {
              setTxPreviewOpen(false);
              void handleCommitManualTx();
            }}
          >
            COMMIT 提交
          </Button>
        ]}
      >
        <div style={{ height: 280, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
          <CodeMirrorEditor
            value={wrapStatementsInTransaction(txStagedSqls, asset?.driverKey)}
            language="sql"
            dialect={asset?.driverKey}
            readOnly
          />
        </div>
      </Modal>
    </div>
  );
};
