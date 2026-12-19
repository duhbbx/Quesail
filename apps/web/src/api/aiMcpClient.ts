import { getAccessToken, request } from './client';
import type { AiChatContextMeta, AiChatRequest } from '../types/api';

export type AIAPIStyle = 'chat_completions' | 'openai_responses' | 'anthropic_messages';
export type MCPPermissionLevel = 'inherit' | 'disabled' | 'schema' | 'read_only' | 'data_write' | 'full_access';

export interface AIProviderPreset {
  id: string;
  title: string;
  apiStyle: AIAPIStyle;
  baseUrl: string;
  needsKey: boolean;
  hint?: string;
}

export interface AIModelProfileItem {
  id: string;
  name: string;
  providerPreset: string;
  apiStyle: AIAPIStyle;
  baseUrl?: string;
  model: string;
  hasApiKey: boolean;
  hasCustomHeaders?: boolean;
  customHeaderKeys?: string[];
  sendApiKey: boolean;
  temperature: number;
  contextTokens: number;
  outputTokens: number;
  maxRetries: number;
  proxyUrl?: string;
  isDefault: boolean;
  enabled: boolean;
  allowedRoles: string[];
  description?: string;
  createdBy?: string;
  updatedMs?: number;
}

export interface AIAssistantPolicy {
  enabled: boolean;
  globalSystemPrompt: string;
  allowSchemaAutoEnrich: boolean;
  allowExplainAutoEnrich: boolean;
  maskPiiInContext: boolean;
  allowedEnvTiers: string[];
  fallbackModelId?: string;
  dailyQuotaPerUser?: number;
}

export interface AIChatSessionItem {
  id: string;
  userId: string;
  username: string;
  title: string;
  assetId?: string;
  assetName?: string;
  database?: string;
  schema?: string;
  modelId?: string;
  messages: unknown[];
  updatedMs: number;
  createdMs: number;
}

export interface AIChatAuditItem {
  id: string;
  userId: string;
  username: string;
  modelId?: string;
  modelName?: string;
  assetId?: string;
  assetName?: string;
  mode: string;
  status: string;
  fallbackFrom?: string;
  redactedCount: number;
  estPromptTokens: number;
  estOutputTokens: number;
  elapsedMs: number;
  createdMs: number;
}

export interface AIStatsResponse {
  totalCalls: number;
  successCalls: number;
  fallbackCalls: number;
  builtinCalls: number;
  totalPromptTokens: number;
  totalOutputTokens: number;
  totalRedacted: number;
  avgElapsedMs: number;
  byModel: Array<{ name: string; calls: number; tokens: number }>;
  byUser: Array<{ name: string; calls: number; tokens: number }>;
}

export interface MCPSimulateRow {
  assetId: string;
  assetName: string;
  driverKey: string;
  envTier: string;
  rbacAllowed: boolean;
  tokenAllowed: boolean;
  effective: string;
  limit: string;
  allowWriteReview: boolean;
  allowAiContext: boolean;
}

export interface AIModelsResponse {
  models: AIModelProfileItem[];
  policy: AIAssistantPolicy;
  presets: AIProviderPreset[];
  canConfigure: boolean;
}

export interface AIChatExtendedContextMeta extends AiChatContextMeta {
  redactedCount?: number;
  ragMatches?: number;
}

export interface AIGlossaryItem {
  id: string;
  term: string;
  aliases: string;
  category: 'term' | 'metric' | 'table_desc' | 'sql_rule';
  definition: string;
  sqlSnippet: string;
  assetId: string;
  tags: string;
  enabled: boolean;
  createdBy?: string;
  updatedMs?: number;
}

export interface AIAgentStepEvent {
  stepIndex: number;
  tool: string;
  args: Record<string, unknown>;
  ok: boolean;
  summary: string;
  elapsedMs: number;
}

export interface AIAgentProposalEvent {
  title: string;
  sql: string;
  reason?: string;
  database?: string;
  schema?: string;
}

export interface AIInlineEditResponse {
  rewrittenSql: string;
  explanation: string;
  provider: string;
  context?: AIChatExtendedContextMeta;
}

export interface TicketAIPrecheckResponse {
  ticketId: string;
  score: number;
  riskLevel: 'low' | 'medium' | 'high';
  summary: string;
  lockRisks: string[];
  rollbackAssessment: string;
  checklist: string[];
  approvalAdvice: string;
  provider: string;
  elapsedMs: number;
}

export interface AIChatExtendedResponse {
  reply: string;
  suggestedSql?: string;
  provider: string;
  modelId?: string;
  fallbackFrom?: string;
  fallbackReason?: string;
  context?: AIChatExtendedContextMeta;
}

export interface MCPConnectionPolicy {
  permission: MCPPermissionLevel;
  allDatabases?: boolean;
  databaseScopes?: Record<string, string>;
  allowWriteReview?: boolean;
  allowAiContext?: boolean;
}

export interface MCPPolicyConfig {
  enabled: boolean;
  defaultPermission: Exclude<MCPPermissionLevel, 'inherit'>;
  defaultAllDatabases: boolean;
  requireWriteConfirmation: boolean;
  proposeActionOnly: boolean;
  maskSensitiveResults: boolean;
  auditEnabled: boolean;
  queryTimeoutSeconds: number;
  maxRows: number;
  queryStatementLimit: number;
  allowUserSelfTokens?: boolean;
  selfTokenMaxPermission?: string;
  selfTokenMaxDays?: number;
  alertChannelId?: string;
  alertOnDenied?: boolean;
  alertOnProdPropose?: boolean;
  disabledTools: string[];
  connectionPolicies: Record<string, MCPConnectionPolicy>;
}

export interface MCPEffectiveMatrixRow {
  assetId: string;
  assetName: string;
  driverKey: string;
  envTier: string;
  readOnly: boolean;
  dbName?: string;
  selection: MCPPermissionLevel;
  requested: string;
  effective: string;
  limit: string;
  allowWriteReview: boolean;
  allowAiContext: boolean;
  allDatabases: boolean;
  databaseScopes?: Record<string, string>;
}

export interface MCPPolicyResponse {
  policy: MCPPolicyConfig;
  effectiveMatrix: MCPEffectiveMatrixRow[];
}

export interface MCPToolAdminItem {
  name: string;
  group: string;
  title: string;
  description: string;
  requiredPermission: string;
  highRisk: boolean;
  enabled: boolean;
}

export interface MCPTokenItem {
  id: string;
  name: string;
  userId: string;
  username: string;
  tokenPrefix: string;
  maxPermission: string;
  allowedAssetIds: string[];
  expireMs: number;
  lastUsedMs: number;
  revoked: boolean;
  createdBy: string;
  createdMs: number;
  allowedCidrs?: string[];
  rateLimitRpm?: number;
}

export interface MCPAuditItem {
  id: string;
  transport: string;
  clientName: string;
  userId: string;
  username: string;
  tokenId?: string;
  toolName: string;
  assetId?: string;
  assetName?: string;
  databaseName?: string;
  status: string;
  summary?: string;
  elapsedMs: number;
  createdMs: number;
}

export interface MCPClientSnippets {
  endpoint: string;
  claudeDesktop: string;
  cursor: string;
  vscode: string;
  codex: string;
}

export const aiMcpApi = {
  listModels: () => request<AIModelsResponse>('/ai/models', { method: 'GET' }),

  saveModel: (
    payload: Partial<AIModelProfileItem> & {
      apiKey?: string;
      clearApiKey?: boolean;
      customHeaders?: Record<string, string>;
      clearCustomHeaders?: boolean;
    }
  ) =>
    request<{ model: AIModelProfileItem }>('/ai/models', { method: 'POST', body: JSON.stringify(payload) }),

  deleteModel: (modelId: string) =>
    request<{ deleted: boolean }>(`/ai/models/${encodeURIComponent(modelId)}`, { method: 'DELETE' }),

  setDefaultModel: (modelId: string) =>
    request<{ defaultModelId: string }>(`/ai/models/${encodeURIComponent(modelId)}/default`, { method: 'POST' }),

  testModel: (payload: {
    modelId?: string;
    apiStyle?: AIAPIStyle;
    baseUrl?: string;
    model?: string;
    apiKey?: string;
    customHeaders?: Record<string, string>;
    sendApiKey?: boolean;
    proxyUrl?: string;
    temperature?: number;
  }) =>
    request<{ ok: boolean; latencyMs: number; replyPreview?: string; error?: string }>('/ai/models/test', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  discoverModels: (payload: {
    modelId?: string;
    apiStyle?: AIAPIStyle;
    baseUrl?: string;
    apiKey?: string;
    customHeaders?: Record<string, string>;
    proxyUrl?: string;
  }) =>
    request<{ ok: boolean; models: string[]; error?: string }>('/ai/models/discover', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  getPolicy: () => request<AIAssistantPolicy>('/ai/policy', { method: 'GET' }),

  savePolicy: (payload: AIAssistantPolicy) =>
    request<AIAssistantPolicy>('/ai/policy', { method: 'PUT', body: JSON.stringify(payload) }),

  chat: (payload: AiChatRequest & { modelId?: string; modelName?: string; reasoningEffort?: string }) =>
    request<AIChatExtendedResponse>('/ai/chat', { method: 'POST', body: JSON.stringify(payload) }),

  chatStream: async (
    payload: AiChatRequest & { modelId?: string; modelName?: string; reasoningEffort?: string },
    handlers: {
      onMeta?: (meta: Partial<AIChatExtendedResponse>) => void;
      onDelta?: (text: string) => void;
      onDone?: (res: AIChatExtendedResponse) => void;
    },
    signal?: AbortSignal
  ): Promise<void> => {
    const headers = new Headers({ 'Content-Type': 'application/json', Accept: 'text/event-stream' });
    const tok = getAccessToken();
    if (tok) headers.set('Authorization', `Bearer ${tok}`);
    const resp = await fetch('/api/v1/ai/chat/stream', {
      method: 'POST',
      headers,
      credentials: 'include',
      body: JSON.stringify(payload),
      signal
    });
    if (!resp.ok) {
      const txt = await resp.text().catch(() => resp.statusText);
      let msg = txt || `HTTP ${resp.status}`;
      try {
        const parsed = JSON.parse(txt) as { error?: { message?: string } | string; message?: string };
        if (typeof parsed.error === 'string') msg = parsed.error;
        else if (parsed.error?.message) msg = parsed.error.message;
        else if (parsed.message) msg = parsed.message;
      } catch {
        // raw text fallback
      }
      throw new Error(msg);
    }
    const reader = resp.body?.getReader();
    if (!reader) {
      throw new Error('浏览器不支持流式响应读取');
    }
    const decoder = new TextDecoder();
    let buffer = '';
    while (true) {
      const { value, done } = await reader.read();
      if (done) break;
      buffer += decoder.decode(value, { stream: true });
      const blocks = buffer.split(/\r?\n\r?\n/);
      buffer = blocks.pop() || '';
      for (const blk of blocks) {
        let evName = 'message';
        const dataLines: string[] = [];
        for (const rawLine of blk.split(/\r?\n/)) {
          if (rawLine.startsWith('event:')) evName = rawLine.slice(6).trim();
          else if (rawLine.startsWith('data:')) dataLines.push(rawLine.slice(5).trim());
        }
        if (dataLines.length === 0) continue;
        const jsonStr = dataLines.join('\n');
        try {
          const parsed = JSON.parse(jsonStr);
          if (evName === 'meta') handlers.onMeta?.(parsed);
          else if (evName === 'delta' && typeof parsed.text === 'string') handlers.onDelta?.(parsed.text);
          else if (evName === 'done') handlers.onDone?.(parsed);
        } catch {
          // ignore malformed event chunk
        }
      }
    }
  },

  agentStream: async (
    payload: AiChatRequest & { modelId?: string; modelName?: string; reasoningEffort?: string },
    handlers: {
      onMeta?: (meta: Partial<AIChatExtendedResponse>) => void;
      onStep?: (step: AIAgentStepEvent) => void;
      onProposal?: (prop: AIAgentProposalEvent) => void;
      onDelta?: (text: string) => void;
      onDone?: (res: AIChatExtendedResponse) => void;
    },
    signal?: AbortSignal
  ): Promise<void> => {
    const headers = new Headers({ 'Content-Type': 'application/json', Accept: 'text/event-stream' });
    const tok = getAccessToken();
    if (tok) headers.set('Authorization', `Bearer ${tok}`);
    const resp = await fetch('/api/v1/ai/agent/stream', {
      method: 'POST',
      headers,
      credentials: 'include',
      body: JSON.stringify(payload),
      signal
    });
    if (!resp.ok) {
      const txt = await resp.text().catch(() => resp.statusText);
      let msg = txt || `HTTP ${resp.status}`;
      try {
        const parsed = JSON.parse(txt) as { error?: { message?: string } | string; message?: string };
        if (typeof parsed.error === 'string') msg = parsed.error;
        else if (parsed.error?.message) msg = parsed.error.message;
        else if (parsed.message) msg = parsed.message;
      } catch {
        // raw text fallback
      }
      throw new Error(msg);
    }
    const reader = resp.body?.getReader();
    if (!reader) throw new Error('浏览器不支持流式响应读取');
    const decoder = new TextDecoder();
    let buffer = '';
    while (true) {
      const { value, done } = await reader.read();
      if (done) break;
      buffer += decoder.decode(value, { stream: true });
      const blocks = buffer.split(/\r?\n\r?\n/);
      buffer = blocks.pop() || '';
      for (const blk of blocks) {
        let evName = 'message';
        const dataLines: string[] = [];
        for (const rawLine of blk.split(/\r?\n/)) {
          if (rawLine.startsWith('event:')) evName = rawLine.slice(6).trim();
          else if (rawLine.startsWith('data:')) dataLines.push(rawLine.slice(5).trim());
        }
        if (dataLines.length === 0) continue;
        try {
          const parsed = JSON.parse(dataLines.join('\n'));
          if (evName === 'meta') handlers.onMeta?.(parsed);
          else if (evName === 'step') handlers.onStep?.(parsed as AIAgentStepEvent);
          else if (evName === 'proposal') handlers.onProposal?.(parsed as AIAgentProposalEvent);
          else if (evName === 'delta' && typeof parsed.text === 'string') handlers.onDelta?.(parsed.text);
          else if (evName === 'done') handlers.onDone?.(parsed);
        } catch {
          // ignore malformed event chunk
        }
      }
    }
  },

  inlineEdit: (payload: {
    assetId?: string;
    database?: string;
    schema?: string;
    selectedSql?: string;
    fullSql?: string;
    instruction?: string;
    action?: string;
    targetDialect?: string;
    modelId?: string;
  }) =>
    request<AIInlineEditResponse>('/ai/inline-edit', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  ticketAiPrecheck: (ticketId: string) =>
    request<TicketAIPrecheckResponse>(`/tickets/${encodeURIComponent(ticketId)}/ai-precheck`, {
      method: 'POST'
    }),

  listGlossary: (params?: { assetId?: string; q?: string }) => {
    const qs = new URLSearchParams();
    if (params?.assetId) qs.set('assetId', params.assetId);
    if (params?.q) qs.set('q', params.q);
    const s = qs.toString();
    return request<{ items: AIGlossaryItem[] }>(`/ai/glossary${s ? `?${s}` : ''}`, { method: 'GET' });
  },

  saveGlossary: (payload: Partial<AIGlossaryItem>) =>
    request<{ item: AIGlossaryItem }>('/ai/glossary', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  deleteGlossary: (entryId: string) =>
    request<{ deleted: boolean }>(`/ai/glossary/${encodeURIComponent(entryId)}`, { method: 'DELETE' }),

  getMcpPolicy: () => request<MCPPolicyResponse>('/admin/mcp/policy', { method: 'GET' }),

  saveMcpPolicy: (payload: MCPPolicyConfig) =>
    request<MCPPolicyResponse>('/admin/mcp/policy', { method: 'PUT', body: JSON.stringify(payload) }),

  listMcpTools: () => request<{ tools: MCPToolAdminItem[] }>('/admin/mcp/tools', { method: 'GET' }),

  listMcpTokens: () => request<{ items: MCPTokenItem[] }>('/admin/mcp/tokens', { method: 'GET' }),

  createMcpToken: (payload: {
    name: string;
    userId?: string;
    maxPermission: string;
    allowedAssetIds?: string[];
    expireDays?: number;
    allowedCidrs?: string[];
    rateLimitRpm?: number;
  }) =>
    request<{ item: MCPTokenItem; token: string; snippets?: MCPClientSnippets }>('/admin/mcp/tokens', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  rotateMcpToken: (tokenId: string) =>
    request<{ item: MCPTokenItem; token: string; snippets?: MCPClientSnippets }>(
      `/admin/mcp/tokens/${encodeURIComponent(tokenId)}/rotate`,
      { method: 'POST' }
    ),

  revokeMcpToken: (tokenId: string) =>
    request<{ revoked: boolean }>(`/admin/mcp/tokens/${encodeURIComponent(tokenId)}`, { method: 'DELETE' }),

  listMcpAudit: () => request<{ items: MCPAuditItem[] }>('/admin/mcp/audit', { method: 'GET' }),

  clearMcpAudit: () => request<{ cleared: boolean }>('/admin/mcp/audit', { method: 'DELETE' }),

  getMcpClientSnippets: () => request<MCPClientSnippets>('/admin/mcp/client-snippets', { method: 'GET' }),

  listSessions: (params?: { assetId?: string; q?: string }) => {
    const qs = new URLSearchParams();
    if (params?.assetId) qs.set('assetId', params.assetId);
    if (params?.q) qs.set('q', params.q);
    const s = qs.toString();
    return request<{ items: AIChatSessionItem[] }>(`/ai/sessions${s ? `?${s}` : ''}`, { method: 'GET' });
  },

  saveSession: (payload: {
    id?: string;
    title?: string;
    assetId?: string;
    assetName?: string;
    database?: string;
    schema?: string;
    modelId?: string;
    messages: unknown[];
  }) => request<{ session: AIChatSessionItem }>('/ai/sessions', { method: 'POST', body: JSON.stringify(payload) }),

  deleteSession: (sessionId: string) =>
    request<{ deleted: boolean }>(`/ai/sessions/${encodeURIComponent(sessionId)}`, { method: 'DELETE' }),

  listAdminAiAudit: () => request<{ items: AIChatAuditItem[] }>('/admin/ai/audit', { method: 'GET' }),

  getAdminAiStats: () => request<AIStatsResponse>('/admin/ai/stats', { method: 'GET' }),

  listMcpAssetDatabases: (assetId: string) =>
    request<{ databases: string[]; live: boolean }>(`/admin/mcp/assets/${encodeURIComponent(assetId)}/databases`, {
      method: 'GET'
    }),

  simulateMcp: (payload: { userId?: string; tokenId?: string; database?: string }) =>
    request<{ user: string; token: string; rows: MCPSimulateRow[] }>('/admin/mcp/simulate', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  runMcpPlayground: (payload: {
    toolName: string;
    arguments: Record<string, unknown>;
    userId?: string;
    tokenId?: string;
  }) =>
    request<{ ok: boolean; isError: boolean; elapsedMs: number; result: unknown }>('/admin/mcp/playground', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  listMyMcpTokens: () =>
    request<{
      allowed: boolean;
      maxPermission: string;
      maxDays: number;
      endpoint: string;
      items: MCPTokenItem[];
    }>('/mcp/my-tokens', { method: 'GET' }),

  createMyMcpToken: (payload: {
    name: string;
    maxPermission: string;
    allowedAssetIds?: string[];
    expireDays?: number;
    allowedCidrs?: string[];
    rateLimitRpm?: number;
  }) =>
    request<{ item: MCPTokenItem; token: string; snippets: MCPClientSnippets }>('/mcp/my-tokens', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  rotateMyMcpToken: (tokenId: string) =>
    request<{ item: MCPTokenItem; token: string; snippets: MCPClientSnippets }>(
      `/mcp/my-tokens/${encodeURIComponent(tokenId)}/rotate`,
      { method: 'POST' }
    ),

  revokeMyMcpToken: (tokenId: string) =>
    request<{ revoked: boolean }>(`/mcp/my-tokens/${encodeURIComponent(tokenId)}`, { method: 'DELETE' })
};
