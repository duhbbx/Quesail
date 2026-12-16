export type EnvTier = 'dev' | 'test' | 'staging' | 'prod';
export type AssetKind = 'database' | 'ssh' | 'k8s' | 'object_storage';
export type TicketKind = 'sql_change' | 'data_export' | 'perm_grant';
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
}

export interface AuthUser {
  id: string;
  username: string;
  displayName: string;
  email?: string;
  authSource: 'local' | 'ldap' | 'oidc';
  isActive: boolean;
  mustResetPw?: boolean;
  roles: string[];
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
    canExport: boolean;
    maxExportRows: number;
    canSubmitTicket: boolean;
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
  createdMs: number;
  updatedMs: number;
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

export interface QueryResultResponse {
  columns: string[];
  columnTypes: string[];
  rows: Array<Array<string | number | boolean | null>>;
  affectedRows: number;
  elapsedMs: number;
  truncated: boolean;
  cellTruncated: boolean;
  maskedCount?: number;
  appliedEnvPolicy?: string;
  error?: string;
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
  approverType?: 'role' | 'users' | 'project_owner';
  approverRoles?: string[];
  approverUsers?: string[];
  conditionExpr?: string;
  isDefaultBranch?: boolean;
  ccChannel?: 'webhook' | 'email';
  ccTarget?: string;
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

export interface TicketApprovalRecord {
  id: string;
  ticketId: string;
  nodeId: string;
  approverId: string;
  approverName?: string;
  decision: 'approve' | 'reject' | 'transfer' | 'comment';
  remark?: string;
  decidedMs: number;
}

export interface TicketItem {
  id: string;
  ticketNo: string;
  ticketKind: TicketKind;
  projectId: string;
  assetId: string;
  assetName?: string;
  envTier: EnvTier;
  applicantId: string;
  applicantName?: string;
  workflowVerId: string;
  curNodeId: string;
  ticketState: TicketState;
  riskLevel: RiskLevel;
  title: string;
  payloadJson: {
    database?: string;
    sql?: string;
    exportFormat?: 'csv' | 'json' | 'xlsx';
    exportRowCap?: number;
    requestedCapabilities?: string[];
    expireHours?: number;
    reason?: string;
  };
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
  opKind: 'login' | 'query' | 'ticket' | 'ssh_cmd' | 'sftp' | 'rbac' | 'inspect' | 'server_ops';
  opAction: string;
  riskLevel: RiskLevel;
  clientIp: string;
  detailJson: Record<string, unknown>;
  createdMs: number;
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
