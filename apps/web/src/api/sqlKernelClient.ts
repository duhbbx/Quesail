import { getAccessToken } from './client';

export interface SqlKernelCatalogColumn {
  name: string;
  type?: string;
  nullable?: boolean;
}

export interface SqlKernelCatalogTable {
  database?: string;
  schema?: string;
  name: string;
  columns?: SqlKernelCatalogColumn[];
  rows?: number;
}

export interface SqlKernelCatalog {
  tables: SqlKernelCatalogTable[];
}

export interface SqlKernelTextEdit {
  begin: number;
  end: number;
  replacement: string;
}

export interface SqlKernelQuickFix {
  id: string;
  title: string;
  isPreferred: boolean;
  edits: SqlKernelTextEdit[];
}

export interface SqlKernelRange {
  begin: number;
  end: number;
}

export interface SqlKernelDiagnostic {
  code?: number;
  ruleId?: string;
  severity: 'error' | 'warning' | 'info' | 'hint' | string;
  message: string;
  line: number;
  column: number;
  endLine: number;
  endColumn: number;
  range?: SqlKernelRange;
  quickFixes?: SqlKernelQuickFix[];
}

export interface SqlKernelStatusResponse {
  available: boolean;
  abiVersion: number;
  libPath?: string;
}

export interface SqlKernelParseCstRequest {
  dialect: string;
  sql: string;
  catalog?: SqlKernelCatalog;
  maxDepth?: number;
  maxNodes?: number;
  includeTrivia?: boolean;
  includeTokens?: boolean;
}

export interface SqlKernelParseCstResponse {
  ok: boolean;
  abiVersion: number;
  dialect: string;
  syntaxValid: boolean;
  diagnostics: SqlKernelDiagnostic[];
  cst?: unknown;
  tokens?: Array<{ begin: number; end: number; value: string }>;
  error?: string;
}

export interface SqlKernelLintRequest {
  dialect: string;
  sql: string;
  envTier?: 'prod' | 'test' | 'dev';
  catalog?: SqlKernelCatalog;
  lintConfig?: Record<string, unknown> | string;
  lintConfigYaml?: string;
  customRules?: Array<Record<string, unknown>>;
  custom_rules?: string;
  rulePack?: string;
  disabledRules?: string[];
  includeCompilerDiagnostics?: boolean;
}

export interface SqlKernelLintResponse {
  engine?: 'quesail_sql_c' | 'go_fallback' | string;
  ok: boolean;
  abiVersion?: number;
  dialect: string;
  diagnostics: SqlKernelDiagnostic[];
  errorCount: number;
  warningCount: number;
  infoCount: number;
  hintCount: number;
  blocked: boolean;
  error?: string;
}

export interface SqlKernelFormatRequest {
  dialect: string;
  sql: string;
  preset?: string;
  style?: string;
  blankLinesBetweenStatements?: number;
  routineMaxEmptyLines?: number;
  indentWidth?: number;
  keywordCase?: string;
  commaPosition?: string;
  cursor?: number;
  range?: SqlKernelRange;
}

export interface SqlKernelFormatResponse {
  ok: boolean;
  abiVersion: number;
  dialect: string;
  sql: string;
  diagnostics: SqlKernelDiagnostic[];
  error?: string;
}

export interface SqlKernelCompleteRequest {
  dialect: string;
  sql: string;
  offset?: number;
  line?: number;
  column?: number;
  catalog?: SqlKernelCatalog;
  limit?: number;
}

export interface SqlKernelCompletionItem {
  label: string;
  kind: string;
  detail: string;
  insertText: string;
  priority: number;
}

export interface SqlKernelCompleteResponse {
  ok: boolean;
  abiVersion: number;
  dialect: string;
  offset: number;
  parsedScope: boolean;
  items: SqlKernelCompletionItem[];
  error?: string;
}

export interface SqlKernelConvertRequest {
  sourceDialect: string;
  targetDialect: string;
  sql: string;
  mode?: 'strict' | 'portable' | 'best_effort';
  portable?: boolean;
  enableCanonicalFunctionMatrix?: boolean;
  topological?: boolean;
  catalog?: SqlKernelCatalog;
  allowDdlTransactionChange?: boolean;
}

export interface SqlKernelFidelityEntry {
  level: string;
  statement: number;
  category: string;
  sourceConstruct: string;
  targetConstruct?: string;
  detail: string;
}

export interface SqlKernelManualReviewItem {
  statement: number;
  category: string;
  sourceConstruct: string;
  detail: string;
}

export interface SqlKernelObjectOrderItem {
  stage: string;
  objectName: string;
  deferredForeignKey?: boolean;
}

export interface SqlKernelFidelityReport {
  overall: string;
  summary: string;
  exactCount: number;
  equivalentCount: number;
  approximateCount: number;
  manualReviewCount: number;
  unsupportedCount: number;
  entries: SqlKernelFidelityEntry[];
}

export interface SqlKernelConvertResponse {
  engine?: string;
  ok: boolean;
  abiVersion: number;
  sourceDialect: string;
  targetDialect: string;
  sql: string;
  portable?: boolean;
  fidelityGrade?: 'A' | 'B' | 'C' | 'D' | string;
  fidelity?: SqlKernelFidelityReport;
  semanticRisks?: SqlKernelFidelityEntry[];
  manualReviewItems?: SqlKernelManualReviewItem[];
  usedIrPipeline?: boolean;
  objectOrder?: SqlKernelObjectOrderItem[];
  equivalentStatements?: number;
  degradedStatements?: number;
  manualStatements?: number;
  targetValidated?: boolean;
  notes?: string[];
  diagnostics: SqlKernelDiagnostic[];
  error?: string;
}

export interface SqlKernelOptimizeRequest {
  dialect: string;
  sql: string;
  catalog?: SqlKernelCatalog;
  explainText?: string;
}

export interface SqlKernelPlanNode {
  id: number;
  operator: string;
  object: string;
  rows: number;
  cost: number;
  calibrated: boolean;
}

export interface SqlKernelOptimizeResponse {
  ok: boolean;
  abiVersion: number;
  dialect: string;
  cost: number;
  calibratedNodes: number;
  planSql: string;
  bestPlan?: SqlKernelPlanNode[];
  advice?: Array<{ title: string; detail: string }>;
  diagnostics: SqlKernelDiagnostic[];
  error?: string;
}

export interface SqlKernelExplainFeedbackRequest {
  dialect: string;
  sql?: string;
  explainText: string;
  catalog?: SqlKernelCatalog;
}

export interface SqlKernelExplainDrift {
  node?: string;
  object: string;
  kind: string;
  severity: 'info' | 'warning' | 'critical' | string;
  estimatedRows?: number;
  actualRows?: number;
  ratio?: number;
  localDetail?: string;
  liveDetail?: string;
  recommendation?: string;
}

export interface SqlKernelExplainFeedbackResponse {
  engine?: string;
  ok: boolean;
  abiVersion: number;
  dialect: string;
  parsed: boolean;
  analyzeData: boolean;
  hasActualStats: boolean;
  joinFeedbackCount: number;
  beforeCost?: number;
  afterCost?: number;
  beforeTotalCost?: number;
  afterTotalCost?: number;
  calibratedNodes: number;
  compatible?: boolean;
  summary?: string;
  findings?: Array<{
    object: string;
    localDetail: string;
    liveDetail: string;
    recommendation: string;
  }>;
  drifts?: SqlKernelExplainDrift[];
  beforePlan?: SqlKernelPlanNode[];
  afterPlan?: SqlKernelPlanNode[];
  suggestions?: string[];
  calibratedTables?: Array<{
    tableName: string;
    observedOutputRows: number;
    estimatedRows: number;
    selectivityScale: number;
    indexUsed: string;
  }>;
  explainText?: string;
  error?: string;
}

export interface SqlKernelExplainCalibrateRequest {
  dialect: string;
  sql?: string;
  explainText?: string;
  assetId?: string;
  database?: string;
  schema?: string;
  analyze?: boolean;
  catalog?: SqlKernelCatalog;
}

export interface TeamRulePack {
  id: string;
  name: string;
  format: 'json' | 'yaml';
  content: string;
  enabled: boolean;
  updatedAt?: string;
  updatedBy?: string;
}

export interface SqlKernelRulePacksResponse {
  packs: TeamRulePack[];
  available: boolean;
}

export interface SqlKernelValidatedRuleSummary {
  id: string;
  code: string;
  title: string;
  matchKind: string;
  severity: string;
  enabled: boolean;
  dialects?: string[];
}

export interface SqlKernelValidateRulePackResponse {
  engine?: string;
  ok: boolean;
  abiVersion?: number;
  valid: boolean;
  error?: string;
  ruleCount: number;
  disabledCount?: number;
  severityOverrideCount?: number;
  rules: SqlKernelValidatedRuleSummary[];
}

export interface SqlKernelRefactorRequest {
  dialect: string;
  sql: string;
  action?: 'discover' | 'plan';
  kind?: string;
  uri?: string;
  schemaName?: string;
  objectName?: string;
  columnName?: string;
  newName?: string;
  selection?: SqlKernelRange;
  catalog?: SqlKernelCatalog;
}

export interface SqlKernelRefactorPlan {
  id: string;
  kind: string;
  title: string;
  applicable: boolean;
  safeToApply: boolean;
  conflicts: Array<{
    severity: string;
    code: string;
    message: string;
    begin: number;
    end: number;
    uri?: string;
  }>;
  fileEdits: Array<{
    uri: string;
    previewBefore: string;
    previewAfter: string;
    edits: SqlKernelTextEdit[];
  }>;
  ddlStatements?: string[];
}

export interface SqlKernelRefactorResponse {
  engine?: string;
  ok: boolean;
  abiVersion?: number;
  dialect: string;
  action?: string;
  plans: SqlKernelRefactorPlan[];
  error?: string;
}

const DIALECT_ALIASES: Record<string, string> = {
  // Core relational
  mysql: 'mysql',
  'custom-mysql': 'mysql',
  mariadb: 'mariadb',
  'mariadb-oracle': 'mariadb-oracle',
  'mariadb-oracle-mode': 'mariadb-oracle',
  postgresql: 'postgresql',
  postgres: 'postgresql',
  pg: 'postgresql',
  'custom-postgres': 'postgresql',
  oracle: 'oracle',
  sqlite: 'sqlite',
  sqlite3: 'sqlite',
  sqlserver: 'sqlserver',
  mssql: 'sqlserver',
  tsql: 'sqlserver',
  oceanbase: 'oceanbase',
  'oceanbase-mysql': 'oceanbase-mysql',
  'oceanbase-oracle': 'oceanbase-oracle',
  tidb: 'tidb',
  h2: 'h2',
  db2: 'db2',
  'db2-zos': 'db2-zos',
  db2zos: 'db2-zos',
  'db2-for-zos': 'db2-zos',
  db2i: 'db2i',
  'db2-for-i': 'db2i',
  ibmi: 'db2i',
  firebird: 'firebird',
  // Analytics & lakehouse
  trino: 'trino',
  presto: 'prestosql',
  prestosql: 'prestosql',
  athena: 'athena',
  sparksql: 'sparksql',
  spark: 'sparksql',
  hive: 'hive',
  'databricks-sql': 'databricks-sql',
  databricks: 'databricks-sql',
  googlesql: 'googlesql',
  bigquery: 'bigquery',
  spanner: 'spanner',
  'spanner-postgresql': 'spanner-postgresql',
  snowflake: 'snowflake',
  impala: 'impala',
  dremio: 'dremio',
  databend: 'databend',
  kylin: 'kylin',
  clickhouse: 'clickhouse',
  duckdb: 'duckdb',
  doris: 'doris',
  selectdb: 'selectdb',
  starrocks: 'starrocks',
  redshift: 'redshift',
  greenplum: 'greenplum',
  cloudberry: 'cloudberry',
  vertica: 'vertica',
  teradata: 'teradata',
  exasol: 'exasol',
  netezza: 'netezza',
  firebolt: 'firebolt',
  'firebolt-core': 'firebolt-core',
  yellowbrick: 'yellowbrick',
  'synapse-dedicated': 'synapse-dedicated',
  'fabric-warehouse': 'fabric-warehouse',
  // Enterprise & domestic compatibility profiles
  'sap-hana': 'sap-hana',
  hana: 'sap-hana',
  phoenix: 'phoenix',
  informix: 'informix',
  dameng: 'dameng',
  dm: 'dameng',
  dm8: 'dameng',
  opengauss: 'opengauss',
  gaussdb: 'gaussdb',
  kingbase: 'kingbase',
  uxdb: 'uxdb',
  yashandb: 'yashandb',
  xugudb: 'xugudb',
  goldendb: 'goldendb',
  tdsql: 'tdsql',
  opentenbase: 'opentenbase',
  polardbx: 'polardbx',
  'polardb-postgres': 'polardb-postgres',
  'polardb-mysql': 'polardb-mysql',
  greatsql: 'greatsql',
  singlestore: 'singlestore',
  hologres: 'hologres',
  gbase8a: 'gbase8a',
  gbase8s: 'gbase8s',
  gbase8c: 'gbase8c',
  sundb: 'sundb',
  oscar: 'oscar',
  vastbase: 'vastbase',
  highgo: 'highgo',
  'highgo-mysql': 'highgo-mysql',
  ivorysql: 'ivorysql',
  'edb-postgres-advanced': 'edb-postgres-advanced',
  epas: 'epas',
  // Distributed, embedded, time-series & NoSQL SQL
  cockroachdb: 'cockroachdb',
  cockroach: 'cockroachdb',
  yugabytedb: 'yugabytedb',
  yugabyte: 'yugabytedb',
  cratedb: 'cratedb',
  risingwave: 'risingwave',
  materialize: 'materialize',
  timescaledb: 'timescaledb',
  questdb: 'questdb',
  influxdb3: 'influxdb3',
  cnosdb: 'cnosdb',
  tdengine: 'tdengine',
  'iotdb-table': 'iotdb-table',
  'iotdb-tree': 'iotdb-tree',
  iotdb: 'iotdb',
  ignite2: 'ignite2',
  ignite3: 'ignite3',
  access: 'access',
  'ms-access': 'access',
  iris: 'iris',
  'intersystems-cache': 'intersystems-cache',
  cache: 'intersystems-cache',
  hsqldb: 'hsqldb',
  derby: 'derby',
  flink: 'flink',
  cassandra: 'cassandra',
  scylladb: 'scylladb',
  monetdb: 'monetdb',
  ydb: 'ydb',
  drill: 'drill',
  druid: 'druid',
  pinot: 'pinot',
  cubrid: 'cubrid',
  sqlanywhere: 'sqlanywhere',
  'sap-iq': 'sap-iq',
  'sybase-iq': 'sap-iq',
  'sap-ase': 'sap-ase',
  'sybase-ase': 'sap-ase',
  babelfish: 'babelfish',
  ksqldb: 'ksqldb',
  voltdb: 'voltdb',
  couchbase: 'couchbase',
  n1ql: 'n1ql',
  vitess: 'vitess',
  dolt: 'dolt',
  doltgres: 'doltgres',
  turso: 'turso',
  'cloudflare-d1': 'cloudflare-d1',
  rqlite: 'rqlite',
  kwdb: 'kwdb',
  manticoresearch: 'manticoresearch',
  inceptor: 'inceptor',
  argodb: 'argodb',
  alloydb: 'alloydb',
  'aurora-dsql': 'aurora-dsql',
  timesten: 'timesten'
};

export const SUPPORTED_SQL_DIALECTS: string[] = [
  'mysql', 'postgresql', 'oracle', 'sqlite', 'sqlserver', 'mariadb',
  'oceanbase', 'tidb', 'h2', 'db2', 'firebird', 'trino', 'sparksql',
  'googlesql', 'snowflake', 'impala', 'dremio', 'databend', 'kylin',
  'sap-hana', 'phoenix', 'informix', 'vertica', 'teradata', 'exasol',
  'questdb', 'influxdb3', 'cnosdb', 'tdengine', 'iotdb-table',
  'ignite2', 'ignite3', 'access', 'iris', 'intersystems-cache',
  'hsqldb', 'derby', 'iotdb-tree', 'flink', 'cassandra', 'monetdb',
  'ydb', 'drill', 'druid', 'pinot', 'cubrid', 'sqlanywhere', 'ksqldb',
  'netezza', 'voltdb', 'couchbase', 'dameng'
];

export function normalizeSqlDialect(driverKey?: string): string {
  const key = (driverKey || '').trim().toLowerCase();
  if (!key) return 'postgresql';
  if (DIALECT_ALIASES[key]) return DIALECT_ALIASES[key];
  const underscored = key.replace(/_/g, '-');
  if (DIALECT_ALIASES[underscored]) return DIALECT_ALIASES[underscored];
  return key;
}

const API_BASE = '/api/v1/sql';
const STATUS_TTL_MS = 60_000;

let cachedAvailable: boolean | null = null;
let cachedAtMs = 0;
let inFlightProbe: Promise<boolean> | null = null;

async function kernelFetch<T>(
  path: string,
  init: RequestInit = {}
): Promise<T> {
  const token = getAccessToken();
  const headers: Record<string, string> = {
    'Content-Type': 'application/json',
    ...((init.headers as Record<string, string>) || {})
  };
  if (token) {
    headers.Authorization = `Bearer ${token}`;
  }
  const res = await fetch(`${API_BASE}${path}`, {
    ...init,
    headers,
    credentials: 'include'
  });
  if (!res.ok) {
    let msg = `SQL kernel HTTP ${res.status}`;
    try {
      const data = (await res.json()) as { error?: string; message?: string };
      msg = data.message || data.error || msg;
    } catch {
      // Ignore JSON decode errors on non-JSON failure bodies
    }
    throw new Error(msg);
  }
  return (await res.json()) as T;
}

export function resetAvailabilityCache(): void {
  cachedAvailable = null;
  cachedAtMs = 0;
  inFlightProbe = null;
}

export const sqlKernelClient = {
  normalizeSqlDialect,
  resetAvailabilityCache,

  async status(signal?: AbortSignal): Promise<SqlKernelStatusResponse> {
    return kernelFetch<SqlKernelStatusResponse>('/kernel/status', {
      method: 'GET',
      signal
    });
  },

  async isAvailable(forceRefresh = false): Promise<boolean> {
    const now = Date.now();
    if (!forceRefresh && cachedAvailable !== null && now - cachedAtMs < STATUS_TTL_MS) {
      return cachedAvailable;
    }
    if (inFlightProbe) return inFlightProbe;
    inFlightProbe = (async () => {
      try {
        const res = await this.status();
        cachedAvailable = Boolean(res?.available);
      } catch {
        cachedAvailable = false;
      } finally {
        cachedAtMs = Date.now();
        inFlightProbe = null;
      }
      return Boolean(cachedAvailable);
    })();
    return inFlightProbe;
  },

  async parseCst(
    req: SqlKernelParseCstRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelParseCstResponse> {
    return kernelFetch<SqlKernelParseCstResponse>('/parse-cst', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  },

  async lint(
    req: SqlKernelLintRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelLintResponse> {
    return kernelFetch<SqlKernelLintResponse>('/lint', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  },

  async format(
    req: SqlKernelFormatRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelFormatResponse> {
    return kernelFetch<SqlKernelFormatResponse>('/format', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  },

  async complete(
    req: SqlKernelCompleteRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelCompleteResponse> {
    return kernelFetch<SqlKernelCompleteResponse>('/complete', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  },

  async convert(
    req: SqlKernelConvertRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelConvertResponse> {
    return kernelFetch<SqlKernelConvertResponse>('/convert', {
      method: 'POST',
      body: JSON.stringify({
        ...req,
        sourceDialect: normalizeSqlDialect(req.sourceDialect),
        targetDialect: normalizeSqlDialect(req.targetDialect)
      }),
      signal
    });
  },

  async optimize(
    req: SqlKernelOptimizeRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelOptimizeResponse> {
    return kernelFetch<SqlKernelOptimizeResponse>('/optimize', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  },

  async explainFeedback(
    req: SqlKernelExplainFeedbackRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelExplainFeedbackResponse> {
    return kernelFetch<SqlKernelExplainFeedbackResponse>('/explain-feedback', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  },

  async explainCalibrate(
    req: SqlKernelExplainCalibrateRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelExplainFeedbackResponse> {
    return kernelFetch<SqlKernelExplainFeedbackResponse>('/explain-calibrate', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  },

  async getRulePacks(signal?: AbortSignal): Promise<SqlKernelRulePacksResponse> {
    return kernelFetch<SqlKernelRulePacksResponse>('/lint/rule-packs', {
      method: 'GET',
      signal
    });
  },

  async saveRulePacks(
    packs: TeamRulePack[],
    signal?: AbortSignal
  ): Promise<{ ok: boolean; packs: TeamRulePack[] }> {
    return kernelFetch<{ ok: boolean; packs: TeamRulePack[] }>('/lint/rule-packs', {
      method: 'PUT',
      body: JSON.stringify({ packs }),
      signal
    });
  },

  async validateRulePack(
    rulePack: string,
    signal?: AbortSignal
  ): Promise<SqlKernelValidateRulePackResponse> {
    return kernelFetch<SqlKernelValidateRulePackResponse>('/lint/rule-packs/validate', {
      method: 'POST',
      body: JSON.stringify({ rulePack }),
      signal
    });
  },

  async refactor(
    req: SqlKernelRefactorRequest,
    signal?: AbortSignal
  ): Promise<SqlKernelRefactorResponse> {
    return kernelFetch<SqlKernelRefactorResponse>('/refactor', {
      method: 'POST',
      body: JSON.stringify({ ...req, dialect: normalizeSqlDialect(req.dialect) }),
      signal
    });
  }
};

export { sqlKernelApi, applyUtf8TextEdits } from './sqlKernelApi';
export type {
  SqlKernelStatus,
  SqlTextEdit,
  SqlQuickFix,
  CustomLintPackResponse,
  ExplainFeedbackFinding,
  ExplainFeedbackResponse,
  ObjectUsageItem,
  FindUsagesResponse,
  LocalAnalyticsTablePayload,
  LocalAnalyticsQueryResponse,
  RedisSlowlogItem,
} from './sqlKernelApi';
