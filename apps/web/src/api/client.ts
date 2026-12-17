import type {
  ActiveSshSession,
  AiChatRequest,
  AiChatResponse,
  AiConfigResponse,
  AssetItem,
  AuditLogItem,
  AuthUser,
  CatalogNode,
  CatalogResponse,
  ConvertSqlResponse,
  CreateMigrationPayload,
  DbMonitorSnapshot,
  CompleteSqlResponse,
  DependenciesResponse,
  DesktopSyncBundle,
  DiagnoseSqlResponse,
  EnvPolicyItem,
  ExplainResponse,
  ExportJobItem,
  FormatSqlResponse,
  HealthResponse,
  InfraInspectResponse,
  InspectionReport,
  InspectionSchedule,
  MfaSetupResponse,
  MfaStatusResponse,
  MfaVerifyResponse,
  MigrationJobItem,
  NoSqlInspectResponse,
  NotificationChannel,
  ObjectSourceResponse,
  OptimizeSqlResponse,
  PolicyCheckResponse,
  ProjectItem,
  QuesailImportPayload,
  QuesailImportResult,
  QueryHistoryItem,
  QueryResultResponse,
  RedisCommandResponse,
  RedisKeysResponse,
  RedisValueResponse,
  RelatedTableImpact,
  RoleItem,
  RolePermissionMatrix,
  SavedQueryRecord,
  ScheduledSqlRunResult,
  ScheduledSqlTask,
  SchemaResponse,
  SemanticHighlightPreset,
  ServerOpsKind,
  ServerOpsResponse,
  SftpEntry,
  SlowSqlEntry,
  SshBatchExecResponse,
  SshCmdRule,
  SshCommandCheckResponse,
  SshPresetsResponse,
  SshRecordingItem,
  SshSessionWatchResponse,
  StatementImpact,
  SubmitTicketPayload,
  SymbolInfoResponse,
  TerminalColorPreset,
  TableDataCommitPayload,
  TableDataCommitResponse,
  TableDataQueryPayload,
  TableDataResponse,
  TableDdlPreviewPayload,
  TableDdlPreviewResponse,
  TableDetailResponse,
  TicketImpactReport,
  TicketItem,
  TicketPayload,
  TicketScheduleInfo,
  UserItem,
  WarmMetadataResponse,
  WorkflowTemplate,
  WorkflowValidationResponse,
  WorkflowVersion
} from '../types/api';
import {
  DEMO_ASCIICAST,
  DEMO_ASSETS,
  DEMO_AUDIT_LOGS,
  DEMO_ENV_POLICIES,
  DEMO_HEALTH,
  DEMO_INSPECTION_REPORTS,
  DEMO_MONITOR,
  DEMO_PROJECTS,
  DEMO_QUERY_HISTORY,
  DEMO_QUERY_RESULT,
  DEMO_RECORDINGS,
  DEMO_ROLES,
  DEMO_SCHEDULES,
  DEMO_SCHEMA,
  DEMO_SFTP_ENTRIES,
  DEMO_SLOW_SQL,
  DEMO_SSH_PRESETS,
  DEMO_SSH_RULES,
  DEMO_TICKETS,
  DEMO_USER,
  DEMO_USERS,
  DEMO_WORKFLOWS,
  commitDemoTableData,
  diagnoseDemoSql,
  executeDemoSql,
  formatDemoSql,
  getDemoExplainSql,
  getDemoObjectSource,
  getDemoServerOps,
  getDemoTableData,
  getDemoTableDetail,
  getDemoWorkbenchCatalog,
  previewDemoTableDdl
} from './demoData';

const TOKEN_KEY = 'quesail_access_token';
const DEMO_MODE_KEY = 'quesail_offline_preview';
const DEMO_USERS_STORAGE_KEY = 'quesail_demo_users_v1';

export class ApiError extends Error {
  status: number;
  constructor(status: number, message: string) {
    super(message);
    this.status = status;
  }
}

let refreshInFlight: Promise<string | null> | null = null;
let offlineListeners = new Set<(offline: boolean) => void>();
let isOfflineMode = localStorage.getItem(DEMO_MODE_KEY) === '1';

export function subscribeOfflineMode(fn: (offline: boolean) => void): () => void {
  offlineListeners.add(fn);
  return () => offlineListeners.delete(fn);
}

export function getOfflineMode(): boolean {
  return isOfflineMode;
}

export function setOfflineMode(val: boolean): void {
  isOfflineMode = val;
  if (val) {
    localStorage.setItem(DEMO_MODE_KEY, '1');
  } else {
    localStorage.removeItem(DEMO_MODE_KEY);
  }
  offlineListeners.forEach((fn) => fn(val));
}

export function getAccessToken(): string | null {
  return localStorage.getItem(TOKEN_KEY);
}

export function setAccessToken(token: string | null): void {
  if (token) {
    localStorage.setItem(TOKEN_KEY, token);
  } else {
    localStorage.removeItem(TOKEN_KEY);
  }
}

async function rotateRefreshToken(): Promise<string | null> {
  if (refreshInFlight) return refreshInFlight;
  refreshInFlight = (async () => {
    try {
      const res = await fetch('/api/v1/auth/refresh', {
        method: 'POST',
        credentials: 'include'
      });
      if (!res.ok) return null;
      const data = (await res.json()) as { accessToken?: string };
      if (data.accessToken) {
        setAccessToken(data.accessToken);
        return data.accessToken;
      }
      return null;
    } catch {
      return null;
    } finally {
      refreshInFlight = null;
    }
  })();
  return refreshInFlight;
}

async function request<T>(
  path: string,
  init: RequestInit = {},
  fallback?: () => T | Promise<T>
): Promise<T> {
  if (isOfflineMode && fallback) {
    return fallback();
  }

  const doFetch = async (token: string | null) => {
    const headers = new Headers(init.headers);
    if (!headers.has('Content-Type') && !(init.body instanceof FormData)) {
      headers.set('Content-Type', 'application/json');
    }
    if (token) {
      headers.set('Authorization', `Bearer ${token}`);
    }
    return fetch(`/api/v1${path}`, {
      ...init,
      headers,
      credentials: 'include'
    });
  };

  try {
    let res = await doFetch(getAccessToken());
    if (res.status === 401 && path !== '/auth/login' && path !== '/auth/bootstrap') {
      const refreshed = await rotateRefreshToken();
      if (refreshed) {
        res = await doFetch(refreshed);
      }
    }

    if (!res.ok) {
      const errText = await res.text().catch(() => res.statusText);
      // When backend proxy returns 502/503/504 or 404 from Vite dev server without Go API running, fall back smoothly if allowed
      if ((res.status === 502 || res.status === 503 || res.status === 504) && fallback) {
        setOfflineMode(true);
        return fallback();
      }
      let parsedMsg = errText;
      try {
        const errObj = JSON.parse(errText) as { error?: { message?: string } | string; message?: string };
        if (errObj?.error && typeof errObj.error === 'object' && typeof errObj.error.message === 'string') {
          parsedMsg = errObj.error.message;
        } else if (typeof errObj?.message === 'string') {
          parsedMsg = errObj.message;
        } else if (typeof errObj?.error === 'string') {
          parsedMsg = errObj.error;
        }
      } catch {
        // Keep raw errText when non-JSON
      }
      throw new ApiError(res.status, parsedMsg || `HTTP ${res.status}`);
    }

    setOfflineMode(false);
    if (res.status === 204) {
      return undefined as T;
    }
    const ct = res.headers.get('content-type') || '';
    if (ct.includes('application/json')) {
      return (await res.json()) as T;
    }
    return (await res.text()) as unknown as T;
  } catch (err) {
    if (err instanceof DOMException && err.name === 'AbortError') throw err;
    if ((err as { name?: string })?.name === 'AbortError') throw err;
    if (err instanceof ApiError) throw err;
    if (fallback) {
      setOfflineMode(true);
      return fallback();
    }
    throw err;
  }
}

function clone<T>(val: T): T {
  return JSON.parse(JSON.stringify(val)) as T;
}

function ensureItems<T>(res: { items?: T[] | null } | null | undefined): { items: T[] } {
  return { items: Array.isArray(res?.items) ? res.items : [] };
}

function resolveRoleNames(roleRefs: string[], roleList: RoleItem[]): string[] {
  const seen = new Set<string>();
  const out: string[] = [];
  for (const ref of roleRefs) {
    const found = roleList.find((r) => r.id === ref || r.roleCode === ref);
    const label = found ? found.roleName : ref;
    if (label && !seen.has(label)) {
      seen.add(label);
      out.push(label);
    }
  }
  return out;
}

function normalizeUserItem(raw: Record<string, unknown>, roleList: RoleItem[] = DEMO_ROLES): UserItem {
  const roleIds = Array.isArray(raw.roleIds)
    ? raw.roleIds.map(String).filter(Boolean)
    : Array.isArray(raw.roles)
    ? raw.roles.map(String).filter(Boolean)
    : [];
  const roleCodes = Array.isArray(raw.roleCodes) ? raw.roleCodes.map(String).filter(Boolean) : undefined;
  const rawNames = Array.isArray(raw.roleNames) ? raw.roleNames.map(String).filter(Boolean) : [];
  const roleNames = rawNames.length > 0 ? rawNames : resolveRoleNames(roleIds, roleList);
  return {
    id: String(raw.id || ''),
    username: String(raw.username || ''),
    displayName: String(raw.displayName || raw.username || ''),
    email: raw.email ? String(raw.email) : undefined,
    authSource: (raw.authSource || 'local') as UserItem['authSource'],
    isActive: raw.isActive !== undefined ? Boolean(raw.isActive) : true,
    mustResetPw: Boolean(raw.mustResetPw),
    roles: roleIds,
    roleIds,
    ...(roleCodes ? { roleCodes } : {}),
    roleNames,
    createdMs: Number(raw.createdMs || 0),
    updatedMs: Number(raw.updatedMs || 0)
  };
}

function loadDemoUsers(): UserItem[] {
  try {
    const stored = localStorage.getItem(DEMO_USERS_STORAGE_KEY);
    if (stored) {
      const parsed = JSON.parse(stored);
      if (Array.isArray(parsed) && parsed.length > 0) {
        return parsed.map((u) => normalizeUserItem(u as Record<string, unknown>, DEMO_ROLES));
      }
    }
  } catch {
    // Ignore storage read errors and fall back to seed data
  }
  return clone(DEMO_USERS).map((u) => normalizeUserItem(u as unknown as Record<string, unknown>, DEMO_ROLES));
}

function saveDemoUsers(users: UserItem[]): void {
  try {
    const safeList = users.map((u) => ({
      id: u.id,
      username: u.username,
      displayName: u.displayName,
      email: u.email,
      authSource: u.authSource,
      isActive: u.isActive,
      mustResetPw: u.mustResetPw,
      roles: u.roleIds ?? u.roles ?? [],
      roleIds: u.roleIds ?? u.roles ?? [],
      roleNames: u.roleNames ?? [],
      createdMs: u.createdMs,
      updatedMs: u.updatedMs
    }));
    localStorage.setItem(DEMO_USERS_STORAGE_KEY, JSON.stringify(safeList));
  } catch {
    // Ignore storage quota errors
  }
}

// Local mutable store for seamless offline preview interactions
const previewStore = {
  users: loadDemoUsers(),
  roles: clone(DEMO_ROLES),
  projects: clone(DEMO_PROJECTS),
  assets: clone(DEMO_ASSETS),
  envPolicies: clone(DEMO_ENV_POLICIES),
  sshRules: clone(DEMO_SSH_RULES),
  workflows: clone(DEMO_WORKFLOWS),
  tickets: clone(DEMO_TICKETS),
  reports: clone(DEMO_INSPECTION_REPORTS),
  schedules: clone(DEMO_SCHEDULES),
  auditLogs: clone(DEMO_AUDIT_LOGS),
  recordings: clone(DEMO_RECORDINGS),
  monitor: clone(DEMO_MONITOR),
  queryHistory: clone(DEMO_QUERY_HISTORY),
  exports: [
    {
      id: 'exp-demo-1',
      assetId: 'asset-pg-prod',
      assetName: 'prod-orders-pg16',
      database: 'orders_prod',
      sql: 'SELECT id, order_no, customer_phone, email, status, amount_cents FROM public.orders ORDER BY id DESC LIMIT 200;',
      format: 'csv',
      status: 'completed',
      rowCount: 200,
      fileBytes: 18432,
      fileName: 'orders_masked_demo.csv',
      createdBy: 'admin',
      createdMs: Date.now() - 3600_000,
      completedMs: Date.now() - 3598_000
    }
  ] as ExportJobItem[],
  scheduledSql: [
    {
      id: 'sched-sql-1',
      name: '每日异常订单巡检汇总',
      assetId: 'asset-pg-prod',
      assetName: 'prod-orders-pg16',
      database: 'orders_prod',
      sql: "SELECT status, COUNT(*) AS cnt FROM public.orders WHERE created_at >= now() - interval '1 day' GROUP BY status;",
      cronExpr: '0 8 * * *',
      channelId: 'ch-feishu-1',
      channelName: '核心运维飞书群',
      isEnabled: true,
      lastStatus: 'succeeded',
      lastRunMs: Date.now() - 7200_000,
      lastMessage: '返回 4 行结果并已推送到飞书机器人',
      createdMs: Date.now() - 86400_000
    }
  ] as ScheduledSqlTask[],
  notificationChannels: [
    {
      id: 'ch-feishu-1',
      name: '核心运维飞书群',
      kind: 'feishu',
      webhookUrl: 'https://open.feishu.cn/open-apis/bot/v2/hook/demo-token',
      isEnabled: true,
      createdMs: Date.now() - 86400_000 * 3
    },
    {
      id: 'ch-dingtalk-1',
      name: 'DBA 值班钉钉告警',
      kind: 'dingtalk',
      webhookUrl: 'https://oapi.dingtalk.com/robot/send?access_token=demo-token',
      isEnabled: true,
      createdMs: Date.now() - 86400_000 * 2
    }
  ] as NotificationChannel[],
  mfaStatus: {
    enabled: false,
    issuer: 'Quesail Platform',
    account: 'admin@quesail.local',
    recoveryCodesRemaining: 0,
    updatedMs: Date.now()
  } as MfaStatusResponse,
  activeSshSessions: [
    {
      id: 'ssh-sess-101',
      assetId: 'asset-ssh-prod',
      assetName: 'prod-app-node-01',
      host: '10.20.1.18',
      username: 'opsadmin',
      clientIp: '192.168.10.25',
      startedMs: Date.now() - 420_000,
      lastActiveMs: Date.now() - 3_000,
      status: 'active'
    }
  ] as ActiveSshSession[]
};

type RawRecord = Record<string, any>;

function mapMaskStrategy(kind?: string): RolePermissionMatrix['maskingRules'][number]['strategy'] {
  switch (kind) {
    case 'mobile_phone':
    case 'phone':
      return 'phone';
    case 'id_card':
      return 'id_card';
    case 'email':
      return 'email';
    case 'bank_card':
      return 'bank_card';
    case 'secret_token':
    case 'secret':
      return 'secret';
    default:
      return 'full_mask';
  }
}

function normalizeMaskingRules(rawRules: unknown): RolePermissionMatrix['maskingRules'] {
  if (!Array.isArray(rawRules)) return [];
  return rawRules.map((r: RawRecord) => ({
    fieldPattern: String(r.fieldPattern ?? r.columnNamePattern ?? '*'),
    strategy: mapMaskStrategy(r.strategy ?? r.kind)
  }));
}

function normalizeMenus(rawMenus: unknown, isSuperAdmin: boolean): string[] {
  const base = Array.isArray(rawMenus) ? rawMenus.map((m) => String(m)) : [];
  const set = new Set(base);
  if (set.has('ssh') || set.has('sftp') || set.has('server_ops')) {
    set.add('ops');
  }
  if (set.has('assets') || set.has('projects') || set.has('users') || set.has('roles') || set.has('policies') || set.has('settings')) {
    set.add('admin');
  }
  if (set.has('inspections')) {
    set.add('diagnostics');
  }
  if (isSuperAdmin) {
    ['workbench', 'tickets', 'workflows', 'diagnostics', 'ops', 'audit', 'admin'].forEach((m) => set.add(m));
  }
  return Array.from(set);
}

function normalizeCapabilities(rawCaps: unknown, isSuperAdmin: boolean): RolePermissionMatrix['capabilities'] {
  if (rawCaps && !Array.isArray(rawCaps) && typeof rawCaps === 'object') {
    const obj = rawCaps as RawRecord;
    return {
      canQuery: isSuperAdmin || Boolean(obj.canQuery),
      canWriteDirect: isSuperAdmin || Boolean(obj.canWriteDirect),
      canExport: isSuperAdmin || Boolean(obj.canExport),
      maxExportRows: typeof obj.maxExportRows === 'number' ? obj.maxExportRows : isSuperAdmin ? 50000 : 10000,
      canSubmitTicket: isSuperAdmin || Boolean(obj.canSubmitTicket),
      canApproveTicket: isSuperAdmin || Boolean(obj.canApproveTicket),
      canExecuteTicket: isSuperAdmin || Boolean(obj.canExecuteTicket),
      canUseSsh: isSuperAdmin || Boolean(obj.canUseSsh),
      canSftpRead: isSuperAdmin || Boolean(obj.canSftpRead),
      canSftpWrite: isSuperAdmin || Boolean(obj.canSftpWrite),
      canServerOps: isSuperAdmin || Boolean(obj.canServerOps),
      canKillSession: isSuperAdmin || Boolean(obj.canKillSession),
      canManageUsers: isSuperAdmin || Boolean(obj.canManageUsers),
      canManageRoles: isSuperAdmin || Boolean(obj.canManageRoles),
      canManageAssets: isSuperAdmin || Boolean(obj.canManageAssets),
      canManageWorkflows: isSuperAdmin || Boolean(obj.canManageWorkflows),
      canViewAudit: isSuperAdmin || Boolean(obj.canViewAudit)
    };
  }

  const capList = Array.isArray(rawCaps) ? rawCaps.map((c) => String(c)) : [];
  const has = (key: string) => isSuperAdmin || capList.includes(key);

  return {
    canQuery: has('query:read'),
    canWriteDirect: has('query:write_direct'),
    canExport: has('export:direct'),
    maxExportRows: isSuperAdmin ? 50000 : 10000,
    canSubmitTicket: has('ticket:submit_sql') || has('ticket:submit_export') || has('ticket:submit_perm'),
    canApproveTicket: has('ticket:approve'),
    canExecuteTicket: has('ticket:execute'),
    canUseSsh: has('ssh:connect'),
    canSftpRead: has('sftp:read'),
    canSftpWrite: has('sftp:write') || has('sftp:delete'),
    canServerOps: has('server_ops:read') || has('server_ops:control'),
    canKillSession: has('diagnostics:kill_session'),
    canManageUsers: has('users:manage'),
    canManageRoles: has('roles:manage'),
    canManageAssets: has('assets:manage'),
    canManageWorkflows: has('workflows:manage'),
    canViewAudit: has('audit:read')
  };
}

function normalizeRolePermissions(rawPerms: RawRecord | undefined, isSuperAdmin = false): RolePermissionMatrix {
  const p = rawPerms || {};
  return {
    menus: normalizeMenus(p.menus, isSuperAdmin),
    assetScopes: Array.isArray(p.assetScopes) ? p.assetScopes : [],
    capabilities: normalizeCapabilities(p.capabilities, isSuperAdmin),
    maskingRules: normalizeMaskingRules(p.maskingRules)
  };
}

function normalizeRoleItem(raw: RawRecord): RoleItem {
  const isSuper = raw.roleCode === 'super_admin';
  return {
    id: String(raw.id || ''),
    roleCode: String(raw.roleCode || ''),
    roleName: String(raw.roleName || ''),
    isBuiltin: Boolean(raw.isBuiltin),
    perms: normalizeRolePermissions(raw.perms, isSuper),
    createdMs: Number(raw.createdMs || 0),
    updatedMs: Number(raw.updatedMs || 0)
  };
}

export function normalizeAuthUser(rawInput: unknown): AuthUser {
  const raw = (rawInput || {}) as RawRecord;
  const baseUser = (raw.user && typeof raw.user === 'object' ? raw.user : raw) as RawRecord;

  const rawRoles = Array.isArray(raw.roles)
    ? raw.roles
    : Array.isArray(baseUser.roles)
    ? baseUser.roles
    : [];

  const roleCodes = rawRoles
    .map((r: unknown) => {
      if (typeof r === 'string') return r;
      if (r && typeof r === 'object') {
        const ro = r as RawRecord;
        return String(ro.roleCode ?? ro.code ?? '');
      }
      return '';
    })
    .filter(Boolean);

  const isSuperAdmin = Boolean(raw.isSuperAdmin || baseUser.isSuperAdmin || roleCodes.includes('super_admin'));
  if (isSuperAdmin && !roleCodes.includes('super_admin')) {
    roleCodes.unshift('super_admin');
  }

  const rawCapList: string[] = Array.isArray(raw.capabilities)
    ? raw.capabilities.map(String)
    : Array.isArray(raw.permissions?.capabilities)
    ? raw.permissions.capabilities.map(String)
    : [];

  const permissions: RolePermissionMatrix = raw.permissions && !Array.isArray(raw.permissions.capabilities)
    ? {
        menus: normalizeMenus(raw.permissions.menus, isSuperAdmin),
        assetScopes: Array.isArray(raw.permissions.assetScopes) ? raw.permissions.assetScopes : [],
        capabilities: normalizeCapabilities(raw.permissions.capabilities, isSuperAdmin),
        maskingRules: normalizeMaskingRules(raw.permissions.maskingRules)
      }
    : {
        menus: normalizeMenus(raw.menus ?? raw.permissions?.menus, isSuperAdmin),
        assetScopes: Array.isArray(raw.assetScopes) ? raw.assetScopes : [],
        capabilities: normalizeCapabilities(raw.capabilities ?? raw.permissions?.capabilities, isSuperAdmin),
        maskingRules: normalizeMaskingRules(raw.maskingRules ?? raw.permissions?.maskingRules)
      };

  return {
    id: String(baseUser.id || ''),
    username: String(baseUser.username || ''),
    displayName: String(baseUser.displayName || baseUser.username || ''),
    email: baseUser.email ? String(baseUser.email) : undefined,
    authSource: (baseUser.authSource || 'local') as AuthUser['authSource'],
    isActive: baseUser.isActive !== undefined ? Boolean(baseUser.isActive) : true,
    mustResetPw: Boolean(baseUser.mustResetPw),
    isSuperAdmin,
    roles: roleCodes,
    rawCapabilities: rawCapList,
    permissions
  };
}

function normalizeTicket(rawInput: unknown): TicketItem {
  const raw = (rawInput || {}) as RawRecord;
  const t = (raw.ticket && typeof raw.ticket === 'object' ? raw.ticket : raw) as RawRecord;
  const rawPayload = ((t.payload && typeof t.payload === 'object' ? t.payload : t.payloadJson) || {}) as RawRecord;
  const payloadObj: TicketPayload = {
    ...(rawPayload as TicketPayload),
    impact: rawPayload.impact ? normalizeTicketImpact(rawPayload.impact) : undefined
  };
  const wfVer = raw.workflowVersion as RawRecord | undefined;
  const wfGraph = t.workflowGraph ?? wfVer?.graph ?? wfVer?.graphJson;
  const approvals = Array.isArray(t.approvals)
    ? t.approvals
    : Array.isArray(raw.approvals)
    ? raw.approvals
    : [];
  const baseAsset = !t.assetName && t.assetId ? previewStore.assets.find((a) => a.id === t.assetId) : undefined;
  return {
    ...(t as unknown as TicketItem),
    assetName: t.assetName || baseAsset?.assetName,
    payload: payloadObj,
    payloadJson: payloadObj,
    policyJson: t.policyJson ?? t.policy,
    execLogJson: t.execLogJson ?? t.execLog,
    workflowGraph: wfGraph,
    approvals
  };
}

function splitSqlStatementsSafe(sqlText: string): string[] {
  const out: string[] = [];
  let start = 0;
  let inSingle = false;
  let inDouble = false;
  let inBacktick = false;
  let inLineComment = false;
  let inBlockComment = false;

  for (let i = 0; i < sqlText.length; i++) {
    const ch = sqlText[i];
    const nxt = sqlText[i + 1] || '';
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
    if (!inSingle && !inDouble && !inBacktick) {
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
        const piece = sqlText.slice(start, i).trim();
        if (piece) out.push(piece);
        start = i + 1;
        continue;
      }
    }
    if (ch === "'" && !inDouble && !inBacktick) {
      if (inSingle && nxt === "'") i++;
      else inSingle = !inSingle;
    } else if (ch === '"' && !inSingle && !inBacktick) {
      inDouble = !inDouble;
    } else if (ch === '`' && !inSingle && !inDouble) {
      inBacktick = !inBacktick;
    }
  }
  const tail = sqlText.slice(start).trim();
  if (tail) out.push(tail);
  return out;
}

function stripLeadingSqlComments(stmt: string): string {
  let s = stmt.trimStart();
  while (s.length > 0) {
    if (s.startsWith('--')) {
      const nl = s.indexOf('\n');
      s = nl >= 0 ? s.slice(nl + 1).trimStart() : '';
    } else if (s.startsWith('/*')) {
      const end = s.indexOf('*/');
      s = end >= 0 ? s.slice(end + 2).trimStart() : '';
    } else {
      break;
    }
  }
  return s.trim();
}

function countInsertValueTuples(stmt: string): number {
  let depth = 0;
  let inSingle = false;
  let inDouble = false;
  let inBacktick = false;
  let inLineComment = false;
  let inBlockComment = false;
  let valuesPos = -1;

  for (let i = 0; i < stmt.length; i++) {
    const ch = stmt[i];
    const nxt = stmt[i + 1] || '';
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
    if (!inSingle && !inDouble && !inBacktick) {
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
    }
    if (ch === "'" && !inDouble && !inBacktick) {
      if (inSingle && nxt === "'") i++;
      else inSingle = !inSingle;
      continue;
    }
    if (ch === '"' && !inSingle && !inBacktick) {
      inDouble = !inDouble;
      continue;
    }
    if (ch === '`' && !inSingle && !inDouble) {
      inBacktick = !inBacktick;
      continue;
    }
    if (inSingle || inDouble || inBacktick) continue;

    if (ch === '(') {
      depth++;
      continue;
    }
    if (ch === ')') {
      if (depth > 0) depth--;
      continue;
    }
    if (depth === 0 && /[a-zA-Z]/.test(ch)) {
      const prev = i > 0 ? stmt[i - 1] : '';
      if (!/[a-zA-Z0-9_$]/.test(prev)) {
        const tail = stmt.slice(i);
        const m = /^(VALUES|VALUE)\b/i.exec(tail);
        if (m) {
          valuesPos = i + m[0].length;
          break;
        }
      }
    }
  }

  if (valuesPos < 0) return 0;

  let tupleCount = 0;
  depth = 0;
  inSingle = false;
  inDouble = false;
  inBacktick = false;
  inLineComment = false;
  inBlockComment = false;

  for (let i = valuesPos; i < stmt.length; i++) {
    const ch = stmt[i];
    const nxt = stmt[i + 1] || '';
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
    if (!inSingle && !inDouble && !inBacktick) {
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
    }
    if (ch === "'" && !inDouble && !inBacktick) {
      if (inSingle && nxt === "'") i++;
      else inSingle = !inSingle;
      continue;
    }
    if (ch === '"' && !inSingle && !inBacktick) {
      inDouble = !inDouble;
      continue;
    }
    if (ch === '`' && !inSingle && !inDouble) {
      inBacktick = !inBacktick;
      continue;
    }
    if (inSingle || inDouble || inBacktick) continue;

    if (depth === 0 && /[a-zA-Z]/.test(ch)) {
      const prev = i > 0 ? stmt[i - 1] : '';
      if (!/[a-zA-Z0-9_$]/.test(prev)) {
        if (/^(ON|RETURNING)\b/i.test(stmt.slice(i))) {
          break;
        }
      }
    }

    if (ch === '(') {
      if (depth === 0) tupleCount++;
      depth++;
    } else if (ch === ')' && depth > 0) {
      depth--;
    }
  }

  return tupleCount;
}

function normalizeTicketImpact(rawInput: unknown): TicketImpactReport {
  const raw = (rawInput || {}) as RawRecord;
  const rawStatements = Array.isArray(raw.statements) ? (raw.statements as RawRecord[]) : [];
  const collectedRelated: RelatedTableImpact[] = [];
  const seenRelated = new Set<string>();
  const pushRelated = (r: RawRecord) => {
    const table = String(r.table ?? r.tableName ?? '').trim();
    const relation = String(r.relation ?? r.relationKind ?? 'related').trim();
    const constraintName = r.constraintName ? String(r.constraintName) : undefined;
    const key = `${relation.toLowerCase()}|${table.toLowerCase()}|${(constraintName || '').toLowerCase()}`;
    if (!table || seenRelated.has(key)) return;
    seenRelated.add(key);
    const estRaw = r.estimatedRows;
    collectedRelated.push({
      table,
      relation,
      constraintName,
      estimatedRows: typeof estRaw === 'number' && estRaw >= 0 ? estRaw : undefined,
      detail: r.detail ? String(r.detail) : undefined
    });
  };

  if (Array.isArray(raw.relatedImpacts)) {
    (raw.relatedImpacts as RawRecord[]).forEach(pushRelated);
  }

  const statements: StatementImpact[] = rawStatements.map((s, idx) => {
    const opRaw = String(s.operation ?? s.kind ?? 'OTHER').toUpperCase();
    const operation = opRaw === 'OTHER' ? 'SQL' : opRaw;
    const needsWhere = operation === 'UPDATE' || operation === 'DELETE';
    const hasWhere = needsWhere ? Boolean(s.hasWhere ?? s.hasWhereClause) : true;
    const estMode = String(s.estimationMode || '');
    const estimated =
      s.estimated !== undefined
        ? Boolean(s.estimated)
        : !['exact_count', 'values_count', 'ddl', 'select'].includes(estMode);
    if (Array.isArray(s.relatedImpacts)) {
      (s.relatedImpacts as RawRecord[]).forEach(pushRelated);
    }
    return {
      statementIndex: Number(s.statementIndex ?? s.index ?? idx),
      operation,
      targetTable: String(s.targetTable ?? ''),
      affectedRows: Number(s.affectedRows ?? 0),
      estimated,
      hasWhere,
      warning: (s.warning ?? s.riskWarning) ? String(s.warning ?? s.riskWarning) : undefined
    };
  });

  const hasMissingWhere =
    typeof raw.hasMissingWhere === 'boolean'
      ? raw.hasMissingWhere
      : statements.some((s) => (s.operation === 'UPDATE' || s.operation === 'DELETE') && !s.hasWhere);

  const exactCount =
    typeof raw.exactCount === 'boolean'
      ? raw.exactCount
      : statements.length > 0 && statements.every((s) => !s.estimated && s.affectedRows >= 0);

  const warnings: string[] = Array.isArray(raw.warnings) ? raw.warnings.map(String) : [];
  if (warnings.length === 0) {
    if (hasMissingWhere) {
      warnings.push('存在缺少 WHERE 条件的更新或删除语句，可能导致全表行受影响');
    }
    for (const s of statements) {
      if (s.warning && !warnings.includes(s.warning)) {
        warnings.push(s.warning);
      }
    }
  }

  return {
    totalAffectedRows: Number(raw.totalAffectedRows ?? 0),
    exactCount,
    hasMissingWhere,
    warnings,
    statements,
    relatedImpacts: collectedRelated,
    analyzedAtMs: Number(raw.analyzedAtMs ?? Date.now()),
    error: raw.error ? String(raw.error) : undefined
  };
}

function buildDemoTicketImpact(sqlText: string): TicketImpactReport {
  const stmts = splitSqlStatementsSafe(sqlText).filter((s) => stripLeadingSqlComments(s).length > 0);
  const statements: StatementImpact[] = stmts.map((stmt, idx) => {
    const clean = stripLeadingSqlComments(stmt);
    const firstWord = /^([a-zA-Z]+)/.exec(clean)?.[1]?.toUpperCase() || '';
    const tableMatch =
      /\b(?:FROM|UPDATE|INTO|TABLE|ON)\s+([a-zA-Z0-9_."`]+)/i.exec(clean)?.[1]?.replace(/["`]/g, '') || 'public.orders';

    if (firstWord === 'INSERT' || firstWord === 'REPLACE') {
      const tuples = countInsertValueTuples(clean);
      const isValues = tuples > 0;
      return {
        statementIndex: idx,
        operation: 'INSERT',
        targetTable: tableMatch,
        affectedRows: isValues ? tuples : 1,
        estimated: !isValues,
        hasWhere: true
      };
    }

    if (firstWord === 'DELETE' || firstWord === 'UPDATE') {
      const hasWhere = /\bWHERE\b/i.test(clean);
      return {
        statementIndex: idx,
        operation: firstWord,
        targetTable: tableMatch,
        affectedRows: hasWhere ? 1 : 12840,
        estimated: !hasWhere,
        hasWhere,
        warning: !hasWhere ? '未检测到 WHERE 过滤条件，将影响全表数据' : undefined
      };
    }

    if (firstWord === 'TRUNCATE') {
      return {
        statementIndex: idx,
        operation: 'TRUNCATE',
        targetTable: tableMatch,
        affectedRows: 12840,
        estimated: true,
        hasWhere: true,
        warning: 'TRUNCATE 将清空目标表全部数据'
      };
    }

    if (['ALTER', 'DROP', 'CREATE', 'RENAME'].includes(firstWord)) {
      return {
        statementIndex: idx,
        operation: 'DDL',
        targetTable: tableMatch,
        affectedRows: 0,
        estimated: false,
        hasWhere: true,
        warning: 'DDL 结构变更可能触发表锁或索引重建'
      };
    }

    if (['SELECT', 'WITH', 'SHOW', 'EXPLAIN', 'DESCRIBE', 'DESC'].includes(firstWord)) {
      return {
        statementIndex: idx,
        operation: 'SELECT',
        targetTable: tableMatch,
        affectedRows: 0,
        estimated: false,
        hasWhere: true
      };
    }

    return {
      statementIndex: idx,
      operation: firstWord || 'SQL',
      targetTable: tableMatch,
      affectedRows: 0,
      estimated: true,
      hasWhere: true
    };
  });

  const hasMissingWhere = statements.some((s) => (s.operation === 'UPDATE' || s.operation === 'DELETE') && !s.hasWhere);
  const totalAffectedRows = statements.reduce((sum, s) => sum + s.affectedRows, 0);
  const exactCount = statements.length > 0 && statements.every((s) => !s.estimated && s.affectedRows >= 0);
  const warnings: string[] = [];
  if (hasMissingWhere) {
    warnings.push('存在缺少 WHERE 条件的更新或删除语句，可能导致全表行受影响');
  }

  const hasCascadeCandidate = statements.some((s) =>
    ['UPDATE', 'DELETE', 'TRUNCATE', 'DDL'].includes(s.operation)
  );
  const hasDml = statements.some((s) => ['INSERT', 'UPDATE', 'DELETE', 'TRUNCATE', 'DDL'].includes(s.operation));
  const relatedImpacts: RelatedTableImpact[] = [];
  if (hasCascadeCandidate) {
    relatedImpacts.push({
      table: 'public.order_items',
      relation: 'foreign_key',
      estimatedRows: totalAffectedRows > 0 ? totalAffectedRows * 3 : 0,
      detail: '外键 fk_order_items_order_id 引用目标主表'
    });
  }
  if (hasDml) {
    relatedImpacts.push({
      table: 'public.v_daily_order_summary',
      relation: 'view',
      detail: '汇总视图依赖目标表字段'
    });
  }

  return {
    totalAffectedRows,
    exactCount,
    hasMissingWhere,
    warnings,
    statements,
    relatedImpacts,
    analyzedAtMs: Date.now()
  };
}

export const api = {
  health: async (): Promise<HealthResponse> => {
    const raw = await request<HealthResponse>('/health', { method: 'GET' }, () => DEMO_HEALTH);
    return {
      ...raw,
      bootstrapRequired: Boolean(raw.bootstrapRequired ?? raw.needsBootstrap)
    };
  },

  bootstrap: async (payload: {
    username: string;
    displayName: string;
    email?: string;
    password: string;
    authSource?: 'local' | 'ldap' | 'oidc';
  }): Promise<{ accessToken: string; user: AuthUser }> => {
    const mode = payload.authSource || 'local';
    const raw = await request<RawRecord>(
      '/auth/bootstrap',
      { method: 'POST', body: JSON.stringify({ ...payload, mode, authSource: mode }) },
      () => ({
        accessToken: 'preview-token',
        user: { ...DEMO_USER, username: payload.username, displayName: payload.displayName, email: payload.email }
      })
    );
    let accessToken = String(raw.accessToken || '');
    if (!accessToken && !isOfflineMode) {
      try {
        const loginRaw = await request<RawRecord>('/auth/login', {
          method: 'POST',
          body: JSON.stringify({ username: payload.username, password: payload.password, mode: 'local', authSource: 'local' })
        });
        accessToken = String(loginRaw.accessToken || '');
      } catch {
        // ignore if auto-login fails
      }
    }
    if (accessToken) {
      setAccessToken(accessToken);
    }
    const rawUser = raw.user ?? raw;
    let normalized = normalizeAuthUser(rawUser);
    if (!rawUser?.permissions && accessToken && !isOfflineMode) {
      try {
        normalized = await api.me();
      } catch {
        // fallback to normalized bootstrap user
      }
    }
    return { accessToken, user: normalized };
  },

  login: async (payload: {
    username: string;
    password: string;
    authSource?: 'local' | 'ldap' | 'oidc';
  }): Promise<{ accessToken: string; user: AuthUser }> => {
    const mode = payload.authSource || 'local';
    const raw = await request<RawRecord>(
      '/auth/login',
      { method: 'POST', body: JSON.stringify({ ...payload, mode, authSource: mode }) },
      () => ({
        accessToken: 'preview-token',
        user: { ...DEMO_USER, username: payload.username || 'admin' }
      })
    );
    const accessToken = String(raw.accessToken || '');
    if (accessToken) {
      setAccessToken(accessToken);
    }
    const rawUser = raw.user ?? raw;
    if (!rawUser?.permissions && accessToken && !isOfflineMode) {
      try {
        const me = await api.me();
        return { accessToken, user: me };
      } catch {
        // fallback to normalizing login payload user
      }
    }
    return { accessToken, user: normalizeAuthUser(rawUser) };
  },

  me: async (): Promise<AuthUser> => {
    const raw = await request<unknown>('/auth/me', { method: 'GET' }, () => DEMO_USER);
    return normalizeAuthUser(raw);
  },

  // Users & Roles & Projects
  listUsers: async (q?: string): Promise<{ items: UserItem[] }> => {
    const raw = await request<{ items?: RawRecord[] | null }>(
      `/users${q ? `?q=${encodeURIComponent(q)}` : ''}`,
      { method: 'GET' },
      () => ({
        items: previewStore.users.filter(
          (u) =>
            !q ||
            u.username.toLowerCase().includes(q.toLowerCase()) ||
            u.displayName.toLowerCase().includes(q.toLowerCase())
        )
      })
    );
    return {
      items: (Array.isArray(raw?.items) ? raw.items : []).map((u) => normalizeUserItem(u, previewStore.roles))
    };
  },

  createUser: async (
    payload: Partial<UserItem> & { password?: string; roleIds?: string[] }
  ): Promise<UserItem> => {
    const requestedRoleIds = Array.isArray(payload.roleIds)
      ? payload.roleIds
      : Array.isArray(payload.roles)
      ? payload.roles
      : [];
    const raw = await request<RawRecord>(
      '/users',
      { method: 'POST', body: JSON.stringify({ ...payload, roleIds: requestedRoleIds }) },
      () => {
        const username = String(payload.username || '').trim();
        if (!username) {
          throw new ApiError(400, '用户名不能为空');
        }
        if (previewStore.users.some((u) => u.username.toLowerCase() === username.toLowerCase())) {
          throw new ApiError(409, '用户名已存在');
        }
        const item: UserItem = {
          id: `user-${Date.now()}`,
          username,
          displayName: String(payload.displayName || username).trim(),
          email: payload.email ? String(payload.email).trim() : undefined,
          authSource: payload.authSource || 'local',
          isActive: payload.isActive ?? true,
          mustResetPw: payload.mustResetPw ?? true,
          roles: requestedRoleIds,
          roleIds: requestedRoleIds,
          roleNames: resolveRoleNames(requestedRoleIds, previewStore.roles),
          createdMs: Date.now(),
          updatedMs: Date.now()
        };
        previewStore.users.unshift(item);
        saveDemoUsers(previewStore.users);
        return item;
      }
    );
    return normalizeUserItem((raw.user ?? raw) as RawRecord, previewStore.roles);
  },

  updateUser: async (
    userId: string,
    payload: Partial<UserItem> & { password?: string; resetPassword?: string; roleIds?: string[]; replaceRoles?: boolean }
  ): Promise<UserItem> => {
    const raw = await request<RawRecord>(
      `/users/${userId}`,
      { method: 'PATCH', body: JSON.stringify(payload) },
      () => {
        const idx = previewStore.users.findIndex((u) => u.id === userId);
        if (idx < 0) {
          throw new ApiError(404, '用户不存在');
        }
        const cur = previewStore.users[idx];
        const nextRoleIds =
          payload.replaceRoles || payload.roleIds !== undefined
            ? Array.isArray(payload.roleIds)
              ? payload.roleIds
              : []
            : cur.roleIds ?? cur.roles ?? [];
        const next: UserItem = {
          ...cur,
          ...(payload.displayName !== undefined ? { displayName: payload.displayName } : {}),
          ...(payload.email !== undefined ? { email: payload.email } : {}),
          ...(payload.isActive !== undefined ? { isActive: payload.isActive } : {}),
          ...(payload.mustResetPw !== undefined ? { mustResetPw: payload.mustResetPw } : {}),
          roles: nextRoleIds,
          roleIds: nextRoleIds,
          roleNames: resolveRoleNames(nextRoleIds, previewStore.roles),
          updatedMs: Date.now()
        };
        previewStore.users[idx] = next;
        saveDemoUsers(previewStore.users);
        return next;
      }
    );
    return normalizeUserItem((raw.user ?? raw) as RawRecord, previewStore.roles);
  },

  listRoles: async (): Promise<{ items: RoleItem[] }> => {
    const raw = await request<{ items?: RawRecord[] | null }>('/roles', { method: 'GET' }, () => ({ items: previewStore.roles }));
    return {
      items: (Array.isArray(raw?.items) ? raw.items : []).map((r) => normalizeRoleItem(r))
    };
  },

  createRole: async (payload: Partial<RoleItem>): Promise<RoleItem> => {
    const raw = await request<RawRecord>('/roles', { method: 'POST', body: JSON.stringify(payload) }, () => {
      const item: RoleItem = {
        id: `role-${Date.now()}`,
        roleCode: payload.roleCode || `custom_${Date.now()}`,
        roleName: payload.roleName || '自定义角色',
        isBuiltin: false,
        perms: payload.perms || clone(DEMO_ROLES[2].perms),
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.roles.push(item);
      return item;
    });
    return normalizeRoleItem(raw.role ?? raw);
  },

  updateRole: async (roleId: string, payload: Partial<RoleItem>): Promise<RoleItem> => {
    const raw = await request<RawRecord>(`/roles/${roleId}`, { method: 'PATCH', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.roles.findIndex((r) => r.id === roleId);
      if (idx >= 0) {
        previewStore.roles[idx] = { ...previewStore.roles[idx], ...payload, updatedMs: Date.now() };
        return previewStore.roles[idx];
      }
      return previewStore.roles[0];
    });
    return normalizeRoleItem(raw.role ?? raw);
  },

  listProjects: async (): Promise<{ items: ProjectItem[] }> =>
    ensureItems(
      await request<{ items?: ProjectItem[] | null }>('/projects', { method: 'GET' }, () => ({ items: previewStore.projects }))
    ),

  createProject: async (payload: Partial<ProjectItem>): Promise<ProjectItem> => {
    const raw = await request<RawRecord>('/projects', { method: 'POST', body: JSON.stringify(payload) }, () => {
      const item: ProjectItem = {
        id: `proj-${Date.now()}`,
        projCode: payload.projCode || `proj_${Date.now()}`,
        projName: payload.projName || '新项目空间',
        remark: payload.remark,
        memberCount: 1,
        createdMs: Date.now()
      };
      previewStore.projects.push(item);
      return item;
    });
    return (raw.project ?? raw) as ProjectItem;
  },

  // Env policies & SSH high-risk rules
  listEnvPolicies: async (): Promise<{ items: EnvPolicyItem[] }> =>
    ensureItems(
      await request<{ items?: EnvPolicyItem[] | null }>('/env-policies', { method: 'GET' }, () => ({
        items: previewStore.envPolicies
      }))
    ),

  updateEnvPolicy: async (payload: EnvPolicyItem): Promise<EnvPolicyItem> => {
    const raw = await request<RawRecord>('/env-policies', { method: 'PUT', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.envPolicies.findIndex((p) => p.envTier === payload.envTier);
      if (idx >= 0) {
        previewStore.envPolicies[idx] = { ...payload, updatedMs: Date.now() };
        return previewStore.envPolicies[idx];
      }
      previewStore.envPolicies.push(payload);
      return payload;
    });
    return (raw.policy ?? raw) as EnvPolicyItem;
  },

  listSshCmdRules: async (): Promise<{ items: SshCmdRule[] }> =>
    ensureItems(
      await request<{ items?: SshCmdRule[] | null }>('/ssh-cmd-rules', { method: 'GET' }, () => ({ items: previewStore.sshRules }))
    ),

  saveSshCmdRule: async (payload: Partial<SshCmdRule>): Promise<SshCmdRule> => {
    const raw = await request<RawRecord>('/ssh-cmd-rules', { method: 'POST', body: JSON.stringify(payload) }, () => {
      if (payload.id) {
        const idx = previewStore.sshRules.findIndex((r) => r.id === payload.id);
        if (idx >= 0) {
          previewStore.sshRules[idx] = { ...previewStore.sshRules[idx], ...payload } as SshCmdRule;
          return previewStore.sshRules[idx];
        }
      }
      const created: SshCmdRule = {
        id: `rule-${Date.now()}`,
        ruleName: payload.ruleName || '新建拦截规则',
        pattern: payload.pattern || 'rm\\s+-rf',
        envTier: payload.envTier || 'prod',
        actionMode: payload.actionMode || 'confirm',
        isEnabled: payload.isEnabled ?? true,
        remark: payload.remark
      };
      previewStore.sshRules.unshift(created);
      return created;
    });
    return (raw.rule ?? raw) as SshCmdRule;
  },

  // Assets
  listAssets: async (): Promise<{ items: AssetItem[] }> =>
    ensureItems(
      await request<{ items?: AssetItem[] | null }>('/assets', { method: 'GET' }, () => ({ items: previewStore.assets }))
    ),

  createAsset: async (payload: Partial<AssetItem> & { secretPassword?: string; privateKey?: string }): Promise<AssetItem> => {
    const raw = await request<RawRecord>('/assets', { method: 'POST', body: JSON.stringify(payload) }, () => {
      const created: AssetItem = {
        id: `asset-${Date.now()}`,
        projectId: payload.projectId || 'proj-core',
        projectName: previewStore.projects.find((p) => p.id === payload.projectId)?.projName || '核心电商交易域',
        assetName: payload.assetName || 'new-asset',
        assetKind: payload.assetKind || 'database',
        driverKey: payload.driverKey || 'postgresql',
        envTier: payload.envTier || 'dev',
        host: payload.host || '127.0.0.1',
        port: payload.port ?? 5432,
        dbName: payload.dbName,
        username: payload.username,
        readOnly: payload.readOnly ?? false,
        recEnabled: payload.recEnabled ?? -1,
        hideEndpoint: Boolean(payload.hideEndpoint),
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.assets.push(created);
      return created;
    });
    return (raw.asset ?? raw) as AssetItem;
  },

  updateAsset: async (assetId: string, payload: Partial<AssetItem> & { secretPassword?: string }): Promise<AssetItem> => {
    const raw = await request<RawRecord>(`/assets/${assetId}`, { method: 'PATCH', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.assets.findIndex((a) => a.id === assetId);
      if (idx >= 0) {
        previewStore.assets[idx] = { ...previewStore.assets[idx], ...payload, updatedMs: Date.now() };
        return previewStore.assets[idx];
      }
      return previewStore.assets[0];
    });
    return (raw.asset ?? raw) as AssetItem;
  },

  deleteAsset: (assetId: string) =>
    request<void>(`/assets/${assetId}`, { method: 'DELETE' }, () => {
      previewStore.assets = previewStore.assets.filter((a) => a.id !== assetId);
    }),

  testAsset: (assetId: string) =>
    request<{ ok: boolean; latencyMs: number; message: string }>(
      `/assets/${assetId}/test`,
      { method: 'POST' },
      () => ({ ok: true, latencyMs: 12, message: 'TCP + 协议握手测试成功' })
    ),

  importQuesailConnections: (payload: QuesailImportPayload): Promise<QuesailImportResult> =>
    request<QuesailImportResult>(
      '/assets/import-quesail',
      {
        method: 'POST',
        body: JSON.stringify({
          groups: payload.groups || [],
          connections: payload.connections || [],
          rewriteLocalhostToDockerHost: Boolean(payload.rewriteLocalhostToDockerHost)
        })
      },
      () => {
        const groups = payload.groups || [];
        const connections = payload.connections || [];
        let importedProjects = 0;
        let importedAssets = 0;
        let skippedAssets = 0;

        const groupMap = new Map<string, string>();
        for (const g of groups) {
          const gid = (g.id || '').trim();
          const gname = (g.name || gid).trim();
          if (!gid && !gname) continue;
          const existing = previewStore.projects.find(
            (p) => (gid && p.projCode === gid) || p.projName === gname
          );
          if (existing) {
            if (gid) groupMap.set(gid, existing.id);
          } else {
            const created: ProjectItem = {
              id: `proj-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`,
              projCode: gid || `grp-${Date.now()}`,
              projName: gname,
              remark: 'Imported from Quesail Desktop',
              memberCount: 1,
              createdMs: Date.now()
            };
            previewStore.projects.push(created);
            if (gid) groupMap.set(gid, created.id);
            importedProjects += 1;
          }
        }

        const ensureDefaultProject = (): ProjectItem => {
          const existing = previewStore.projects.find(
            (p) => p.projCode === 'default' || p.projName === '默认分组'
          );
          if (existing) return existing;
          const created: ProjectItem = {
            id: `proj-default-${Date.now()}`,
            projCode: 'default',
            projName: '默认分组',
            remark: 'Imported from Quesail Desktop',
            memberCount: 1,
            createdMs: Date.now()
          };
          previewStore.projects.push(created);
          importedProjects += 1;
          return created;
        };

        for (const c of connections) {
          const name = (c.name || '').trim();
          if (!name) continue;
          let projectId = c.groupId ? groupMap.get(c.groupId) : undefined;
          if (!projectId) {
            projectId = ensureDefaultProject().id;
          }
          const dup = previewStore.assets.some(
            (a) => a.projectId === projectId && a.assetName === name
          );
          if (dup) {
            skippedAssets += 1;
            continue;
          }
          let driverKey = (c.driver || 'postgresql').trim().toLowerCase();
          if (driverKey === 'postgres') driverKey = 'postgresql';
          const assetKind = driverKey === 'ssh' ? 'ssh' : 'database';
          const envRaw = (c.environment || '').trim().toLowerCase();
          const envTier =
            envRaw === 'prod' || envRaw === 'staging' || envRaw === 'test' || envRaw === 'dev'
              ? envRaw
              : 'dev';
          let host = (c.host || '').trim();
          if (
            payload.rewriteLocalhostToDockerHost &&
            (host === '127.0.0.1' || host.toLowerCase() === 'localhost' || host === '::1')
          ) {
            host = 'host.docker.internal';
          }
          const proj = previewStore.projects.find((p) => p.id === projectId);
          previewStore.assets.push({
            id: `asset-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`,
            projectId,
            projectName: proj?.projName,
            assetName: name,
            assetKind,
            driverKey,
            envTier,
            host,
            port: Number(c.port || 0),
            dbName: c.database || undefined,
            username: c.user || undefined,
            readOnly: Boolean(c.readOnly),
            recEnabled: -1,
            createdMs: Date.now(),
            updatedMs: Date.now()
          });
          importedAssets += 1;
        }

        return {
          importedProjects,
          importedAssets,
          skippedAssets,
          totalInput: connections.length
        };
      }
    ),

  // Workbench
  getWorkbenchSchema: async (
    assetId: string,
    database?: string,
    forceRefresh = false
  ): Promise<SchemaResponse> => {
    const qs = new URLSearchParams();
    if (database) qs.set('database', database);
    if (forceRefresh) qs.set('forceRefresh', 'true');
    const qStr = qs.toString();
    const raw = await request<Partial<SchemaResponse>>(
      `/workbench/${assetId}/schema${qStr ? `?${qStr}` : ''}`,
      { method: 'GET' },
      () => DEMO_SCHEMA
    );
    return {
      databases: Array.isArray(raw?.databases) ? raw.databases : [],
      schemas: Array.isArray(raw?.schemas) ? raw.schemas : [],
      tables: Array.isArray(raw?.tables) ? raw.tables : []
    };
  },

  runWorkbenchQuery: async (
    assetId: string,
    payload: { requestId?: string; database?: string; sql: string; maxRows?: number }
  ): Promise<QueryResultResponse> => {
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/query`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        const asset = previewStore.assets.find((a) => a.id === assetId);
        const pol = previewStore.envPolicies.find(
          (p) => p.envTier === (asset?.envTier === 'staging' ? 'prod' : asset?.envTier)
        );
        const stripped = payload.sql
          .replace(/--[^\n]*/g, ' ')
          .replace(/\/\*[\s\S]*?\*\//g, ' ')
          .trimStart();
        const isWrite = /^(INSERT|REPLACE|UPDATE|DELETE|TRUNCATE|ALTER|DROP|CREATE|RENAME)\b/i.test(stripped);
        if (isWrite && (asset?.readOnly || asset?.envTier === 'prod' || pol?.requireTicket)) {
          throw new ApiError(
            403,
            '当前环境或数据源配置要求写操作通过变更工单审批执行（当前为离线预览模式；若需写入真实数据库，请点击左下角切换实连）'
          );
        }
        const { result } = executeDemoSql(payload.sql);
        const res: QueryResultResponse = {
          ...result,
          maskedCount: asset?.envTier === 'prod' ? 6 : 0,
          appliedEnvPolicy:
            asset?.envTier === 'prod'
              ? 'prod (read-only + dynamic PII masking)'
              : asset?.envTier || 'dev'
        };
        previewStore.queryHistory.unshift({
          id: `hist-${Date.now()}`,
          assetId,
          database: payload.database,
          sql: payload.sql,
          elapsedMs: res.elapsedMs,
          rowCount: res.rows.length,
          affectedRows: res.affectedRows,
          status: 'succeeded',
          executedMs: Date.now()
        });
        return res;
      }
    );
    if (raw.result) {
      return {
        ...raw.result,
        requestId: raw.requestId ?? raw.result.requestId,
        maskedCount: raw.maskCount ?? raw.result.maskedCount,
        appliedEnvPolicy: raw.envPolicy?.envTier ?? raw.result.appliedEnvPolicy
      } as QueryResultResponse;
    }
    return raw as QueryResultResponse;
  },

  policyCheck: async (
    assetId: string,
    payload: { database?: string; schema?: string; sql: string }
  ): Promise<PolicyCheckResponse> => {
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/policy-check`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        const upper = payload.sql.toUpperCase();
        const isDdl = /\b(DROP|TRUNCATE|ALTER|CREATE)\b/.test(upper);
        const noWhereDelete = /\b(DELETE|UPDATE)\b/.test(upper) && !/\bWHERE\b/.test(upper);
        if (noWhereDelete) {
          return {
            allowed: false,
            requiresRollbackPlan: true,
            effectiveAction: 'block',
            riskLevel: 'high',
            summary: '检测到无 WHERE 条件的 DELETE/UPDATE 语句，已被策略护栏阻断',
            violations: [
              {
                statementIndex: 0,
                line: 1,
                ruleId: 'dml_without_where',
                statementPreview: payload.sql.slice(0, 80),
                reason: '禁止无 WHERE 条件的整表更新或删除操作',
                action: 'block'
              }
            ],
            rollbackPlan: {
              supported: false,
              reversible: false,
              operation: 'DELETE',
              targetTable: 'public.orders',
              rollbackSql: '-- 无法为全表无条件变更生成可靠逆向回滚脚本，请补充精确主键条件',
              warnings: ['无 WHERE 过滤条件']
            }
          };
        }
        return {
          allowed: true,
          requiresRollbackPlan: isDdl || /\b(UPDATE|DELETE|INSERT)\b/.test(upper),
          effectiveAction: isDdl ? 'confirm' : 'allow',
          riskLevel: isDdl ? 'high' : 'low',
          summary: isDdl ? '包含 DDL 变更，需审批并附带逆向回滚脚本' : '策略预检通过',
          violations: isDdl
            ? [
                {
                  statementIndex: 0,
                  line: 1,
                  ruleId: 'ddl_requires_ticket',
                  statementPreview: payload.sql.slice(0, 80),
                  reason: '生产环境 DDL 变更需经审批流放行',
                  action: 'confirm'
                }
              ]
            : [],
          rollbackPlan: {
            supported: true,
            reversible: true,
            operation: isDdl ? 'DDL' : 'DML',
            targetTable: 'public.orders',
            snapshotBackupSql: 'SELECT * FROM public.orders WHERE id = 100421;',
            affectedPreviewSql: 'SELECT COUNT(*) FROM public.orders WHERE id = 100421;',
            rollbackSql: isDdl
              ? '-- PreChangeRollbackPlan\nDROP INDEX CONCURRENTLY IF EXISTS public.idx_orders_status_created;'
              : "-- PreChangeRollbackPlan\nUPDATE public.orders SET status = 'PAID' WHERE id = 100421;",
            warnings: []
          }
        };
      }
    );
    if (raw.policy) {
      return {
        ...raw.policy,
        rollbackPlan: raw.rollbackPlan ?? raw.policy.rollbackPlan
      } as PolicyCheckResponse;
    }
    return raw as PolicyCheckResponse;
  },

  checkSqlPolicy: (
    assetId: string,
    payload: { database?: string; schema?: string; sql: string }
  ): Promise<PolicyCheckResponse> => api.policyCheck(assetId, payload),

  getWorkbenchCatalog: async (
    assetId: string,
    node?: CatalogNode,
    forceRefresh = false
  ): Promise<CatalogResponse> => {
    const goNode = node
      ? {
          kind: node.kind === 'materialized_view' ? 'materializedView' : node.kind,
          name: node.name,
          database: node.database,
          schema: node.schema,
          object: node.table,
          key: node.id,
          detail: node.typeInfo,
          comment: node.comment,
          expandable: node.hasChildren ?? true
        }
      : null;
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/catalog`,
      {
        method: 'POST',
        body: JSON.stringify({ database: node?.database, node: goNode, forceRefresh })
      },
      () => getDemoWorkbenchCatalog(previewStore.assets.find((a) => a.id === assetId), node)
    );
    const nodes: CatalogNode[] = (raw.nodes || []).map((n: RawRecord) => {
      const normKind = (n.kind === 'materializedView' ? 'materialized_view' : n.kind) as CatalogNode['kind'];
      return {
        id: String(n.id || n.key || `${normKind}:${n.database || ''}:${n.schema || ''}:${n.object || n.table || ''}:${n.name}`),
        name: String(n.name || ''),
        kind: normKind,
        folderKind: n.folderKind ?? (normKind === 'folder' ? String(n.key || n.name) : undefined),
        database: n.database,
        schema: n.schema,
        table: n.table ?? n.object,
        comment: n.comment,
        typeInfo: n.typeInfo ?? n.detail,
        nullable: n.nullable,
        primaryKey: n.primaryKey,
        health: n.health,
        hasChildren: n.hasChildren ?? n.expandable,
        editable: n.editable,
        ddl: n.ddl,
        children: n.children
      };
    });
    return {
      databases: raw.databases,
      currentDatabase: raw.currentDatabase,
      nodes
    };
  },

  getTableDetail: async (
    assetId: string,
    payload: { database?: string; schema: string; table: string }
  ): Promise<TableDetailResponse> => {
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/table-detail`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => getDemoTableDetail(previewStore.assets.find((a) => a.id === assetId), payload.schema, payload.table)
    );
    const def = (raw.definition && typeof raw.definition === 'object' ? raw.definition : {}) as RawRecord;
    const objects = (raw.objects && typeof raw.objects === 'object' ? raw.objects : {}) as RawRecord;
    const columns = Array.isArray(raw.columns)
      ? raw.columns
      : Array.isArray(def.columns)
      ? def.columns
      : [];
    const indexes = Array.isArray(raw.indexes)
      ? raw.indexes
      : Array.isArray(objects.indexes)
      ? objects.indexes
      : [];
    const foreignKeys = Array.isArray(raw.foreignKeys)
      ? raw.foreignKeys
      : Array.isArray(objects.foreignKeys)
      ? objects.foreignKeys
      : [];
    const constraints = Array.isArray(raw.constraints)
      ? raw.constraints
      : Array.isArray(objects.constraints)
      ? objects.constraints
      : [];
    const triggers = Array.isArray(raw.triggers)
      ? raw.triggers
      : Array.isArray(objects.triggers)
      ? objects.triggers
      : [];
    const partitions = Array.isArray(raw.partitions)
      ? raw.partitions
      : Array.isArray(def.partitions)
      ? def.partitions
      : [];
    return {
      database: raw.database ?? payload.database,
      schema: raw.schema ?? payload.schema,
      table: raw.table ?? payload.table,
      comment: raw.comment ?? def.comment,
      engine: raw.engine ?? def.engine,
      charset: raw.charset ?? def.charset,
      columns,
      indexes,
      foreignKeys,
      constraints,
      triggers,
      partitions,
      ddl: raw.ddl
    };
  },

  previewTableDdl: async (assetId: string, payload: TableDdlPreviewPayload): Promise<TableDdlPreviewResponse> => {
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/table-ddl-preview`,
      {
        method: 'POST',
        body: JSON.stringify({
          database: payload.database,
          before: payload.original ?? null,
          after: payload.draft
        })
      },
      () => previewDemoTableDdl(payload)
    );
    const statements = Array.isArray(raw.statements) ? raw.statements.map(String) : undefined;
    return {
      ddl: String(raw.ddl ?? raw.previewSql ?? (statements ? statements.join('\n') : '')),
      statements,
      warnings: Array.isArray(raw.warnings) ? raw.warnings.map(String) : undefined,
      isDestructive: Boolean(raw.isDestructive)
    };
  },

  getObjectSource: async (assetId: string, node: CatalogNode): Promise<ObjectSourceResponse> => {
    const goNode = {
      kind: node.kind === 'materialized_view' ? 'materializedView' : node.kind,
      name: node.name,
      database: node.database,
      schema: node.schema,
      object: node.table,
      key: node.id
    };
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/object-source`,
      { method: 'POST', body: JSON.stringify({ database: node.database, node: goNode }) },
      () => getDemoObjectSource(previewStore.assets.find((a) => a.id === assetId), node)
    );
    const sqlText = String(raw.sourceSql ?? raw.sql ?? raw.ddl ?? '');
    return {
      kind: String(raw.kind ?? node.kind),
      database: raw.database ?? node.database,
      schema: raw.schema ?? node.schema,
      name: String(raw.name ?? node.name),
      language: raw.language ?? 'sql',
      editable: raw.editable ?? true,
      sourceSql: sqlText,
      ddl: raw.ddl ?? sqlText,
      health: raw.health ?? node.health,
      statusMessage: raw.statusMessage
    };
  },

  getTableData: async (assetId: string, payload: TableDataQueryPayload): Promise<TableDataResponse> => {
    const page = payload.page || 1;
    const pageSize = payload.pageSize || 50;
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/table-data`,
      {
        method: 'POST',
        body: JSON.stringify({
          database: payload.database,
          schema: payload.schema,
          table: payload.table,
          pageSize,
          offset: (page - 1) * pageSize,
          filterExpression: payload.whereClause || undefined,
          order: payload.orderBy ? [{ column: payload.orderBy, direction: payload.orderDir || 'ASC' }] : undefined
        })
      },
      () => getDemoTableData(previewStore.assets.find((a) => a.id === assetId), payload)
    );
    return {
      database: raw.database ?? payload.database,
      schema: raw.schema ?? payload.schema,
      table: raw.table ?? payload.table,
      columns: Array.isArray(raw.columns) ? raw.columns : [],
      columnTypes: Array.isArray(raw.columnTypes) ? raw.columnTypes : [],
      primaryKeyColumns: Array.isArray(raw.primaryKeyColumns) ? raw.primaryKeyColumns : [],
      rows: Array.isArray(raw.rows) ? raw.rows : [],
      page: raw.page ?? page,
      pageSize: raw.pageSize ?? pageSize,
      totalRows: raw.totalRows,
      hasMore: Boolean(raw.hasMore),
      elapsedMs: Number(raw.elapsedMs || 0),
      editable: raw.editable !== undefined ? Boolean(raw.editable) : true,
      readOnlyReason: raw.readOnlyReason,
      maskedCount: raw.maskedCount
    };
  },

  commitTableData: async (assetId: string, payload: TableDataCommitPayload): Promise<TableDataCommitResponse> => {
    try {
      const raw = await request<RawRecord>(
        `/workbench/${assetId}/table-data/commit`,
        {
          method: 'POST',
          body: JSON.stringify({
            database: payload.database,
            schema: payload.schema,
            table: payload.table,
            previewOnly: Boolean(payload.dryRun),
            changes: payload.changes
          })
        },
        () => commitDemoTableData(previewStore.assets.find((a) => a.id === assetId), payload, previewStore.envPolicies)
      );
      const affected =
        raw.affectedRows ??
        Number(raw.inserted || 0) + Number(raw.updated || 0) + Number(raw.deleted || 0);
      return {
        previewSql: raw.previewSql,
        statements: raw.statements,
        committed:
          raw.committed !== undefined
            ? Boolean(raw.committed)
            : !payload.dryRun && !raw.rolledBack && !raw.error,
        affectedRows: affected,
        elapsedMs: Number(raw.elapsedMs || 0),
        requiresTicket: Boolean(raw.requiresTicket),
        reason: raw.reason ?? raw.error
      };
    } catch (err) {
      if (err instanceof ApiError && err.status === 403 && !payload.dryRun) {
        let previewSql = '';
        let statements: string[] | undefined;
        try {
          const preview = await api.commitTableData(assetId, { ...payload, dryRun: true });
          previewSql = preview.previewSql || '';
          statements = preview.statements;
        } catch {
          // ignore preview error
        }
        return {
          previewSql,
          statements,
          committed: false,
          affectedRows: 0,
          elapsedMs: 0,
          requiresTicket: true,
          reason: err.message
        };
      }
      throw err;
    }
  },

  explainSql: async (assetId: string, payload: { database?: string; sql: string }): Promise<ExplainResponse> => {
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/explain`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => getDemoExplainSql(payload.sql)
    );
    return {
      sql: String(raw.sql ?? payload.sql),
      summary: raw.summary,
      rawPlan: String(raw.rawPlan ?? raw.planText ?? ''),
      planTree: raw.planTree,
      warnings: raw.warnings,
      elapsedMs: raw.elapsedMs
    };
  },

  formatSql: (assetId: string, payload: { driver?: string; sql: string }) =>
    request<FormatSqlResponse>(
      `/workbench/${assetId}/format-sql`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({ formattedSql: formatDemoSql(payload.sql) })
    ),

  diagnoseSql: async (
    assetId: string,
    payload: { driver?: string; database?: string; schema?: string; sql: string }
  ): Promise<DiagnoseSqlResponse> => {
    const raw = await request<RawRecord>(
      `/workbench/${assetId}/diagnose-sql`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => diagnoseDemoSql(payload.sql)
    );
    const list = Array.isArray(raw.diagnostics) ? raw.diagnostics : [];
    return {
      metadataFresh: Boolean(raw.metadataFresh),
      catalogObjectCount: Number(raw.catalogObjectCount || 0),
      diagnostics: list.map((d: RawRecord) => ({
        line: Number(d.line || 1),
        column: d.column,
        endLine: d.endLine,
        endColumn: d.endColumn,
        severity: (String(d.severity || 'info').toLowerCase() as 'error' | 'warning' | 'info'),
        code: d.code,
        message: String(d.message || '')
      }))
    };
  },

  completeSql: async (
    assetId: string,
    payload: {
      driver?: string;
      database?: string;
      schema?: string;
      sql: string;
      cursor: number;
      maxItems?: number;
      automatic?: boolean;
    },
    signal?: AbortSignal
  ): Promise<CompleteSqlResponse | null> => {
    try {
      const raw = await request<CompleteSqlResponse>(
        `/workbench/${assetId}/complete-sql`,
        { method: 'POST', body: JSON.stringify(payload), signal },
        () => {
          const before = payload.sql.slice(0, payload.cursor);
          const wordMatch = before.match(/[\w$]+$/);
          const mockFrom = wordMatch ? payload.cursor - wordMatch[0].length : payload.cursor;
          return {
            from: mockFrom,
            to: payload.cursor,
            metadataFresh: true,
            parsedScope: true,
            suppressed: false,
            items: []
          };
        }
      );
      return raw;
    } catch (err) {
      if ((err as { name?: string })?.name === 'AbortError') return null;
      return null;
    }
  },

  warmMetadata: async (
    assetId: string,
    payload?: { database?: string; schema?: string; forceRefresh?: boolean }
  ): Promise<WarmMetadataResponse> => {
    return request<WarmMetadataResponse>(
      `/workbench/${assetId}/warm-metadata`,
      { method: 'POST', body: JSON.stringify(payload || {}) },
      () => {
        const tables: Record<string, string[]> = {};
        DEMO_SCHEMA.tables.forEach((tb) => {
          const cols = tb.columns.map((c) => c.name);
          tables[`${tb.schema}.${tb.name}`] = cols;
          tables[tb.name] = cols;
        });
        return {
          ready: true,
          fromCache: true,
          database: payload?.database || DEMO_SCHEMA.databases[0] || '',
          schema: payload?.schema || 'public',
          objectCount: DEMO_SCHEMA.tables.length,
          tableCount: DEMO_SCHEMA.tables.length,
          routineCount: 0,
          refreshedAtMs: Date.now(),
          tables
        };
      }
    );
  },

  invalidateMetadata: async (
    assetId: string,
    database?: string
  ): Promise<{ invalidated: number }> => {
    return request<{ invalidated: number }>(
      `/workbench/${assetId}/invalidate-metadata`,
      { method: 'POST', body: JSON.stringify({ database: database || '' }) },
      () => ({ invalidated: 0 })
    );
  },

  cancelQuery: (requestId: string) =>
    request<{ cancelled: boolean }>(
      `/workbench/cancel/${encodeURIComponent(requestId)}`,
      { method: 'POST' },
      () => ({ cancelled: true })
    ),

  listQueryHistory: async (assetId: string): Promise<{ items: QueryHistoryItem[] }> => {
    const raw = await request<{ items: RawRecord[] }>(
      `/workbench/${assetId}/history`,
      { method: 'GET' },
      () => ({
        items: previewStore.queryHistory.filter(
          (h) => !assetId || h.assetId === assetId || previewStore.queryHistory.length <= 3
        )
      })
    );
    const items: QueryHistoryItem[] = (raw.items || []).map((it) => ({
      id: String(it.id || ''),
      assetId: String(it.assetId || assetId),
      database: it.database ?? it.detailJson?.database,
      sql: String(it.sql ?? it.detailJson?.sql ?? ''),
      elapsedMs: Number(it.elapsedMs ?? it.detailJson?.elapsedMs ?? 0),
      rowCount: it.rowCount,
      affectedRows: it.affectedRows,
      status: (it.status || 'succeeded') as QueryHistoryItem['status'],
      error: it.error,
      executedMs: Number(it.executedMs ?? it.createdMs ?? Date.now())
    }));
    return { items };
  },

  // Workflows
  listWorkflows: async (): Promise<{ items: WorkflowTemplate[] }> => {
    const raw = await request<{ items?: RawRecord[] | null }>('/workflows', { method: 'GET' }, () => ({
      items: previewStore.workflows
    }));
    const normalizeWorkflow = (item: RawRecord): WorkflowTemplate => {
      const tpl = (item.template ?? item) as RawRecord;
      const ver = item.version as RawRecord | null | undefined;
      const rawGraph = (ver?.graph ?? ver?.graphJson ?? tpl.draftGraph ?? { nodes: [], edges: [] }) as RawRecord;
      const normalizeVer = (v: RawRecord): WorkflowVersion => {
        const g = (v.graph ?? v.graphJson ?? { nodes: [], edges: [] }) as RawRecord;
        return {
          id: String(v.id || ''),
          tplId: String(v.tplId || tpl.id || ''),
          verNum: Number(v.verNum ?? 0),
          graphJson: {
            nodes: Array.isArray(g.nodes) ? g.nodes : [],
            edges: Array.isArray(g.edges) ? g.edges : []
          },
          createdBy: String(v.createdBy || 'admin'),
          createdMs: Number(v.createdMs || Date.now())
        };
      };
      const rawVers = Array.isArray(item.versions)
        ? item.versions
        : Array.isArray(tpl.versions)
        ? tpl.versions
        : null;
      const versions: WorkflowVersion[] = rawVers
        ? rawVers.map(normalizeVer).filter((v) => v.verNum > 0)
        : ver && Number(ver.verNum ?? 0) > 0
        ? [normalizeVer(ver)]
        : [];
      const hasDraft =
        item.hasDraft !== undefined
          ? Boolean(item.hasDraft)
          : tpl.hasDraft !== undefined
          ? Boolean(tpl.hasDraft)
          : Boolean((ver && Number(ver.verNum ?? -1) === 0) || !tpl.activeVerId);
      return {
        id: String(tpl.id || ''),
        tplName: String(tpl.tplName || '未命名审批流'),
        projectId: tpl.projectId ?? null,
        activeVerId: tpl.activeVerId ?? null,
        hasDraft,
        isEnabled: tpl.isEnabled !== undefined ? Boolean(tpl.isEnabled) : true,
        matchJson: tpl.matchJson ?? tpl.match ?? { envTiers: ['prod'], ticketKinds: ['sql_change'] },
        draftGraph: {
          nodes: Array.isArray(rawGraph.nodes) ? rawGraph.nodes : [],
          edges: Array.isArray(rawGraph.edges) ? rawGraph.edges : []
        },
        versions,
        createdMs: Number(tpl.createdMs || Date.now()),
        updatedMs: Number(tpl.updatedMs || Date.now())
      };
    };
    const items = Array.isArray(raw.items) ? raw.items.map(normalizeWorkflow) : [];
    return { items };
  },

  saveWorkflowDraft: async (payload: Partial<WorkflowTemplate>): Promise<WorkflowTemplate> => {
    const body = {
      id: payload.id,
      tplName: payload.tplName || '新建审批流',
      projectId: payload.projectId ?? null,
      isEnabled: payload.isEnabled ?? true,
      match: payload.matchJson || { envTiers: ['prod'], ticketKinds: ['sql_change'] },
      graph: payload.draftGraph || { nodes: [], edges: [] }
    };
    const raw = await request<RawRecord>('/workflows', { method: 'POST', body: JSON.stringify(body) }, () => {
      if (payload.id) {
        const idx = previewStore.workflows.findIndex((w) => w.id === payload.id);
        if (idx >= 0) {
          previewStore.workflows[idx] = {
            ...previewStore.workflows[idx],
            ...payload,
            hasDraft: true,
            updatedMs: Date.now()
          };
          return previewStore.workflows[idx];
        }
      }
      const created: WorkflowTemplate = {
        id: `wf-${Date.now()}`,
        tplName: payload.tplName || '新建审批流',
        projectId: payload.projectId ?? null,
        hasDraft: true,
        isEnabled: true,
        matchJson: payload.matchJson || { envTiers: ['prod'], ticketKinds: ['sql_change'] },
        draftGraph: payload.draftGraph ?? { nodes: [], edges: [] },
        versions: [],
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.workflows.push(created);
      return created;
    });
    const tpl = (raw.template ?? raw) as RawRecord;
    const ver = raw.version as RawRecord | null | undefined;
    const rawGraph = (ver?.graph ?? ver?.graphJson ?? tpl.draftGraph ?? payload.draftGraph ?? { nodes: [], edges: [] }) as RawRecord;
    return {
      id: String(tpl.id || payload.id || ''),
      tplName: String(tpl.tplName || body.tplName),
      projectId: tpl.projectId ?? null,
      activeVerId: tpl.activeVerId ?? null,
      hasDraft: true,
      isEnabled: tpl.isEnabled !== undefined ? Boolean(tpl.isEnabled) : true,
      matchJson: tpl.matchJson ?? tpl.match ?? body.match,
      draftGraph: {
        nodes: Array.isArray(rawGraph.nodes) ? rawGraph.nodes : [],
        edges: Array.isArray(rawGraph.edges) ? rawGraph.edges : []
      },
      versions: Array.isArray(tpl.versions) ? tpl.versions.filter((v: RawRecord) => Number(v.verNum ?? 0) > 0) : [],
      createdMs: Number(tpl.createdMs || Date.now()),
      updatedMs: Number(tpl.updatedMs || Date.now())
    };
  },

  validateWorkflow: async (workflowId: string, graphJson: WorkflowTemplate['draftGraph']): Promise<WorkflowValidationResponse> => {
    const raw = await request<RawRecord>(
      `/workflows/${workflowId}/validate`,
      { method: 'POST', body: JSON.stringify({ graph: graphJson }) },
      () => {
        const errors: string[] = [];
        const warnings: string[] = [];
        const nodes = graphJson.nodes;
        const edges = graphJson.edges;
        if (!nodes.some((n) => n.data.kind === 'start')) errors.push('缺少触发起点 (Start) 节点');
        if (!nodes.some((n) => n.data.kind === 'end')) errors.push('缺少结束 (End) 节点');

        // Check condition gateway default branch
        for (const cond of nodes.filter((n) => n.data.kind === 'condition')) {
          const outEdges = edges.filter((e) => e.source === cond.id);
          if (outEdges.length < 2) {
            warnings.push(`条件网关 "${cond.data.label}" 分支少于 2 条`);
          }
          if (!outEdges.some((e) => e.data?.isDefault || (e.label || '').includes('默认'))) {
            errors.push(`条件网关 "${cond.data.label}" 必须包含一条"默认/兜底分支"`);
          }
        }

        // Cycle detection via Kahn's algorithm
        const inDeg = new Map<string, number>();
        const adj = new Map<string, string[]>();
        nodes.forEach((n) => {
          inDeg.set(n.id, 0);
          adj.set(n.id, []);
        });
        edges.forEach((e) => {
          adj.get(e.source)?.push(e.target);
          inDeg.set(e.target, (inDeg.get(e.target) || 0) + 1);
        });
        const queue = nodes.filter((n) => (inDeg.get(n.id) || 0) === 0).map((n) => n.id);
        let visited = 0;
        while (queue.length > 0) {
          const cur = queue.shift()!;
          visited++;
          for (const nxt of adj.get(cur) || []) {
            const d = (inDeg.get(nxt) || 0) - 1;
            inDeg.set(nxt, d);
            if (d === 0) queue.push(nxt);
          }
        }
        if (visited < nodes.length) {
          errors.push('检测到拓扑环路（DAG 不允许存在死循环）');
        }

        // Isolated nodes
        for (const n of nodes) {
          const hasIn = edges.some((e) => e.target === n.id);
          const hasOut = edges.some((e) => e.source === n.id);
          if (n.data.kind !== 'start' && !hasIn) errors.push(`节点 "${n.data.label}" 没有前置连线（孤立节点）`);
          if (n.data.kind !== 'end' && !hasOut) errors.push(`节点 "${n.data.label}" 没有后续连线（死胡同）`);
        }

        return { valid: errors.length === 0, errors, warnings };
      }
    );
    return {
      valid: Boolean(raw.valid),
      errors: Array.isArray(raw.errors) ? raw.errors : [],
      warnings: Array.isArray(raw.warnings) ? raw.warnings : []
    };
  },

  publishWorkflow: async (workflowId: string, graphJson: WorkflowTemplate['draftGraph']): Promise<WorkflowVersion> => {
    const raw = await request<RawRecord>(
      `/workflows/${workflowId}/publish`,
      { method: 'POST', body: JSON.stringify({ graph: graphJson }) },
      () => {
        const wf = previewStore.workflows.find((w) => w.id === workflowId);
        const verNum = (wf?.versions?.[0]?.verNum || 0) + 1;
        const ver: WorkflowVersion = {
          id: `wfv-${Date.now()}`,
          tplId: workflowId,
          verNum,
          graphJson: clone(graphJson),
          createdBy: 'admin',
          createdMs: Date.now()
        };
        if (wf) {
          wf.activeVerId = ver.id;
          wf.hasDraft = false;
          wf.draftGraph = clone(graphJson);
          wf.versions = [ver, ...(wf.versions || [])];
        }
        return ver;
      }
    );
    const ver = (raw.version ?? raw) as RawRecord;
    const rawGraph = (ver.graph ?? ver.graphJson ?? graphJson) as RawRecord;
    return {
      id: String(ver.id || ''),
      tplId: String(ver.tplId || workflowId),
      verNum: Number(ver.verNum || 1),
      graphJson: {
        nodes: Array.isArray(rawGraph.nodes) ? rawGraph.nodes : [],
        edges: Array.isArray(rawGraph.edges) ? rawGraph.edges : []
      },
      createdBy: String(ver.createdBy || 'admin'),
      createdMs: Number(ver.createdMs || Date.now())
    };
  },

  // Tickets
  listTickets: async (filters?: { state?: string; kind?: string; env?: string; pendingMe?: boolean }): Promise<{ items: TicketItem[] }> => {
    const res = ensureItems(
      await request<{ items?: RawRecord[] | null }>(
        `/tickets?${new URLSearchParams(
          Object.entries(filters || {})
            .filter(([, v]) => v !== undefined && v !== '')
            .map(([k, v]) => [k, String(v)])
        ).toString()}`,
        { method: 'GET' },
        () => ({
          items: previewStore.tickets.filter((t) => {
            if (filters?.state && t.ticketState !== filters.state) return false;
            if (filters?.kind && t.ticketKind !== filters.kind) return false;
            if (filters?.env && t.envTier !== filters.env) return false;
            if (filters?.pendingMe && t.ticketState !== 'pending') return false;
            return true;
          }) as unknown as RawRecord[]
        })
      )
    );
    return { items: res.items.map((item) => normalizeTicket(item)) };
  },

  getTicket: async (ticketId: string): Promise<TicketItem> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}`, { method: 'GET' }, () => {
      return (previewStore.tickets.find((t) => t.id === ticketId) || previewStore.tickets[0]) as unknown as RawRecord;
    });
    return normalizeTicket(raw);
  },

  createTicket: async (payload: SubmitTicketPayload): Promise<TicketItem> => {
    const resolvedPayload: TicketPayload = {
      ...(payload.payload ?? payload.payloadJson ?? {}),
      ...(payload.schema ? { schema: payload.schema } : {})
    };
    const bodyPayload = {
      ticketKind: payload.ticketKind,
      projectId: payload.projectId,
      assetId: payload.assetId,
      title: payload.title,
      workflowTplId: payload.workflowTplId,
      schema: payload.schema ?? resolvedPayload.schema,
      payload: resolvedPayload,
      rollbackSql: payload.rollbackSql,
      schedExecMs: payload.schedExecMs
    };
    const raw = await request<RawRecord>('/tickets', { method: 'POST', body: JSON.stringify(bodyPayload) }, () => {
      const asset = previewStore.assets.find((a) => a.id === payload.assetId) || previewStore.assets[0];
      const tkt: TicketItem = {
        id: `tkt-${Date.now()}`,
        ticketNo: `QS-${new Date().toISOString().slice(0, 10).replace(/-/g, '')}-${Math.floor(1000 + Math.random() * 9000)}`,
        ticketKind: payload.ticketKind,
        projectId: asset.projectId,
        assetId: asset.id,
        assetName: asset.assetName,
        envTier: asset.envTier,
        applicantId: DEMO_USER.id,
        applicantName: DEMO_USER.displayName,
        workflowVerId: previewStore.workflows[0].activeVerId || 'wfv-prod-3',
        curNodeId: 'n-app-high',
        ticketState: 'pending',
        riskLevel: asset.envTier === 'prod' ? 'high' : 'medium',
        title: payload.title,
        payload: resolvedPayload,
        payloadJson: resolvedPayload,
        rollbackSql: payload.rollbackSql,
        workflowGraph: clone(previewStore.workflows[0].draftGraph),
        approvals: [],
        schedExecMs: payload.schedExecMs,
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.tickets.unshift(tkt);
      return tkt as unknown as RawRecord;
    });
    return normalizeTicket(raw);
  },

  previewTicketImpact: async (payload: {
    assetId: string;
    database?: string;
    schema?: string;
    sql: string;
  }): Promise<TicketImpactReport> => {
    const raw = await request<RawRecord>(
      '/tickets/impact-preview',
      { method: 'POST', body: JSON.stringify(payload) },
      () => buildDemoTicketImpact(payload.sql)
    );
    return normalizeTicketImpact(raw.impact ?? raw);
  },

  refreshTicketImpact: async (ticketId: string): Promise<{ impact: TicketImpactReport; ticket?: TicketItem }> => {
    const raw = await request<RawRecord>(
      `/tickets/${ticketId}/impact-refresh`,
      { method: 'POST' },
      () => {
        const found = previewStore.tickets.find((x) => x.id === ticketId);
        const sqlText = found?.payload?.sql ?? found?.payloadJson?.sql ?? '';
        const impact = buildDemoTicketImpact(sqlText);
        if (found) {
          const nextPayload: TicketPayload = { ...(found.payload ?? found.payloadJson), impact };
          found.payload = nextPayload;
          found.payloadJson = nextPayload;
          found.updatedMs = Date.now();
        }
        return {
          impact,
          ticket: found ? normalizeTicket(found) : undefined
        };
      }
    );
    if (raw.ticket || raw.impact) {
      const normalized = raw.ticket ? normalizeTicket(raw.ticket) : undefined;
      return {
        impact: normalizeTicketImpact(raw.impact ?? normalized?.payload?.impact ?? raw),
        ticket: normalized
      };
    }
    return { impact: normalizeTicketImpact(raw) };
  },

  approveTicket: async (
    ticketId: string,
    payload: { decision: 'approve' | 'reject' | 'transfer' | 'comment'; remark?: string }
  ): Promise<TicketItem> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}/approve`, { method: 'POST', body: JSON.stringify(payload) }, () => {
      const t = previewStore.tickets.find((x) => x.id === ticketId)!;
      t.approvals = [
        ...(t.approvals || []),
        {
          id: `app-${Date.now()}`,
          ticketId,
          nodeId: t.curNodeId,
          approverId: DEMO_USER.id,
          approverName: DEMO_USER.displayName,
          decision: payload.decision,
          remark: payload.remark,
          decidedMs: Date.now()
        }
      ];
      if (payload.decision === 'approve') {
        t.ticketState = 'approved';
        t.curNodeId = 'n-exec';
      } else if (payload.decision === 'reject') {
        t.ticketState = 'rejected';
      }
      t.updatedMs = Date.now();
      return clone(t) as unknown as RawRecord;
    });
    return normalizeTicket(raw);
  },

  executeTicket: async (ticketId: string): Promise<TicketItem> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}/execute`, { method: 'POST' }, () => {
      const t = previewStore.tickets.find((x) => x.id === ticketId)!;
      const sqlText = t.payload?.sql ?? t.payloadJson?.sql ?? '';
      const { statementLogs } = executeDemoSql(sqlText);
      t.ticketState = 'succeeded';
      t.curNodeId = 'n-end';
      t.execLogJson = statementLogs;
      t.updatedMs = Date.now();
      return clone(t) as unknown as RawRecord;
    });
    return normalizeTicket(raw);
  },

  createRollbackTicket: async (ticketId: string): Promise<TicketItem> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}/rollback`, { method: 'POST' }, () => {
      const orig = previewStore.tickets.find((x) => x.id === ticketId)!;
      const origPayload = orig.payload ?? orig.payloadJson;
      const rbPayload: TicketPayload = {
        database: origPayload.database,
        schema: origPayload.schema,
        sql: orig.rollbackSql || '-- rollback',
        reason: `基于工单 ${orig.ticketNo} 发起逆向回滚`
      };
      const rb: TicketItem = {
        ...clone(orig),
        id: `tkt-rb-${Date.now()}`,
        ticketNo: `${orig.ticketNo}-RB`,
        title: `[回滚] ${orig.title}`,
        ticketState: 'pending',
        curNodeId: 'n-app-high',
        payload: rbPayload,
        payloadJson: rbPayload,
        execLogJson: undefined,
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.tickets.unshift(rb);
      return rb as unknown as RawRecord;
    });
    return normalizeTicket(raw);
  },

  // Inspections & Diagnostics
  listInspectionSchedules: async (): Promise<{ items: InspectionSchedule[] }> =>
    ensureItems(
      await request<{ items?: InspectionSchedule[] | null }>('/inspections/schedules', { method: 'GET' }, () => ({
        items: previewStore.schedules
      }))
    ),

  saveInspectionSchedule: async (payload: Partial<InspectionSchedule>): Promise<InspectionSchedule> => {
    const raw = await request<RawRecord>('/inspections/schedules', { method: 'POST', body: JSON.stringify(payload) }, () => {
      const s: InspectionSchedule = {
        id: payload.id || `sched-${Date.now()}`,
        assetId: payload.assetId || 'asset-pg-prod',
        assetName: previewStore.assets.find((a) => a.id === payload.assetId)?.assetName || 'prod-orders-pg16',
        cronExpr: payload.cronExpr || '0 3 * * *',
        isEnabled: payload.isEnabled ?? true,
        webhookUrl: payload.webhookUrl,
        createdMs: Date.now()
      };
      previewStore.schedules.unshift(s);
      return s;
    });
    return (raw.schedule ?? raw) as InspectionSchedule;
  },

  runInspection: async (assetId: string): Promise<InspectionReport> => {
    const raw = await request<RawRecord>(`/inspections/${assetId}/run`, { method: 'POST' }, () => {
      const asset = previewStore.assets.find((a) => a.id === assetId);
      const rep: InspectionReport = {
        ...clone(DEMO_INSPECTION_REPORTS[0]),
        id: `rep-${Date.now()}`,
        assetId,
        assetName: asset?.assetName || assetId,
        score: Math.floor(80 + Math.random() * 14),
        triggeredBy: DEMO_USER.username,
        capturedMs: Date.now()
      };
      previewStore.reports.unshift(rep);
      return rep;
    });
    return (raw.report ?? raw) as InspectionReport;
  },

  listInspectionReports: async (): Promise<{ items: InspectionReport[] }> =>
    ensureItems(
      await request<{ items?: InspectionReport[] | null }>('/inspections/reports', { method: 'GET' }, () => ({
        items: previewStore.reports
      }))
    ),

  listSlowSql: (assetId: string) =>
    request<{ entries: SlowSqlEntry[] }>(`/diagnostics/${assetId}/slow-sql`, { method: 'GET' }, () => ({
      entries: DEMO_SLOW_SQL
    })),

  getDbMonitor: (assetId: string) =>
    request<DbMonitorSnapshot>(`/diagnostics/${assetId}/monitor`, { method: 'GET' }, () =>
      clone(previewStore.monitor)
    ),

  killSession: (assetId: string, sessionId: string) =>
    request<{ killed: boolean; message: string }>(
      `/diagnostics/${assetId}/sessions/${sessionId}/kill`,
      { method: 'POST' },
      () => {
        previewStore.monitor.sessions = previewStore.monitor.sessions.filter((s) => s.sessionId !== sessionId);
        return { killed: true, message: `会话 ${sessionId} 已终止` };
      }
    ),

  // SSH / SFTP / ServerOps
  getSshPresets: async (): Promise<SshPresetsResponse> => {
    const raw = await request<RawRecord>('/ssh/presets', { method: 'GET' }, () => DEMO_SSH_PRESETS);

    const mapColorNameToAnsi = (color?: string, bold?: boolean): string => {
      const c = String(color || '').toLowerCase();
      const map: Record<string, string> = {
        red: bold ? '\x1b[1;91m' : '\x1b[91m',
        green: bold ? '\x1b[1;92m' : '\x1b[92m',
        yellow: bold ? '\x1b[1;93m' : '\x1b[93m',
        blue: bold ? '\x1b[1;94m' : '\x1b[94m',
        magenta: bold ? '\x1b[1;95m' : '\x1b[95m',
        cyan: bold ? '\x1b[1;96m' : '\x1b[96m',
        white: bold ? '\x1b[1;97m' : '\x1b[37m',
        gray: '\x1b[90m',
        grey: '\x1b[90m'
      };
      return map[c] || (bold ? '\x1b[1;33m' : '\x1b[36m');
    };

    const rawThemes = Array.isArray(raw.themes) ? raw.themes : DEMO_SSH_PRESETS.themes;
    const themes: TerminalColorPreset[] = rawThemes.map((th: RawRecord) => {
      const fallback =
        DEMO_SSH_PRESETS.themes.find((d) => d.id === th.id) || DEMO_SSH_PRESETS.themes[0];
      const pal = (th.palette || {}) as Record<string, string | undefined>;
      return {
        id: String(th.id || fallback.id),
        name: String(th.name || fallback.name),
        background: String(th.background || fallback.background),
        foreground: String(th.foreground || fallback.foreground),
        cursor: String(th.cursor || fallback.cursor),
        selectionBackground: String(th.selectionBackground || fallback.selectionBackground),
        black: String(th.black || pal.black || fallback.black),
        red: String(th.red || pal.red || fallback.red),
        green: String(th.green || pal.green || fallback.green),
        yellow: String(th.yellow || pal.yellow || fallback.yellow),
        blue: String(th.blue || pal.blue || fallback.blue),
        magenta: String(th.magenta || pal.magenta || fallback.magenta),
        cyan: String(th.cyan || pal.cyan || fallback.cyan),
        white: String(th.white || pal.white || fallback.white),
        brightBlack: String(th.brightBlack || fallback.brightBlack),
        brightRed: String(th.brightRed || pal.red || fallback.brightRed),
        brightGreen: String(th.brightGreen || pal.green || fallback.brightGreen),
        brightYellow: String(th.brightYellow || pal.yellow || fallback.brightYellow),
        brightBlue: String(th.brightBlue || pal.blue || fallback.brightBlue),
        brightMagenta: String(th.brightMagenta || pal.magenta || fallback.brightMagenta),
        brightCyan: String(th.brightCyan || pal.cyan || fallback.brightCyan),
        brightWhite: String(th.brightWhite || pal.white || fallback.brightWhite)
      };
    });

    const rawPresets = Array.isArray(raw.highlightPresets)
      ? raw.highlightPresets
      : DEMO_SSH_PRESETS.highlightPresets;
    const highlightPresets: SemanticHighlightPreset[] = rawPresets.map((hp: RawRecord) => {
      const demoMatch = DEMO_SSH_PRESETS.highlightPresets.find((d) => d.id === hp.id);
      const rawRules = Array.isArray(hp.rules) ? hp.rules : [];
      return {
        id: String(hp.id || ''),
        name: String(hp.name || ''),
        description: String(hp.description || demoMatch?.description || hp.name || ''),
        rules: rawRules.map((r: RawRecord) => ({
          pattern: String(r.pattern || ''),
          ansiColor: String(r.ansiColor || mapColorNameToAnsi(r.color, Boolean(r.bold))),
          label: String(r.label || r.name || 'Rule')
        }))
      };
    });

    return { themes, highlightPresets };
  },

  checkSshCommand: (assetId: string, command: string) =>
    request<SshCommandCheckResponse>(
      `/ssh/${assetId}/command-check`,
      { method: 'POST', body: JSON.stringify({ command }) },
      () => {
        const asset = previewStore.assets.find((a) => a.id === assetId);
        const env = asset?.envTier || 'prod';
        for (const r of previewStore.sshRules) {
          if (!r.isEnabled) continue;
          if (r.envTier !== '*' && r.envTier !== env) continue;
          try {
            const re = new RegExp(r.pattern, 'i');
            if (re.test(command)) {
              return { decision: r.actionMode, matchedRule: r, reason: r.remark };
            }
          } catch {
            // ignore bad user regex
          }
        }
        return { decision: 'allow' };
      }
    ),

  sftpList: async (assetId: string, path: string): Promise<{ path: string; entries: SftpEntry[] }> => {
    const raw = await request<{ path?: string; entries?: SftpEntry[] | null }>(
      `/sftp/${assetId}/list?path=${encodeURIComponent(path)}`,
      { method: 'GET' },
      () => ({ path, entries: DEMO_SFTP_ENTRIES })
    );
    return {
      path: raw?.path ?? path,
      entries: Array.isArray(raw?.entries) ? raw.entries : []
    };
  },

  sftpUpload: async (assetId: string, path: string, file: File): Promise<{ ok: boolean }> => {
    const form = new FormData();
    form.append('path', path);
    form.append('file', file);
    return request<{ ok: boolean }>(
      `/sftp/${assetId}/upload`,
      { method: 'POST', body: form },
      () => ({ ok: true })
    );
  },

  serverOpsInspect: (assetId: string, kind: ServerOpsKind) =>
    request<ServerOpsResponse>(
      `/server-ops/${assetId}/inspect?kind=${encodeURIComponent(kind)}`,
      { method: 'GET' },
      () => getDemoServerOps(kind)
    ),

  // Audit & Recordings
  listAuditLogs: async (params?: { opKind?: string; riskLevel?: string; q?: string }): Promise<{ items: AuditLogItem[] }> =>
    ensureItems(
      await request<{ items?: AuditLogItem[] | null }>(
        `/audit/logs?${new URLSearchParams(
          Object.entries(params || {})
            .filter(([, v]) => Boolean(v))
            .map(([k, v]) => [k, String(v)])
        ).toString()}`,
        { method: 'GET' },
        () => ({
          items: previewStore.auditLogs.filter((l) => {
            if (params?.opKind && l.opKind !== params.opKind) return false;
            if (params?.riskLevel && l.riskLevel !== params.riskLevel) return false;
            if (params?.q && !JSON.stringify(l).toLowerCase().includes(params.q.toLowerCase())) return false;
            return true;
          })
        })
      )
    ),

  listRecordings: async (): Promise<{ items: SshRecordingItem[] }> =>
    ensureItems(
      await request<{ items?: SshRecordingItem[] | null }>('/recordings', { method: 'GET' }, () => ({
        items: previewStore.recordings
      }))
    ),

  getRecordingCast: (recordingId: string) =>
    request<string>(`/recordings/${recordingId}/cast`, { method: 'GET' }, () => DEMO_ASCIICAST),

  // Saved Queries (Server-persisted shared/private query library)
  listSavedQueries: async (): Promise<{ items: SavedQueryRecord[] }> =>
    ensureItems(
      await request<{ items?: SavedQueryRecord[] | null }>('/workbench/saved-queries', { method: 'GET' }, () => ({
        items: []
      }))
    ),

  upsertSavedQuery: async (
    payload: Omit<SavedQueryRecord, 'id' | 'createdBy' | 'updatedMs'> & { id?: string }
  ): Promise<SavedQueryRecord> => {
    const res = await request<{ item: SavedQueryRecord }>(
      '/workbench/saved-queries',
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        item: {
          id: payload.id || `qlib-${Date.now()}`,
          title: payload.title,
          description: payload.description,
          sql: payload.sql,
          tags: payload.tags,
          assetId: payload.assetId,
          database: payload.database,
          visibility: payload.visibility,
          createdBy: 'admin',
          updatedMs: Date.now()
        }
      })
    );
    return res.item;
  },

  deleteSavedQuery: (queryId: string) =>
    request<{ deleted: boolean }>(
      `/workbench/saved-queries/${encodeURIComponent(queryId)}`,
      { method: 'DELETE' },
      () => ({ deleted: true })
    ),

  // Multi-Modal: Redis & Infra (ES / Nacos / Consul)
  redisListKeys: (assetId: string, payload: { db: number; pattern: string; limit?: number }) =>
    request<RedisKeysResponse>(
      `/multimodal/${encodeURIComponent(assetId)}/redis/keys`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        db: payload.db,
        keys: [
          { key: 'session:admin:token', type: 'string', ttl: 3580 },
          { key: 'order:cache:latest', type: 'hash', ttl: -1 },
          { key: 'queue:async:jobs', type: 'list', ttl: -1 },
          { key: 'feature:flags:enabled', type: 'set', ttl: 86400 }
        ]
      })
    ),

  redisGetKey: (assetId: string, payload: { db: number; key: string }) =>
    request<RedisValueResponse>(
      `/multimodal/${encodeURIComponent(assetId)}/redis/get`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        key: payload.key,
        type: 'string',
        ttl: 3580,
        value: JSON.stringify({ user: 'admin', role: 'super_admin', ts: Date.now() }, null, 2)
      })
    ),

  redisRunCommand: (assetId: string, payload: { db: number; command: string }) =>
    request<RedisCommandResponse>(
      `/multimodal/${encodeURIComponent(assetId)}/redis/command`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        command: payload.command,
        reply: payload.command.trim().toUpperCase() === 'PING' ? 'PONG' : `OK [preview]: ${payload.command}`,
        elapsedMs: 3
      })
    ),

  infraInspect: (
    assetId: string,
    payload: { action: 'overview' | 'search' | 'get'; index?: string; query?: string; dataId?: string; group?: string; key?: string }
  ) =>
    request<InfraInspectResponse>(
      `/multimodal/${encodeURIComponent(assetId)}/infra/inspect`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        kind: 'elasticsearch',
        summary: { cluster_name: 'quesail-preview-cluster', status: 'green', number_of_nodes: 3 },
        items: [
          { index: 'quesail-orders-2026.12', health: 'green', 'docs.count': '128420', 'store.size': '42mb' },
          { index: 'quesail-audit-logs', health: 'green', 'docs.count': '45120', 'store.size': '15mb' }
        ]
      })
    ),

  // AI Assistant
  getAiConfig: () =>
    request<AiConfigResponse>('/ai/config', { method: 'GET' }, () => ({
      provider: 'openai-compatible',
      baseUrl: '',
      model: 'gpt-4o-mini',
      temperature: 0.2,
      hasApiKey: false,
      canConfigure: true
    })),

  saveAiConfig: (payload: { provider: string; baseUrl: string; model: string; apiKey?: string; temperature: number }) =>
    request<AiConfigResponse>(
      '/ai/config',
      { method: 'PUT', body: JSON.stringify(payload) },
      () => ({
        provider: payload.provider,
        baseUrl: payload.baseUrl,
        model: payload.model,
        temperature: payload.temperature,
        hasApiKey: Boolean(payload.apiKey),
        canConfigure: true
      })
    ),

  aiChat: (payload: AiChatRequest) =>
    request<AiChatResponse>(
      '/ai/chat',
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        reply: '本地预览模式已启用 built-in SQL Copilot：建议显式指定查询列名并加上 LIMIT 保护。',
        suggestedSql: payload.currentSql?.trim() || 'SELECT id, status, amount_cents\nFROM orders\nORDER BY id DESC\nLIMIT 100;',
        provider: 'quesail-builtin-copilot'
      })
    ),

  // Cross-DB Background Migrations
  listMigrations: async (): Promise<{ items: MigrationJobItem[] }> =>
    ensureItems(
      await request<{ items?: MigrationJobItem[] | null }>('/migrations', { method: 'GET' }, () => ({
        items: []
      }))
    ),

  createMigration: async (payload: CreateMigrationPayload): Promise<MigrationJobItem> => {
    const res = await request<{ job: MigrationJobItem }>(
      '/migrations',
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        job: {
          id: `mig-${Date.now()}`,
          jobName: payload.jobName,
          sourceAssetId: payload.sourceAssetId,
          targetAssetId: payload.targetAssetId,
          sourceDb: payload.sourceDb,
          targetDb: payload.targetDb,
          tables: payload.tables,
          options: payload.options,
          jobState: 'completed',
          totalTables: payload.tables.length,
          doneTables: payload.tables.length,
          totalRows: payload.tables.length * 100,
          migratedRows: payload.tables.length * 100,
          progressPct: 100,
          logs: ['[preview] 模拟跨库迁移已完成（阶段1 DDL -> 阶段2 数据 -> 阶段3 后置索引与外键）'],
          generatedSql: `-- Preview DDL for ${payload.tables.join(', ')}`,
          createdBy: 'admin',
          createdMs: Date.now(),
          updatedMs: Date.now()
        }
      })
    );
    return res.job;
  },

  // Group 1: Symbol Lookup, C++ SQL Optimizer, Dialect Converter, Dependencies
  lookupSymbol: async (
    assetId: string,
    payload: { driver?: string; database?: string; schema?: string; sql: string; cursor: number; symbol?: string }
  ): Promise<SymbolInfoResponse | null> => {
    try {
      return await request<SymbolInfoResponse>(
        `/workbench/${encodeURIComponent(assetId)}/symbol-info`,
        { method: 'POST', body: JSON.stringify(payload) },
        () => {
          const text = payload.sql || '';
          const cur = Math.max(0, Math.min(payload.cursor, text.length));
          let start = cur;
          while (start > 0 && /[\w.$]/.test(text[start - 1])) start--;
          let end = cur;
          while (end < text.length && /[\w.$]/.test(text[end])) end++;
          const rawToken = (payload.symbol || text.slice(start, end)).trim();
          const token = rawToken.includes('.') ? rawToken.split('.').pop() || rawToken : rawToken;
          if (!token) {
            return { found: false, kind: 'unknown', name: '' };
          }
          const matchedTable = DEMO_SCHEMA.tables.find(
            (tb) => tb.name.toLowerCase() === token.toLowerCase()
          );
          if (matchedTable) {
            return {
              found: true,
              kind: matchedTable.kind,
              schema: matchedTable.schema,
              name: matchedTable.name,
              tableName: matchedTable.name,
              detail: `${matchedTable.schema}.${matchedTable.name} (${matchedTable.columns.length} columns)`,
              comment: matchedTable.comment || '示例数据表',
              columns: matchedTable.columns.map((c) => ({
                name: c.name,
                type: c.type,
                primaryKey: c.primaryKey
              })),
              targetKind: matchedTable.kind,
              from: start,
              to: end
            };
          }
          for (const tb of DEMO_SCHEMA.tables) {
            const matchedCol = tb.columns.find((c) => c.name.toLowerCase() === token.toLowerCase());
            if (matchedCol) {
              return {
                found: true,
                kind: 'column',
                schema: tb.schema,
                name: matchedCol.name,
                tableName: tb.name,
                detail: `${tb.schema}.${tb.name}.${matchedCol.name} : ${matchedCol.type}`,
                comment: `${tb.schema}.${tb.name} 字段`,
                columns: tb.columns.map((c) => ({
                  name: c.name,
                  type: c.type,
                  primaryKey: c.primaryKey
                })),
                targetKind: tb.kind,
                from: start,
                to: end
              };
            }
          }
          return { found: false, kind: 'unknown', name: token, from: start, to: end };
        }
      );
    } catch {
      return null;
    }
  },

  optimizeSql: (
    assetId: string,
    payload: { driver?: string; database?: string; schema?: string; sql: string }
  ) =>
    request<OptimizeSqlResponse>(
      `/workbench/${encodeURIComponent(assetId)}/optimize-sql`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        ok: true,
        elapsedMs: 14,
        baselineCost: 1420.5,
        bestCost: 186.2,
        rulesApplied: ['PredicatePushdown', 'ProjectionPruning', 'LimitPushdown', 'IndexSeekRewrite'],
        advice: [
          {
            title: '避免 SELECT * 减少回表开销',
            detail: '建议显式投影业务所需列，可配合覆盖索引消除回表 IO。',
            line: 1
          },
          {
            title: 'WHERE 条件列建议建立联合索引',
            detail: '对高频过滤字段与排序字段建立组合索引 (status, id DESC)，预估扫描成本下降 86%。',
            line: 3
          }
        ],
        planReport:
          'Limit (cost=0.43..186.20 rows=100)\n  -> Index Scan Backward using idx_orders_status_id on orders (cost=0.43..186.20 rows=100)\n       Filter: (status = \'PAID\')',
        diagnostics: []
      })
    ),

  convertSql: (
    assetId: string,
    payload: { sourceDriver?: string; targetDriver: string; database?: string; schema?: string; sql: string }
  ) =>
    request<ConvertSqlResponse>(
      `/workbench/${encodeURIComponent(assetId)}/convert-sql`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        const src = payload.sourceDriver || 'postgresql';
        const tgt = payload.targetDriver;
        let converted = payload.sql;
        const changes: ConvertSqlResponse['changes'] = [];
        if (tgt === 'mysql' && /LIMIT\s+(\d+)\s+OFFSET\s+(\d+)/i.test(converted)) {
          const prev = converted;
          converted = converted.replace(/LIMIT\s+(\d+)\s+OFFSET\s+(\d+)/gi, 'LIMIT $2, $1');
          changes.push({ statement: 1, before: prev, after: converted });
        } else if (tgt === 'oracle' && /\bLIMIT\s+(\d+)/i.test(converted)) {
          const prev = converted;
          converted = converted.replace(/\bLIMIT\s+(\d+)/gi, 'FETCH FIRST $1 ROWS ONLY');
          changes.push({ statement: 1, before: prev, after: converted });
        } else if (tgt === 'mssql' && /\bSELECT\s+/i.test(converted) && /\bLIMIT\s+(\d+)/i.test(converted)) {
          const m = /\bLIMIT\s+(\d+)/i.exec(converted);
          const prev = converted;
          if (m) {
            converted = converted.replace(/\bSELECT\s+/i, `SELECT TOP ${m[1]} `).replace(/\bLIMIT\s+\d+/gi, '');
            changes.push({ statement: 1, before: prev, after: converted });
          }
        }
        return {
          ok: true,
          targetValidated: true,
          sourceDialect: src,
          targetDialect: tgt,
          convertedSql: converted,
          notes: [`已从 ${src.toUpperCase()} 转换为 ${tgt.toUpperCase()} 语法规范并通过目标词法校验。`],
          changes,
          diagnostics: []
        };
      }
    ),

  getObjectDependencies: (assetId: string, database?: string) =>
    request<DependenciesResponse>(
      `/workbench/${encodeURIComponent(assetId)}/dependencies${database ? `?database=${encodeURIComponent(database)}` : ''}`,
      { method: 'GET' },
      () => ({
        nodes: [
          { id: 'public.customers', name: 'customers', kind: 'table', schema: 'public' },
          { id: 'public.orders', name: 'orders', kind: 'table', schema: 'public' },
          { id: 'public.order_items', name: 'order_items', kind: 'table', schema: 'public' },
          { id: 'public.v_paid_orders', name: 'v_paid_orders', kind: 'view', schema: 'public' },
          { id: 'public.fn_calc_gmv', name: 'fn_calc_gmv', kind: 'function', schema: 'public' }
        ],
        edges: [
          { from: 'public.orders', to: 'public.customers', relation: 'FOREIGN_KEY' },
          { from: 'public.order_items', to: 'public.orders', relation: 'FOREIGN_KEY' },
          { from: 'public.v_paid_orders', to: 'public.orders', relation: 'VIEW_DEPENDS_ON' },
          { from: 'public.fn_calc_gmv', to: 'public.v_paid_orders', relation: 'ROUTINE_READS' }
        ]
      })
    ),

  // Group 2: Async Masked Exports & Scheduled SQL
  listExports: async (): Promise<{ items: ExportJobItem[] }> =>
    ensureItems(
      await request<{ items?: ExportJobItem[] | null }>('/exports', { method: 'GET' }, () => ({
        items: previewStore.exports
      }))
    ),

  createExport: async (payload: {
    assetId: string;
    database?: string;
    sql: string;
    format: 'csv' | 'jsonl' | 'sql';
  }): Promise<ExportJobItem> => {
    const raw = await request<RawRecord>(
      '/exports',
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        const asset = previewStore.assets.find((a) => a.id === payload.assetId);
        const created: ExportJobItem = {
          id: `exp-${Date.now()}`,
          assetId: payload.assetId,
          assetName: asset?.assetName || payload.assetId,
          database: payload.database,
          sql: payload.sql,
          format: payload.format,
          status: 'completed',
          rowCount: DEMO_QUERY_RESULT.rows.length,
          fileBytes: 2048,
          fileName: `export_${Date.now()}.${payload.format}`,
          createdBy: DEMO_USER.username,
          createdMs: Date.now(),
          completedMs: Date.now()
        };
        previewStore.exports.unshift(created);
        return created;
      }
    );
    return (raw.job ?? raw.item ?? raw) as ExportJobItem;
  },

  downloadExportFile: async (jobId: string, filename: string): Promise<void> => {
    const triggerDownload = (blob: Blob) => {
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = filename || `quesail-export-${jobId}`;
      document.body.appendChild(a);
      a.click();
      a.remove();
      URL.revokeObjectURL(url);
    };

    if (isOfflineMode) {
      const sample = [
        DEMO_QUERY_RESULT.columns.join(','),
        ...DEMO_QUERY_RESULT.rows.map((r) => r.map((c) => `"${String(c ?? '')}"`).join(','))
      ].join('\n');
      triggerDownload(new Blob([sample], { type: 'text/csv;charset=utf-8' }));
      return;
    }

    const doFetch = async (token: string | null) => {
      const headers = new Headers();
      if (token) headers.set('Authorization', `Bearer ${token}`);
      return fetch(`/api/v1/exports/${encodeURIComponent(jobId)}/download`, {
        method: 'GET',
        headers,
        credentials: 'include'
      });
    };

    let res = await doFetch(getAccessToken());
    if (res.status === 401) {
      const refreshed = await rotateRefreshToken();
      if (refreshed) {
        res = await doFetch(refreshed);
      }
    }
    if (!res.ok) {
      const text = await res.text().catch(() => res.statusText);
      throw new ApiError(res.status, text || `下载导出文件失败 (HTTP ${res.status})`);
    }
    const blob = await res.blob();
    triggerDownload(blob);
  },

  listScheduledSql: async (): Promise<{ items: ScheduledSqlTask[] }> =>
    ensureItems(
      await request<{ items?: ScheduledSqlTask[] | null }>('/scheduled-sql', { method: 'GET' }, () => ({
        items: previewStore.scheduledSql
      }))
    ),

  saveScheduledSql: async (
    payload: Partial<ScheduledSqlTask> & { name: string; assetId: string; sql: string; cronExpr: string }
  ): Promise<ScheduledSqlTask> => {
    const raw = await request<RawRecord>(
      '/scheduled-sql',
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        const asset = previewStore.assets.find((a) => a.id === payload.assetId);
        const channel = previewStore.notificationChannels.find((c) => c.id === payload.channelId);
        if (payload.id) {
          const idx = previewStore.scheduledSql.findIndex((t) => t.id === payload.id);
          if (idx >= 0) {
            previewStore.scheduledSql[idx] = {
              ...previewStore.scheduledSql[idx],
              ...payload,
              assetName: asset?.assetName || previewStore.scheduledSql[idx].assetName,
              channelName: channel?.name,
              updatedMs: Date.now()
            };
            return previewStore.scheduledSql[idx];
          }
        }
        const created: ScheduledSqlTask = {
          id: `sched-sql-${Date.now()}`,
          name: payload.name,
          assetId: payload.assetId,
          assetName: asset?.assetName || payload.assetId,
          database: payload.database,
          sql: payload.sql,
          cronExpr: payload.cronExpr,
          channelId: payload.channelId,
          channelName: channel?.name,
          isEnabled: payload.isEnabled ?? true,
          lastStatus: 'pending',
          createdMs: Date.now(),
          updatedMs: Date.now()
        };
        previewStore.scheduledSql.unshift(created);
        return created;
      }
    );
    return (raw.task ?? raw.item ?? raw) as ScheduledSqlTask;
  },

  deleteScheduledSql: (id: string) =>
    request<{ deleted?: boolean }>(
      `/scheduled-sql/${encodeURIComponent(id)}`,
      { method: 'DELETE' },
      () => {
        previewStore.scheduledSql = previewStore.scheduledSql.filter((t) => t.id !== id);
        return { deleted: true };
      }
    ),

  runScheduledSql: (id: string) =>
    request<ScheduledSqlRunResult>(
      `/scheduled-sql/${encodeURIComponent(id)}/run`,
      { method: 'POST' },
      () => {
        const idx = previewStore.scheduledSql.findIndex((t) => t.id === id);
        if (idx >= 0) {
          previewStore.scheduledSql[idx].lastStatus = 'succeeded';
          previewStore.scheduledSql[idx].lastRunMs = Date.now();
          previewStore.scheduledSql[idx].lastMessage = '预览执行完成 (12 ms, 返回 4 行)';
        }
        return { ok: true, rowCount: 4, elapsedMs: 12, status: 'succeeded', message: '定时任务触发执行成功' };
      }
    ),

  // Group 3: NoSQL / MQ Inspector (MongoDB / Kafka / ZooKeeper / ClickHouse)
  nosqlInspect: (
    assetId: string,
    payload: { action: string; target?: string; filter?: string; limit?: number }
  ) =>
    request<NoSqlInspectResponse>(
      `/multimodal/${encodeURIComponent(assetId)}/nosql/inspect`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        const asset = previewStore.assets.find((a) => a.id === assetId);
        const drv = (asset?.driverKey || 'mongodb').toLowerCase();
        if (drv.includes('kafka')) {
          return {
            kind: 'kafka',
            summary: { brokers: 3, topics: 6, consumerGroups: 4, status: 'healthy' },
            items: [
              { name: 'orders.paid.events', partitions: 12, replicationFactor: 3, lag: 0 },
              { name: 'audit.trail.stream', partitions: 6, replicationFactor: 3, lag: 2 },
              { name: 'dlq.payment.retry', partitions: 3, replicationFactor: 3, lag: 14 }
            ],
            documents: payload.target
              ? [
                  { partition: 0, offset: 48120, key: 'ORD-2026-0091', value: { event: 'ORDER_PAID', amountCents: 19900 } },
                  { partition: 1, offset: 48121, key: 'ORD-2026-0092', value: { event: 'ORDER_PAID', amountCents: 8900 } }
                ]
              : undefined
          };
        }
        if (drv.includes('zookeeper') || drv === 'zk') {
          return {
            kind: 'zookeeper',
            summary: { mode: 'leader', znodes: 128, latencyMs: 2 },
            items: [
              { path: '/quesail/cluster/leader', ephemeral: true, dataLength: 42 },
              { path: '/quesail/config/routing', ephemeral: false, dataLength: 512 },
              { path: '/brokers/ids/0', ephemeral: true, dataLength: 188 }
            ],
            raw: JSON.stringify({ leader: 'node-01', epoch: 14, updatedAt: new Date().toISOString() }, null, 2)
          };
        }
        if (drv.includes('clickhouse')) {
          return {
            kind: 'clickhouse',
            summary: { version: '24.8', tables: 8, totalRows: '18.4M', diskUsed: '1.8 GB' },
            items: [
              { name: 'events_log', engine: 'MergeTree', total_rows: 15420100, total_bytes: '1.4 GB' },
              { name: 'sql_metrics_1m', engine: 'SummingMergeTree', total_rows: 3012000, total_bytes: '410 MB' }
            ],
            documents: payload.target
              ? [{ ts: '2026-12-17 08:00:00', service: 'web-api', p99_ms: 18.4, qps: 612 }]
              : undefined
          };
        }
        return {
          kind: 'mongodb',
          summary: { database: asset?.dbName || 'app_nosql', collections: 4, storageSize: '256 MB' },
          items: [
            { name: 'order_snapshots', count: 48210, avgObjSize: 1240 },
            { name: 'session_traces', count: 125400, avgObjSize: 640 },
            { name: 'webhook_deliveries', count: 9412, avgObjSize: 880 }
          ],
          documents: payload.target
            ? [
                { _id: '6760c1a8e4b01a', orderNo: 'ORD-2026-1001', status: 'PAID', tags: ['vip', 'flash'] },
                { _id: '6760c1a8e4b01b', orderNo: 'ORD-2026-1002', status: 'SHIPPED', tags: ['standard'] }
              ]
            : undefined
        };
      }
    ),

  // Group 4: SSH Batch Execution & Session Supervision
  batchExecSsh: (payload: { assetIds: string[]; command: string; timeoutSec?: number }) =>
    request<SshBatchExecResponse>(
      '/ssh/batch-exec',
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        results: payload.assetIds.map((id) => {
          const asset = previewStore.assets.find((a) => a.id === id);
          const blocked = /\brm\s+-rf\b|\bmkfs\b|\bshutdown\b/i.test(payload.command);
          return {
            assetId: id,
            assetName: asset?.assetName || id,
            host: asset?.host || '127.0.0.1',
            status: blocked ? 'blocked' : 'ok',
            exitCode: blocked ? 126 : 0,
            stdout: blocked ? '' : `[preview ${asset?.host || id}] $ ${payload.command}\nup 42 days, load average: 0.18, 0.22, 0.19\n`,
            stderr: blocked ? 'Blocked by SSH command guard policy' : '',
            reason: blocked ? '命中高危命令阻断策略' : undefined,
            elapsedMs: 38
          };
        })
      })
    ),

  listActiveSshSessions: async (): Promise<{ items: ActiveSshSession[] }> =>
    ensureItems(
      await request<{ items?: ActiveSshSession[] | null }>('/ssh/sessions/active', { method: 'GET' }, () => ({
        items: previewStore.activeSshSessions
      }))
    ),

  watchSshSession: (sessionId: string) =>
    request<SshSessionWatchResponse>(
      `/ssh/sessions/${encodeURIComponent(sessionId)}/watch`,
      { method: 'GET' },
      () => ({
        sessionId,
        snapshot: `opsadmin@prod-app-node-01:~$ systemctl status quesail-worker\n● quesail-worker.service - Quesail C++ Worker\n   Active: active (running) since Wed 2026-12-16 04:00:00 UTC\n   Memory: 48.2M\nopsadmin@prod-app-node-01:~$ tail -n 3 /var/log/quesail/worker.log\n[INFO] pool=prod-orders-pg16 latency=4ms`,
        updatedMs: Date.now(),
        status: 'active'
      })
    ),

  terminateSshSession: (sessionId: string) =>
    request<{ terminated: boolean; message?: string }>(
      `/ssh/sessions/${encodeURIComponent(sessionId)}/terminate`,
      { method: 'POST' },
      () => {
        previewStore.activeSshSessions = previewStore.activeSshSessions.filter((s) => s.id !== sessionId);
        return { terminated: true, message: `SSH 会话 ${sessionId} 已强制断开` };
      }
    ),

  // Group 5: MFA, Notification Channels, Ticket Schedule, Desktop Sync Bundle, Prometheus Metrics
  getMfaStatus: () =>
    request<MfaStatusResponse>('/auth/mfa/status', { method: 'GET' }, () => clone(previewStore.mfaStatus)),

  setupMfa: () =>
    request<MfaSetupResponse>('/auth/mfa/setup', { method: 'POST' }, () => ({
      secret: 'JBSWY3DPEHPK3PXP',
      otpauthUrl: 'otpauth://totp/Quesail:admin@quesail.local?secret=JBSWY3DPEHPK3PXP&issuer=Quesail'
    })),

  verifyMfa: (code: string) =>
    request<MfaVerifyResponse>(
      '/auth/mfa/verify',
      { method: 'POST', body: JSON.stringify({ code }) },
      () => {
        previewStore.mfaStatus = {
          ...previewStore.mfaStatus,
          enabled: true,
          recoveryCodesRemaining: 6,
          updatedMs: Date.now()
        };
        return {
          enabled: true,
          verified: true,
          recoveryCodes: ['QS-8192-AB', 'QS-4410-CD', 'QS-9921-EF', 'QS-3104-GH', 'QS-7712-IJ', 'QS-5508-KL']
        };
      }
    ),

  disableMfa: (code?: string) =>
    request<{ enabled: boolean }>(
      '/auth/mfa/disable',
      { method: 'POST', body: JSON.stringify({ code: code || '' }) },
      () => {
        previewStore.mfaStatus = { ...previewStore.mfaStatus, enabled: false, updatedMs: Date.now() };
        return { enabled: false };
      }
    ),

  listNotificationChannels: async (): Promise<{ items: NotificationChannel[] }> =>
    ensureItems(
      await request<{ items?: NotificationChannel[] | null }>('/notifications/channels', { method: 'GET' }, () => ({
        items: previewStore.notificationChannels
      }))
    ),

  saveNotificationChannel: async (
    payload: Partial<NotificationChannel> & { name: string; kind: string; webhookUrl: string }
  ): Promise<NotificationChannel> => {
    const raw = await request<RawRecord>(
      '/notifications/channels',
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        if (payload.id) {
          const idx = previewStore.notificationChannels.findIndex((c) => c.id === payload.id);
          if (idx >= 0) {
            previewStore.notificationChannels[idx] = {
              ...previewStore.notificationChannels[idx],
              ...payload,
              updatedMs: Date.now()
            };
            return previewStore.notificationChannels[idx];
          }
        }
        const created: NotificationChannel = {
          id: `ch-${Date.now()}`,
          name: payload.name,
          kind: payload.kind,
          webhookUrl: payload.webhookUrl,
          secret: payload.secret,
          isEnabled: payload.isEnabled ?? true,
          createdMs: Date.now()
        };
        previewStore.notificationChannels.unshift(created);
        return created;
      }
    );
    return (raw.channel ?? raw.item ?? raw) as NotificationChannel;
  },

  deleteNotificationChannel: (id: string) =>
    request<{ deleted?: boolean }>(
      `/notifications/channels/${encodeURIComponent(id)}`,
      { method: 'DELETE' },
      () => {
        previewStore.notificationChannels = previewStore.notificationChannels.filter((c) => c.id !== id);
        return { deleted: true };
      }
    ),

  testNotificationChannel: (id: string) =>
    request<{ ok: boolean; message: string; statusCode?: number }>(
      `/notifications/channels/${encodeURIComponent(id)}/test`,
      { method: 'POST' },
      () => ({ ok: true, message: '测试通知已发送成功 (preview)', statusCode: 200 })
    ),

  getTicketSchedule: (ticketId: string) =>
    request<TicketScheduleInfo>(
      `/tickets/${encodeURIComponent(ticketId)}/schedule`,
      { method: 'GET' },
      () => {
        const t = previewStore.tickets.find((x) => x.id === ticketId);
        return {
          ticketId,
          scheduledMs: t?.schedExecMs,
          windowLabel: t?.schedWindowLabel
        };
      }
    ),

  scheduleTicket: (ticketId: string, payload: { scheduledMs: number; windowLabel?: string }) =>
    request<TicketScheduleInfo>(
      `/tickets/${encodeURIComponent(ticketId)}/schedule`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => {
        const t = previewStore.tickets.find((x) => x.id === ticketId);
        if (t) {
          t.schedExecMs = payload.scheduledMs;
          t.schedWindowLabel = payload.windowLabel;
          t.updatedMs = Date.now();
        }
        return {
          ticketId,
          scheduledMs: payload.scheduledMs,
          windowLabel: payload.windowLabel,
          status: 'scheduled'
        };
      }
    ),

  getDesktopSyncBundle: () =>
    request<DesktopSyncBundle>('/sync/desktop-bundle', { method: 'GET' }, () => ({
      version: '2.0',
      exportedAtMs: Date.now(),
      groups: previewStore.projects.map((p) => ({ id: p.id, name: p.projName })),
      connections: previewStore.assets.map((a) => ({
        id: a.id,
        groupId: a.projectId,
        name: a.assetName,
        driver: a.driverKey,
        host: a.host,
        port: a.port,
        database: a.dbName,
        user: a.username,
        environment: a.envTier,
        readOnly: a.readOnly
      }))
    })),

  getPrometheusMetrics: async (): Promise<string> => {
    const demoMetrics = [
      '# HELP quesail_http_requests_total Total HTTP requests handled by Quesail web-api',
      '# TYPE quesail_http_requests_total counter',
      'quesail_http_requests_total{status="2xx"} 14820',
      'quesail_http_requests_total{status="4xx"} 42',
      '# HELP quesail_sql_queries_total Total SQL executions dispatched to worker',
      '# TYPE quesail_sql_queries_total counter',
      'quesail_sql_queries_total{result="ok"} 3912',
      '# HELP quesail_active_ssh_sessions Current active Web SSH sessions',
      '# TYPE quesail_active_ssh_sessions gauge',
      `quesail_active_ssh_sessions ${previewStore.activeSshSessions.length}`,
      '# HELP quesail_scheduled_sql_tasks_total Configured scheduled SQL tasks',
      '# TYPE quesail_scheduled_sql_tasks_total gauge',
      `quesail_scheduled_sql_tasks_total ${previewStore.scheduledSql.length}`
    ].join('\n');

    if (isOfflineMode) return demoMetrics;
    try {
      const headers = new Headers();
      const token = getAccessToken();
      if (token) headers.set('Authorization', `Bearer ${token}`);
      const res = await fetch('/metrics', { method: 'GET', headers, credentials: 'include' });
      if (!res.ok) return demoMetrics;
      return await res.text();
    } catch {
      return demoMetrics;
    }
  }
};

export function buildMigrationEventsUrl(jobId: string): string {
  const token = getAccessToken() || '';
  return `/api/v1/migrations/${encodeURIComponent(jobId)}/events?token=${encodeURIComponent(token)}`;
}

export function buildSshWsUrl(assetId: string): string {
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  const token = getAccessToken() || '';
  return `${proto}//${window.location.host}/api/v1/ssh/${encodeURIComponent(assetId)}/terminal?token=${encodeURIComponent(token)}`;
}
