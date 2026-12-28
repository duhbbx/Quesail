export type EnvTier = 'dev' | 'test' | 'staging' | 'prod';
export type AssetKind = 'database' | 'ssh' | 'k8s' | 'object_storage' | 'rdp' | 'vnc';
export type TicketKind = 'ddl_change' | 'dml_change' | 'sql_change' | 'data_export' | 'perm_grant';
export type TicketState =
  | 'pending'
  | 'approved'
  | 'rejected'
  | 'executing'
  | 'succeeded'
  | 'failed'
  | 'rolled_back'
  | 'cancelled';
export type RiskLevel = 'low' | 'medium' | 'high';
export type SshActionMode = 'allow' | 'warn' | 'confirm' | 'block';

export interface HealthResponse {
  status: string;
  version?: string;
  dbDriver: 'sqlite' | 'mysql' | 'postgresql' | 'oracle' | string;
  sqliteSingleNodeWarning?: boolean;
  bootstrapRequired?: boolean;
  needsBootstrap?: boolean;
  workerStatus?: string;
}

export interface AuthUser {
  id: string;
  username: string;
  displayName: string;
  email?: string;
  authSource: 'local' | 'ldap' | 'oidc';
  isActive: boolean;
  mustResetPw?: boolean;
  isSuperAdmin?: boolean;
  roles: string[];
  rawCapabilities?: string[];
  permissions: RolePermissionMatrix;
}

export interface RolePermissionMatrix {
  menus: string[];
  assetScopes: Array<{
    projectId: string;
    assetPattern: string;
    dbPattern: string;
    tablePattern: string;
    expireMs?: number;
  }>;
  capabilities: {
    canQuery: boolean;
    canWriteDirect?: boolean;
    canExport: boolean;
    maxExportRows: number;
    canSubmitTicket: boolean;
    canApproveTicket?: boolean;
    canExecuteTicket: boolean;
    canUseSsh: boolean;
    canSftpRead: boolean;
    canSftpWrite: boolean;
    canServerOps: boolean;
    canKillSession: boolean;
    canManageUsers: boolean;
    canManageRoles: boolean;
    canManageAssets: boolean;
    canManageWorkflows: boolean;
    canViewAudit: boolean;
  };
  maskingRules: Array<{
    fieldPattern: string;
    strategy: 'phone' | 'id_card' | 'email' | 'bank_card' | 'secret' | 'full_mask';
  }>;
}

export interface RoleItem {
  id: string;
  roleCode: string;
  roleName: string;
  isBuiltin: boolean;
  perms: RolePermissionMatrix;
  createdMs: number;
  updatedMs: number;
}

export interface UserItem {
  id: string;
  username: string;
  displayName: string;
  email?: string;
  authSource: 'local' | 'ldap' | 'oidc';
  isActive: boolean;
  mustResetPw: boolean;
  roles: string[];
  roleIds?: string[];
  roleCodes?: string[];
  roleNames?: string[];
  createdMs: number;
  updatedMs: number;
}

export interface ProjectItem {
  id: string;
  projCode: string;
  projName: string;
  remark?: string;
  memberCount?: number;
  members?: Array<{
    userId: string;
    username: string;
    isOwner: boolean;
    expireMs: number;
  }>;
  createdMs: number;
}

export interface AssetDriverInfo {
  driverKey: string;
  displayName: string;
  interface: 'Native' | 'Protocol' | 'JDBC' | 'SSH' | string;
  hasDriver: boolean;
  status: 'ready' | 'missing_jar' | 'missing_runtime' | 'unsupported' | string;
  driverVersion: string;
  jarName?: string;
  message?: string;
}

export type AssetAccessMode = 'read' | 'write' | 'ddl';

export interface AssetGrantScope {
  databaseName: string;
  schemaName: string;
  accessMode: AssetAccessMode | string;
  expireMs: number;
}

export interface AssetDiagnosticResult {
  assetId: string;
  checkedAtMs: number;
  driver: AssetDriverInfo;
  dnsStatus: 'ok' | 'ip_literal' | 'local' | 'failed' | string;
  dnsResolved?: string[];
  dnsLatencyMs?: number;
  dnsError?: string;
  pingOk: boolean;
  pingMethod: 'tcp' | 'local' | 'skipped' | string;
  pingLatencyMs?: number;
  pingError?: string;
  connTested: boolean;
  connOk: boolean;
  connLatencyMs?: number;
  connMessage?: string;
  serverVersion?: string;
  ok: boolean;
  message: string;
  latencyMs?: number;
}

export interface UserAssetGrant {
  id: string;
  userId: string;
  assetId: string;
  assetName?: string;
  driverKey?: string;
  envTier?: string;
  databaseName: string;
  schemaName: string;
  accessMode: AssetAccessMode | string;
  expireMs: number;
  grantedBy: string;
  remark?: string;
  createdMs: number;
  updatedMs: number;
}

export interface GlobalSearchItem {
  key: string;
  scope: 'table' | 'column' | 'object';
  assetId: string;
  assetName: string;
  driverKey: string;
  envTier: EnvTier;
  database: string;
  schema: string;
  parentTable?: string;
  name: string;
  detail: string;
  comment?: string;
  primaryKey?: boolean;
  kind: 'table' | 'view' | 'column' | string;
}

export interface GlobalSearchResponse {
  items: GlobalSearchItem[];
  total: number;
  scannedAssets: number;
  truncated: boolean;
}

export interface ParsedImportFileResponse {
  format: 'xlsx' | 'csv' | 'tsv' | 'json' | 'sql' | string;
  fileName: string;
  sheets?: string[];
  selectedSheet?: string;
  columns: string[];
  rows: string[][];
  totalRows: number;
  truncated: boolean;
  statements?: string[];
}

export interface TicketDMLSnapshot {
  id: string;
  ticketId: string;
  assetId: string;
  databaseName?: string;
  schemaName?: string;
  tableName: string;
  operation: 'UPDATE' | 'DELETE' | string;
  rowCount: number;
  rollbackSql: string;
  createdMs: number;
}

export interface ReleaseStage {
  stageIndex: number;
  stageName: string;
  envTier: string;
  assetId: string;
  assetName?: string;
  database?: string;
  schema?: string;
  ticketId?: string;
  ticketNo?: string;
  stageState: 'pending' | 'active' | 'succeeded' | 'failed' | 'skipped' | string;
  executedMs?: number;
}

export interface ReleasePipeline {
  id: string;
  releaseNo: string;
  title: string;
  description?: string;
  ticketKind: string;
  sqlScript: string;
  stages: ReleaseStage[];
  curStage: number;
  releaseState: 'running' | 'completed' | 'failed' | 'aborted' | string;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

export interface SchemaDriftDiff {
  kind:
    | 'missing_table'
    | 'extra_table'
    | 'missing_column'
    | 'extra_column'
    | 'column_type_mismatch'
    | 'nullable_mismatch'
    | string;
  table: string;
  column?: string;
  baselineVal?: string;
  targetVal?: string;
  detail: string;
}

export interface SchemaDriftCheck {
  id: string;
  name: string;
  baselineAssetId: string;
  baselineDb?: string;
  baselineSchema?: string;
  targetAssetId: string;
  targetDb?: string;
  targetSchema?: string;
  cronExpr?: string;
  notifyChannelId?: string;
  enabled: boolean;
  lastState: 'clean' | 'drifted' | 'error' | 'never' | string;
  lastDriftCount: number;
  diffs: SchemaDriftDiff[];
  lastRunMs: number;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

export interface DataArchiveJob {
  id: string;
  name: string;
  assetId: string;
  databaseName?: string;
  schemaName?: string;
  sourceTable: string;
  targetTable: string;
  timeColumn: string;
  retainDays: number;
  extraWhere?: string;
  batchSize: number;
  sleepMs: number;
  deleteSource: boolean;
  cronExpr?: string;
  enabled: boolean;
  lastState: 'succeeded' | 'dry_run' | 'failed' | 'never' | string;
  lastArchivedRows: number;
  lastDeletedRows: number;
  lastError?: string;
  lastRunMs: number;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

export interface DBAccessRequest {
  id: string;
  requestNo: string;
  applicantId: string;
  applicantName: string;
  applicantEmail?: string;
  requestedScope: string;
  accessMode: AssetAccessMode | string;
  expireHours: number;
  reason: string;
  reqState: 'pending' | 'approved' | 'rejected' | 'cancelled' | string;
  reviewerId?: string;
  reviewerName?: string;
  reviewRemark?: string;
  granted?: UserAssetGrant[];
  createdMs: number;
  updatedMs: number;
  decidedMs: number;
}

export interface AssetItem {
  id: string;
  projectId: string;
  projectName?: string;
  assetName: string;
  assetKind: AssetKind;
  driverKey: string;
  envTier: EnvTier;
  host: string;
  port: number;
  dbName?: string;
  username?: string;
  readOnly: boolean;
  recEnabled: -1 | 0 | 1;
  networkZoneId?: string;
  jumpProfileId?: string;
  hideEndpoint?: boolean;
  endpointHidden?: boolean;
  hasSecret?: boolean;
  grantedScopes?: AssetGrantScope[];
  driverInfo?: AssetDriverInfo;
  lastDiag?: AssetDiagnosticResult;
  createdMs: number;
  updatedMs: number;
}

export interface QuesailImportGroupInput {
  id: string;
  name: string;
}

export interface QuesailImportConnectionInput {
  id?: string;
  groupId?: string;
  name: string;
  driver: string;
  host?: string;
  port?: number;
  database?: string;
  user?: string;
  environment?: string;
  readOnly?: boolean;
}

export interface QuesailImportPayload {
  groups?: QuesailImportGroupInput[];
  connections: QuesailImportConnectionInput[];
  rewriteLocalhostToDockerHost?: boolean;
}

export interface QuesailImportResult {
  importedProjects: number;
  importedAssets: number;
  skippedAssets: number;
  totalInput: number;
}

export type WatermarkTone = 'danger' | 'warning' | 'accent' | 'neutral';

export interface WatermarkStyleConfig {
  opacity: number;
  fontSize: number;
  fontWeight: number;
  rotate: number;
  gapX: number;
  gapY: number;
  zIndex: number;
  tone: WatermarkTone;
  showUserAsset: boolean;
  showTimestamp: boolean;
}

export interface EnvPolicyExtraConfig {
  watermark?: Partial<WatermarkStyleConfig>;
  forbidSelfApproval?: boolean;
  [key: string]: unknown;
}

export interface EnvPolicyItem {
  id: string;
  envTier: 'dev' | 'test' | 'prod';
  watermarkOn: boolean;
  watermarkText?: string;
  requireTicket: boolean;
  allowDirectDdl: boolean;
  sshRecDefault: boolean;
  exportRowCap: number;
  forbidSelfApproval?: boolean;
  policy?: EnvPolicyExtraConfig;
  policyJson?: Record<string, unknown>;
  updatedMs: number;
}

export interface SshCmdRule {
  id: string;
  ruleName: string;
  pattern: string;
  envTier: '*' | 'prod' | 'test' | 'dev';
  actionMode: 'block' | 'confirm' | 'warn';
  isEnabled: boolean;
  remark?: string;
}

export interface SchemaColumn {
  name: string;
  type: string;
  nullable: boolean;
  primaryKey: boolean;
}

export interface SchemaTable {
  schema: string;
  name: string;
  kind: 'table' | 'view' | 'collection';
  comment?: string;
  columns: SchemaColumn[];
}

export interface SchemaResponse {
  databases: string[];
  schemas: string[];
  tables: SchemaTable[];
}

export interface QueryResultSet {
  title?: string;
  columns: string[];
  columnTypes: string[];
  rows: Array<Array<string | number | boolean | null>>;
  affectedRows: number;
  elapsedMs?: number;
  truncated?: boolean;
  cellTruncated?: boolean;
  sqlPreview?: string;
  error?: string;
}

export interface QueryResultResponse {
  requestId?: string;
  columns: string[];
  columnTypes: string[];
  rows: Array<Array<string | number | boolean | null>>;
  affectedRows: number;
  elapsedMs: number;
  truncated: boolean;
  cellTruncated: boolean;
  maskedCount?: number;
  maskedColumns?: string[];
  breakGlassNo?: string;
  appliedEnvPolicy?: string;
  messages?: string[];
  resultSets?: QueryResultSet[];
  error?: string; failedStatements?: number;
}

export type CatalogNodeKind =
  | 'connection'
  | 'database'
  | 'schema'
  | 'folder'
  | 'tables'
  | 'views'
  | 'materializedViews'
  | 'functions'
  | 'procedures'
  | 'packages'
  | 'triggers'
  | 'sequences'
  | 'events'
  | 'columns'
  | 'indexes'
  | 'foreignKeys'
  | 'checks'
  | 'tablespaces'
  | 'serverAccounts'
  | 'table'
  | 'view'
  | 'materialized_view'
  | 'mongoCollection'
  | 'function'
  | 'procedure'
  | 'package'
  | 'trigger'
  | 'sequence'
  | 'event'
  | 'user'
  | 'column'
  | 'index'
  | 'foreign_key'
  | (string & {});

export interface CatalogNode {
  id: string;
  rawKey?: string;
  name: string;
  kind: CatalogNodeKind;
  folderKind?: string;
  database?: string;
  schema?: string;
  table?: string;
  comment?: string;
  typeInfo?: string;
  nullable?: boolean;
  primaryKey?: boolean;
  health?: 'healthy' | 'warning' | 'invalid' | string;
  hasChildren?: boolean;
  editable?: boolean;
  ddl?: string;
  tableProperties?: Record<string, unknown>;
  children?: CatalogNode[];
}

export interface CatalogResponse {
  databases?: string[];
  currentDatabase?: string;
  nodes: CatalogNode[];
}

export interface TableColumnDef {
  id?: string;
  name: string;
  originalName?: string;
  type: string;
  length?: number;
  scale?: number;
  nullable: boolean;
  primaryKey: boolean;
  primaryKeyOrder?: number;
  autoIncrement?: boolean;
  defaultValue?: string;
  default?: string;
  generated?: string;
  generation?: string;
  comment?: string;
}

export interface TableIndexDef {
  id?: string;
  name: string;
  originalName?: string;
  unique: boolean;
  method?: string;
  columns: string[];
  predicate?: string;
  comment?: string;
}

export interface TableForeignKeyDef {
  id?: string;
  name: string;
  columns: string[];
  refSchema?: string;
  refTable: string;
  refColumns: string[];
  onDelete?: string;
  onUpdate?: string;
}

export interface TableConstraintDef {
  id?: string;
  name: string;
  kind: string;
  definition: string;
  enabled?: boolean;
}

export interface TablePartitionDef {
  id?: string;
  name: string;
  method?: string;
  expression?: string;
  boundSpec?: string;
  rowsEstimate?: number;
}

export interface TableDetailResponse {
  database?: string;
  schema: string;
  table: string;
  comment?: string;
  engine?: string;
  charset?: string;
  columns: TableColumnDef[];
  indexes: TableIndexDef[];
  foreignKeys: TableForeignKeyDef[];
  constraints: TableConstraintDef[];
  triggers?: TableConstraintDef[];
  partitions: TablePartitionDef[];
  ddl?: string;
}

export interface TableDdlPreviewPayload {
  database?: string;
  schema: string;
  table: string;
  comment?: string;
  original?: TableDetailResponse;
  draft: TableDetailResponse;
}

export interface TableDdlPreviewResponse {
  ddl: string;
  statements?: string[];
  warnings?: string[];
  isDestructive?: boolean;
}

export type StatementTemplateKind = 'select' | 'count' | 'insert' | 'update' | 'delete';

export interface StatementTemplateResponse {
  sql: string;
  template: StatementTemplateKind;
  table?: string;
  schema?: string;
  database?: string;
}

export type TableActionSqlKind =
  | 'rename'
  | 'copy_structure'
  | 'copy_data'
  | 'truncate'
  | 'drop'
  | 'drop_cascade'
  | 'refresh_mv'
  | 'call';

export interface TableActionSqlResponse {
  sql: string;
  action: TableActionSqlKind | string;
  table?: string;
  schema?: string;
  database?: string;
}

export interface SchemaCompareOptionsPayload {
  ignoreComments?: boolean;
  ignoreTableOptions?: boolean;
  ignoreAutoIncrement?: boolean;
  caseInsensitiveNames?: boolean;
  detectRenames?: boolean;
  includeTables?: boolean;
  includeViews?: boolean;
  nameFilter?: string;
}

export interface SchemaComparePropertyDiff {
  property: string;
  sourceValue: string;
  targetValue: string;
}

export interface SchemaCompareColumn {
  name: string;
  type: string;
  nullable: boolean;
  primaryKey: boolean;
  primaryKeyOrder?: number;
  autoIncrement?: boolean;
  defaultValue?: string;
  comment?: string;
}

export interface SchemaCompareObjectDiff {
  objectKind: string;
  objectName: string;
  sourceSchema: string;
  targetSchema: string;
  sourceMatchedName?: string;
  kind: 'identical' | 'only_source' | 'only_target' | 'modified';
  properties: SchemaComparePropertyDiff[];
  sourceColumns: SchemaCompareColumn[];
  targetColumns: SchemaCompareColumn[];
  syncSql: string;
}

export interface SchemaCompareResponse {
  sourceSchema: string;
  targetSchema: string;
  identicalCount: number;
  onlyInSourceCount: number;
  onlyInTargetCount: number;
  modifiedCount: number;
  warnings: string[];
  diffs: SchemaCompareObjectDiff[];
  allSyncSql: string;
}

export interface DataCompareOptionsPayload {
  keyColumns?: string[];
  maxRows?: number;
  floatEpsilon?: number;
  trimStrings?: boolean;
  nullEqualsEmpty?: boolean;
  caseInsensitiveStrings?: boolean;
}

export interface DataCompareRowDiff {
  kind: 'identical' | 'only_source' | 'only_target' | 'modified';
  keyValues: Array<string | number | boolean | null>;
  sourceValues: Array<string | number | boolean | null>;
  targetValues: Array<string | number | boolean | null>;
  changedColumns: number[];
  syncSql: string;
}

export interface DataCompareResponse {
  columns: string[];
  keyColumns: string[];
  identicalCount: number;
  onlyInSourceCount: number;
  onlyInTargetCount: number;
  differentCount: number;
  truncated: boolean;
  warnings: string[];
  diffs: DataCompareRowDiff[];
  allSyncSql: string;
}

export type WorkerExportFormat = 'sql' | 'csv' | 'json' | 'markdown' | 'html' | 'ndjson' | 'xlsx';

export interface WorkerExportResultResponse {
  content: string;
  encoding: 'utf8' | 'base64' | string;
  mimeType: string;
  rowCount: number;
}

export interface ObjectSourceResponse {
  kind: CatalogNodeKind | string;
  database?: string;
  schema?: string;
  name: string;
  language?: string;
  editable?: boolean;
  sourceSql: string;
  ddl?: string;
  health?: 'healthy' | 'warning' | 'invalid' | string;
  statusMessage?: string;
}

export interface TableDataQueryPayload {
  database?: string;
  schema: string;
  table: string;
  page?: number;
  pageSize?: number;
  whereClause?: string;
  orderBy?: string;
  orderDir?: 'ASC' | 'DESC';
  visibleColumns?: string[];
}

export interface TableDataResponse {
  database?: string;
  schema: string;
  table: string;
  columns: string[];
  columnTypes: string[];
  primaryKeyColumns: string[];
  protectedColumns?: Record<string, string>;
  autoIncrementColumns?: string[];
  rows: Array<Array<string | number | boolean | null>>;
  page: number;
  pageSize: number;
  totalRows?: number;
  hasMore?: boolean;
  elapsedMs: number;
  editable: boolean;
  readOnlyReason?: string;
  maskedCount?: number;
  maskedColumns?: string[];
}

export interface TableDataChangeOp {
  op: 'insert' | 'update' | 'delete';
  primaryKey?: Record<string, string | number | boolean | null>;
  values?: Record<string, string | number | boolean | null>;
  originalRow?: Record<string, string | number | boolean | null>;
}

export interface TableDataCommitPayload {
  database?: string;
  schema: string;
  table: string;
  dryRun?: boolean;
  changes: TableDataChangeOp[];
}

export interface TableDataCommitResponse {
  previewSql?: string;
  statements?: string[];
  committed: boolean;
  affectedRows: number;
  elapsedMs: number;
  requiresTicket?: boolean;
  reason?: string;
}

export interface ExplainPlanNode {
  id: string;
  operation: string;
  object?: string;
  cost?: string;
  totalCost?: number;
  costPercent?: number;
  rows?: number;
  width?: number;
  actualTimeMs?: number;
  riskLevel?: 'high' | 'medium' | 'low' | string;
  riskTags?: string[];
  detail?: string;
  children?: ExplainPlanNode[];
}

export interface ExplainResponse {
  sql: string;
  dialect?: string;
  analyzed?: boolean;
  summary?: string;
  rawPlan: string;
  planTree?: ExplainPlanNode[];
  warnings?: string[];
  rootWarnings?: string[];
  totalCost?: number;
  totalActualTimeMs?: number;
  elapsedMs?: number;
  columns?: string[];
  rows?: Array<Array<string | number | boolean | null>>;
}

export interface FormatSqlResponse {
  formattedSql: string;
}

export interface SqlDiagnosticItem {
  line: number;
  column?: number;
  endLine?: number;
  endColumn?: number;
  severity: 'error' | 'warning' | 'info';
  code?: string;
  message: string; unnecessary?: boolean;
}

export interface DiagnoseSqlResponse {
  diagnostics: SqlDiagnosticItem[];
  metadataFresh?: boolean;
  catalogObjectCount?: number;
}

export interface SqlCompletionItem {
  label: string;
  insertText: string;
  detail?: string;
  kind: string;
  comment?: string;
  priority?: number;
  from?: number;
  to?: number;
  cursor?: number;
  selection?: number;
}

export interface CompleteSqlResponse {
  from: number;
  to: number;
  metadataFresh: boolean;
  parsedScope: boolean;
  suppressed: boolean;
  truncated?: boolean;
  items: SqlCompletionItem[];
}

export interface WarmMetadataResponse {
  ready: boolean;
  fromCache: boolean;
  database: string;
  schema: string;
  serverVersion?: string;
  objectCount: number;
  tableCount: number;
  routineCount: number;
  refreshedAtMs: number;
  tables: Record<string, string[]>;
}

export interface QueryHistoryItem {
  id: string;
  assetId: string;
  actorUsername?: string;
  database?: string;
  sql: string;
  elapsedMs: number;
  rowCount?: number;
  affectedRows?: number;
  status: 'succeeded' | 'failed' | 'cancelled';
  error?: string;
  executedMs: number;
}

export interface PolicyViolation {
  statementIndex: number;
  line: number;
  ruleId: string;
  statementPreview: string;
  reason: string;
  action: 'allow' | 'warn' | 'confirm' | 'block';
}

export interface PolicyCheckResponse {
  allowed: boolean;
  requiresRollbackPlan: boolean;
  effectiveAction: 'allow' | 'warn' | 'confirm' | 'block';
  riskLevel?: RiskLevel;
  summary: string;
  violations: PolicyViolation[];
  rollbackPlan?: {
    supported: boolean;
    reversible: boolean;
    operation: string;
    targetTable: string;
    snapshotBackupSql?: string;
    affectedPreviewSql?: string;
    rollbackSql: string;
    warnings: string[];
  };
}

export type WorkflowNodeKind =
  | 'start'
  | 'policy_check'
  | 'condition'
  | 'approval'
  | 'cc_notify'
  | 'execute'
  | 'end';

export interface WorkflowNodeConfig {
  label: string;
  kind: WorkflowNodeKind;
  approvalMode?: 'single' | 'all' | 'any';
  mode?: 'single' | 'all' | 'any';
  approverType?: 'role' | 'users' | 'project_owner';
  approverRoles?: string[];
  assigneeRoles?: string[];
  approverUsers?: string[];
  conditionExpr?: string;
  isDefaultBranch?: boolean;
  ccChannel?: 'webhook' | 'email';
  ccTarget?: string;
  webhookUrl?: string;
  execMode?: 'manual' | 'auto' | 'scheduled';
  notes?: string;
}

export interface WorkflowGraphNode {
  id: string;
  type: string;
  position: { x: number; y: number };
  data: WorkflowNodeConfig;
}

export interface WorkflowGraphEdge {
  id: string;
  source: string;
  target: string;
  label?: string;
  data?: {
    conditionLabel?: string;
    isDefault?: boolean;
    envTiers?: EnvTier[];
    ticketKinds?: TicketKind[];
    riskLevels?: RiskLevel[];
    requireDdl?: boolean;
  };
}

export interface WorkflowVersion {
  id: string;
  tplId: string;
  verNum: number;
  graphJson: {
    nodes: WorkflowGraphNode[];
    edges: WorkflowGraphEdge[];
  };
  createdBy: string;
  createdMs: number;
}

export interface WorkflowTemplate {
  id: string;
  tplName: string;
  projectId?: string | null;
  activeVerId?: string | null;
  hasDraft?: boolean;
  isEnabled: boolean;
  matchJson: {
    envTiers?: EnvTier[];
    ticketKinds?: TicketKind[];
    riskLevels?: RiskLevel[];
  };
  draftGraph: {
    nodes: WorkflowGraphNode[];
    edges: WorkflowGraphEdge[];
  };
  versions?: WorkflowVersion[];
  createdMs: number;
  updatedMs: number;
}

export interface WorkflowValidationResponse {
  valid: boolean;
  errors: string[];
  warnings: string[];
}

export type WorkflowPresetComplexity = 'simple' | 'standard' | 'advanced';

export interface WorkflowPresetItem {
  key: string;
  name: string;
  complexity: WorkflowPresetComplexity;
  complexityLabel: string;
  summary: string;
  tags: string[];
  autoPublish: boolean;
  installed: boolean;
  nodeCount: number;
  match: {
    envTiers?: EnvTier[];
    ticketKinds?: TicketKind[];
  };
  graph: {
    nodes: WorkflowGraphNode[];
    edges: WorkflowGraphEdge[];
  };
}

export interface TicketApprovalRecord {
  id: string;
  ticketId: string;
  nodeId: string;
  approverId: string;
  approverName?: string;
  decision: 'approve' | 'reject' | 'transfer' | 'comment' | 'cancel';
  remark?: string;
  decidedMs: number;
}

export interface RelatedTableImpact {
  table: string;
  relation: string;
  constraintName?: string;
  estimatedRows?: number;
  detail?: string;
}

export interface StatementImpact {
  statementIndex: number;
  operation: string;
  targetTable: string;
  affectedRows: number;
  estimated: boolean;
  hasWhere: boolean;
  warning?: string;
}

export interface TicketImpactReport {
  totalAffectedRows: number;
  exactCount: boolean;
  hasMissingWhere: boolean;
  warnings: string[];
  statements: StatementImpact[];
  relatedImpacts: RelatedTableImpact[];
  analyzedAtMs: number;
  error?: string;
}

export interface ObjectSemanticChange {
  category:
    | 'column'
    | 'index'
    | 'constraint'
    | 'foreign_key'
    | 'parameter'
    | 'return_type'
    | 'projection'
    | 'dependency'
    | 'transaction'
    | 'attribute'
    | 'statement'
    | 'object'
    | string;
  action: 'added' | 'removed' | 'modified' | 'renamed' | 'reordered' | string;
  target: string;
  summary: string;
  before?: string;
  after?: string;
  severity: 'info' | 'warning' | 'breaking' | string;
}

export interface ObjectSyntaxDiagnostic {
  severity: 'error' | 'warning' | 'info' | string;
  line?: number;
  column?: number;
  message: string;
}

export interface ObjectDiffItem {
  objectKind: 'table' | 'view' | 'materialized_view' | 'function' | 'procedure' | 'trigger' | 'package' | string;
  schema?: string;
  objectName: string;
  nodeKey?: string;
  changeType: 'create' | 'alter' | 'replace' | 'drop' | string;
  existedBefore: boolean;
  beforeDdl?: string;
  afterDdl?: string;
  changeSql?: string;
  addedLines: number;
  removedLines: number;
  summary: string;
  hasBreakingChange: boolean;
  semanticChanges?: ObjectSemanticChange[];
  syntaxDiagnostics?: ObjectSyntaxDiagnostic[];
  sourceNote?: string;
}

export interface TicketPayload {
  database?: string;
  schema?: string;
  sql?: string;
  exportFormat?: 'csv' | 'json' | 'xlsx';
  exportRowCap?: number;
  exportMaxRows?: number;
  requestedCapabilities?: string[];
  expireHours?: number;
  reason?: string;
  impact?: TicketImpactReport;
  objectDiffs?: ObjectDiffItem[];
  parentTicketId?: string;
  parentTicketNo?: string;
  revisionNo?: number;
  transferredApprovers?: Record<string, string>;
}

export interface ObjectDriftEntry {
  objectKind: string;
  schema?: string;
  objectName: string;
  snapshotExisted: boolean;
  liveExisted: boolean;
  snapshotDdl?: string;
  liveDdl?: string;
  drifted: boolean;
  reason?: string;
}

export interface PreExecuteDriftReport {
  checkedAtMs: number;
  hasDrift: boolean;
  summary: string;
  items: ObjectDriftEntry[];
}

export interface TicketApproverOption {
  id: string;
  username: string;
  displayName: string;
}

export interface UserNotificationItem {
  id: string;
  userId: string;
  category: string;
  severity: 'info' | 'success' | 'warning' | 'error' | string;
  title: string;
  body?: string;
  refKind?: string;
  refId?: string;
  isRead: boolean;
  createdMs: number;
  readMs?: number;
}

export interface SubmitTicketPayload {
  ticketKind: TicketKind;
  projectId?: string;
  assetId: string;
  title: string;
  workflowTplId?: string;
  schema?: string;
  payload?: TicketPayload;
  payloadJson?: TicketPayload;
  rollbackSql?: string;
  schedExecMs?: number;
}

export interface TicketItem {
  id: string;
  ticketNo: string;
  ticketKind: TicketKind;
  projectId: string;
  assetId: string;
  assetName?: string;
  driverKey?: string;
  envTier: EnvTier;
  applicantId: string;
  applicantName?: string;
  workflowVerId: string;
  curNodeId: string;
  ticketState: TicketState;
  riskLevel: RiskLevel;
  title: string;
  payload?: TicketPayload;
  payloadJson: TicketPayload;
  policyJson?: PolicyCheckResponse;
  rollbackSql?: string;
  execLogJson?: Array<{
    statementIndex: number;
    sqlPreview: string;
    affectedRows: number;
    elapsedMs: number;
    status: 'succeeded' | 'failed';
    message?: string;
  }>;
  workflowGraph?: {
    nodes: WorkflowGraphNode[];
    edges: WorkflowGraphEdge[];
  };
  approvals?: TicketApprovalRecord[];
  schedExecMs?: number;
  schedWindowLabel?: string;
  createdMs: number;
  updatedMs: number;
}

export interface InspectionFinding {
  category: 'configuration' | 'performance' | 'locks_sessions' | 'storage_bloat' | 'security_compliance';
  severity: 'info' | 'warning' | 'critical';
  title: string;
  detail: string;
  recommendation: string;
  metricValue?: string;
}

export interface InspectionReport {
  id: string;
  assetId: string;
  assetName?: string;
  driver?: string;
  scheduleId?: string | null;
  score: number;
  summaryTxt: string;
  findings: InspectionFinding[];
  triggeredBy: string;
  capturedMs: number;
}

export interface InspectionSchedule {
  id: string;
  assetId: string;
  assetName?: string;
  cronExpr: string;
  isEnabled: boolean;
  webhookUrl?: string;
  lastRunMs?: number;
  createdMs: number;
}

export interface SlowSqlEntry {
  sqlDigest: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  explainPlan?: string;
  aiSuggestion?: string;
  suggestedIndexSql?: string;
}

export interface DbMonitorSession {
  sessionId: string;
  user: string;
  host: string;
  database: string;
  command: string;
  state: string;
  durationMs: number;
  waitEvent?: string;
  blockingSessionId?: string;
  sqlText: string;
}

export interface DbMonitorSnapshot {
  metrics: {
    activeConnections: number;
    activeQueries: number;
    qpsEstimate: number;
    bufferHitRatio: number;
    blockedSessions: number;
    capturedAtUtcMs: number;
  };
  sessions: DbMonitorSession[];
  lockEdges: Array<{ waitingSessionId: string; blockingSessionId: string; lockMode: string }>;
}

export interface TerminalColorPreset {
  id: string;
  name: string;
  background: string;
  foreground: string;
  cursor: string;
  selectionBackground: string;
  black: string;
  red: string;
  green: string;
  yellow: string;
  blue: string;
  magenta: string;
  cyan: string;
  white: string;
  brightBlack: string;
  brightRed: string;
  brightGreen: string;
  brightYellow: string;
  brightBlue: string;
  brightMagenta: string;
  brightCyan: string;
  brightWhite: string;
}

export interface SemanticHighlightRule {
  pattern: string;
  ansiColor: string;
  label: string;
}

export interface SemanticHighlightPreset {
  id: string;
  name: string;
  description: string;
  rules: SemanticHighlightRule[];
}

export interface SshPresetsResponse {
  themes: TerminalColorPreset[];
  highlightPresets: SemanticHighlightPreset[];
}

export interface SshCommandCheckResponse {
  decision: SshActionMode;
  matchedRule?: SshCmdRule;
  reason?: string;
}

export interface SftpEntry {
  name: string;
  path: string;
  isDir: boolean;
  sizeBytes: number;
  mode: string;
  modifiedMs: number;
}

export type ServerOpsKind =
  | 'processes'
  | 'systemd'
  | 'docker'
  | 'nginx'
  | 'frp'
  | 'firewall'
  | 'dns'
  | 'python';

export interface ServerOpsResponse {
  kind: ServerOpsKind;
  summary: Record<string, string | number>;
  items: Array<Record<string, string | number | boolean>>;
  diagnostics: Array<{ level: 'info' | 'warning' | 'critical'; message: string }>;
  rawOutput?: string;
}

export interface AuditLogItem {
  id: string;
  userId: string;
  username: string;
  assetId?: string;
  assetName?: string;
  envTier?: EnvTier;
  opKind: 'login' | 'query' | 'ticket' | 'ssh_cmd' | 'sftp' | 'rbac' | 'inspect' | 'server_ops' | string;
  opAction: string;
  riskLevel: RiskLevel;
  clientIp: string;
  detailJson: Record<string, unknown>;
  createdMs: number;
  chainSeq?: number;
  prevHash?: string;
  rowHash?: string;
}

export interface AuditChainBrokenEntry {
  id: string;
  chainSeq: number;
  reason: string;
  expectedHash?: string;
  actualHash?: string;
}

export interface AuditChainVerifyReport {
  valid: boolean;
  checkedRows: number;
  legacyRows: number;
  firstSeq: number;
  lastSeq: number;
  lastRowHash?: string;
  brokenEntries: AuditChainBrokenEntry[];
  verifiedAtMs: number;
}

export interface SshRecordingItem {
  id: string;
  assetId: string;
  assetName?: string;
  userId: string;
  username?: string;
  envTier: EnvTier;
  storageKey: string;
  fileBytes: number;
  durationMs: number;
  truncated: boolean;
  startedMs: number;
  endedMs: number;
}

export interface SavedQueryRecord {
  id: string;
  title: string;
  description?: string;
  sql: string;
  tags: string[];
  assetId?: string;
  database?: string;
  visibility: 'private' | 'team';
  createdBy: string;
  updatedMs: number;
}

export interface RedisKeyItem {
  key: string;
  type: string;
  ttl: number;
}

export interface RedisKeysResponse {
  db: number;
  keys: RedisKeyItem[];
}

export interface RedisValueResponse {
  key: string;
  type: string;
  ttl: number;
  value: unknown;
  memoryBytes?: number;
}

export interface RedisCommandResponse {
  command: string;
  reply: string;
  elapsedMs: number;
}

export interface InfraInspectResponse {
  kind: string;
  summary?: Record<string, unknown>;
  items?: unknown;
  services?: unknown;
  nodes?: unknown;
  aliases?: unknown;
  namespaces?: unknown;
  mapping?: unknown;
  settings?: unknown;
  raw?: string;
  status?: number;
  message?: string;
}

export interface AiConfigResponse {
  provider: string;
  baseUrl: string;
  model: string;
  temperature: number;
  hasApiKey: boolean;
  canConfigure?: boolean;
}

export interface AiChatRequest {
  assetId?: string;
  database?: string;
  schema?: string;
  mode: 'chat' | 'generate_sql' | 'explain' | 'optimize' | 'fix_error';
  prompt: string;
  currentSql?: string;
  errorText?: string;
  schemaSummary?: string;
  explainPlan?: string;
  history?: Array<{ role: 'user' | 'assistant'; content: string }>;
  autoFetchContext?: boolean;
}

export interface AiChatContextMeta {
  tablesCount?: number;
  hasExplain?: boolean;
  dialect?: string;
  autoEnriched?: boolean;
}

export interface AiChatResponse {
  reply: string;
  suggestedSql?: string;
  provider: string;
  context?: AiChatContextMeta;
}

export interface MigrationOptions {
  includeDdl: boolean;
  includeData: boolean;
  deferIndexesFk: boolean;
  dryRun: boolean;
  maxRowsPerTable: number;
}

export interface MigrationJobItem {
  id: string;
  jobName: string;
  sourceAssetId: string;
  targetAssetId: string;
  sourceDb?: string;
  targetDb?: string;
  tables: string[];
  options: MigrationOptions;
  jobState: 'queued' | 'running' | 'completed' | 'failed';
  totalTables: number;
  doneTables: number;
  totalRows: number;
  migratedRows: number;
  progressPct: number;
  logs: string[];
  generatedSql?: string;
  errorMsg?: string;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

export interface CreateMigrationPayload {
  jobName: string;
  sourceAssetId: string;
  targetAssetId: string;
  sourceDb?: string;
  targetDb?: string;
  tables: string[];
  options: MigrationOptions;
}

// Group 1-5 Platform V2 Extensions

export interface SymbolInfoColumn {
  name: string;
  type: string;
  primaryKey?: boolean;
  comment?: string;
}

export interface SymbolInfoResponse {
  found: boolean;
  kind: string;
  schema?: string;
  name: string;
  tableName?: string;
  detail?: string;
  comment?: string;
  columns?: SymbolInfoColumn[];
  signature?: string;
  targetKind?: string;
  from?: number;
  to?: number;
}

export interface OptimizeSqlAdviceItem {
  title: string;
  detail: string;
  line?: number;
}

export interface OptimizeSqlResponse {
  ok: boolean;
  elapsedMs: number;
  baselineCost: number;
  bestCost: number;
  rulesApplied: string[];
  advice: OptimizeSqlAdviceItem[];
  planReport?: string;
  diagnostics?: SqlDiagnosticItem[];
}

export interface ConvertSqlChangeItem {
  statement?: number | string;
  before: string;
  after: string;
}

export interface ConvertSqlResponse {
  ok: boolean;
  targetValidated: boolean;
  sourceDialect: string;
  targetDialect: string;
  convertedSql: string;
  notes?: string[];
  changes?: ConvertSqlChangeItem[];
  diagnostics?: SqlDiagnosticItem[];
}

export interface ObjectDependencyNode {
  id: string;
  name: string;
  kind: string;
  schema?: string;
}

export interface ObjectDependencyEdge {
  from: string;
  to: string;
  relation: string;
}

export interface DependenciesResponse {
  nodes: ObjectDependencyNode[];
  edges: ObjectDependencyEdge[];
}

export interface ExportJobItem {
  id: string;
  assetId: string;
  assetName?: string;
  database?: string;
  sql: string;
  format: 'csv' | 'jsonl' | 'sql' | string;
  status: 'queued' | 'running' | 'completed' | 'failed' | string;
  rowCount?: number;
  fileBytes?: number;
  fileName?: string;
  errorMsg?: string;
  createdBy?: string;
  createdMs: number;
  completedMs?: number;
}

export interface ScheduledSqlTask {
  id: string;
  name: string;
  assetId: string;
  assetName?: string;
  database?: string;
  sql: string;
  cronExpr: string;
  channelId?: string;
  channelName?: string;
  isEnabled: boolean;
  lastStatus?: string;
  lastRunMs?: number;
  lastMessage?: string;
  createdMs: number;
  updatedMs?: number;
}

export interface ScheduledSqlRunResult {
  ok?: boolean;
  runId?: string;
  rowCount?: number;
  elapsedMs?: number;
  status?: string;
  message?: string;
}

export interface NoSqlInspectResponse {
  kind: string;
  summary?: Record<string, unknown>;
  items?: Array<Record<string, unknown>>;
  documents?: unknown[];
  raw?: string;
  message?: string;
}

export interface SshBatchExecResultItem {
  assetId: string;
  assetName?: string;
  host?: string;
  status: 'ok' | 'blocked' | 'error' | string;
  exitCode?: number;
  stdout?: string;
  stderr?: string;
  reason?: string;
  elapsedMs?: number;
}

export interface SshBatchExecResponse {
  results: SshBatchExecResultItem[];
}

export interface ActiveSshSession {
  id: string;
  sessionId?: string;
  assetId: string;
  assetName?: string;
  envTier?: EnvTier;
  host?: string;
  username?: string;
  clientIp?: string;
  startedMs: number;
  lastActiveMs?: number;
  bytesSent?: number;
  watcherCount?: number;
  status: string;
}

export interface MfaStepUpStatus {
  required: boolean;
  enrolled: boolean;
  verified: boolean;
  verifiedUntilMs?: number;
  ttlMinutes: number;
}

export interface SshSessionWatchResponse {
  sessionId: string;
  snapshot: string;
  updatedMs?: number;
  status?: string;
}

export interface MfaStatusResponse {
  enabled: boolean;
  issuer?: string;
  account?: string;
  recoveryCodesRemaining?: number;
  updatedMs?: number;
}

export interface MfaSetupResponse {
  secret: string;
  otpauthUrl: string;
  qrSvg?: string;
}

export interface MfaVerifyResponse {
  enabled: boolean;
  verified: boolean;
  recoveryCodes?: string[];
}

export type NotificationChannelKind = 'feishu' | 'dingtalk' | 'wecom' | 'webhook';

export interface NotificationChannel {
  id: string;
  name: string;
  kind: NotificationChannelKind | string;
  webhookUrl: string;
  secret?: string;
  isEnabled: boolean;
  createdMs: number;
  updatedMs?: number;
}

export interface TicketScheduleInfo {
  ticketId: string;
  scheduledMs?: number;
  windowLabel?: string;
  status?: string;
}

export interface PlatformPreferences {
  general: {
    themeMode: 'light' | 'dark' | 'light-yellow' | 'light-green' | string;
    uiLanguage: 'zh_CN' | 'zh_TW' | 'en_US' | 'fr_FR' | 'de_DE' | 'ja_JP' | 'ko_KR' | 'es_ES' | string;
    restoreWorkspace: boolean;
    prodDefaultReadOnly: boolean;
    piiMaskingEnabled: boolean;
    recordQueryHistory: boolean;
    queryHistoryRetentionDays: number;
    displayTimezone: string;
    confirmCloseUnsavedQueryTab: boolean;
    prominentConnectionColorBanner: boolean;
  };
  editor: {
    editorFontFamily: string;
    editorFontSize: number;
    editorIndentWidth: number;
    editorWordWrap: boolean;
    showIndentGuides: boolean;
    editorCompletion: boolean;
    autoTriggerAutocomplete: boolean;
    completionAcceptOnEnter: boolean;
    completionMinPrefix: number;
    completionTriggerDelayMs: number;
    uppercaseKeywordsOnSpace: boolean;
    completionQualifyWithAlias: boolean;
    formatSqlOnSave: boolean;
    hoverDdlPreview: boolean;
    sqlLineCommentInsertSpace: boolean;
  };
  queryResult: {
    queryRowLimit: number;
    defaultTablePageSize: number;
    querySplitLayout: 'vertical' | 'horizontal';
    multiResultLayout: 'tabs' | 'stacked';
    prettyPrintJsonByDefault: boolean;
    showGridColumnComments: boolean;
    showColumnTypeInGridHeader: boolean;
    showResultRowNumbers: boolean;
    defaultCopyFormat: 'csv' | 'tsv' | 'json';
    displayBinaryAsHex: boolean;
    damengVarcharUnit: 'auto' | 'CHAR' | 'BYTE';
    useMonospaceGridFont: boolean;
    compactDataGridHeader: boolean;
    lastExportFormat: 'csv' | 'json' | 'sql_insert' | 'markdown';
  };
  formatting: {
    preset: 'Readable' | 'Compact' | 'Expanded' | 'River' | 'Navicat' | 'DataGrip' | 'PgFormatter' | 'OneLine';
    keywordCase: 'Upper' | 'Lower' | 'Capitalize' | 'Preserve';
    indentWidth: number;
    useTabs: boolean;
    commaStyle: 'Trailing' | 'Leading';
    blankLinesBetweenStatements: number; routineMaxEmptyLines?: number; formatOnSave?: boolean;
  };
  objectNavigation: {
    autoMetadata: boolean;
    showSystemObjects: boolean;
    showColumns: boolean;
    showCounts: boolean;
    prefetchCounts: boolean;
    showComments: boolean;
    showTableRowCounts: boolean;
    sortObjectsAlphabetically: boolean;
    sortCaseInsensitive: boolean;
    autoRefreshOnExpand: boolean;
    catalogObjectLimit: number;
    hiddenTablePrefixes: string;
    navigatorRowHeightPx: number;
    navigatorFontSizePt: number;
  };
  querySafety: {
    promptOnProductionDml: boolean;
    ddlGuard: 'allow' | 'confirm' | 'block';
    requireWhereOnUpdateDelete: boolean;
    maxDirectAffectRows: number;
    queryStatementLimit: number;
    sqlFileStatementLimit: number;
    disableResultDataExport: boolean;
  };
  optimizer: {
    assumedRows: number;
    memoryMiB: number;
    timeMs: number;
    filterPushdown: boolean;
    joinCommute: boolean;
    joinAssociate: boolean;
    hep: boolean;
  };
  ssh: {
    cursorStyle: 'remote' | 'block' | 'bar' | 'underline';
    cursorBlink: boolean;
    keepaliveIntervalSec: number;
    connectTimeoutSec: number;
    defaultHighlightPreset: string;
  };
}

export interface PreferencesResponse {
  preferences: PlatformPreferences;
  canEdit: boolean;
  updatedMs: number;
}

export interface UserWorkbenchPreferences {
  general?: Partial<
    Omit<
      PlatformPreferences['general'],
      'prodDefaultReadOnly' | 'piiMaskingEnabled' | 'recordQueryHistory' | 'queryHistoryRetentionDays'
    >
  >;
  editor?: Partial<PlatformPreferences['editor']>;
  queryResult?: Partial<PlatformPreferences['queryResult']>;
  formatting?: Partial<PlatformPreferences['formatting']>;
  objectNavigation?: Partial<PlatformPreferences['objectNavigation']>;
  optimizer?: Partial<PlatformPreferences['optimizer']>;
  ssh?: Partial<PlatformPreferences['ssh']>;
}

export interface UserWorkbenchPreferencesResponse {
  preferences: UserWorkbenchPreferences;
  updatedMs: number;
}

export type ConnectionSortMode = 'custom' | 'name_asc' | 'name_desc' | 'env' | 'driver';

export interface UserConnectionGroup {
  id: string;
  name: string;
}

export interface UserConnectionLayout {
  groups: UserConnectionGroup[];
  groupOrder: string[];
  assetGroupMap: Record<string, string>;
  groupAssetOrder: Record<string, string[]>;
  sortMode: ConnectionSortMode;
  pinnedAssetIds: string[];
}

export interface UserConnectionLayoutResponse {
  layout: UserConnectionLayout;
  updatedMs: number;
}

export type SqlLintAction = 'off' | 'warn' | 'block';

export interface SqlLintRuleConfig {
  id: string;
  category: string;
  name: string;
  description: string;
  prodAction: SqlLintAction;
  testAction: SqlLintAction;
  devAction: SqlLintAction;
  threshold?: number;
  unit?: string;
}

export interface SqlLintViolation {
  ruleId: string;
  ruleName: string;
  action: 'warn' | 'block';
  severity: 'warning' | 'error';
  line: number;
  column: number;
  endLine: number;
  endColumn: number;
  statementIndex: number;
  statementPreview: string;
  message: string;
}

export interface SqlLintRulesResponse {
  rules: SqlLintRuleConfig[];
  canEdit: boolean;
  updatedMs: number;
}

export interface SqlLintTestResponse {
  violations: SqlLintViolation[];
  blocked: boolean;
  errorCount: number;
  warningCount: number;
}

export interface DesktopSyncBundle {
  version?: string;
  exportedAtMs?: number;
  groups?: Array<{ id: string; name: string }>;
  connections?: Array<Record<string, unknown>>;
  settings?: Record<string, unknown>;
  preferences?: PlatformPreferences;
  [key: string]: unknown;
}

export interface DriverRuntimeInfo {
  javaAvailable: boolean;
  javaPath?: string;
  javaVersion?: string;
  jdbcBridgeAvailable: boolean;
  jdbcBridgePath?: string;
  driversDir: string;
  totalBytes: number;
}

export interface DriverCatalogItem {
  driverKey: string;
  displayName: string;
  displayNameEn: string;
  tier: 'builtin_native' | 'builtin_protocol' | 'managed_jdbc' | 'vendor_jdbc' | string;
  interface: 'Native' | 'Protocol' | 'JDBC' | string;
  status: 'ready' | 'missing_jar' | 'missing_runtime' | string;
  installed: boolean;
  jarName?: string;
  jarPath?: string;
  jarSizeBytes?: number;
  updatedMs?: number;
  downloadable: boolean;
  mavenArtifact?: string;
  mavenUrl?: string;
  driverVersion?: string;
  notes?: string;
}

export interface DriverListResponse {
  runtime: DriverRuntimeInfo;
  drivers: DriverCatalogItem[];
}

export type SensitiveCategory =
  | 'phone'
  | 'id_card'
  | 'email'
  | 'bank_card'
  | 'credential'
  | 'name'
  | 'address'
  | 'financial'
  | 'custom';

export type MaskAlgorithm =
  | 'phone'
  | 'email'
  | 'id_card'
  | 'bank_card'
  | 'name'
  | 'keep_ends'
  | 'redact_full'
  | 'hash_sha256'
  | 'nullify';

export interface SensitiveColumnTag {
  id: string;
  assetId: string;
  assetName?: string;
  databaseName: string;
  schemaName: string;
  tableName: string;
  columnName: string;
  category: SensitiveCategory | string;
  sensitivityLvl: 'P1' | 'P2' | 'P3' | 'P4' | string;
  maskAlgo: MaskAlgorithm | string;
  keepPrefix: number;
  keepSuffix: number;
  exemptRoles: string[];
  detectSource: string;
  confidence: number;
  enabled: boolean;
  remark?: string;
  updatedBy: string;
  updatedMs: number;
}

export interface SensitiveScanResponse {
  scannedTables: number;
  scannedCols: number;
  found: number;
  created: number;
  updated: number;
  items: SensitiveColumnTag[];
}

export interface BreakGlassPolicy {
  enabled: boolean;
  maxDurationMinutes: number;
  defaultDurationMinutes: number;
  allowedRoleCodes: string[];
  requireMfaIfEnabled: boolean;
  allowProdWrite: boolean;
  allowProdDdl: boolean;
  allowUnmask: boolean;
}

export interface BreakGlassSession {
  id: string;
  sessionNo: string;
  userId: string;
  username: string;
  assetId: string;
  assetName?: string;
  driverKey?: string;
  envTier?: string;
  databaseName: string;
  schemaName: string;
  accessScope: string;
  incidentRef: string;
  reason: string;
  sessionState: 'active' | 'revoked' | 'expired';
  reviewState: 'pending' | 'reviewed';
  reviewerId?: string;
  reviewerName?: string;
  reviewNote?: string;
  mfaVerified: boolean;
  startedMs: number;
  expireMs: number;
  endedMs: number;
  reviewedMs: number;
}

export interface NotifySettings {
  publicBaseUrl: string;
  subscribedEvents: string[];
}

export interface NotificationDeliveryLog {
  id: string;
  channelId: string;
  channelName: string;
  channelType: string;
  eventKind: string;
  refId?: string;
  title: string;
  deliveryState: 'sent' | 'failed';
  httpCode: number;
  latencyMs: number;
  errorMsg?: string;
  payloadPreview?: string;
  createdMs: number;
}

export interface OnlineDDLTools {
  ghostInstalled: boolean;
  ghostPath?: string;
  ghostVersion?: string;
  ptoscInstalled: boolean;
  ptoscPath?: string;
  ptoscVersion?: string;
  nativeSupported: boolean;
}

export interface OnlineDDLAnalysis {
  parsed: {
    kind: string;
    database?: string;
    table: string;
    alterSpec: string;
    operations: string[];
  };
  driver: string;
  tableRows: number;
  dataBytes: number;
  indexBytes: number;
  hasPrimaryKey: boolean;
  lockLevel: 'INSTANT' | 'INPLACE' | 'COPY_REBUILD' | string;
  riskLevel: 'low' | 'medium' | 'high' | string;
  recommendedTool: 'gh-ost' | 'pt-osc' | 'native_online' | string;
  warnings: string[];
  cmdPreview: string;
  nativeSql?: string;
}

export interface OnlineDDLJob {
  id: string;
  ticketId?: string;
  assetId: string;
  assetName?: string;
  databaseName: string;
  tableName: string;
  alterSql: string;
  ddlTool: 'gh-ost' | 'pt-osc' | 'native_online' | string;
  jobState: 'pending' | 'running' | 'paused' | 'cutting_over' | 'succeeded' | 'failed' | 'aborted' | string;
  progressPct: number;
  copiedRows: number;
  totalRows: number;
  etaSec: number;
  throttled: boolean;
  maxLoad?: string;
  criticalLoad?: string;
  chunkSize: number;
  cutoverMode: 'auto' | 'manual' | string;
  socketPath?: string;
  cmdPreview?: string;
  logs: string[];
  errorMsg?: string;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

export interface WireProxyListenerStatus {
  protocol: string;
  listenAddr: string;
  active: boolean;
  error?: string;
}

export interface WireProxyToken {
  id: string;
  tokenPrefix: string;
  userId: string;
  username: string;
  assetId: string;
  assetName?: string;
  driverKey?: string;
  envTier?: string;
  databaseName: string;
  accessMode: 'read' | 'write';
  protocolKind: string;
  tokenState: 'active' | 'revoked' | 'expired';
  expireMs: number;
  connCount: number;
  lastUsedMs: number;
  createdMs: number;
}

export interface WireProxyActiveSession {
  id: string;
  protocol: string;
  tokenId: string;
  username: string;
  assetId: string;
  assetName: string;
  database: string;
  accessMode: string;
  clientAddr: string;
  startedMs: number;
  commandCount: number;
}

export interface EdgeAgent {
  id: string;
  agentName: string;
  zoneId: string;
  agentState: 'offline' | 'online' | 'disabled' | string;
  agentVer?: string;
  hostName?: string;
  remoteIp?: string;
  activeTunnels: number;
  lastHbMs: number;
  remark?: string;
  createdMs: number;
  updatedMs: number;
}

export interface GlobalSearchItem {
  key: string;
  scope: 'table' | 'column' | 'object';
  assetId: string;
  assetName: string;
  driverKey: string;
  envTier: EnvTier;
  database: string;
  schema: string;
  parentTable?: string;
  name: string;
  detail: string;
  comment?: string;
  primaryKey?: boolean;
  kind: 'table' | 'view' | 'column' | string;
}

export interface GlobalSearchResponse {
  items: GlobalSearchItem[];
  total: number;
  scannedAssets: number;
  truncated: boolean;
}

export interface ParsedImportFileResponse {
  format: 'xlsx' | 'csv' | 'tsv' | 'json' | 'sql' | string;
  fileName: string;
  sheets?: string[];
  selectedSheet?: string;
  columns: string[];
  rows: string[][];
  totalRows: number;
  truncated: boolean;
  statements?: string[];
}

export interface TicketDMLSnapshot {
  id: string;
  ticketId: string;
  assetId: string;
  databaseName?: string;
  schemaName?: string;
  tableName: string;
  operation: 'UPDATE' | 'DELETE' | string;
  rowCount: number;
  rollbackSql: string;
  createdMs: number;
}

export interface ReleaseStage {
  stageIndex: number;
  stageName: string;
  envTier: string;
  assetId: string;
  assetName?: string;
  database?: string;
  schema?: string;
  ticketId?: string;
  ticketNo?: string;
  stageState: 'pending' | 'active' | 'succeeded' | 'failed' | 'skipped' | string;
  executedMs?: number;
}

export interface ReleasePipeline {
  id: string;
  releaseNo: string;
  title: string;
  description?: string;
  ticketKind: string;
  sqlScript: string;
  stages: ReleaseStage[];
  curStage: number;
  releaseState: 'running' | 'completed' | 'failed' | 'aborted' | string;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

export interface SchemaDriftDiff {
  kind:
    | 'missing_table'
    | 'extra_table'
    | 'missing_column'
    | 'extra_column'
    | 'column_type_mismatch'
    | 'nullable_mismatch'
    | string;
  table: string;
  column?: string;
  baselineVal?: string;
  targetVal?: string;
  detail: string;
}

export interface SchemaDriftCheck {
  id: string;
  name: string;
  baselineAssetId: string;
  baselineDb?: string;
  baselineSchema?: string;
  targetAssetId: string;
  targetDb?: string;
  targetSchema?: string;
  cronExpr?: string;
  notifyChannelId?: string;
  enabled: boolean;
  lastState: 'clean' | 'drifted' | 'error' | 'never' | string;
  lastDriftCount: number;
  diffs: SchemaDriftDiff[];
  lastRunMs: number;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

export interface DataArchiveJob {
  id: string;
  name: string;
  assetId: string;
  databaseName?: string;
  schemaName?: string;
  sourceTable: string;
  targetTable: string;
  timeColumn: string;
  retainDays: number;
  extraWhere?: string;
  batchSize: number;
  sleepMs: number;
  deleteSource: boolean;
  cronExpr?: string;
  enabled: boolean;
  lastState: 'succeeded' | 'dry_run' | 'failed' | 'never' | string;
  lastArchivedRows: number;
  lastDeletedRows: number;
  lastError?: string;
  lastRunMs: number;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface SlowSQLFingerprint {
  digest: string;
  fingerprint: string;
  sampleSql: string;
  execCount: number;
  totalTimeMs: number;
  avgTimeMs: number;
  maxTimeMs: number;
  rowsExamined: number;
  totalTimePct: number;
  optimizationHint: string;
}

export interface SlowSQLFingerprintsResponse {
  assetId: string;
  totalTimeMs: number;
  items: SlowSQLFingerprint[];
}

export interface TableStorageStatItem {
  schema: string;
  table: string;
  rowEstimate: number;
  dataBytes: number;
  indexBytes: number;
  totalBytes: number;
  deadTuples: number;
  bloatPct: number;
}

export interface TableStorageStatsSummary {
  totalTables: number;
  totalBytes: number;
  totalDataBytes: number;
  totalIndexBytes: number;
  highBloatCount: number;
}

export interface TableStorageStatsResponse {
  assetId: string;
  driverKey: string;
  supported: boolean;
  note?: string;
  summary: TableStorageStatsSummary;
  items: TableStorageStatItem[];
}

export interface LDAPProviderConfig {
  enabled: boolean;
  host: string;
  port: number;
  useTls: boolean;
  baseDn: string;
  bindUserFmt: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface OIDCProviderConfig {
  enabled: boolean;
  issuer: string;
  clientId: string;
  clientSecret?: string;
  tokenEndpoint: string;
  userInfoUrl: string;
  redirectUri: string;
  roleMapping: Record<string, string>;
  defaultRole: string;
}

export interface AuthProviderConfig {
  ldap: LDAPProviderConfig;
  oidc: OIDCProviderConfig;
}

export interface PublicAuthProviders {
  ldapEnabled: boolean;
  oidcEnabled: boolean;
  oidcAuthorizeUrl?: string;
  oidcClientId?: string;
  oidcRedirectUri?: string;
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
}

export interface SecurityPolicy {
  ipAllowlistEnabled: boolean;
  ipAllowlistCidrs: string[];
  enforceMfaForAdmins: boolean;
  enforceMfaAllUsers: boolean;
  exportRateLimitPerHour: number;
  maxQueryRowsAlert: number;
  notifyChannelId?: string;
}

export interface DataAccessPolicy {
  id: string;
  name: string;
  assetId?: string;
  databaseName?: string;
  schemaName?: string;
  tableName?: string;
  subjectType: 'role' | 'user' | string;
  subjectId: string;
  deniedColumns: string[];
  rowFilterExpr?: string;
  enabled: boolean;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface ComplianceReportStat {
  key: string;
  count: number;
}

export interface ComplianceReport {
  fromMs: number;
  toMs: number;
  totalEvents: number;
  highRiskCount: number;
  failedLogins: number;
  ticketOps: number;
  queryOps: number;
  sshOps: number;
  byOpKind: ComplianceReportStat[];
  byRiskLevel: ComplianceReportStat[];
  topUsers: ComplianceReportStat[];
  highRiskEvents: AuditLogItem[];
}

export interface WatermarkTraceResponse {
  query: string;
  parsedTokens: {
    ips?: string[];
    dates?: string[];
    terms?: string[];
  };
  matchedUsers: UserItem[];
  events: AuditLogItem[];
  summary: string;
}

export interface WorkerLaneStats {
  name: string;
  connected: boolean;
  inFlight: number;
  totalCalls: number;
  totalErrors: number;
  reconnects: number;
}

export interface DistLockItem {
  lockKey: string;
  ownerId: string;
  leaseUntilMs: number;
  updatedMs: number;
}

export interface HaClusterStatus {
  nodeId: string;
  hostname: string;
  dbDriver: string;
  haReady: boolean;
  uptimeSec: number;
  goroutines: number;
  sseSubscribers: number;
  activeSshSessions: number;
  workerPool?: {
    socketPath?: string;
    lanes?: WorkerLaneStats[];
  };
  distLocks: DistLockItem[];
}

export interface SecurityPolicy {
  requireMfaForSensitiveOps?: boolean;
  mfaStepUpTtlMinutes?: number;
}

export interface SiemConfig {
  enabled: boolean;
  syslogEnabled: boolean;
  syslogProtocol: 'udp' | 'tcp';
  syslogAddr: string;
  syslogFormat: 'rfc5424' | 'cef';
  webhookEnabled: boolean;
  webhookUrl: string;
  webhookToken?: string;
  webhookTokenSet?: boolean;
  minRiskLevel: 'low' | 'medium' | 'high';
  opKinds: string[];
}

export interface SiemStats {
  sentTotal: number;
  failedTotal: number;
  droppedTotal: number;
  lastSentMs: number;
  lastError?: string;
}

export interface SiemConfigResponse {
  config: SiemConfig;
  stats: SiemStats;
}

export interface PiiAutoScanConfig {
  enabled: boolean;
  intervalHours: number;
  assetIds: string[];
  sampleRows: number;
  maxSampleTables: number;
  autoEnableMask: boolean;
  lastRunMs?: number;
  lastRunSummary?: string;
  lastNewCount?: number;
}

export interface OpenApiDocument {
  openapi: string;
  info: {
    title: string;
    version: string;
    description?: string;
  };
  servers?: Array<{ url: string; description?: string }>;
  tags?: Array<{ name: string }>;
  paths: Record<
    string,
    Record<
      string,
      {
        tags?: string[];
        summary?: string;
        description?: string;
        operationId?: string;
        parameters?: Array<{ name: string; in: string; required?: boolean; schema?: { type?: string } }>;
        responses?: Record<string, { description?: string }>;
      }
    >
  >;
}

// Track 1 (Governance Last-Mile) & Track 2 (D-Phase 2) extensions
export interface RedisBusStats {
  enabled: boolean;
  connected: boolean;
  addr?: string;
  channel?: string;
  publishedTotal: number;
  receivedTotal: number;
  errorsTotal: number;
  lastError?: string;
}

export interface HaClusterStatus {
  storageBackend?: string;
  s3Bucket?: string;
  redisBus?: RedisBusStats;
}

export interface TicketPostCheckItem {
  target: string;
  objectKind?: string;
  checkType: string;
  status: 'passed' | 'warning' | 'failed';
  summary: string;
}

export interface TicketPostCheckReport {
  status: 'passed' | 'warning' | 'failed';
  checkedAtMs: number;
  checkedBy?: string;
  summary: string;
  items: TicketPostCheckItem[];
}

export interface TicketPayload {
  postCheck?: TicketPostCheckReport;
  slaNotifiedAtMs?: number;
}

export interface TicketGovernancePolicy {
  pendingSlaHours: number;
  approvedValidHours: number;
  autoExpireApproved: boolean;
  escalationRoleCode: string;
  quickRejectReasons: string[];
}

export interface ApproverDelegation {
  id: string;
  delegatorId: string;
  delegatorName?: string;
  delegateId: string;
  delegateName?: string;
  startMs: number;
  endMs: number;
  reason?: string;
  enabled: boolean;
  createdMs: number;
}

export interface BatchApproveResult {
  succeeded: TicketItem[];
  failed: Array<{ ticketId: string; error: string }>;
  succeededCount: number;
  failedCount: number;
}

export interface GitOpsRepo {
  id: string;
  repoName: string;
  provider: 'github' | 'gitlab' | string;
  repoUrl?: string;
  targetBranch: string;
  sqlPathGlob: string;
  assetId: string;
  assetName?: string;
  databaseName?: string;
  schemaName?: string;
  webhookSecret?: string;
  webhookSecretSet?: boolean;
  commentApiToken?: string;
  commentTokenSet?: boolean;
  autoCreateTicket: boolean;
  enabled: boolean;
  createdMs: number;
  updatedMs: number;
}

export interface GitOpsRun {
  id: string;
  repoId: string;
  repoName: string;
  eventType: string;
  branch?: string;
  commitSha?: string;
  prNumber?: string;
  actorName?: string;
  filesCount: number;
  policyStatus: 'passed' | 'warning' | 'blocked' | string;
  summary: string;
  report?: {
    assetName?: string;
    envTier?: string;
    files?: Array<{ path: string; sql?: string }>;
    violations?: Array<{ ruleId: string; reason: string; action: string }>;
    objectDiffs?: ObjectDiffItem[];
    commentPosted?: boolean;
  };
  ticketId?: string;
  ticketNo?: string;
  createdMs: number;
}

export interface PamRotationPolicy {
  id: string;
  assetId: string;
  assetName?: string;
  driverKey?: string;
  envTier?: string;
  accountName: string;
  rotationDays: number;
  passwordLength: number;
  kickSessions: boolean;
  enabled: boolean;
  lastRotatedMs: number;
  lastStatus?: string;
  lastError?: string;
  nextDueMs: number;
  createdMs: number;
  updatedMs: number;
}

export interface PamRotationLog {
  id: string;
  policyId: string;
  assetId: string;
  assetName?: string;
  accountName: string;
  status: 'succeeded' | 'failed' | string;
  verified: boolean;
  kickedSessions: number;
  triggeredBy: string;
  message?: string;
  rotatedMs: number;
}

// Track A (Dev Productivity Suite) & Track B (D-Phase 3) extensions
export interface StegoWatermarkDecodeResult {
  decoded: {
    payload: {
      e: string;
      u?: string;
      n: string;
      a?: string;
      v?: string;
      i?: string;
      t: number;
    };
    signature: string;
    verified: boolean;
    method: 'zero_width' | 'sql_tag' | 'json_field' | string;
  };
  job?: ExportJobItem | null;
}

export interface BIReportParamDef {
  name: string;
  label?: string;
  kind: 'text' | 'number' | 'date' | 'select';
  defaultValue?: string;
  options?: string[];
  required?: boolean;
}

export interface BIReport {
  id: string;
  reportName: string;
  description?: string;
  assetId: string;
  assetName?: string;
  databaseName?: string;
  schemaName?: string;
  sqlText: string;
  params: BIReportParamDef[];
  chartKind: 'bar' | 'line' | 'area' | 'pie' | 'kpi' | 'table' | string;
  chartConfig?: Record<string, unknown>;
  refreshSec: number;
  isShared: boolean;
  shareToken?: string;
  createdBy: string;
  createdMs: number;
  updatedMs: number;
}

export interface BIReportRunResult {
  reportId: string;
  renderedSql: string;
  columns: string[];
  columnTypes: string[];
  rows: unknown[][];
  elapsedMs: number;
  truncated: boolean;
  maskedColumns?: string[];
  maskCount: number;
}

export interface GuacStatus {
  guacdAddr: string;
  reachable: boolean;
  activeSessions: number;
  error?: string;
}

export interface GuacActiveSession {
  sessionId: string;
  assetId: string;
  assetName: string;
  protocol: 'rdp' | 'vnc' | string;
  userId: string;
  username: string;
  startedMs: number;
  bytesIn: number;
  bytesOut: number;
}

export interface GuacSessionItem {
  id: string;
  assetId: string;
  assetName: string;
  protocol: 'rdp' | 'vnc' | string;
  userId: string;
  username: string;
  clientIp?: string;
  status: string;
  startedMs: number;
  endedMs: number;
  bytesIn: number;
  bytesOut: number;
  closeReason?: string;
}

export interface BackupDrillPlan {
  id: string;
  planName: string;
  sourceAssetId: string;
  sourceAssetName?: string;
  targetAssetId?: string;
  targetAssetName?: string;
  sourceDb?: string;
  sourceSchema?: string;
  drillKind: 'sandbox_sqlite' | 'target_asset' | string;
  verifySql?: string;
  minExpectedRows: number;
  intervalHours: number;
  enabled: boolean;
  lastRunMs: number;
  lastState?: string;
  lastRtoMs: number;
  nextDueMs: number;
  createdMs: number;
  updatedMs: number;
}

export interface BackupDrillRun {
  id: string;
  planId: string;
  planName: string;
  sourceAssetId: string;
  targetAssetId?: string;
  runState: 'passed' | 'failed' | string;
  restoreMs: number;
  verifyMs: number;
  rtoMs: number;
  tablesRestored: number;
  rowsVerified: number;
  triggeredBy: string;
  summary?: string;
  report?: Record<string, unknown>;
  startedMs: number;
  finishedMs: number;
}

export interface ExternalKmsConfig {
  enabled: boolean;
  addr: string;
  namespace?: string;
  mountPath: string;
  pathPrefix: string;
  token?: string;
  tokenSet?: boolean;
  syncPamRotations: boolean;
}

export interface TerraformExportResult {
  mainTf: string;
  variablesTf: string;
  counts?: {
    projects: number;
    envPolicies: number;
    assets: number;
    pamPolicies: number;
  };
}
