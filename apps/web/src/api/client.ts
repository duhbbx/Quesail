import type {
  ActiveSshSession,
  AiChatRequest,
  AiChatResponse,
  AiConfigResponse,
  AssetDiagnosticResult,
  AssetItem,
  AuditLogItem,
  AuthUser,
  CatalogNode,
  CatalogResponse,
  CompleteSqlResponse,
  ConvertSqlResponse,
  CreateMigrationPayload,
  DBAccessRequest,
  DbMonitorSnapshot,
  DependenciesResponse,
  DesktopSyncBundle,
  DiagnoseSqlResponse,
  DriverCatalogItem,
  DriverListResponse,
  DriverRuntimeInfo,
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
  PlatformPreferences,
  PolicyCheckResponse,
  PreferencesResponse,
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
  TableDataCommitPayload,
  TableDataCommitResponse,
  TableDataQueryPayload,
  TableDataResponse,
  TableDdlPreviewPayload,
  TableDdlPreviewResponse,
  TableDetailResponse,
  TerminalColorPreset,
  TicketImpactReport,
  TicketItem,
  TicketPayload,
  TicketScheduleInfo,
  UserAssetGrant,
  UserItem,
  WarmMetadataResponse,
  WorkflowPresetItem,
  WorkflowTemplate,
  WorkflowValidationResponse,
  WorkflowVersion
} from '../types/api';

const TOKEN_KEY = 'quesail_access_token';
const LEGACY_OFFLINE_KEYS = ['quesail_offline_preview', 'quesail_demo_users_v1'];

// Clean up any stale offline preview flags left in browser storage from earlier builds.
try {
  LEGACY_OFFLINE_KEYS.forEach((k) => localStorage.removeItem(k));
  if (localStorage.getItem(TOKEN_KEY) === 'preview-token') {
    localStorage.removeItem(TOKEN_KEY);
  }
} catch {
  // Ignore storage access errors
}

export class ApiError extends Error {
  status: number;
  isAuthExpired: boolean;
  constructor(status: number, message: string) {
    super(message);
    this.status = status;
    this.isAuthExpired = status === 401;
  }
}

export function isAuthExpiredError(err: unknown): boolean {
  return err instanceof ApiError && (err.isAuthExpired || err.status === 401);
}

let lastAuthExpiredEventMs = 0;

export function notifyAuthExpired(reason?: string): void {
  setAccessToken(null);
  const now = Date.now();
  if (now - lastAuthExpiredEventMs < 2000) return;
  lastAuthExpiredEventMs = now;
  window.dispatchEvent(new CustomEvent('quesail:auth-expired', { detail: { message: reason } }));
}

export async function refreshAccessToken(): Promise<string | null> {
  return rotateRefreshToken();
}

let refreshInFlight: Promise<string | null> | null = null;

export function getAccessToken(): string | null {
  const token = localStorage.getItem(TOKEN_KEY);
  if (token === 'preview-token') {
    localStorage.removeItem(TOKEN_KEY);
    return null;
  }
  return token;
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

function parseErrorBody(errText: string, status: number): string {
  try {
    const errObj = JSON.parse(errText) as { error?: { message?: string } | string; message?: string };
    if (errObj?.error && typeof errObj.error === 'object' && typeof errObj.error.message === 'string') {
      return errObj.error.message;
    }
    if (typeof errObj?.message === 'string') {
      return errObj.message;
    }
    if (typeof errObj?.error === 'string') {
      return errObj.error;
    }
  } catch {
    // Non-JSON body
  }
  return errText || `HTTP ${status}`;
}

async function request<T>(path: string, init: RequestInit = {}): Promise<T> {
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

  let res = await doFetch(getAccessToken());
  if (res.status === 401 && path !== '/auth/login' && path !== '/auth/bootstrap') {
    const refreshed = await rotateRefreshToken();
    if (refreshed) {
      res = await doFetch(refreshed);
    }
  }

  if (!res.ok) {
    const errText = await res.text().catch(() => res.statusText);
    const errMsg = parseErrorBody(errText, res.status);
    if (res.status === 401 && path !== '/auth/login' && path !== '/auth/bootstrap' && path !== '/auth/refresh') {
      notifyAuthExpired(errMsg);
    }
    throw new ApiError(res.status, errMsg);
  }

  if (res.status === 204) {
    return undefined as T;
  }
  const ct = res.headers.get('content-type') || '';
  if (ct.includes('application/json')) {
    return (await res.json()) as T;
  }
  return (await res.text()) as unknown as T;
}

type RawRecord = Record<string, any>;

function ensureItems<T>(res: { items?: T[] | null } | null | undefined): { items: T[] } {
  return { items: Array.isArray(res?.items) ? res.items : [] };
}

function normalizeUserItem(raw: RawRecord): UserItem {
  const roleIds = Array.isArray(raw.roleIds)
    ? raw.roleIds.map(String).filter(Boolean)
    : Array.isArray(raw.roles)
    ? raw.roles.map(String).filter(Boolean)
    : [];
  const roleCodes = Array.isArray(raw.roleCodes) ? raw.roleCodes.map(String).filter(Boolean) : undefined;
  const roleNames = Array.isArray(raw.roleNames) ? raw.roleNames.map(String).filter(Boolean) : [];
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

function normalizeTicketGraph(rawGraph: unknown): TicketItem['workflowGraph'] {
  if (!rawGraph || typeof rawGraph !== 'object') return undefined;
  const g = rawGraph as RawRecord;
  const rawNodes = Array.isArray(g.nodes) ? (g.nodes as RawRecord[]) : [];
  const rawEdges = Array.isArray(g.edges) ? (g.edges as RawRecord[]) : [];
  return {
    nodes: rawNodes.map((n, idx) => {
      const pos = (n.position && typeof n.position === 'object' ? n.position : {}) as RawRecord;
      const data = (n.data && typeof n.data === 'object' ? n.data : {}) as RawRecord;
      const kind = String(data.kind || n.type || 'approval');
      return {
        ...n,
        id: String(n.id || `node-${idx}`),
        type: String(n.type || kind),
        position: {
          x: typeof pos.x === 'number' && Number.isFinite(pos.x) ? pos.x : 40 + idx * 240,
          y: typeof pos.y === 'number' && Number.isFinite(pos.y) ? pos.y : 80
        },
        data: {
          ...data,
          kind: kind as never,
          label: String(data.label || n.id || kind),
          approvalMode: (data.approvalMode ?? data.mode) as never,
          approverRoles: Array.isArray(data.approverRoles)
            ? data.approverRoles.map(String)
            : Array.isArray(data.assigneeRoles)
            ? data.assigneeRoles.map(String)
            : undefined
        }
      };
    }),
    edges: rawEdges.map((e, idx) => ({
      ...e,
      id: String(e.id || `edge-${idx}`),
      source: String(e.source || ''),
      target: String(e.target || '')
    }))
  } as TicketItem['workflowGraph'];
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
  const wfGraph = normalizeTicketGraph(t.workflowGraph ?? wfVer?.graph ?? wfVer?.graphJson);
  const approvals = Array.isArray(t.approvals)
    ? t.approvals
    : Array.isArray(raw.approvals)
    ? raw.approvals
    : [];
  return {
    ...(t as unknown as TicketItem),
    applicantName: t.applicantName ? String(t.applicantName) : undefined,
    assetName: t.assetName ? String(t.assetName) : undefined,
    payload: payloadObj,
    payloadJson: payloadObj,
    policyJson: t.policyJson ?? t.policy,
    execLogJson: t.execLogJson ?? t.execLog,
    workflowGraph: wfGraph,
    approvals
  };
}

const DEFAULT_TERMINAL_THEME: TerminalColorPreset = {
  id: 'quesail-dark',
  name: 'Quesail Dark',
  background: '#0f172a',
  foreground: '#e2e8f0',
  cursor: '#38bdf8',
  selectionBackground: '#334155',
  black: '#1e293b',
  red: '#f87171',
  green: '#4ade80',
  yellow: '#facc15',
  blue: '#60a5fa',
  magenta: '#c084fc',
  cyan: '#22d3ee',
  white: '#f1f5f9',
  brightBlack: '#475569',
  brightRed: '#fca5a5',
  brightGreen: '#86efac',
  brightYellow: '#fde047',
  brightBlue: '#93c5fd',
  brightMagenta: '#d8b4fe',
  brightCyan: '#67e8f9',
  brightWhite: '#ffffff'
};

export const api = {
  health: async (): Promise<HealthResponse> => {
    const raw = await request<HealthResponse>('/health', { method: 'GET' });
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
    const raw = await request<RawRecord>('/auth/bootstrap', {
      method: 'POST',
      body: JSON.stringify({ ...payload, mode, authSource: mode })
    });
    let accessToken = String(raw.accessToken || '');
    if (!accessToken) {
      const loginRaw = await request<RawRecord>('/auth/login', {
        method: 'POST',
        body: JSON.stringify({ username: payload.username, password: payload.password, mode: 'local', authSource: 'local' })
      });
      accessToken = String(loginRaw.accessToken || '');
    }
    if (accessToken) {
      setAccessToken(accessToken);
    }
    const rawUser = raw.user ?? raw;
    let normalized = normalizeAuthUser(rawUser);
    if (!rawUser?.permissions && accessToken) {
      try {
        normalized = await api.me();
      } catch {
        // Fallback to normalized bootstrap user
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
    const raw = await request<RawRecord>('/auth/login', {
      method: 'POST',
      body: JSON.stringify({ ...payload, mode, authSource: mode })
    });
    const accessToken = String(raw.accessToken || '');
    if (accessToken) {
      setAccessToken(accessToken);
    }
    const rawUser = raw.user ?? raw;
    if (!rawUser?.permissions && accessToken) {
      try {
        const me = await api.me();
        return { accessToken, user: me };
      } catch {
        // Fallback to normalized login payload user
      }
    }
    return { accessToken, user: normalizeAuthUser(rawUser) };
  },

  me: async (): Promise<AuthUser> => {
    const raw = await request<unknown>('/auth/me', { method: 'GET' });
    return normalizeAuthUser(raw);
  },

  changePassword: async (payload: {
    oldPassword: string;
    newPassword: string;
  }): Promise<{ accessToken: string; user: AuthUser }> => {
    const raw = await request<RawRecord>('/auth/change-password', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    const accessToken = String(raw.accessToken || '');
    if (accessToken) {
      setAccessToken(accessToken);
    }
    let user = normalizeAuthUser(raw.user ?? raw);
    if (accessToken && (!raw.user?.permissions || user.mustResetPw)) {
      try {
        user = await api.me();
      } catch {
        // fallback to normalized response
      }
    }
    return { accessToken, user };
  },

  logout: async (): Promise<void> => {
    try {
      await request<void>('/auth/logout', { method: 'POST' });
    } catch {
      // ignore logout error on expired token
    }
  },

  // Users & Roles & Projects
  listUsers: async (q?: string): Promise<{ items: UserItem[] }> => {
    const raw = await request<{ items?: RawRecord[] | null }>(
      `/users${q ? `?username=${encodeURIComponent(q)}` : ''}`,
      { method: 'GET' }
    );
    return {
      items: (Array.isArray(raw?.items) ? raw.items : []).map((u) => normalizeUserItem(u))
    };
  },

  createUser: async (
    payload: Partial<UserItem> & { password?: string; roleIds?: string[]; mustResetPw?: boolean }
  ): Promise<{ user: UserItem; initialPassword?: string }> => {
    const requestedRoleIds = Array.isArray(payload.roleIds)
      ? payload.roleIds
      : Array.isArray(payload.roles)
      ? payload.roles
      : [];
    const raw = await request<RawRecord>('/users', {
      method: 'POST',
      body: JSON.stringify({ ...payload, roleIds: requestedRoleIds })
    });
    return {
      user: normalizeUserItem((raw.user ?? raw) as RawRecord),
      initialPassword: raw.initialPassword ? String(raw.initialPassword) : undefined
    };
  },

  updateUser: async (
    userId: string,
    payload: Partial<UserItem> & { password?: string; resetPassword?: string; roleIds?: string[]; replaceRoles?: boolean }
  ): Promise<UserItem> => {
    const raw = await request<RawRecord>(`/users/${userId}`, {
      method: 'PATCH',
      body: JSON.stringify(payload)
    });
    return normalizeUserItem((raw.user ?? raw) as RawRecord);
  },

  listRoles: async (): Promise<{ items: RoleItem[] }> => {
    const raw = await request<{ items?: RawRecord[] | null }>('/roles', { method: 'GET' });
    return {
      items: (Array.isArray(raw?.items) ? raw.items : []).map((r) => normalizeRoleItem(r))
    };
  },

  createRole: async (payload: Partial<RoleItem>): Promise<RoleItem> => {
    const raw = await request<RawRecord>('/roles', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return normalizeRoleItem(raw.role ?? raw);
  },

  updateRole: async (roleId: string, payload: Partial<RoleItem>): Promise<RoleItem> => {
    const raw = await request<RawRecord>(`/roles/${roleId}`, {
      method: 'PATCH',
      body: JSON.stringify(payload)
    });
    return normalizeRoleItem(raw.role ?? raw);
  },

  listProjects: async (): Promise<{ items: ProjectItem[] }> =>
    ensureItems(await request<{ items?: ProjectItem[] | null }>('/projects', { method: 'GET' })),

  createProject: async (payload: Partial<ProjectItem>): Promise<ProjectItem> => {
    const raw = await request<RawRecord>('/projects', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.project ?? raw) as ProjectItem;
  },

  // Env policies & SSH high-risk rules
  listEnvPolicies: async (): Promise<{ items: EnvPolicyItem[] }> =>
    ensureItems(await request<{ items?: EnvPolicyItem[] | null }>('/env-policies', { method: 'GET' })),

  updateEnvPolicy: async (payload: EnvPolicyItem): Promise<EnvPolicyItem> => {
    const raw = await request<RawRecord>('/env-policies', {
      method: 'PUT',
      body: JSON.stringify(payload)
    });
    return (raw.policy ?? raw) as EnvPolicyItem;
  },

  listSshCmdRules: async (): Promise<{ items: SshCmdRule[] }> =>
    ensureItems(await request<{ items?: SshCmdRule[] | null }>('/ssh-cmd-rules', { method: 'GET' })),

  saveSshCmdRule: async (payload: Partial<SshCmdRule>): Promise<SshCmdRule> => {
    const raw = await request<RawRecord>('/ssh-cmd-rules', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.rule ?? raw) as SshCmdRule;
  },

  // Assets
  listAssets: async (): Promise<{ items: AssetItem[] }> =>
    ensureItems(await request<{ items?: AssetItem[] | null }>('/assets', { method: 'GET' })),

  createAsset: async (
    payload: Partial<AssetItem> & {
      password?: string;
      secretPassword?: string;
      privateKey?: string;
      passphrase?: string;
    }
  ): Promise<AssetItem> => {
    const raw = await request<RawRecord>('/assets', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.asset ?? raw) as AssetItem;
  },

  updateAsset: async (
    assetId: string,
    payload: Partial<AssetItem> & {
      password?: string;
      secretPassword?: string;
      privateKey?: string;
      passphrase?: string;
      clearPassword?: boolean;
      clearPrivateKey?: boolean;
    }
  ): Promise<AssetItem> => {
    const raw = await request<RawRecord>(`/assets/${assetId}`, {
      method: 'PATCH',
      body: JSON.stringify(payload)
    });
    return (raw.asset ?? raw) as AssetItem;
  },

  deleteAsset: (assetId: string) => request<void>(`/assets/${assetId}`, { method: 'DELETE' }),

  probeAsset: (assetId: string) =>
    request<AssetDiagnosticResult>(`/assets/${encodeURIComponent(assetId)}/probe`, { method: 'POST' }),

  batchProbeAssets: (payload?: { assetIds?: string[]; includeConnTest?: boolean }) =>
    request<{ items: Record<string, AssetDiagnosticResult> }>('/assets/batch-probe', {
      method: 'POST',
      body: JSON.stringify(payload || {})
    }),

  testAsset: (assetId: string) =>
    request<AssetDiagnosticResult>(`/assets/${encodeURIComponent(assetId)}/test`, { method: 'POST' }),

  // User DB/Schema Grants & Access Requests
  listUserGrants: async (userId: string): Promise<{ items: UserAssetGrant[] }> =>
    ensureItems(await request<{ items?: UserAssetGrant[] | null }>(`/users/${encodeURIComponent(userId)}/grants`, { method: 'GET' })),

  createUserGrant: async (
    userId: string,
    payload: {
      assetId: string;
      databaseName?: string;
      schemaName?: string;
      accessMode?: 'read' | 'write';
      expireHours?: number;
      remark?: string;
    }
  ): Promise<UserAssetGrant> => {
    const raw = await request<RawRecord>(`/users/${encodeURIComponent(userId)}/grants`, {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.grant ?? raw) as UserAssetGrant;
  },

  deleteUserGrant: (userId: string, grantId: string) =>
    request<void>(`/users/${encodeURIComponent(userId)}/grants/${encodeURIComponent(grantId)}`, {
      method: 'DELETE'
    }),

  listMyGrants: async (): Promise<{ items: UserAssetGrant[] }> =>
    ensureItems(await request<{ items?: UserAssetGrant[] | null }>('/my-grants', { method: 'GET' })),

  listAccessRequests: async (params?: { state?: string; mine?: boolean }): Promise<{ items: DBAccessRequest[] }> => {
    const qs = new URLSearchParams();
    if (params?.state) qs.set('state', params.state);
    if (params?.mine) qs.set('mine', 'true');
    const qStr = qs.toString();
    return ensureItems(
      await request<{ items?: DBAccessRequest[] | null }>(`/access-requests${qStr ? `?${qStr}` : ''}`, {
        method: 'GET'
      })
    );
  },

  createAccessRequest: async (payload: {
    requestedScope: string;
    accessMode?: 'read' | 'write';
    expireHours?: number;
    reason: string;
  }): Promise<DBAccessRequest> => {
    const raw = await request<RawRecord>('/access-requests', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.request ?? raw) as DBAccessRequest;
  },

  cancelAccessRequest: async (requestId: string): Promise<DBAccessRequest> => {
    const raw = await request<RawRecord>(`/access-requests/${encodeURIComponent(requestId)}/cancel`, {
      method: 'POST'
    });
    return (raw.request ?? raw) as DBAccessRequest;
  },

  reviewAccessRequest: async (
    requestId: string,
    payload: {
      decision: 'approve' | 'reject';
      remark?: string;
      grants?: Array<{
        assetId: string;
        databaseName?: string;
        schemaName?: string;
        accessMode?: 'read' | 'write';
        expireHours?: number;
        remark?: string;
      }>;
    }
  ): Promise<{ request: DBAccessRequest; grants: UserAssetGrant[] }> =>
    request(`/access-requests/${encodeURIComponent(requestId)}/review`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  getPendingAccessRequestCount: () =>
    request<{ count: number }>('/access-requests/pending-count', { method: 'GET' }),

  importQuesailConnections: (payload: QuesailImportPayload): Promise<QuesailImportResult> =>
    request<QuesailImportResult>('/assets/import-quesail', {
      method: 'POST',
      body: JSON.stringify({
        groups: payload.groups || [],
        connections: payload.connections || [],
        rewriteLocalhostToDockerHost: Boolean(payload.rewriteLocalhostToDockerHost)
      })
    }),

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
      { method: 'GET' }
    );
    return {
      databases: Array.isArray(raw?.databases) ? raw.databases : [],
      schemas: Array.isArray(raw?.schemas) ? raw.schemas : [],
      tables: Array.isArray(raw?.tables) ? raw.tables : []
    };
  },

  runWorkbenchQuery: async (
    assetId: string,
    payload: { requestId?: string; database?: string; schema?: string; sql: string; maxRows?: number }
  ): Promise<QueryResultResponse> => {
    const raw = await request<RawRecord>(`/workbench/${assetId}/query`, {
      method: 'POST',
      body: JSON.stringify(payload)
    });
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
    const raw = await request<RawRecord>(`/workbench/${assetId}/policy-check`, {
      method: 'POST',
      body: JSON.stringify(payload)
    });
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
          key: node.rawKey ?? '',
          detail: node.typeInfo,
          comment: node.comment,
          expandable: node.hasChildren ?? true
        }
      : null;
    const raw = await request<RawRecord>(`/workbench/${assetId}/catalog`, {
      method: 'POST',
      body: JSON.stringify({ database: node?.database, node: goNode, forceRefresh })
    });
    const parentPrefix = node && node.kind !== 'connection' ? node.id : '';
    const seenIds = new Map<string, number>();
    const nodes: CatalogNode[] = (raw.nodes || []).map((n: RawRecord) => {
      const normKind = (n.kind === 'materializedView' ? 'materialized_view' : n.kind) as CatalogNode['kind'];
      const rawKey = typeof n.key === 'string' && n.key !== '' ? n.key : undefined;
      const baseId =
        typeof n.id === 'string' && n.id !== ''
          ? n.id
          : [
              parentPrefix,
              normKind,
              String(n.database || ''),
              String(n.schema || ''),
              String(n.object || n.table || ''),
              String(n.name || ''),
              rawKey || ''
            ].join('::');
      const count = seenIds.get(baseId) ?? 0;
      seenIds.set(baseId, count + 1);
      const uniqueId = count === 0 ? baseId : `${baseId}#${count}`;
      return {
        id: uniqueId,
        rawKey,
        name: String(n.name || ''),
        kind: normKind,
        folderKind: n.folderKind ?? (normKind === 'folder' ? String(rawKey || n.name) : undefined),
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
    const raw = await request<RawRecord>(`/workbench/${assetId}/table-detail`, {
      method: 'POST',
      body: JSON.stringify(payload)
    });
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
    const raw = await request<RawRecord>(`/workbench/${assetId}/table-ddl-preview`, {
      method: 'POST',
      body: JSON.stringify({
        database: payload.database,
        before: payload.original ?? null,
        after: payload.draft
      })
    });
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
      key: node.rawKey ?? ''
    };
    const raw = await request<RawRecord>(`/workbench/${assetId}/object-source`, {
      method: 'POST',
      body: JSON.stringify({ database: node.database, node: goNode })
    });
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
    const raw = await request<RawRecord>(`/workbench/${assetId}/table-data`, {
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
    });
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
      const raw = await request<RawRecord>(`/workbench/${assetId}/table-data/commit`, {
        method: 'POST',
        body: JSON.stringify({
          database: payload.database,
          schema: payload.schema,
          table: payload.table,
          previewOnly: Boolean(payload.dryRun),
          changes: payload.changes
        })
      });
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
    const raw = await request<RawRecord>(`/workbench/${assetId}/explain`, {
      method: 'POST',
      body: JSON.stringify(payload)
    });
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
    request<FormatSqlResponse>(`/workbench/${assetId}/format-sql`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  diagnoseSql: async (
    assetId: string,
    payload: { driver?: string; database?: string; schema?: string; sql: string },
    signal?: AbortSignal
  ): Promise<DiagnoseSqlResponse> => {
    const raw = await request<RawRecord>(`/workbench/${assetId}/diagnose-sql`, {
      method: 'POST',
      body: JSON.stringify(payload),
      signal
    });
    const list = Array.isArray(raw.diagnostics) ? raw.diagnostics : [];
    return {
      metadataFresh: Boolean(raw.metadataFresh),
      catalogObjectCount: Number(raw.catalogObjectCount || 0),
      diagnostics: list.map((d: RawRecord) => ({
        line: Number(d.line || 1),
        column: d.column,
        endLine: d.endLine,
        endColumn: d.endColumn,
        severity: String(d.severity || 'info').toLowerCase() as 'error' | 'warning' | 'info',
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
      return await request<CompleteSqlResponse>(`/workbench/${assetId}/complete-sql`, {
        method: 'POST',
        body: JSON.stringify(payload),
        signal
      });
    } catch (err) {
      if ((err as { name?: string })?.name === 'AbortError') return null;
      return null;
    }
  },

  warmMetadata: async (
    assetId: string,
    payload?: { database?: string; schema?: string; forceRefresh?: boolean }
  ): Promise<WarmMetadataResponse> =>
    request<WarmMetadataResponse>(`/workbench/${assetId}/warm-metadata`, {
      method: 'POST',
      body: JSON.stringify(payload || {})
    }),

  invalidateMetadata: async (
    assetId: string,
    database?: string
  ): Promise<{ invalidated: number }> =>
    request<{ invalidated: number }>(`/workbench/${assetId}/invalidate-metadata`, {
      method: 'POST',
      body: JSON.stringify({ database: database || '' })
    }),

  cancelQuery: (requestId: string) =>
    request<{ cancelled: boolean }>(`/workbench/cancel/${encodeURIComponent(requestId)}`, { method: 'POST' }),

  listQueryHistory: async (assetId: string): Promise<{ items: QueryHistoryItem[] }> => {
    const raw = await request<{ items: RawRecord[] }>(`/workbench/${assetId}/history`, { method: 'GET' });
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
    const raw = await request<{ items?: RawRecord[] | null }>('/workflows', { method: 'GET' });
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
        matchJson: tpl.matchJson ?? tpl.match ?? { envTiers: ['prod'], ticketKinds: ['ddl_change', 'dml_change'] },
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
      match: payload.matchJson || { envTiers: ['prod'], ticketKinds: ['ddl_change', 'dml_change'] },
      graph: payload.draftGraph || { nodes: [], edges: [] }
    };
    const raw = await request<RawRecord>('/workflows', {
      method: 'POST',
      body: JSON.stringify(body)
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

  listWorkflowPresets: async (): Promise<{ items: WorkflowPresetItem[] }> => {
    const raw = await request<{ items?: WorkflowPresetItem[] | null }>('/workflows/presets', { method: 'GET' });
    return { items: Array.isArray(raw.items) ? raw.items : [] };
  },

  applyWorkflowPreset: async (payload: {
    presetKey?: string;
    applyAll?: boolean;
    publish?: boolean;
    customName?: string;
  }): Promise<{
    template?: WorkflowTemplate;
    version?: WorkflowVersion;
    created?: WorkflowTemplate[];
    skipped?: string[];
  }> => {
    return request('/workflows/presets/apply', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
  },

  validateWorkflow: async (workflowId: string, graphJson: WorkflowTemplate['draftGraph']): Promise<WorkflowValidationResponse> => {
    const raw = await request<RawRecord>(`/workflows/${workflowId}/validate`, {
      method: 'POST',
      body: JSON.stringify({ graph: graphJson })
    });
    const issues = Array.isArray(raw.issues)
      ? raw.issues.map((i: RawRecord) => String(i?.message || i?.code || '')).filter(Boolean)
      : [];
    const rawErrors = Array.isArray(raw.errors) ? raw.errors.map(String) : [];
    return {
      valid: Boolean(raw.valid),
      errors: rawErrors.length > 0 ? rawErrors : issues,
      warnings: Array.isArray(raw.warnings) ? raw.warnings : []
    };
  },

  publishWorkflow: async (workflowId: string, graphJson: WorkflowTemplate['draftGraph']): Promise<WorkflowVersion> => {
    const raw = await request<RawRecord>(`/workflows/${workflowId}/publish`, {
      method: 'POST',
      body: JSON.stringify({ graph: graphJson })
    });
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
  listTickets: async (filters?: { state?: string; kind?: string; env?: string; pendingMe?: boolean; mine?: boolean }): Promise<{ items: TicketItem[] }> => {
    const qs = new URLSearchParams(
      Object.entries(filters || {})
        .filter(([, v]) => v !== undefined && v !== '')
        .map(([k, v]) => [k, String(v)])
    ).toString();
    const res = ensureItems(
      await request<{ items?: RawRecord[] | null }>(`/tickets${qs ? `?${qs}` : ''}`, { method: 'GET' })
    );
    return { items: res.items.map((item) => normalizeTicket(item)) };
  },

  getTicket: async (ticketId: string): Promise<TicketItem> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}`, { method: 'GET' });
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
    const raw = await request<RawRecord>('/tickets', {
      method: 'POST',
      body: JSON.stringify(bodyPayload)
    });
    return normalizeTicket(raw);
  },

  previewTicketImpact: async (payload: {
    assetId: string;
    database?: string;
    schema?: string;
    sql: string;
  }): Promise<TicketImpactReport> => {
    const raw = await request<RawRecord>('/tickets/impact-preview', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return normalizeTicketImpact(raw.impact ?? raw);
  },

  refreshTicketImpact: async (ticketId: string): Promise<{ impact: TicketImpactReport; ticket?: TicketItem }> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}/impact-refresh`, { method: 'POST' });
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
    const raw = await request<RawRecord>(`/tickets/${ticketId}/approve`, {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return normalizeTicket(raw);
  },

  executeTicket: async (ticketId: string): Promise<TicketItem> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}/execute`, { method: 'POST' });
    return normalizeTicket(raw);
  },

  getPendingApprovalCount: async (): Promise<{ count: number }> =>
    request<{ count: number }>('/tickets/pending-count'),

  createRollbackTicket: async (ticketId: string): Promise<TicketItem> => {
    const raw = await request<RawRecord>(`/tickets/${ticketId}/rollback`, { method: 'POST' });
    return normalizeTicket(raw);
  },

  // Inspections & Diagnostics
  listInspectionSchedules: async (): Promise<{ items: InspectionSchedule[] }> =>
    ensureItems(await request<{ items?: InspectionSchedule[] | null }>('/inspections/schedules', { method: 'GET' })),

  saveInspectionSchedule: async (payload: Partial<InspectionSchedule>): Promise<InspectionSchedule> => {
    const raw = await request<RawRecord>('/inspections/schedules', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.schedule ?? raw) as InspectionSchedule;
  },

  runInspection: async (assetId: string): Promise<InspectionReport> => {
    const raw = await request<RawRecord>(`/inspections/${assetId}/run`, { method: 'POST' });
    return (raw.report ?? raw) as InspectionReport;
  },

  listInspectionReports: async (): Promise<{ items: InspectionReport[] }> =>
    ensureItems(await request<{ items?: InspectionReport[] | null }>('/inspections/reports', { method: 'GET' })),

  listSlowSql: (assetId: string) =>
    request<{ entries: SlowSqlEntry[] }>(`/diagnostics/${assetId}/slow-sql`, { method: 'GET' }),

  getDbMonitor: (assetId: string) =>
    request<DbMonitorSnapshot>(`/diagnostics/${assetId}/monitor`, { method: 'GET' }),

  killSession: (assetId: string, sessionId: string) =>
    request<{ killed: boolean; message: string }>(`/diagnostics/${assetId}/sessions/${sessionId}/kill`, {
      method: 'POST'
    }),

  // SSH / SFTP / ServerOps
  getSshPresets: async (): Promise<SshPresetsResponse> => {
    const raw = await request<RawRecord>('/ssh/presets', { method: 'GET' });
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

    const rawThemes = Array.isArray(raw.themes) ? raw.themes : [DEFAULT_TERMINAL_THEME];
    const themes: TerminalColorPreset[] = rawThemes.map((th: RawRecord) => {
      const fallback = DEFAULT_TERMINAL_THEME;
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

    const rawPresets = Array.isArray(raw.highlightPresets) ? raw.highlightPresets : [];
    const highlightPresets: SemanticHighlightPreset[] = rawPresets.map((hp: RawRecord) => {
      const rawRules = Array.isArray(hp.rules) ? hp.rules : [];
      return {
        id: String(hp.id || ''),
        name: String(hp.name || ''),
        description: String(hp.description || hp.name || ''),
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
    request<SshCommandCheckResponse>(`/ssh/${assetId}/command-check`, {
      method: 'POST',
      body: JSON.stringify({ command })
    }),

  sftpList: async (assetId: string, path: string): Promise<{ path: string; entries: SftpEntry[] }> => {
    const raw = await request<{ path?: string; entries?: SftpEntry[] | null }>(
      `/sftp/${assetId}/list?path=${encodeURIComponent(path)}`,
      { method: 'GET' }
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
    return request<{ ok: boolean }>(`/sftp/${assetId}/upload`, {
      method: 'POST',
      body: form
    });
  },

  serverOpsInspect: (assetId: string, kind: ServerOpsKind) =>
    request<ServerOpsResponse>(`/server-ops/${assetId}/inspect?kind=${encodeURIComponent(kind)}`, {
      method: 'GET'
    }),

  // Audit & Recordings
  listAuditLogs: async (params?: { opKind?: string; riskLevel?: string; q?: string }): Promise<{ items: AuditLogItem[] }> => {
    const qs = new URLSearchParams(
      Object.entries(params || {})
        .filter(([, v]) => Boolean(v))
        .map(([k, v]) => [k, String(v)])
    ).toString();
    return ensureItems(
      await request<{ items?: AuditLogItem[] | null }>(`/audit/logs${qs ? `?${qs}` : ''}`, { method: 'GET' })
    );
  },

  listRecordings: async (): Promise<{ items: SshRecordingItem[] }> =>
    ensureItems(await request<{ items?: SshRecordingItem[] | null }>('/recordings', { method: 'GET' })),

  getRecordingCast: (recordingId: string) =>
    request<string>(`/recordings/${recordingId}/cast`, { method: 'GET' }),

  // Saved Queries
  listSavedQueries: async (): Promise<{ items: SavedQueryRecord[] }> =>
    ensureItems(await request<{ items?: SavedQueryRecord[] | null }>('/workbench/saved-queries', { method: 'GET' })),

  upsertSavedQuery: async (
    payload: Omit<SavedQueryRecord, 'id' | 'createdBy' | 'updatedMs'> & { id?: string }
  ): Promise<SavedQueryRecord> => {
    const res = await request<{ item: SavedQueryRecord }>('/workbench/saved-queries', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return res.item;
  },

  deleteSavedQuery: (queryId: string) =>
    request<{ deleted: boolean }>(`/workbench/saved-queries/${encodeURIComponent(queryId)}`, { method: 'DELETE' }),

  // Multi-Modal: Redis & Infra (ES / Nacos / Consul)
  redisListKeys: (assetId: string, payload: { db: number; pattern: string; limit?: number }) =>
    request<RedisKeysResponse>(`/multimodal/${encodeURIComponent(assetId)}/redis/keys`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  redisGetKey: (assetId: string, payload: { db: number; key: string }) =>
    request<RedisValueResponse>(`/multimodal/${encodeURIComponent(assetId)}/redis/get`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  redisRunCommand: (assetId: string, payload: { db: number; command: string }) =>
    request<RedisCommandResponse>(`/multimodal/${encodeURIComponent(assetId)}/redis/command`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  infraInspect: (
    assetId: string,
    payload: {
      action:
        | 'overview'
        | 'search'
        | 'get'
        | 'mapping'
        | 'doc_get'
        | 'doc_upsert'
        | 'doc_delete'
        | 'index_create'
        | 'index_delete'
        | 'rest'
        | 'history'
        | 'publish'
        | 'put'
        | 'delete'
        | 'query'
        | 'query_range';
      index?: string;
      docId?: string;
      method?: string;
      path?: string;
      body?: string;
      query?: string;
      namespace?: string;
      dataId?: string;
      group?: string;
      content?: string;
      configType?: string;
      key?: string;
      value?: string;
      start?: string;
      end?: string;
      step?: string;
    }
  ) =>
    request<InfraInspectResponse>(`/multimodal/${encodeURIComponent(assetId)}/infra/inspect`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  // AI Assistant
  getAiConfig: () => request<AiConfigResponse>('/ai/config', { method: 'GET' }),

  saveAiConfig: (payload: { provider: string; baseUrl: string; model: string; apiKey?: string; temperature: number }) =>
    request<AiConfigResponse>('/ai/config', {
      method: 'PUT',
      body: JSON.stringify(payload)
    }),

  aiChat: (payload: AiChatRequest) =>
    request<AiChatResponse>('/ai/chat', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  // Cross-DB Background Migrations
  listMigrations: async (): Promise<{ items: MigrationJobItem[] }> =>
    ensureItems(await request<{ items?: MigrationJobItem[] | null }>('/migrations', { method: 'GET' })),

  createMigration: async (payload: CreateMigrationPayload): Promise<MigrationJobItem> => {
    const res = await request<{ job: MigrationJobItem }>('/migrations', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return res.job;
  },

  // Symbol Lookup, C++ SQL Optimizer, Dialect Converter, Dependencies
  lookupSymbol: async (
    assetId: string,
    payload: { driver?: string; database?: string; schema?: string; sql: string; cursor: number; symbol?: string }
  ): Promise<SymbolInfoResponse | null> => {
    try {
      return await request<SymbolInfoResponse>(`/workbench/${encodeURIComponent(assetId)}/symbol-info`, {
        method: 'POST',
        body: JSON.stringify(payload)
      });
    } catch {
      return null;
    }
  },

  optimizeSql: (
    assetId: string,
    payload: { driver?: string; database?: string; schema?: string; sql: string }
  ) =>
    request<OptimizeSqlResponse>(`/workbench/${encodeURIComponent(assetId)}/optimize-sql`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  convertSql: (
    assetId: string,
    payload: { sourceDriver?: string; targetDriver: string; database?: string; schema?: string; sql: string }
  ) =>
    request<ConvertSqlResponse>(`/workbench/${encodeURIComponent(assetId)}/convert-sql`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  getObjectDependencies: (assetId: string, database?: string) =>
    request<DependenciesResponse>(
      `/workbench/${encodeURIComponent(assetId)}/dependencies${database ? `?database=${encodeURIComponent(database)}` : ''}`,
      { method: 'GET' }
    ),

  // Async Masked Exports & Scheduled SQL
  listExports: async (): Promise<{ items: ExportJobItem[] }> =>
    ensureItems(await request<{ items?: ExportJobItem[] | null }>('/exports', { method: 'GET' })),

  createExport: async (payload: {
    assetId: string;
    database?: string;
    sql: string;
    format: 'csv' | 'jsonl' | 'sql';
  }): Promise<ExportJobItem> => {
    const raw = await request<RawRecord>('/exports', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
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
      const errMsg = parseErrorBody(text, res.status) || `下载导出文件失败 (HTTP ${res.status})`;
      if (res.status === 401) {
        notifyAuthExpired(errMsg);
      }
      throw new ApiError(res.status, errMsg);
    }
    const blob = await res.blob();
    triggerDownload(blob);
  },

  listScheduledSql: async (): Promise<{ items: ScheduledSqlTask[] }> =>
    ensureItems(await request<{ items?: ScheduledSqlTask[] | null }>('/scheduled-sql', { method: 'GET' })),

  saveScheduledSql: async (
    payload: Partial<ScheduledSqlTask> & { name: string; assetId: string; sql: string; cronExpr: string }
  ): Promise<ScheduledSqlTask> => {
    const raw = await request<RawRecord>('/scheduled-sql', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.task ?? raw.item ?? raw) as ScheduledSqlTask;
  },

  deleteScheduledSql: (id: string) =>
    request<{ deleted?: boolean }>(`/scheduled-sql/${encodeURIComponent(id)}`, { method: 'DELETE' }),

  runScheduledSql: (id: string) =>
    request<ScheduledSqlRunResult>(`/scheduled-sql/${encodeURIComponent(id)}/run`, { method: 'POST' }),

  // NoSQL / MQ Inspector (MongoDB / Kafka / ZooKeeper / ClickHouse)
  nosqlInspect: (
    assetId: string,
    payload: { action: string; target?: string; filter?: string; limit?: number }
  ) =>
    request<NoSqlInspectResponse>(`/multimodal/${encodeURIComponent(assetId)}/nosql/inspect`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  // SSH Batch Execution & Session Supervision
  batchExecSsh: (payload: { assetIds: string[]; command: string; timeoutSec?: number }) =>
    request<SshBatchExecResponse>('/ssh/batch-exec', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  listActiveSshSessions: async (): Promise<{ items: ActiveSshSession[] }> =>
    ensureItems(await request<{ items?: ActiveSshSession[] | null }>('/ssh/sessions/active', { method: 'GET' })),

  watchSshSession: (sessionId: string) =>
    request<SshSessionWatchResponse>(`/ssh/sessions/${encodeURIComponent(sessionId)}/watch`, { method: 'GET' }),

  terminateSshSession: (sessionId: string) =>
    request<{ terminated: boolean; message?: string }>(
      `/ssh/sessions/${encodeURIComponent(sessionId)}/terminate`,
      { method: 'POST' }
    ),

  // MFA, Notification Channels, Ticket Schedule, Desktop Sync Bundle, Prometheus Metrics
  getMfaStatus: () => request<MfaStatusResponse>('/auth/mfa/status', { method: 'GET' }),

  setupMfa: () => request<MfaSetupResponse>('/auth/mfa/setup', { method: 'POST' }),

  verifyMfa: (code: string) =>
    request<MfaVerifyResponse>('/auth/mfa/verify', {
      method: 'POST',
      body: JSON.stringify({ code })
    }),

  disableMfa: (code?: string) =>
    request<{ enabled: boolean }>('/auth/mfa/disable', {
      method: 'POST',
      body: JSON.stringify({ code: code || '' })
    }),

  listNotificationChannels: async (): Promise<{ items: NotificationChannel[] }> =>
    ensureItems(await request<{ items?: NotificationChannel[] | null }>('/notifications/channels', { method: 'GET' })),

  saveNotificationChannel: async (
    payload: Partial<NotificationChannel> & { name: string; kind: string; webhookUrl: string }
  ): Promise<NotificationChannel> => {
    const raw = await request<RawRecord>('/notifications/channels', {
      method: 'POST',
      body: JSON.stringify(payload)
    });
    return (raw.channel ?? raw.item ?? raw) as NotificationChannel;
  },

  deleteNotificationChannel: (id: string) =>
    request<{ deleted?: boolean }>(`/notifications/channels/${encodeURIComponent(id)}`, { method: 'DELETE' }),

  testNotificationChannel: (id: string) =>
    request<{ ok: boolean; message: string; statusCode?: number }>(
      `/notifications/channels/${encodeURIComponent(id)}/test`,
      { method: 'POST' }
    ),

  getTicketSchedule: (ticketId: string) =>
    request<TicketScheduleInfo>(`/tickets/${encodeURIComponent(ticketId)}/schedule`, { method: 'GET' }),

  scheduleTicket: (ticketId: string, payload: { scheduledMs: number; windowLabel?: string }) =>
    request<TicketScheduleInfo>(`/tickets/${encodeURIComponent(ticketId)}/schedule`, {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  getDesktopSyncBundle: () => request<DesktopSyncBundle>('/sync/desktop-bundle', { method: 'GET' }),

  getPreferences: () => request<PreferencesResponse>('/preferences', { method: 'GET' }),

  savePreferences: (preferences: PlatformPreferences) =>
    request<PreferencesResponse>('/preferences', {
      method: 'PUT',
      body: JSON.stringify(preferences)
    }),

  resetPreferences: () =>
    request<PreferencesResponse>('/preferences/reset', {
      method: 'POST'
    }),

  issueWsTicket: () =>
    request<{ ticket: string; expiresInSec: number }>('/auth/ws-ticket', { method: 'POST' }),

  listDrivers: () => request<DriverListResponse>('/drivers', { method: 'GET' }),

  uploadDriverJar: async (driverKey: string, file: File): Promise<{ runtime: DriverRuntimeInfo; driver: DriverCatalogItem }> => {
    const fd = new FormData();
    fd.append('file', file);
    return request(`/drivers/${encodeURIComponent(driverKey)}/jar`, {
      method: 'POST',
      body: fd
    });
  },

  downloadDriverJar: (driverKey: string, mirrorUrl?: string) =>
    request<{ runtime: DriverRuntimeInfo; driver: DriverCatalogItem }>(
      `/drivers/${encodeURIComponent(driverKey)}/download`,
      {
        method: 'POST',
        body: JSON.stringify({ mirrorUrl: mirrorUrl || undefined })
      }
    ),

  deleteDriverJar: (driverKey: string) =>
    request<{ runtime: DriverRuntimeInfo; driver: DriverCatalogItem }>(
      `/drivers/${encodeURIComponent(driverKey)}/jar`,
      { method: 'DELETE' }
    ),

  getPrometheusMetrics: async (): Promise<string> => {
    const headers = new Headers();
    const token = getAccessToken();
    if (token) headers.set('Authorization', `Bearer ${token}`);
    const res = await fetch('/metrics', { method: 'GET', headers, credentials: 'include' });
    if (!res.ok) {
      const text = await res.text().catch(() => res.statusText);
      const errMsg = parseErrorBody(text, res.status);
      if (res.status === 401) {
        notifyAuthExpired(errMsg);
      }
      throw new ApiError(res.status, errMsg);
    }
    return await res.text();
  }
};

export function buildSshWsUrl(assetId: string, ticket: string): string {
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  return `${proto}//${window.location.host}/api/v1/ssh/${encodeURIComponent(assetId)}/terminal?ticket=${encodeURIComponent(ticket)}`;
}
