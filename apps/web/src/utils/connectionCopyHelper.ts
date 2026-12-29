export interface CopyableAssetInfo {
  driverKey: string;
  host?: string;
  port?: number;
  username?: string;
  dbName?: string;
  schema?: string;
}

const DEFAULT_PORTS: Record<string, number> = {
  postgresql: 5432,
  mysql: 3306,
  mariadb: 3306,
  tidb: 4000,
  doris: 9030,
  starrocks: 9030,
  oracle: 1521,
  sqlserver: 1433,
  mssql: 1433,
  clickhouse: 8123,
  mongodb: 27017,
  redis: 6379,
  elasticsearch: 9200,
  dameng: 5236,
  kingbase: 54321,
  opengauss: 5432,
  gaussdb: 8000
};

function resolveScheme(driverKey: string): string {
  const k = driverKey.toLowerCase();
  if (k.includes('postgres') || k.includes('opengauss') || k.includes('gauss')) return 'postgresql';
  if (k.includes('mysql') || k.includes('maria') || k.includes('tidb') || k.includes('doris') || k.includes('starrocks')) return 'mysql';
  if (k.includes('oracle')) return 'oracle';
  if (k.includes('sqlserver') || k.includes('mssql')) return 'sqlserver';
  if (k.includes('mongo')) return 'mongodb';
  if (k.includes('redis')) return 'redis';
  if (k.includes('elastic')) return 'http';
  if (k.includes('clickhouse')) return 'clickhouse';
  if (k.includes('sqlite')) return 'sqlite';
  return k || 'db';
}

function resolveJdbcPrefix(driverKey: string): string {
  const k = driverKey.toLowerCase();
  if (k.includes('postgres')) return 'jdbc:postgresql://';
  if (k.includes('mysql') || k.includes('tidb') || k.includes('doris') || k.includes('starrocks')) return 'jdbc:mysql://';
  if (k.includes('maria')) return 'jdbc:mariadb://';
  if (k.includes('oracle')) return 'jdbc:oracle:thin:@//';
  if (k.includes('sqlserver') || k.includes('mssql')) return 'jdbc:sqlserver://';
  if (k.includes('clickhouse')) return 'jdbc:clickhouse://';
  if (k.includes('dameng')) return 'jdbc:dm://';
  if (k.includes('kingbase')) return 'jdbc:kingbase8://';
  return `jdbc:${k}://`;
}

export function buildHostPort(asset: CopyableAssetInfo): string {
  const host = (asset.host || '127.0.0.1').trim();
  const port = asset.port && asset.port > 0 ? asset.port : DEFAULT_PORTS[asset.driverKey.toLowerCase()] || 0;
  return port > 0 ? `${host}:${port}` : host;
}

// Always passwordless in Web RBAC Workbench — never includes plaintext credentials.
export function buildPasswordlessConnectionUrl(asset: CopyableAssetInfo, scope?: { database?: string; schema?: string }): string {
  const scheme = resolveScheme(asset.driverKey);
  const hostPort = buildHostPort(asset);
  const db = (scope?.database || asset.dbName || '').trim();
  const user = asset.username ? `${encodeURIComponent(asset.username)}@` : '';
  const path = db ? `/${encodeURIComponent(db)}` : '';
  const schemaParam = scope?.schema ? `?currentSchema=${encodeURIComponent(scope.schema)}` : '';
  return `${scheme}://${user}${hostPort}${path}${schemaParam}`;
}

export function buildPasswordlessJdbcUrl(asset: CopyableAssetInfo, scope?: { database?: string; schema?: string }): string {
  const prefix = resolveJdbcPrefix(asset.driverKey);
  const hostPort = buildHostPort(asset);
  const db = (scope?.database || asset.dbName || '').trim();
  if (prefix.includes('sqlserver')) {
    return `${prefix}${hostPort}${db ? `;databaseName=${db}` : ''}`;
  }
  const path = db ? `/${db}` : '';
  const schemaParam = scope?.schema ? `?currentSchema=${encodeURIComponent(scope.schema)}` : '';
  return `${prefix}${hostPort}${path}${schemaParam}`;
}
