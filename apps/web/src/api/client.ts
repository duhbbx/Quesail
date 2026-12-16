import type {
  AssetItem,
  AuditLogItem,
  AuthUser,
  DbMonitorSnapshot,
  EnvPolicyItem,
  HealthResponse,
  InspectionReport,
  InspectionSchedule,
  PolicyCheckResponse,
  ProjectItem,
  QueryResultResponse,
  RoleItem,
  SchemaResponse,
  ServerOpsKind,
  ServerOpsResponse,
  SftpEntry,
  SlowSqlEntry,
  SshCmdRule,
  SshCommandCheckResponse,
  SshPresetsResponse,
  SshRecordingItem,
  TicketItem,
  TicketKind,
  UserItem,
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
  getDemoServerOps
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
  monitor: clone(DEMO_MONITOR)
};

export const api = {
  health: () => request<HealthResponse>('/health', { method: 'GET' }, () => DEMO_HEALTH),

  bootstrap: (payload: { username: string; displayName: string; email?: string; password: string }) =>
    request<{ accessToken: string; user: AuthUser }>(
      '/auth/bootstrap',
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        accessToken: 'preview-token',
        user: { ...DEMO_USER, username: payload.username, displayName: payload.displayName, email: payload.email }
      })
    ),

  login: (payload: { username: string; password: string; authSource?: 'local' | 'ldap' | 'oidc' }) =>
    request<{ accessToken: string; user: AuthUser }>(
      '/auth/login',
      { method: 'POST', body: JSON.stringify(payload) },
      () => ({
        accessToken: 'preview-token',
        user: { ...DEMO_USER, username: payload.username || 'admin' }
      })
    ),

  me: () => request<AuthUser>('/auth/me', { method: 'GET' }, () => DEMO_USER),

  // Users & Roles & Projects
  listUsers: (q?: string) =>
    request<{ items: UserItem[] }>(
      `/users${q ? `?q=${encodeURIComponent(q)}` : ''}`,
      { method: 'GET' },
      () => ({
        items: previewStore.users.filter((u) => !q || u.username.includes(q) || u.displayName.includes(q))
      })
    ),

  createUser: (payload: Partial<UserItem> & { password?: string }) =>
    request<UserItem>('/users', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
    }),

  updateUser: (userId: string, payload: Partial<UserItem> & { password?: string }) =>
    request<UserItem>(`/users/${userId}`, { method: 'PATCH', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.users.findIndex((u) => u.id === userId);
      if (idx >= 0) {
        previewStore.users[idx] = { ...previewStore.users[idx], ...payload, updatedMs: Date.now() };
        return previewStore.users[idx];
      }
      return previewStore.users[0];
    }),

  listRoles: () =>
    request<{ items: RoleItem[] }>('/roles', { method: 'GET' }, () => ({ items: previewStore.roles })),

  createRole: (payload: Partial<RoleItem>) =>
    request<RoleItem>('/roles', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
    }),

  updateRole: (roleId: string, payload: Partial<RoleItem>) =>
    request<RoleItem>(`/roles/${roleId}`, { method: 'PATCH', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.roles.findIndex((r) => r.id === roleId);
      if (idx >= 0) {
        previewStore.roles[idx] = { ...previewStore.roles[idx], ...payload, updatedMs: Date.now() };
        return previewStore.roles[idx];
      }
      return previewStore.roles[0];
    }),

  listProjects: () =>
    request<{ items: ProjectItem[] }>('/projects', { method: 'GET' }, () => ({ items: previewStore.projects })),

  createProject: (payload: Partial<ProjectItem>) =>
    request<ProjectItem>('/projects', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
    }),

  // Env policies & SSH high-risk rules
  listEnvPolicies: () =>
    request<{ items: EnvPolicyItem[] }>('/env-policies', { method: 'GET' }, () => ({
      items: previewStore.envPolicies
    })),

  updateEnvPolicy: (payload: EnvPolicyItem) =>
    request<EnvPolicyItem>('/env-policies', { method: 'PUT', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.envPolicies.findIndex((p) => p.envTier === payload.envTier);
      if (idx >= 0) {
        previewStore.envPolicies[idx] = { ...payload, updatedMs: Date.now() };
        return previewStore.envPolicies[idx];
      }
      previewStore.envPolicies.push(payload);
      return payload;
    }),

  listSshCmdRules: () =>
    request<{ items: SshCmdRule[] }>('/ssh-cmd-rules', { method: 'GET' }, () => ({ items: previewStore.sshRules })),

  saveSshCmdRule: (payload: Partial<SshCmdRule>) =>
    request<SshCmdRule>('/ssh-cmd-rules', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
    }),

  // Assets
  listAssets: () =>
    request<{ items: AssetItem[] }>('/assets', { method: 'GET' }, () => ({ items: previewStore.assets })),

  createAsset: (payload: Partial<AssetItem> & { secretPassword?: string; privateKey?: string }) =>
    request<AssetItem>('/assets', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
    }),

  updateAsset: (assetId: string, payload: Partial<AssetItem> & { secretPassword?: string }) =>
    request<AssetItem>(`/assets/${assetId}`, { method: 'PATCH', body: JSON.stringify(payload) }, () => {
      const idx = previewStore.assets.findIndex((a) => a.id === assetId);
      if (idx >= 0) {
        previewStore.assets[idx] = { ...previewStore.assets[idx], ...payload, updatedMs: Date.now() };
        return previewStore.assets[idx];
      }
      return previewStore.assets[0];
    }),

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

  // Workbench
  getWorkbenchSchema: (assetId: string) =>
    request<SchemaResponse>(`/workbench/${assetId}/schema`, { method: 'GET' }, () => DEMO_SCHEMA),

  runWorkbenchQuery: (assetId: string, payload: { database?: string; sql: string; maxRows?: number }) =>
    request<QueryResultResponse>(
      `/workbench/${assetId}/query`,
      { method: 'POST', body: JSON.stringify(payload) },
      () => DEMO_QUERY_RESULT
    ),

  policyCheck: (assetId: string, payload: { database?: string; sql: string }) =>
    request<PolicyCheckResponse>(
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
    ),

  // Workflows
  listWorkflows: () =>
    request<{ items: WorkflowTemplate[] }>('/workflows', { method: 'GET' }, () => ({
      items: previewStore.workflows
    })),

  saveWorkflowDraft: (payload: Partial<WorkflowTemplate>) =>
    request<WorkflowTemplate>('/workflows', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
    }),

  validateWorkflow: (workflowId: string, graphJson: WorkflowTemplate['draftGraph']) =>
    request<WorkflowValidationResponse>(
      `/workflows/${workflowId}/validate`,
      { method: 'POST', body: JSON.stringify({ graphJson }) },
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
    ),

  publishWorkflow: (workflowId: string, graphJson: WorkflowTemplate['draftGraph']) =>
    request<WorkflowVersion>(
      `/workflows/${workflowId}/publish`,
      { method: 'POST', body: JSON.stringify({ graphJson }) },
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
    ),

  // Tickets
  listTickets: (filters?: { state?: string; kind?: string; env?: string; pendingMe?: boolean }) =>
    request<{ items: TicketItem[] }>(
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
  listInspectionSchedules: () =>
    request<{ items: InspectionSchedule[] }>('/inspections/schedules', { method: 'GET' }, () => ({
      items: previewStore.schedules
    })),

  saveInspectionSchedule: (payload: Partial<InspectionSchedule>) =>
    request<InspectionSchedule>('/inspections/schedules', { method: 'POST', body: JSON.stringify(payload) }, () => {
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
    }),

  runInspection: (assetId: string) =>
    request<InspectionReport>(`/inspections/${assetId}/run`, { method: 'POST' }, () => {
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
    }),

  listInspectionReports: () =>
    request<{ items: InspectionReport[] }>('/inspections/reports', { method: 'GET' }, () => ({
      items: previewStore.reports
    })),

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
  getSshPresets: () =>
    request<SshPresetsResponse>('/ssh/presets', { method: 'GET' }, () => DEMO_SSH_PRESETS),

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

  sftpList: (assetId: string, path: string) =>
    request<{ path: string; entries: SftpEntry[] }>(
      `/sftp/${assetId}/list?path=${encodeURIComponent(path)}`,
      { method: 'GET' },
      () => ({ path, entries: DEMO_SFTP_ENTRIES })
    ),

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
  listAuditLogs: (params?: { opKind?: string; riskLevel?: string; q?: string }) =>
    request<{ items: AuditLogItem[] }>(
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
    ),

  listRecordings: () =>
    request<{ items: SshRecordingItem[] }>('/recordings', { method: 'GET' }, () => ({
      items: previewStore.recordings
    })),

  getRecordingCast: (recordingId: string) =>
    request<string>(`/recordings/${recordingId}/cast`, { method: 'GET' }, () => DEMO_ASCIICAST)
};

export function buildSshWsUrl(assetId: string): string {
  const proto = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
  const token = getAccessToken() || '';
  return `${proto}//${window.location.host}/api/v1/ssh/${encodeURIComponent(assetId)}/terminal?token=${encodeURIComponent(token)}`;
}
