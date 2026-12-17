import type { WorkspaceTabKind } from '../components/workbench/workbenchTypes';
import type { AssetItem } from '../types/api';

export type EngineFamily =
  | 'sql'
  | 'mongo'
  | 'redis'
  | 'search'
  | 'mq'
  | 'config'
  | 'graph'
  | 'timeseries'
  | 'ssh';

export interface EngineProfile {
  family: EngineFamily;
  displayGroup: string;
  newTabLabel: string;
  shortActionLabel: string;
  defaultTabKind: WorkspaceTabKind;
  supportsSqlTools: boolean;
  supportsSchemaWarm: boolean;
}

const PROFILES: Record<EngineFamily, EngineProfile> = {
  sql: {
    family: 'sql',
    displayGroup: '关系型 / 数仓 SQL',
    newTabLabel: '新建 SQL 查询',
    shortActionLabel: '新建查询',
    defaultTabKind: 'query',
    supportsSqlTools: true,
    supportsSchemaWarm: true
  },
  mongo: {
    family: 'mongo',
    displayGroup: '文档数据库 (MongoDB)',
    newTabLabel: '打开 MongoDB 工作台',
    shortActionLabel: 'Mongo 工作台',
    defaultTabKind: 'mongo_workbench',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  },
  redis: {
    family: 'redis',
    displayGroup: '键值缓存 (Redis)',
    newTabLabel: '打开 Redis 浏览器',
    shortActionLabel: 'Redis 浏览',
    defaultTabKind: 'redis_browser',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  },
  search: {
    family: 'search',
    displayGroup: '全文检索引擎 (ES/OpenSearch)',
    newTabLabel: '打开 ES 检索控制台',
    shortActionLabel: 'ES 检索台',
    defaultTabKind: 'es_workbench',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  },
  mq: {
    family: 'mq',
    displayGroup: '消息队列 (MQ)',
    newTabLabel: '打开消息队列控制台',
    shortActionLabel: 'MQ 控制台',
    defaultTabKind: 'mq_workbench',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  },
  config: {
    family: 'config',
    displayGroup: '注册与配置中心',
    newTabLabel: '打开配置与注册中心',
    shortActionLabel: '配置中心',
    defaultTabKind: 'config_workbench',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  },
  graph: {
    family: 'graph',
    displayGroup: '图数据库',
    newTabLabel: '打开图数据库工作台',
    shortActionLabel: '图工作台',
    defaultTabKind: 'graph_workbench',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  },
  timeseries: {
    family: 'timeseries',
    displayGroup: '时序数据库',
    newTabLabel: '打开时序监控台',
    shortActionLabel: '时序面板',
    defaultTabKind: 'timeseries_workbench',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  },
  ssh: {
    family: 'ssh',
    displayGroup: 'SSH 主机运维',
    newTabLabel: '打开 SSH 终端',
    shortActionLabel: 'SSH 终端',
    defaultTabKind: 'ssh_ops',
    supportsSqlTools: false,
    supportsSchemaWarm: false
  }
};

export function resolveEngineFamily(driverKey?: string, assetKind?: string): EngineFamily {
  if (assetKind === 'ssh') return 'ssh';
  const k = (driverKey || '').toLowerCase().trim();
  if (!k) return 'sql';
  if (k === 'ssh' || k.includes('ssh')) return 'ssh';
  if (k.includes('mongo') || k.includes('documentdb')) return 'mongo';
  if (k.includes('redis') || k.includes('valkey') || k.includes('keydb') || k.includes('dragonfly')) return 'redis';
  if (k.includes('elastic') || k.includes('opensearch')) return 'search';
  if (
    k.includes('kafka') ||
    k.includes('rabbitmq') ||
    k.includes('rocketmq') ||
    k.includes('pulsar') ||
    k.includes('nats') ||
    k.includes('activemq') ||
    k.includes('servicebus') ||
    k.includes('mqtt')
  ) {
    return 'mq';
  }
  if (
    k.includes('nacos') ||
    k.includes('consul') ||
    k.includes('etcd') ||
    k.includes('zookeeper') ||
    k === 'zk'
  ) {
    return 'config';
  }
  if (k.includes('neo4j') || k.includes('nebula')) return 'graph';
  if (k.includes('influx') || k.includes('tdengine') || k.includes('prometheus')) return 'timeseries';
  return 'sql';
}

export function resolveEngineProfile(asset?: Pick<AssetItem, 'driverKey' | 'assetKind'> | null): EngineProfile {
  const family = resolveEngineFamily(asset?.driverKey, asset?.assetKind);
  return PROFILES[family];
}

function matchesScopeDb(database: string | undefined, pattern: string): boolean {
  const pat = pattern.trim().toLowerCase();
  if (!pat || pat === '*') return true;
  const db = (database || '').trim().toLowerCase();
  if (!db) return true;
  if (!pat.includes('*')) return db === pat;
  const escaped = pat.replace(/[.+?^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*');
  return new RegExp(`^${escaped}$`).test(db);
}

/**
 * Reports whether the current user is allowed to execute direct mutations against
 * a non-prod, non-readOnly asset in the given database scope.
 * Production assets and read-only assets always require change-ticket approval.
 */
export function canWriteAssetDirectly(
  asset: AssetItem | null | undefined,
  hasWriteDirectCap: boolean,
  database?: string
): boolean {
  if (!asset) return false;
  if (asset.envTier === 'prod' || asset.readOnly) {
    return false;
  }
  const now = Date.now();
  const activeScopes = (asset.grantedScopes || []).filter(
    (sc) => !sc.expireMs || sc.expireMs > now
  );
  if (activeScopes.length === 0) {
    return hasWriteDirectCap;
  }
  return activeScopes.some(
    (sc) =>
      matchesScopeDb(database, sc.databaseName || '*') &&
      (sc.accessMode === 'write' || sc.accessMode === 'ddl')
  );
}

/**
 * Reports whether the current user is allowed to execute direct DDL changes against
 * an asset. For non-admin users, direct DDL grants are restricted strictly to dev assets.
 */
export function canDdlAssetDirectly(
  asset: AssetItem | null | undefined,
  hasWriteDirectCap: boolean,
  canManageAllAssets: boolean,
  database?: string
): boolean {
  if (!asset || asset.readOnly || asset.envTier === 'prod') {
    return false;
  }
  if (canManageAllAssets) {
    return true;
  }
  if (asset.envTier !== 'dev') {
    return false;
  }
  const now = Date.now();
  const activeScopes = (asset.grantedScopes || []).filter(
    (sc) => !sc.expireMs || sc.expireMs > now
  );
  if (activeScopes.length === 0) {
    return hasWriteDirectCap;
  }
  return activeScopes.some(
    (sc) => matchesScopeDb(database, sc.databaseName || '*') && sc.accessMode === 'ddl'
  );
}

export type EngineContextSelectorMode =
  | 'database_only'
  | 'schema_only'
  | 'database_and_schema'
  | 'none';

/**
 * Classifies how a database engine exposes Database vs Schema hierarchy:
 * - schema_only: Oracle / Dameng / Yashan / OceanBase-Oracle
 * - database_and_schema: PostgreSQL family / SQL Server / DB2 / Snowflake / Redshift / DuckDB
 * - none: single-file SQLite / Access
 * - database_only: MySQL family / ClickHouse / Doris / StarRocks / MongoDB / Redis / TSDB / etc.
 */
export function resolveContextSelectorMode(driverKey?: string): EngineContextSelectorMode {
  const d = (driverKey || '').trim().toLowerCase();
  if (!d) return 'database_only';

  if (d === 'sqlite' || d === 'access') {
    return 'none';
  }

  // Oracle family (database = service/SID configured at connection level, objects live under Schemas)
  if (
    !(d.includes('mysql') || d === 'obmysql') &&
    (d.includes('oracle') ||
      d.includes('dameng') ||
      d === 'dm' ||
      d === 'dm8' ||
      d.includes('yashan') ||
      d.includes('firebird'))
  ) {
    return 'schema_only';
  }

  // Two-level Database -> Schema engines
  if (
    d.includes('postgres') ||
    d === 'pg' ||
    d.includes('highgo') ||
    d.includes('vastbase') ||
    d.includes('kingbase') ||
    d.includes('opengauss') ||
    d.includes('gauss') ||
    d.includes('ivorysql') ||
    d.includes('sqlserver') ||
    d.includes('mssql') ||
    d.includes('db2') ||
    d.includes('snowflake') ||
    d.includes('redshift') ||
    d.includes('hologres') ||
    d.includes('spanner_postgres') ||
    d.includes('duckdb') ||
    d.includes('greenplum') ||
    d.includes('vertica')
  ) {
    return 'database_and_schema';
  }

  return 'database_only';
}

export function pickPreferredSchema(
  schemas: string[],
  driverKey?: string,
  username?: string,
  currentSchema?: string
): string | undefined {
  if (schemas.length === 0) return currentSchema || undefined;
  const trimmedCurrent = (currentSchema || '').trim();
  if (trimmedCurrent) {
    const exact = schemas.find((s) => s === trimmedCurrent);
    if (exact) return exact;
    const ci = schemas.find((s) => s.toLowerCase() === trimmedCurrent.toLowerCase());
    if (ci) return ci;
  }

  const d = (driverKey || '').trim().toLowerCase();
  if (d.includes('mssql') || d.includes('sqlserver')) {
    const dbo = schemas.find((s) => s.toLowerCase() === 'dbo');
    if (dbo) return dbo;
  }
  if (d.includes('oracle') || d.includes('dameng') || d === 'dm' || d === 'dm8' || d.includes('yashan')) {
    const userUpper = (username || '').trim().toUpperCase();
    if (userUpper) {
      const own = schemas.find((s) => s.toUpperCase() === userUpper);
      if (own) return own;
    }
  }
  const pub = schemas.find((s) => s.toLowerCase() === 'public');
  if (pub) return pub;
  return schemas[0];
}
