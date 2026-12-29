// Types for P0/P1/P2 Desktop & Core capabilities synced to Web Workbench.

export interface ServerOutputLine {
  line: number;
  channel: string;
  text: string;
}

export interface SqlTextEdit {
  begin: number;
  end: number;
  replacement: string;
}

export interface SqlQuickFix {
  id: string;
  title: string;
  isPreferred?: boolean;
  edits: SqlTextEdit[];
}

export interface ExportDictionaryRequest {
  database?: string;
  schema?: string;
}

export interface ExportDictionaryResponse {
  html: string;
  scope: string;
  tableCount: number;
  serverVersion: string;
}

export interface FullTextSearchRequest {
  database?: string;
  schema?: string;
  tables?: string[];
  query: string;
  mode?: 'contains' | 'exact' | 'prefix' | 'regex';
  caseSensitive?: boolean;
  columnScope?: 'text' | 'all';
  maxMatchesPerTable?: number;
  maxTotalMatches?: number;
  maxColumnsPerTable?: number;
}

export interface FullTextMatch {
  schema: string;
  table: string;
  column: string;
  value: string;
  rowSummary: string;
  previewSql: string;
}

export interface FullTextSearchResponse {
  matches: FullTextMatch[];
  tablesScanned: number;
  tablesMatched: number;
  truncated: boolean;
  cancelled: boolean;
  warnings?: string[];
}

export interface RenameNamespaceRequest {
  kind: 'database' | 'schema';
  oldName: string;
  newName: string;
  strategy?: string;
  terminateSessions?: boolean;
  rewriteReferences?: boolean;
  stripDefiner?: boolean;
  migrateGrants?: boolean;
  confirmed?: boolean;
}

export interface RenameNamespacePlanResponse {
  strategy: string;
  canProceed: boolean;
  blockers?: string[];
  warnings?: string[];
  previewSqls?: string[];
  diffText?: string;
  affectedObjects?: Array<{ kind: string; name: string; action: string }>;
}

export interface RenameNamespaceExecuteResponse {
  succeeded: boolean;
  strategyUsed: string;
  summary: string;
  error?: string;
  logs?: string[];
}

export interface ColumnImpactRequest {
  database?: string;
  schema: string;
  table: string;
  column: string;
  repoPath?: string;
}

export interface ColumnImpactItem {
  source: string;
  kind: string;
  location: string;
  excerpt: string;
  confidence?: string;
}

export interface ColumnImpactResponse {
  schema: string;
  table: string;
  column: string;
  directCount: number;
  indirectCount?: number;
  summary: string;
  items?: ColumnImpactItem[];
}

export interface BatchObjectSqlRequest {
  database?: string;
  schema?: string;
  objectKind: string;
  action: 'truncate' | 'drop';
  names: string[];
}

export interface BatchObjectSqlResponse {
  combinedSql: string;
  statements: string[];
  count: number;
  warnings?: string[];
}

export interface ProfileResultRequest {
  columns: string[];
  columnTypes?: string[];
  rows: unknown[][];
  compareColumns?: string[];
  compareRows?: unknown[][];
}

export interface ProfileResultResponse {
  totalRows: number;
  columnCount: number;
  avgFillRatePercent: number;
  columns?: unknown[];
  markdown?: string;
  driftMarkdown?: string;
}

export interface EsClearIndexRequest {
  index: string;
  confirmed: boolean;
}

export interface ChangeExpiredPasswordRequest {
  oldPassword: string;
  newPassword: string;
  confirmPassword: string;
}

export interface ChangeExpiredPasswordResponse {
  supported: boolean;
  succeeded: boolean;
  error?: string;
  hint?: string;
}

export interface ConvertProceduralRequest {
  sourceDialect: string;
  targetDialect: string;
  sql: string;
}

export interface ConvertProceduralResponse {
  ok: boolean;
  convertedSql: string;
  diagnostics?: string[];
  warnings?: string[];
  error?: string;
}

export interface ScanPiiRequest {
  database?: string;
  schema?: string;
  sampleRowsPerTable?: number;
  maxTables?: number;
  scanPii?: boolean;
  scanSecrets?: boolean;
  customRegex?: string;
  customRuleLabel?: string;
}

export interface PiiFindingDTO {
  schema: string;
  table: string;
  column: string;
  findingKind: string;
  findingLabel: string;
  riskLevel: 'low' | 'medium' | 'high' | 'critical';
  riskLabel: string;
  matchedRows: number;
  sampledRows: number;
  hitRate: number;
  maskedSamples: string[];
  remediationSql: string;
}

export interface ScanPiiResponse {
  database: string;
  schema: string;
  tablesScanned: number;
  columnsScanned: number;
  rowsSampled: number;
  criticalCount: number;
  highCount: number;
  mediumCount: number;
  lowCount: number;
  findings: PiiFindingDTO[];
  batchMaskingSql: string;
  markdown: string;
  warnings?: string[];
  cancelled?: boolean;
  error?: string;
}

export interface ObjectStorageOpRequest {
  action: 'list_buckets' | 'list_objects' | 'preview_object' | 'delete';
  bucket?: string;
  prefix?: string;
  key?: string;
  maxKeys?: number;
}

export interface ObjectStorageEntryDTO {
  key: string;
  name: string;
  isPrefix: boolean;
  size: number;
  lastModified?: string;
  storageClass?: string;
  etag?: string;
}

export interface ObjectStorageOpResponse {
  bucket?: string;
  prefix?: string;
  key?: string;
  buckets?: Array<{ name: string; region?: string }>;
  entries?: ObjectStorageEntryDTO[];
  size?: number;
  preview?: string;
  duckdbSql?: string;
  truncated?: boolean;
  status: number;
}

export interface VectorOpRequest {
  action: 'templates' | 'command';
  collection?: string;
  topK?: number;
  command?: Record<string, unknown>;
  commandText?: string;
}

export interface VectorOpResponse {
  status: number;
  columns?: string[];
  rows?: unknown[][];
  rowCount?: number;
  templates?: Array<{ label: string; command: Record<string, unknown>; writes?: boolean }>;
  error?: string;
}

export interface SqlOverrideRequest {
  action: 'format' | 'diagnose' | 'complete' | 'symbol';
  database?: string;
  schema?: string;
  sql: string;
  cursor?: number;
  maxItems?: number;
  dialectOverride?: string;
  indentCaseBranches?: boolean;
  alignCaseWhen?: boolean;
  caseWhenIndent?: 'Indented' | 'SameColumn';
  caseThenStyle?: 'Auto' | 'SameLine' | 'NewLine' | 'NewLineIndented';
}

export interface CaseFormatOptions {
  indentCaseBranches?: boolean;
  alignCaseWhen?: boolean;
  caseWhenIndent?: 'Indented' | 'SameColumn';
  caseThenStyle?: 'Auto' | 'SameLine' | 'NewLine' | 'NewLineIndented';
}
