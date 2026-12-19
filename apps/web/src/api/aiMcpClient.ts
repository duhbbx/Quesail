import { request } from './client';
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
}

export interface AIModelsResponse {
  models: AIModelProfileItem[];
  policy: AIAssistantPolicy;
  presets: AIProviderPreset[];
  canConfigure: boolean;
}

export interface AIChatExtendedResponse {
  reply: string;
  suggestedSql?: string;
  provider: string;
  modelId?: string;
  fallbackReason?: string;
  context?: AiChatContextMeta;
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

  saveModel: (payload: Partial<AIModelProfileItem> & { apiKey?: string; clearApiKey?: boolean }) =>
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
    proxyUrl?: string;
  }) =>
    request<{ ok: boolean; models: string[]; error?: string }>('/ai/models/discover', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  getPolicy: () => request<AIAssistantPolicy>('/ai/policy', { method: 'GET' }),

  savePolicy: (payload: AIAssistantPolicy) =>
    request<AIAssistantPolicy>('/ai/policy', { method: 'PUT', body: JSON.stringify(payload) }),

  chat: (payload: AiChatRequest & { modelId?: string }) =>
    request<AIChatExtendedResponse>('/ai/chat', { method: 'POST', body: JSON.stringify(payload) }),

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
  }) =>
    request<{ item: MCPTokenItem; token: string }>('/admin/mcp/tokens', {
      method: 'POST',
      body: JSON.stringify(payload)
    }),

  revokeMcpToken: (tokenId: string) =>
    request<{ revoked: boolean }>(`/admin/mcp/tokens/${encodeURIComponent(tokenId)}`, { method: 'DELETE' }),

  listMcpAudit: () => request<{ items: MCPAuditItem[] }>('/admin/mcp/audit', { method: 'GET' }),

  clearMcpAudit: () => request<{ cleared: boolean }>('/admin/mcp/audit', { method: 'DELETE' }),

  getMcpClientSnippets: () => request<MCPClientSnippets>('/admin/mcp/client-snippets', { method: 'GET' })
};
