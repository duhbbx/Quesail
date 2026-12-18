import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Alert,
  Button,
  Empty,
  Input,
  InputNumber,
  Modal,
  Progress,
  Select,
  Space,
  Spin,
  Table,
  Tabs,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import {
  CodeOutlined,
  DownloadOutlined,
  ExperimentOutlined,
  PlayCircleOutlined,
  ReloadOutlined,
  SendOutlined,
  StopOutlined
} from '@ant-design/icons';
import { api, isAuthExpiredError } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, TableColumnDef, TableDataChangeOp, TableDetailResponse } from '../../types/api';
import {
  getGrantedDatabases,
  getGrantedSchemas,
  isDatabaseAllowedByGrants,
  isSchemaAllowedByGrants,
  resolvePreferredDatabase
} from '../../utils/assetScope';
import {
  canWriteAssetDirectly,
  pickPreferredSchema,
  resolveContextSelectorMode,
  resolveEngineFamily
} from '../../utils/engineProfiles';
import { formatQualifiedSqlName, quoteSqlIdentifier } from '../../utils/sqlIdentifiers';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';

type GenRuleKind =
  | 'auto_inc'
  | 'uuid'
  | 'cn_name'
  | 'email'
  | 'phone'
  | 'int_range'
  | 'decimal_range'
  | 'enum_list'
  | 'datetime_recent'
  | 'boolean'
  | 'json_sample'
  | 'text_lorem';

type ConflictStrategy = 'retry_regenerate' | 'skip_continue' | 'stop';

interface ColumnGenConfig {
  column: string;
  dataType: string;
  primaryKey: boolean;
  rule: GenRuleKind;
  param: string;
  nullPct: number;
}

interface DataGeneratorTabViewProps {
  asset: AssetItem | null;
  dbAssets: AssetItem[];
  initialDatabase?: string;
  initialSchema?: string;
  initialTable?: string;
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

interface TableNameOption {
  table: string;
  schema: string;
  database?: string;
  comment?: string;
}

interface GeneratedItem {
  seqIdx: number;
  previewRow: Record<string, unknown>;
  change: TableDataChangeOp;
  sqlLine: string;
}

interface InsertSummaryState {
  done: number;
  total: number;
  inserted: number;
  retried: number;
  skipped: number;
  finished: boolean;
  aborted: boolean;
  conflictSamples: string[];
}

const RULE_OPTIONS: Array<{ value: GenRuleKind; label: string }> = [
  { value: 'auto_inc', label: '自增序列 (起始值递增)' },
  { value: 'uuid', label: 'UUID 字符串' },
  { value: 'cn_name', label: '中文姓名' },
  { value: 'email', label: '邮箱地址' },
  { value: 'phone', label: '手机号码' },
  { value: 'int_range', label: '整数区间 (min..max)' },
  { value: 'decimal_range', label: '小数金额 (min..max)' },
  { value: 'enum_list', label: '枚举值集合 (逗号分隔)' },
  { value: 'datetime_recent', label: '近 30 天时间戳' },
  { value: 'boolean', label: '布尔值 (true/false)' },
  { value: 'json_sample', label: 'JSON 示例对象' },
  { value: 'text_lorem', label: '随机文本标签' }
];

const CONFLICT_STRATEGY_OPTIONS: Array<{ value: ConflictStrategy; label: string }> = [
  { value: 'retry_regenerate', label: '冲突时重新生成并继续' },
  { value: 'skip_continue', label: '跳过冲突行并继续' },
  { value: 'stop', label: '遇到冲突立即停止' }
];

const CN_SURNAMES = ['张', '李', '王', '刘', '陈', '杨', '赵', '黄', '周', '吴', '徐', '孙'];
const CN_GIVEN = ['伟', '芳', '敏', '静', '强', '磊', '洋', '勇', '杰', '婷', '宇', '晨', '轩', '涵'];

function isIntegerLikeType(typeName: string): boolean {
  const t = (typeName || '').toLowerCase();
  return (
    t.includes('int') ||
    t.includes('serial') ||
    t.includes('number') ||
    t.includes('bigint') ||
    t.includes('smallint') ||
    t.includes('tinyint')
  );
}

function guessRuleForColumn(col: TableColumnDef): Pick<ColumnGenConfig, 'rule' | 'param'> {
  const n = col.name.toLowerCase();
  const t = (col.type || '').toLowerCase();
  if (col.autoIncrement || (col.primaryKey && isIntegerLikeType(t))) {
    return { rule: 'auto_inc', param: '1' };
  }
  if (n.includes('uuid') || (col.primaryKey && (t.includes('uuid') || t.includes('char') || t.includes('varchar')))) {
    return col.primaryKey ? { rule: 'uuid', param: '' } : { rule: 'uuid', param: '' };
  }
  if (n.includes('name') || n.includes('user')) return { rule: 'cn_name', param: '' };
  if (n.includes('mail')) return { rule: 'email', param: 'example.com' };
  if (n.includes('phone') || n.includes('mobile')) return { rule: 'phone', param: '138' };
  if (n.includes('status') || n.includes('state')) {
    return { rule: 'enum_list', param: 'PAID,PENDING,PROCESSING,REFUNDED' };
  }
  if (t.includes('json')) return { rule: 'json_sample', param: '' };
  if (t.includes('bool')) return { rule: 'boolean', param: '' };
  if (t.includes('date') || t.includes('time')) return { rule: 'datetime_recent', param: '' };
  if (t.includes('decimal') || t.includes('numeric') || t.includes('float') || t.includes('double')) {
    return { rule: 'decimal_range', param: '10..9999' };
  }
  if (isIntegerLikeType(t)) return { rule: 'int_range', param: '1..10000' };
  return { rule: 'text_lorem', param: col.name };
}

function randomSaltToken(len = 4): string {
  return Math.random().toString(36).slice(2, 2 + len);
}

function generateValue(
  cfg: ColumnGenConfig,
  seqIdx: number,
  retryAttempt = 0
): string | number | boolean | null {
  if (cfg.nullPct > 0 && retryAttempt === 0 && Math.random() * 100 < cfg.nullPct) {
    return null;
  }
  switch (cfg.rule) {
    case 'auto_inc': {
      const start = Number(cfg.param) || 1;
      const retryBump = retryAttempt > 0 ? retryAttempt * 37 + Math.floor(Math.random() * 19) : 0;
      return start + seqIdx + retryBump;
    }
    case 'uuid':
      return crypto?.randomUUID
        ? crypto.randomUUID()
        : `qs-${Date.now().toString(16)}-${seqIdx}-${randomSaltToken(8)}`;
    case 'cn_name':
      return `${CN_SURNAMES[(seqIdx + retryAttempt) % CN_SURNAMES.length]}${
        CN_GIVEN[(seqIdx * 3 + retryAttempt + Math.floor(Math.random() * 7)) % CN_GIVEN.length]
      }`;
    case 'email': {
      const domain = cfg.param.trim() || 'quesail.dev';
      const stamp = Date.now().toString(36).slice(-4);
      return `u${seqIdx + 1}_${stamp}_${randomSaltToken(4)}@${domain}`;
    }
    case 'phone': {
      const prefix = cfg.param.trim().slice(0, 3) || '138';
      const tail = String(10000000 + ((seqIdx * 7919 + Math.floor(Math.random() * 89999999)) % 89999999));
      return `${prefix}${tail.padStart(8, '0').slice(0, 8)}`;
    }
    case 'int_range': {
      const [loS, hiS] = cfg.param.split('..');
      const lo = Number(loS) || 1;
      const hi = Number(hiS) || 10000;
      const spread = Math.max(hi - lo, 1) + (retryAttempt > 0 ? retryAttempt * 100 : 0);
      return Math.floor(lo + Math.random() * (spread + 1));
    }
    case 'decimal_range': {
      const [loS, hiS] = cfg.param.split('..');
      const lo = Number(loS) || 1;
      const hi = Number(hiS) || 1000;
      return Number((lo + Math.random() * Math.max(hi - lo, 1)).toFixed(2));
    }
    case 'enum_list': {
      const opts = cfg.param.split(',').map((s) => s.trim()).filter(Boolean);
      const pool = opts.length > 0 ? opts : ['A', 'B', 'C'];
      return pool[(seqIdx + retryAttempt) % pool.length];
    }
    case 'datetime_recent': {
      const ms = Date.now() - Math.floor(Math.random() * 30 * 86400 * 1000);
      return new Date(ms).toISOString().slice(0, 19).replace('T', ' ');
    }
    case 'boolean':
      return Math.random() >= 0.5;
    case 'json_sample':
      return JSON.stringify({
        seq: seqIdx + 1,
        salt: retryAttempt > 0 ? randomSaltToken(5) : undefined,
        source: 'quesail-datagen',
        ok: seqIdx % 5 !== 0
      });
    default:
      return retryAttempt > 0
        ? `${cfg.param || 'sample'}_${seqIdx + 1}_${randomSaltToken(4)}`
        : `${cfg.param || 'sample'}_${seqIdx + 1}`;
  }
}

function isUniqueConstraintError(err: unknown): boolean {
  const msg = (err instanceof Error ? err.message : String(err || '')).toLowerCase();
  return (
    msg.includes('violate unique constraint') ||
    msg.includes('unique constraint') ||
    msg.includes('cons134') ||
    msg.includes('duplicate key') ||
    msg.includes('duplicate entry') ||
    msg.includes('duplicate value') ||
    msg.includes('ora-00001') ||
    msg.includes('violation of primary key') ||
    msg.includes('violation of unique key') ||
    msg.includes('sql0803n') ||
    msg.includes('唯一约束') ||
    msg.includes('唯一性约束') ||
    msg.includes('主键冲突') ||
    msg.includes('重复键')
  );
}

function buildRowItem(
  configs: ColumnGenConfig[],
  fullName: string,
  colList: string[],
  seqIdx: number,
  rowKey: number,
  retryAttempt = 0
): GeneratedItem {
  const previewRow: Record<string, unknown> = { __key: rowKey };
  const changeValues: Record<string, string | number | boolean | null> = {};
  const sqlLiterals = configs.map((cf) => {
    const v = generateValue(cf, seqIdx, retryAttempt);
    previewRow[cf.column] = v;
    changeValues[cf.column] = v === null || v === undefined ? null : (v as string | number | boolean);
    if (v === null) return 'NULL';
    if (typeof v === 'number' || typeof v === 'boolean') return String(v);
    return `'${String(v).replace(/'/g, "''")}'`;
  });
  return {
    seqIdx,
    previewRow,
    change: { op: 'insert', values: changeValues },
    sqlLine: `INSERT INTO ${fullName} (${colList.join(', ')}) VALUES (${sqlLiterals.join(', ')});`
  };
}

export const DataGeneratorTabView: React.FC<DataGeneratorTabViewProps> = ({
  asset,
  dbAssets,
  initialDatabase,
  initialSchema,
  initialTable,
  onOpenInQuery
}) => {
  const { themeSpec, envPolicies, hasCapability, openTicketModal } = useApp();
  const c = themeSpec.colors;
  const canManageAssets = hasCapability('assets:manage');

  const sqlAssets = useMemo(() => {
    const filtered = dbAssets.filter((a) => resolveEngineFamily(a.driverKey, a.assetKind) === 'sql');
    return filtered.length > 0 ? filtered : dbAssets;
  }, [dbAssets]);

  const [selectedAssetId, setSelectedAssetId] = useState<string>(asset?.id || sqlAssets[0]?.id || '');
  const targetAsset = useMemo(
    () =>
      sqlAssets.find((a) => a.id === selectedAssetId) ||
      dbAssets.find((a) => a.id === selectedAssetId) ||
      asset ||
      sqlAssets[0] ||
      null,
    [sqlAssets, dbAssets, selectedAssetId, asset]
  );

  const contextMode = useMemo(() => resolveContextSelectorMode(targetAsset?.driverKey), [targetAsset?.driverKey]);

  const [databases, setDatabases] = useState<string[]>([]);
  const [schemas, setSchemas] = useState<string[]>([]);
  const [tableOptions, setTableOptions] = useState<TableNameOption[]>([]);

  const [selectedDatabase, setSelectedDatabase] = useState<string>(initialDatabase || asset?.dbName || '');
  const [selectedSchema, setSelectedSchema] = useState<string>(initialSchema || '');
  const [selectedTableName, setSelectedTableName] = useState<string>(initialTable || '');

  const [loadingScope, setLoadingScope] = useState(false);
  const [loadingDetail, setLoadingDetail] = useState(false);
  const [refreshNonce, setRefreshNonce] = useState(0);

  const [activeTable, setActiveTable] = useState<TableDetailResponse | null>(null);
  const [configs, setConfigs] = useState<ColumnGenConfig[]>([]);
  const [pkOffsetHint, setPkOffsetHint] = useState<string | null>(null);
  const [rowCount, setRowCount] = useState<number>(50);
  const [conflictStrategy, setConflictStrategy] = useState<ConflictStrategy>('retry_regenerate');

  const [previewRows, setPreviewRows] = useState<Array<Record<string, unknown>>>([]);
  const [generatedItems, setGeneratedItems] = useState<GeneratedItem[]>([]);
  const [generatedSql, setGeneratedSql] = useState<string>('');
  const [inserting, setInserting] = useState(false);
  const [insertSummary, setInsertSummary] = useState<InsertSummaryState | null>(null);
  const insertAbortRef = useRef(false);

  // Sync external pre-selection (e.g. from CatalogTreePane context menu "生成测试数据")
  const prevInitRef = useRef<string>('');
  useEffect(() => {
    const key = `${asset?.id || ''}::${initialDatabase || ''}::${initialSchema || ''}::${initialTable || ''}`;
    if (key === prevInitRef.current) return;
    prevInitRef.current = key;
    if (asset?.id) setSelectedAssetId(asset.id);
    if (initialDatabase !== undefined) setSelectedDatabase(initialDatabase);
    if (initialSchema !== undefined) setSelectedSchema(initialSchema);
    if (initialTable !== undefined) setSelectedTableName(initialTable);
  }, [asset?.id, initialDatabase, initialSchema, initialTable]);

  const activeDb = useMemo(() => {
    if (!targetAsset) return undefined;
    if (contextMode === 'none') return targetAsset.dbName || undefined;
    if (contextMode === 'schema_only') return targetAsset.dbName || selectedDatabase || undefined;
    return resolvePreferredDatabase(targetAsset, selectedDatabase || targetAsset.dbName);
  }, [targetAsset, contextMode, selectedDatabase]);

  // Step 1: Discover live (non-cached) Databases & Schemas for the selected connection
  useEffect(() => {
    if (!targetAsset) {
      setDatabases([]);
      setSchemas([]);
      setTableOptions([]);
      setActiveTable(null);
      return;
    }
    let active = true;
    setLoadingScope(true);
    setTableOptions([]);
    setActiveTable(null);
    setConfigs([]);

    (async () => {
      const dbSet = new Set<string>();
      const schemaSet = new Set<string>();
      const collectedTables: TableNameOption[] = [];

      const { restricted: dbRestricted, databases: grantedDbs } = getGrantedDatabases(targetAsset);
      const effectiveDb =
        contextMode === 'schema_only' || contextMode === 'none'
          ? targetAsset.dbName
          : resolvePreferredDatabase(targetAsset, selectedDatabase || targetAsset.dbName);

      let schemaConnFailed = false;
      try {
        // Always forceRefresh = true so we never use cached schema metadata
        const schemaRes = await api.getWorkbenchSchema(targetAsset.id, effectiveDb, true);
        if (!active) return;
        (schemaRes.databases || []).forEach((d) => {
          if (d) dbSet.add(d);
        });
        (schemaRes.schemas || []).forEach((s) => {
          if (s) schemaSet.add(s);
        });
        (schemaRes.tables || []).forEach((t) => {
          if (t.kind === 'view') return;
          if (t.schema) schemaSet.add(t.schema);
          collectedTables.push({
            table: t.name,
            schema: t.schema || '',
            database: effectiveDb,
            comment: t.comment
          });
        });
      } catch (err) {
        const msg = err instanceof Error ? err.message : String(err || '');
        if (/502|bad gateway|worker rpc error|can't connect|unknown .* host|refused|no such host|lookup|timeout|timed out|eof|unreachable|denied|password|decrypt|连接|未安装|无法打开|无权访问|无效的用户名/i.test(msg)) {
          schemaConnFailed = true;
        }
      }

      const needCatalogFallback =
        !schemaConnFailed &&
        (collectedTables.length === 0 ||
          ((contextMode === 'database_only' || contextMode === 'database_and_schema') && dbSet.size === 0) ||
          ((contextMode === 'schema_only' || contextMode === 'database_and_schema') && schemaSet.size === 0));

      if (needCatalogFallback) {
        try {
          const catRes = await api.getWorkbenchCatalog(
            targetAsset.id,
            {
              id: `conn:${targetAsset.id}`,
              name: targetAsset.assetName,
              kind: 'connection',
              database: effectiveDb
            },
            true
          );
          if (!active) return;
          const nodes = catRes.nodes || [];
          nodes.filter((n) => n.kind === 'database').forEach((n) => n.name && dbSet.add(n.name));
          nodes.filter((n) => n.kind === 'schema').forEach((n) => n.name && schemaSet.add(n.name));
          nodes
            .filter((n) => n.kind === 'table')
            .forEach((n) =>
              collectedTables.push({
                table: n.table || n.name,
                schema: n.schema || '',
                database: n.database || effectiveDb,
                comment: n.comment
              })
            );
          if (contextMode === 'database_and_schema' && schemaSet.size === 0) {
            const dbNodes = nodes.filter((n) => n.kind === 'database');
            const targetDbNode =
              dbNodes.find((n) => n.name === effectiveDb) || dbNodes[0];
            if (targetDbNode) {
              try {
                const subCat = await api.getWorkbenchCatalog(targetAsset.id, targetDbNode, true);
                if (!active) return;
                (subCat.nodes || [])
                  .filter((n) => n.kind === 'schema')
                  .forEach((n) => n.name && schemaSet.add(n.name));
              } catch {
                // ignore
              }
            }
          }
        } catch {
          // ignore
        }
      }

      if (!active) return;

      if (dbRestricted) {
        grantedDbs.forEach((d) => {
          if (!d.includes('*')) dbSet.add(d);
        });
      }
      if (effectiveDb && (!dbRestricted || isDatabaseAllowedByGrants(targetAsset, effectiveDb))) {
        dbSet.add(effectiveDb);
      }

      const finalDbs = Array.from(dbSet)
        .filter((d) => !dbRestricted || isDatabaseAllowedByGrants(targetAsset, d))
        .sort((a, b) => a.localeCompare(b));

      const { restricted: schRestricted, schemas: grantedSchemas } = getGrantedSchemas(targetAsset, effectiveDb);
      if (schRestricted) {
        grantedSchemas.forEach((s) => {
          if (!s.includes('*')) schemaSet.add(s);
        });
      }
      const finalSchemas = Array.from(schemaSet)
        .filter((s) => !schRestricted || isSchemaAllowedByGrants(targetAsset, effectiveDb, s))
        .sort((a, b) => a.localeCompare(b));

      setDatabases(finalDbs);
      setSchemas(finalSchemas);

      const nextDb =
        contextMode === 'database_only' || contextMode === 'database_and_schema'
          ? finalDbs.includes(selectedDatabase)
            ? selectedDatabase
            : effectiveDb && finalDbs.includes(effectiveDb)
            ? effectiveDb
            : finalDbs[0] || ''
          : effectiveDb || '';

      if (nextDb && nextDb !== selectedDatabase && contextMode !== 'schema_only') {
        setSelectedDatabase(nextDb);
      }

      let resolvedSchema = selectedSchema;
      if (contextMode === 'schema_only' || contextMode === 'database_and_schema') {
        const picked =
          (selectedSchema && finalSchemas.find((s) => s.toLowerCase() === selectedSchema.toLowerCase())) ||
          pickPreferredSchema(finalSchemas, targetAsset.driverKey, undefined, selectedSchema) ||
          finalSchemas[0] ||
          '';
        resolvedSchema = picked;
        if (picked !== selectedSchema) {
          setSelectedSchema(picked);
        }
      } else {
        resolvedSchema = '';
        if (selectedSchema) setSelectedSchema('');
      }

      // Filter pure table names strictly for the selected (database, schema)
      let filteredTables = collectedTables.filter((t) => {
        if (resolvedSchema && t.schema) {
          return t.schema.toLowerCase() === resolvedSchema.toLowerCase();
        }
        return true;
      });

      // If schema-level table enumeration came back empty, query live catalog for that exact schema/tables folder
      if (filteredTables.length === 0 && (resolvedSchema || nextDb)) {
        try {
          const folderNode =
            resolvedSchema
              ? {
                  id: `schema:${nextDb || ''}:${resolvedSchema}`,
                  name: resolvedSchema,
                  kind: 'schema' as const,
                  database: nextDb || undefined,
                  schema: resolvedSchema
                }
              : {
                  id: `db:${nextDb}`,
                  name: nextDb,
                  kind: 'database' as const,
                  database: nextDb
                };
          const level1 = await api.getWorkbenchCatalog(targetAsset.id, folderNode, true);
          if (!active) return;
          const level1Nodes = level1.nodes || [];
          const directTables = level1Nodes.filter((n) => n.kind === 'table');
          if (directTables.length > 0) {
            filteredTables = directTables.map((n) => ({
              table: n.table || n.name,
              schema: n.schema || resolvedSchema,
              database: n.database || nextDb,
              comment: n.comment
            }));
          } else {
            const tablesFolder = level1Nodes.find(
              (n) => n.kind === 'tables' || (n.kind === 'folder' && n.folderKind === 'tables')
            );
            if (tablesFolder) {
              const level2 = await api.getWorkbenchCatalog(targetAsset.id, tablesFolder, true);
              if (!active) return;
              filteredTables = (level2.nodes || [])
                .filter((n) => n.kind === 'table')
                .map((n) => ({
                  table: n.table || n.name,
                  schema: n.schema || resolvedSchema,
                  database: n.database || nextDb,
                  comment: n.comment
                }));
            }
          }
        } catch {
          // ignore catalog folder fallback errors
        }
      }

      if (!active) return;
      const dedup = new Map<string, TableNameOption>();
      filteredTables.forEach((opt) => {
        if (!opt.table) return;
        const k = opt.table;
        if (!dedup.has(k)) dedup.set(k, opt);
      });
      const pureOptions = Array.from(dedup.values()).sort((a, b) => a.table.localeCompare(b.table));
      setTableOptions(pureOptions);
      setSelectedTableName((prev) => {
        if (prev && pureOptions.some((o) => o.table === prev)) return prev;
        return pureOptions[0]?.table || '';
      });
      setLoadingScope(false);
    })();

    return () => {
      active = false;
    };
  }, [targetAsset, selectedDatabase, selectedSchema, contextMode, refreshNonce]);

  const activeTableOption = useMemo(
    () => tableOptions.find((t) => t.table === selectedTableName) || null,
    [tableOptions, selectedTableName]
  );

  // Step 2: Always load fresh live TableDetail (zero cached columns) when target table changes or refresh is requested
  const loadLiveTableDetail = useCallback(async () => {
    if (!targetAsset || !selectedTableName) {
      setActiveTable(null);
      setConfigs([]);
      setPkOffsetHint(null);
      return;
    }
    const targetSchema =
      contextMode === 'schema_only' || contextMode === 'database_and_schema'
        ? selectedSchema || activeTableOption?.schema || ''
        : activeTableOption?.schema || selectedDatabase || '';
    const targetDb =
      contextMode === 'schema_only' || contextMode === 'none'
        ? targetAsset.dbName || activeDb
        : selectedDatabase || activeDb;

    setLoadingDetail(true);
    setActiveTable(null);
    setConfigs([]);
    setPkOffsetHint(null);
    setPreviewRows([]);
    setGeneratedItems([]);
    setGeneratedSql('');
    setInsertSummary(null);

    try {
      const detail = await api.getTableDetail(targetAsset.id, {
        database: targetDb,
        schema: targetSchema,
        table: selectedTableName
      });
      setActiveTable(detail);
      const nextConfigs: ColumnGenConfig[] = (detail.columns || []).map((col) => {
        const g = guessRuleForColumn(col);
        return {
          column: col.name,
          dataType: col.type,
          primaryKey: col.primaryKey,
          rule: g.rule,
          param: g.param,
          nullPct: 0
        };
      });

      // Best-effort probe MAX(pk) for integer primary key columns so auto_inc starts cleanly past existing rows
      const pkIntCol = (detail.columns || []).find(
        (col) => col.primaryKey && isIntegerLikeType(col.type)
      );
      if (pkIntCol) {
        try {
          const qualified = formatQualifiedSqlName(
            [detail.schema || targetSchema, detail.table],
            targetAsset.driverKey
          );
          const quotedCol = quoteSqlIdentifier(pkIntCol.name, targetAsset.driverKey);
          const probeRes = await api.runWorkbenchQuery(targetAsset.id, {
            database: targetDb,
            schema: detail.schema || targetSchema || undefined,
            sql: `SELECT MAX(${quotedCol}) AS max_pk FROM ${qualified}`,
            maxRows: 1
          });
          const rawMax = probeRes.resultSets?.[0]?.rows?.[0]?.[0];
          const maxNum = rawMax !== null && rawMax !== undefined && rawMax !== '' ? Number(rawMax) : NaN;
          if (Number.isFinite(maxNum)) {
            const nextStart = Math.max(1, Math.floor(maxNum) + 1);
            const idx = nextConfigs.findIndex((cf) => cf.column === pkIntCol.name);
            if (idx >= 0) {
              nextConfigs[idx] = { ...nextConfigs[idx], rule: 'auto_inc', param: String(nextStart) };
              setPkOffsetHint(`已实时探测表「${detail.table}」最大主键值 ${Math.floor(maxNum)}，自增起始值已设为 ${nextStart}`);
            }
          }
        } catch {
          // Ignore MAX probe failures on restricted/empty/unsupported tables
        }
      }

      setConfigs(nextConfigs);
    } catch (err) {
      if (!isAuthExpiredError(err)) {
        showErrorModal({
          key: `datagen-detail-err:${targetAsset.id}:${targetSchema}:${selectedTableName}`,
          title: `获取 ${selectedTableName} 实时表结构失败`,
          error: err,
          asset: targetAsset,
          canManageAssets
        });
      }
    } finally {
      setLoadingDetail(false);
    }
  }, [targetAsset, selectedTableName, selectedSchema, selectedDatabase, contextMode, activeDb, activeTableOption?.schema, canManageAssets]);

  useEffect(() => {
    void loadLiveTableDetail();
  }, [loadLiveTableDetail, refreshNonce]);

  const activeEnvPolicy = useMemo(
    () => envPolicies.find((p) => p.envTier === (targetAsset?.envTier === 'staging' ? 'prod' : targetAsset?.envTier)),
    [envPolicies, targetAsset]
  );

  const canDirectWrite = Boolean(
    targetAsset &&
      !activeEnvPolicy?.requireTicket &&
      canWriteAssetDirectly(targetAsset, hasCapability('query:write_direct'), activeDb)
  );

  const directWriteBlockedReason = !targetAsset
    ? '请先选择目标数据源'
    : targetAsset.readOnly
    ? '当前数据源为只读模式，请点击「转工单审批」提交变更'
    : targetAsset.envTier === 'prod' || activeEnvPolicy?.requireTicket
    ? '生产环境或环境策略强制要求变更走审批工单，请点击「转工单审批」'
    : '当前账号缺少该目标库的直接写入权限，请使用「转工单审批」或申请 write 权限';

  const buildGeneratedBatch = (): {
    items: GeneratedItem[];
    rows: Array<Record<string, unknown>>;
    sql: string;
    fullName: string;
    colList: string[];
  } | null => {
    if (!activeTable || configs.length === 0) return null;
    const dialect = targetAsset?.driverKey;
    const colList = configs.map((cf) => quoteSqlIdentifier(cf.column, dialect));
    const effectiveSchema =
      activeTable.schema ||
      (contextMode === 'schema_only' || contextMode === 'database_and_schema' ? selectedSchema : '');
    const fullName = formatQualifiedSqlName([effectiveSchema, activeTable.table], dialect);
    const items: GeneratedItem[] = [];

    for (let i = 0; i < rowCount; i++) {
      items.push(buildRowItem(configs, fullName, colList, i, i, 0));
    }

    return {
      items,
      rows: items.map((it) => it.previewRow),
      sql: items.map((it) => it.sqlLine).join('\n'),
      fullName,
      colList
    };
  };

  const handleGenerate = async () => {
    const batch = buildGeneratedBatch();
    if (!batch) return;
    setPreviewRows(batch.rows);
    setGeneratedItems(batch.items);
    let finalSql = batch.sql;
    if (targetAsset && activeTable && configs.length > 0 && batch.items.length > 0) {
      const effectiveSchema =
        activeTable.schema ||
        (contextMode === 'schema_only' || contextMode === 'database_and_schema' ? selectedSchema : '');
      const effectiveDb =
        contextMode === 'database_only' || contextMode === 'database_and_schema'
          ? selectedDatabase || activeDb
          : targetAsset.dbName || activeDb;
      try {
        const res = await api.exportResult(targetAsset.id, {
          database: effectiveDb,
          schema: effectiveSchema,
          tableName: activeTable.table,
          format: 'sql',
          columns: configs.map((c) => c.column),
          columnTypes: configs.map((c) => c.dataType),
          rows: batch.items.map((it) =>
            configs.map((c) => {
              const val = it.change.values?.[c.column];
              return val === undefined ? null : (val as string | number | boolean | null);
            })
          )
        });
        if (res.content && res.content.trim()) {
          finalSql = res.content.trim();
        }
      } catch {
        // fallback to client batch.sql if worker export fails
      }
    }
    setGeneratedSql(finalSql);
    setInsertSummary(null);
    message.success(`已为 ${batch.fullName} 生成 ${batch.rows.length} 行测试数据与 INSERT 脚本`);
  };

  const executeDirectInsert = async (
    items: GeneratedItem[],
    fullName: string,
    colList: string[]
  ) => {
    if (!targetAsset || !activeTable || items.length === 0) return;
    insertAbortRef.current = false;
    setInserting(true);

    const targetSchema =
      activeTable.schema ||
      (contextMode === 'schema_only' || contextMode === 'database_and_schema' ? selectedSchema : '');
    const targetDb =
      contextMode === 'schema_only' || contextMode === 'none'
        ? targetAsset.dbName || activeDb
        : selectedDatabase || activeDb;

    const stats: InsertSummaryState = {
      done: 0,
      total: items.length,
      inserted: 0,
      retried: 0,
      skipped: 0,
      finished: false,
      aborted: false,
      conflictSamples: []
    };
    const pushSample = (msg: string) => {
      if (stats.conflictSamples.length < 8 && !stats.conflictSamples.includes(msg)) {
        stats.conflictSamples.push(msg);
      }
    };
    const syncProgress = () => setInsertSummary({ ...stats, conflictSamples: [...stats.conflictSamples] });
    syncProgress();

    let nextRetrySeq = items.length + 100;

    const commitSlice = async (slice: GeneratedItem[]): Promise<void> => {
      if (slice.length === 0) return;
      if (insertAbortRef.current) {
        stats.aborted = true;
        return;
      }

      try {
        const res = await api.commitTableData(targetAsset.id, {
          database: targetDb,
          schema: targetSchema,
          table: activeTable.table,
          dryRun: false,
          changes: slice.map((x) => x.change)
        });
        stats.done += slice.length;
        stats.inserted += res.affectedRows > 0 ? res.affectedRows : slice.length;
        syncProgress();
      } catch (err) {
        if (!isUniqueConstraintError(err) || conflictStrategy === 'stop') {
          throw err;
        }

        if (slice.length > 1) {
          const mid = Math.ceil(slice.length / 2);
          await commitSlice(slice.slice(0, mid));
          if (!insertAbortRef.current) {
            await commitSlice(slice.slice(mid));
          }
          return;
        }

        // Single conflicting row handling
        const errMsg = err instanceof Error ? err.message : String(err);
        if (conflictStrategy === 'skip_continue') {
          stats.done += 1;
          stats.skipped += 1;
          pushSample(errMsg);
          syncProgress();
          return;
        }

        // conflictStrategy === 'retry_regenerate' (up to 4 retries with bumped sequence + fresh entropy)
        let succeeded = false;
        let lastErr = errMsg;
        for (let attempt = 1; attempt <= 4; attempt++) {
          if (insertAbortRef.current) {
            stats.aborted = true;
            return;
          }
          const retrySeq = nextRetrySeq++;
          const regenerated = buildRowItem(configs, fullName, colList, retrySeq, slice[0].seqIdx, attempt);
          try {
            const retryRes = await api.commitTableData(targetAsset.id, {
              database: targetDb,
              schema: targetSchema,
              table: activeTable.table,
              dryRun: false,
              changes: [regenerated.change]
            });
            stats.done += 1;
            stats.inserted += retryRes.affectedRows > 0 ? retryRes.affectedRows : 1;
            stats.retried += 1;
            succeeded = true;
            syncProgress();
            break;
          } catch (retryErr) {
            if (!isUniqueConstraintError(retryErr)) {
              throw retryErr;
            }
            lastErr = retryErr instanceof Error ? retryErr.message : String(retryErr);
          }
        }
        if (!succeeded) {
          stats.done += 1;
          stats.skipped += 1;
          pushSample(lastErr);
          syncProgress();
        }
      }
    };

    const chunkSize = 50;
    try {
      for (let i = 0; i < items.length; i += chunkSize) {
        if (insertAbortRef.current) {
          stats.aborted = true;
          break;
        }
        await commitSlice(items.slice(i, i + chunkSize));
      }
      stats.finished = true;
      setInsertSummary({ ...stats, conflictSamples: [...stats.conflictSamples] });

      if (stats.aborted) {
        message.warning(`已停止写入：成功 ${stats.inserted} / ${stats.total} 行`);
      } else if (stats.skipped > 0) {
        message.warning(
          `写入完成：成功 ${stats.inserted} 行（重试成功 ${stats.retried} 行），仍有 ${stats.skipped} 行因唯一约束冲突跳过`
        );
      } else if (stats.retried > 0) {
        message.success(`写入完成：共成功 ${stats.inserted} 行（含冲突自动重新生成 ${stats.retried} 行）`);
      } else {
        message.success(`已直接向 ${fullName} 写入 ${stats.inserted} 行测试数据`);
      }
    } catch (err) {
      stats.finished = true;
      setInsertSummary({ ...stats, conflictSamples: [...stats.conflictSamples] });
      showErrorModal({
        key: `datagen-direct-insert:${targetAsset.id}`,
        title: `直接写入 ${fullName} 失败${stats.inserted > 0 ? `（此前已成功写入 ${stats.inserted} 行）` : ''}`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setInserting(false);
    }
  };

  const handleDirectInsert = () => {
    if (!targetAsset || !activeTable || configs.length === 0 || !canDirectWrite) return;
    const dialect = targetAsset.driverKey;
    const colList = configs.map((cf) => quoteSqlIdentifier(cf.column, dialect));
    const effectiveSchema =
      activeTable.schema ||
      (contextMode === 'schema_only' || contextMode === 'database_and_schema' ? selectedSchema : '');
    let fullName = formatQualifiedSqlName([effectiveSchema, activeTable.table], dialect);
    let targetItems = generatedItems;

    if (targetItems.length === 0) {
      const batch = buildGeneratedBatch();
      if (!batch) return;
      setPreviewRows(batch.rows);
      setGeneratedItems(batch.items);
      setGeneratedSql(batch.sql);
      targetItems = batch.items;
      fullName = batch.fullName;
    }

    Modal.confirm({
      title: `确认直接写入 ${fullName}`,
      content: `将向数据源「${targetAsset.assetName}」（${targetAsset.envTier.toUpperCase()} 环境）分批插入 ${targetItems.length} 行测试数据。当前冲突策略：${
        CONFLICT_STRATEGY_OPTIONS.find((o) => o.value === conflictStrategy)?.label || conflictStrategy
      }。`,
      okText: '立即写入',
      cancelText: '取消',
      onOk: () => void executeDirectInsert(targetItems, fullName, colList)
    });
  };

  const handleDownloadSql = () => {
    if (!generatedSql) return;
    const blob = new Blob([generatedSql], { type: 'text/sql;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-datagen-${activeTable?.table || 'table'}-${Date.now()}.sql`;
    a.click();
    URL.revokeObjectURL(url);
  };

  const showDbSelect = contextMode === 'database_only' || contextMode === 'database_and_schema';
  const showSchemaSelect = contextMode === 'schema_only' || contextMode === 'database_and_schema';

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
        <Space wrap size={6}>
          <Select
            size="small"
            showSearch
            optionFilterProp="label"
            popupMatchSelectWidth={false}
            style={{ width: 195 }}
            placeholder="选择连接"
            value={targetAsset?.id}
            onChange={(nextId) => {
              setSelectedAssetId(nextId);
              const nextAsset = sqlAssets.find((a) => a.id === nextId);
              setSelectedDatabase(nextAsset?.dbName || '');
              setSelectedSchema('');
              setSelectedTableName('');
            }}
            options={sqlAssets.map((a) => ({ value: a.id, label: `${a.assetName} (${a.driverKey})` }))}
          />
          {showDbSelect && (
            <Select
              size="small"
              showSearch
              optionFilterProp="label"
              popupMatchSelectWidth={false}
              style={{ width: 150 }}
              loading={loadingScope}
              placeholder="选择数据库"
              value={selectedDatabase || undefined}
              onChange={(dbVal) => {
                setSelectedDatabase(dbVal);
                setSelectedTableName('');
              }}
              options={databases.map((d) => ({ value: d, label: d }))}
            />
          )}
          {showSchemaSelect && (
            <Select
              size="small"
              showSearch
              optionFilterProp="label"
              popupMatchSelectWidth={false}
              style={{ width: 150 }}
              loading={loadingScope}
              placeholder="选择 Schema"
              value={selectedSchema || undefined}
              onChange={(schVal) => {
                setSelectedSchema(schVal);
                setSelectedTableName('');
              }}
              options={schemas.map((s) => ({ value: s, label: s }))}
            />
          )}
          <Select
            size="small"
            showSearch
            optionFilterProp="label"
            popupMatchSelectWidth={false}
            style={{ width: 185 }}
            loading={loadingScope || loadingDetail}
            placeholder="搜索并选择数据表"
            value={selectedTableName || undefined}
            onChange={(tblVal) => setSelectedTableName(tblVal)}
            options={tableOptions.map((t) => ({
              value: t.table,
              label: t.table
            }))}
          />
          <Tooltip title="强制刷新库表列表与当前实时表结构（不使用缓存）">
            <Button
              size="small"
              icon={<ReloadOutlined spin={loadingScope || loadingDetail} />}
              onClick={() => setRefreshNonce((n) => n + 1)}
            >
              刷新表结构
            </Button>
          </Tooltip>
          <Select
            size="small"
            style={{ width: 105 }}
            value={rowCount}
            onChange={setRowCount}
            options={[10, 50, 100, 200, 500].map((n) => ({ value: n, label: `生成 ${n} 行` }))}
          />
          <Tooltip title="遇到主键或唯一索引冲突时的处理策略">
            <Select
              size="small"
              popupMatchSelectWidth={false}
              style={{ width: 175 }}
              value={conflictStrategy}
              onChange={setConflictStrategy}
              options={CONFLICT_STRATEGY_OPTIONS}
            />
          </Tooltip>
          <Button
            size="small"
            icon={<ExperimentOutlined />}
            disabled={!activeTable || loadingDetail || inserting}
            onClick={() => void handleGenerate()}
          >
            生成预览与 SQL
          </Button>
          <Tooltip
            title={
              canDirectWrite
                ? '直接向目标表批量插入测试数据（遇到唯一冲突按所选策略自动处理并继续）'
                : directWriteBlockedReason
            }
          >
            <Button
              size="small"
              type="primary"
              icon={<PlayCircleOutlined />}
              loading={inserting}
              disabled={!activeTable || loadingDetail || !canDirectWrite}
              onClick={handleDirectInsert}
            >
              直接写入目标表
            </Button>
          </Tooltip>
          {inserting && (
            <Button
              size="small"
              danger
              icon={<StopOutlined />}
              onClick={() => {
                insertAbortRef.current = true;
              }}
            >
              停止
            </Button>
          )}
        </Space>

        <Space size={6}>
          <Button
            size="small"
            icon={<CodeOutlined />}
            disabled={!generatedSql}
            onClick={() => onOpenInQuery(generatedSql, `测试数据 (${activeTable?.table || ''})`, targetAsset?.id)}
          >
            在查询页打开 SQL
          </Button>
          <Button size="small" icon={<DownloadOutlined />} disabled={!generatedSql} onClick={handleDownloadSql}>
            下载 SQL
          </Button>
          <Button
            size="small"
            icon={<SendOutlined />}
            disabled={!generatedSql}
            onClick={() =>
              openTicketModal({
                sql: generatedSql,
                assetId: targetAsset?.id,
                database: activeDb,
                schema: activeTable?.schema || selectedSchema || undefined,
                kind: 'dml_change',
                title: `批量写入测试数据: ${activeTable?.table || ''}`
              })
            }
          >
            转工单审批
          </Button>
        </Space>
      </div>

      {pkOffsetHint && (
        <div
          style={{
            padding: '4px 12px',
            background: c.bgSubtle,
            borderBottom: `1px solid ${c.borderSubtle}`,
            fontSize: 12,
            color: c.textSecondary,
            flexShrink: 0
          }}
        >
          {pkOffsetHint}
        </div>
      )}

      {insertSummary && (inserting || insertSummary.finished) && (
        <div
          style={{
            padding: '6px 12px',
            background: c.bgSubtle,
            borderBottom: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            flexDirection: 'column',
            gap: 4,
            flexShrink: 0
          }}
        >
          <div style={{ display: 'flex', alignItems: 'center', gap: 12 }}>
            <Typography.Text strong style={{ fontSize: 12, flexShrink: 0 }}>
              {inserting ? '正在直接写入目标表' : insertSummary.aborted ? '写入已停止' : '直接写入完成'}
            </Typography.Text>
            <div style={{ flex: 1, minWidth: 160 }}>
              <Progress
                percent={insertSummary.total > 0 ? Math.round((insertSummary.done / insertSummary.total) * 100) : 0}
                size="small"
                status={
                  inserting
                    ? 'active'
                    : insertSummary.skipped > 0
                    ? 'normal'
                    : 'success'
                }
              />
            </div>
            <Typography.Text type="secondary" style={{ fontSize: 12, flexShrink: 0 }}>
              已处理 {insertSummary.done} / {insertSummary.total} 行 · 成功 {insertSummary.inserted} 行
              {insertSummary.retried > 0 ? ` · 冲突重试成功 ${insertSummary.retried} 行` : ''}
              {insertSummary.skipped > 0 ? ` · 冲突跳过 ${insertSummary.skipped} 行` : ''}
            </Typography.Text>
          </div>
          {insertSummary.finished && insertSummary.conflictSamples.length > 0 && (
            <Alert
              type="warning"
              showIcon
              message={`检测到 ${insertSummary.skipped} 条记录因唯一约束无法重试成功而跳过（其余有效记录已写入）：${insertSummary.conflictSamples[0]}`}
              style={{ padding: '4px 10px', fontSize: 12 }}
            />
          )}
        </div>
      )}

      {loadingDetail ? (
        <div style={{ flex: 1, display: 'flex', alignItems: 'center', justifyContent: 'center', flexDirection: 'column', gap: 8 }}>
          <Spin />
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            正在获取实时表定义...
          </Typography.Text>
        </div>
      ) : !activeTable ? (
        <div style={{ flex: 1, display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
          <Empty description="请依次选择 连接 / 库 / Schema / 表 以实时加载字段规则" />
        </div>
      ) : (
        <Tabs
          className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
          size="small"
          style={{ flex: 1, minHeight: 0 }}
          items={[
            {
              key: 'rules',
              label: `字段生成规则 (${configs.length})`,
              children: (
                <Table
                  size="small"
                  rowKey="column"
                  pagination={false}
                  dataSource={configs}
                  columns={[
                    {
                      title: '字段',
                      dataIndex: 'column',
                      width: 190,
                      render: (v: string, rec: ColumnGenConfig) => (
                        <Space size={4}>
                          <span className="qs-mono">{v}</span>
                          {rec.primaryKey && (
                            <Tag style={{ margin: 0, fontSize: 10, lineHeight: '14px', padding: '0 4px' }}>PK</Tag>
                          )}
                        </Space>
                      )
                    },
                    { title: '类型', dataIndex: 'dataType', width: 130, render: (v: string) => <Tag>{v}</Tag> },
                    {
                      title: '生成策略',
                      dataIndex: 'rule',
                      width: 220,
                      render: (val: GenRuleKind, _, idx) => (
                        <Select
                          size="small"
                          style={{ width: '100%' }}
                          value={val}
                          onChange={(nextRule) =>
                            setConfigs((prev) => prev.map((r, i) => (i === idx ? { ...r, rule: nextRule } : r)))
                          }
                          options={RULE_OPTIONS}
                        />
                      )
                    },
                    {
                      title: '参数 (范围 / 枚举 / 起始值)',
                      dataIndex: 'param',
                      render: (val: string, _, idx) => (
                        <Input
                          size="small"
                          value={val}
                          onChange={(e) =>
                            setConfigs((prev) => prev.map((r, i) => (i === idx ? { ...r, param: e.target.value } : r)))
                          }
                        />
                      )
                    },
                    {
                      title: 'NULL %',
                      dataIndex: 'nullPct',
                      width: 100,
                      render: (val: number, _, idx) => (
                        <InputNumber
                          size="small"
                          min={0}
                          max={100}
                          value={val}
                          onChange={(n) =>
                            setConfigs((prev) => prev.map((r, i) => (i === idx ? { ...r, nullPct: Number(n || 0) } : r)))
                          }
                        />
                      )
                    }
                  ]}
                />
              )
            },
            {
              key: 'preview',
              label: `预览结果 (${previewRows.length})`,
              children:
                previewRows.length === 0 ? (
                  <Empty description="点击「生成预览与 SQL」查看生成样例，或直接点击「直接写入目标表」" />
                ) : (
                  <Table
                    size="small"
                    rowKey="__key"
                    scroll={{ x: 'max-content' }}
                    pagination={{ pageSize: 20, size: 'small' }}
                    dataSource={previewRows}
                    columns={configs.map((cf) => ({
                      title: cf.column,
                      dataIndex: cf.column,
                      render: (val: unknown) =>
                        val === null ? (
                          <Tag style={{ margin: 0, fontSize: 10 }}>NULL</Tag>
                        ) : (
                          <span className="qs-mono">{String(val)}</span>
                        )
                    }))}
                  />
                )
            },
            {
              key: 'sql',
              label: 'INSERT SQL 预览',
              children: (
                <div style={{ height: '100%', minHeight: 320 }}>
                  <CodeMirrorEditor
                    value={generatedSql || '-- 点击「生成预览与 SQL」生成脚本'}
                    onChange={setGeneratedSql}
                    dialect={targetAsset?.driverKey || 'postgres'}
                    height="100%"
                  />
                </div>
              )
            }
          ]}
        />
      )}
      </div>
    </ProdWatermarkGuard>
  );
};
