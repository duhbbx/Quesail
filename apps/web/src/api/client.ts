import type {
  AiChatRequest,
  AiChatResponse,
  AiConfigResponse,
  AssetItem,
  AuditLogItem,
  AuthUser,
  CatalogNode,
  CatalogResponse,
  CreateMigrationPayload,
  DbMonitorSnapshot,
  CompleteSqlResponse,
  DiagnoseSqlResponse,
  EnvPolicyItem,
  ExplainResponse,
  FormatSqlResponse,
  HealthResponse,
  InfraInspectResponse,
  InspectionReport,
  InspectionSchedule,
  MigrationJobItem,
  ObjectSourceResponse,
  PolicyCheckResponse,
  ProjectItem,
  QuesailImportPayload,
  QuesailImportResult,
  QueryHistoryItem,
  QueryResultResponse,
  RedisCommandResponse,
  RedisKeysResponse,
  RedisValueResponse,
  RoleItem,
  RolePermissionMatrix,
  SavedQueryRecord,
  SchemaResponse,
  SemanticHighlightPreset,
  ServerOpsKind,
  ServerOpsResponse,
  SftpEntry,
  SlowSqlEntry,
  SshCmdRule,
  SshCommandCheckResponse,
  SshPresetsResponse,
  SshRecordingItem,
  TerminalColorPreset,
  TableDataCommitPayload,
  TableDataCommitResponse,
  TableDataQueryPayload,
  TableDataResponse,
  TableDdlPreviewPayload,
  TableDdlPreviewResponse,
  TableDetailResponse,
  TicketItem,
  TicketKind,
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
      throw new ApiError(res.status, errText || `HTTP ${res.status}`);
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

// Local mutable store for seamless offline preview interactions
const previewStore = {
  users: clone(DEMO_USERS),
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
  queryHistory: clone(DEMO_QUERY_HISTORY)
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
    const raw = await request<{ items?: UserItem[] | null }>(
      `/users${q ? `?q=${encodeURIComponent(q)}` : ''}`,
      { method: 'GET' },
      () => ({
        items: previewStore.users.filter((u) => !q || u.username.includes(q) || u.displayName.includes(q))
      })
    );
    return ensureItems(raw);
  },

  createUser: async (payload: Partial<UserItem> & { password?: string }): Promise<UserItem> => {
    const raw = await request<RawRecord>('/users', { method: 'POST', body: JSON.stringify(payload) }, () => {
      const item: UserItem = {
        id: `user-${Date.now()}`,
        username: payload.username || 'new_user',
        displayName: payload.displayName || 'New User',
        email: payload.email,
        authSource: payload.authSource || 'local',
        isActive: true,
        mustResetPw: true,
        roles: payload.roles || [],
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.users.unshift(item);
      return item;
    });
    return (raw.user ?? raw) as UserItem;
  },

  updateUser: async (userId: string, payload: Partial<UserItem> & { password?: string }): Promise<UserItem> => {
    const raw = await request<RawRecord>(`/users/${userId}`, { method: 'PATCH', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.users.findIndex((u) => u.id === userId);
      if (idx >= 0) {
        previewStore.users[idx] = { ...previewStore.users[idx], ...payload, updatedMs: Date.now() };
        return previewStore.users[idx];
      }
      return previewStore.users[0];
    });
    return (raw.user ?? raw) as UserItem;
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
        const stmts = payload.sql
          .split(';')
          .map((s) => s.trim())
          .filter((s) => s && !s.startsWith('--'));
        const res = clone(DEMO_QUERY_RESULT);
        if (stmts.length > 1) {
          res.resultSets = stmts.map((st, idx) => ({
            title: `结果 ${idx + 1}`,
            columns: idx === 0 ? res.columns : ['status', 'total_count', 'sum_amount_cents'],
            columnTypes: idx === 0 ? res.columnTypes : ['VARCHAR', 'INT8', 'INT8'],
            rows:
              idx === 0
                ? res.rows
                : [
                    ['PAID', 1, 29900],
                    ['PENDING', 1, 8500],
                    ['REFUNDED', 1, 15900]
                  ],
            affectedRows: 3,
            elapsedMs: 12 + idx * 5,
            sqlPreview: st.slice(0, 80)
          }));
        }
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

  policyCheck: async (assetId: string, payload: { database?: string; sql: string }): Promise<PolicyCheckResponse> => {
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
        () => ({
          from: payload.cursor,
          to: payload.cursor,
          metadataFresh: true,
          parsedScope: true,
          suppressed: false,
          items: []
        })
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
      const normVer = ver
        ? {
            id: String(ver.id || ''),
            tplId: String(ver.tplId || tpl.id || ''),
            verNum: Number(ver.verNum || 1),
            graphJson: {
              nodes: Array.isArray(rawGraph.nodes) ? rawGraph.nodes : [],
              edges: Array.isArray(rawGraph.edges) ? rawGraph.edges : []
            },
            createdBy: String(ver.createdBy || 'admin'),
            createdMs: Number(ver.createdMs || Date.now())
          }
        : undefined;
      return {
        id: String(tpl.id || ''),
        tplName: String(tpl.tplName || '未命名审批流'),
        projectId: tpl.projectId ?? null,
        activeVerId: tpl.activeVerId ?? null,
        isEnabled: tpl.isEnabled !== undefined ? Boolean(tpl.isEnabled) : true,
        matchJson: tpl.matchJson ?? tpl.match ?? { envTiers: ['prod'], ticketKinds: ['sql_change'] },
        draftGraph: {
          nodes: Array.isArray(rawGraph.nodes) ? rawGraph.nodes : [],
          edges: Array.isArray(rawGraph.edges) ? rawGraph.edges : []
        },
        versions: normVer ? [normVer] : Array.isArray(tpl.versions) ? tpl.versions : [],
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
          previewStore.workflows[idx] = { ...previewStore.workflows[idx], ...payload, updatedMs: Date.now() };
          return previewStore.workflows[idx];
        }
      }
      const created: WorkflowTemplate = {
        id: `wf-${Date.now()}`,
        tplName: payload.tplName || '新建审批流',
        projectId: payload.projectId ?? null,
        isEnabled: true,
        matchJson: payload.matchJson || { envTiers: ['prod'], ticketKinds: ['sql_change'] },
        draftGraph: payload.draftGraph || clone(DEMO_WORKFLOWS[0].draftGraph),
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
      isEnabled: tpl.isEnabled !== undefined ? Boolean(tpl.isEnabled) : true,
      matchJson: tpl.matchJson ?? tpl.match ?? body.match,
      draftGraph: {
        nodes: Array.isArray(rawGraph.nodes) ? rawGraph.nodes : [],
        edges: Array.isArray(rawGraph.edges) ? rawGraph.edges : []
      },
      versions: Array.isArray(tpl.versions) ? tpl.versions : [],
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
  listTickets: async (filters?: { state?: string; kind?: string; env?: string; pendingMe?: boolean }): Promise<{ items: TicketItem[] }> =>
    ensureItems(
      await request<{ items?: TicketItem[] | null }>(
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
          })
        })
      )
    ),

  getTicket: (ticketId: string) =>
    request<TicketItem>(`/tickets/${ticketId}`, { method: 'GET' }, () => {
      return previewStore.tickets.find((t) => t.id === ticketId) || previewStore.tickets[0];
    }),

  createTicket: (payload: {
    ticketKind: TicketKind;
    assetId: string;
    title: string;
    payloadJson: TicketItem['payloadJson'];
    rollbackSql?: string;
    schedExecMs?: number;
  }) =>
    request<TicketItem>('/tickets', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
        payloadJson: payload.payloadJson,
        rollbackSql: payload.rollbackSql,
        workflowGraph: clone(previewStore.workflows[0].draftGraph),
        approvals: [],
        schedExecMs: payload.schedExecMs,
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.tickets.unshift(tkt);
      return tkt;
    }),

  approveTicket: (
    ticketId: string,
    payload: { decision: 'approve' | 'reject' | 'transfer' | 'comment'; remark?: string }
  ) =>
    request<TicketItem>(`/tickets/${ticketId}/approve`, { method: 'POST', body: JSON.stringify(payload) }, () => {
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
      return clone(t);
    }),

  executeTicket: (ticketId: string) =>
    request<TicketItem>(`/tickets/${ticketId}/execute`, { method: 'POST' }, () => {
      const t = previewStore.tickets.find((x) => x.id === ticketId)!;
      t.ticketState = 'succeeded';
      t.curNodeId = 'n-end';
      t.execLogJson = [
        {
          statementIndex: 0,
          sqlPreview: (t.payloadJson.sql || '').slice(0, 100),
          affectedRows: 1,
          elapsedMs: 42,
          status: 'succeeded',
          message: '独立短连接执行完成并释放事务'
        }
      ];
      t.updatedMs = Date.now();
      return clone(t);
    }),

  createRollbackTicket: (ticketId: string) =>
    request<TicketItem>(`/tickets/${ticketId}/rollback`, { method: 'POST' }, () => {
      const orig = previewStore.tickets.find((x) => x.id === ticketId)!;
      const rb: TicketItem = {
        ...clone(orig),
        id: `tkt-rb-${Date.now()}`,
        ticketNo: `${orig.ticketNo}-RB`,
        title: `[回滚] ${orig.title}`,
        ticketState: 'pending',
        curNodeId: 'n-app-high',
        payloadJson: {
          database: orig.payloadJson.database,
          sql: orig.rollbackSql || '-- rollback',
          reason: `基于工单 ${orig.ticketNo} 发起逆向回滚`
        },
        execLogJson: undefined,
        createdMs: Date.now(),
        updatedMs: Date.now()
      };
      previewStore.tickets.unshift(rb);
      return rb;
    }),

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
      hasApiKey: false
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
        hasApiKey: Boolean(payload.apiKey)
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
