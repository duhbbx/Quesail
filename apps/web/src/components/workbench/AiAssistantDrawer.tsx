import React, { useCallback, useEffect, useRef, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import { Button, Collapse, Dropdown, Form, Input, InputNumber, Popover, Space, Tag, Tooltip, Typography, message } from 'antd';
import type { MenuProps } from 'antd';
import {
  ClearOutlined,
  CloseOutlined,
  CodeOutlined,
  CompressOutlined,
  DeleteOutlined,
  DiffOutlined,
  ExpandOutlined,
  HistoryOutlined,
  PlusOutlined,
  PlayCircleOutlined,
  RobotOutlined,
  SafetyCertificateOutlined,
  SettingOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import {
  aiMcpApi,
  type AIAgentProposalEvent,
  type AIAgentStepEvent,
  type AIChatExtendedContextMeta,
  type AIChatSessionItem,
  type AIModelProfileItem,
  type AIProviderPreset
} from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';
import type { AiChatRequest, AssetItem } from '../../types/api';
import { canWriteAssetDirectly } from '../../utils/engineProfiles';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { AiComposerBox, type AiAttachedFile, type AiComposerOperation } from './AiComposerBox';
import { AiMessageRenderer, SqlDiffPreview } from './AiMessageRenderer';
import { AiRunbookAgentTab } from './AiRunbookAgentTab';

interface ChatMsg {
  id: string;
  role: 'user' | 'assistant';
  text: string;
  suggestedSql?: string;
  provider?: string;
  fallbackFrom?: string;
  fallbackReason?: string;
  contextMeta?: AIChatExtendedContextMeta;
  steps?: AIAgentStepEvent[];
  proposals?: AIAgentProposalEvent[];
}

export interface AiPendingAction {
  id: number;
  mode: AiChatRequest['mode'];
  prompt?: string;
  errorText?: string;
  sql?: string;
}

interface AiAssistantDrawerProps {
  open: boolean;
  onClose: () => void;
  asset: AssetItem | null;
  database?: string;
  schema?: string;
  currentSql: string;
  schemaSummary: string;
  pendingAction?: AiPendingAction | null;
  expanded?: boolean;
  onToggleExpand?: () => void;
  onInsertSql: (sql: string) => void;
  onApplyAndRunSql?: (sql: string) => void;
  onOpenInNewTab: (sql: string, title?: string) => void;
  onCreateTicket?: (sql: string, title?: string) => void;
}

export const AiAssistantDrawer: React.FC<AiAssistantDrawerProps> = ({
  open,
  onClose,
  asset,
  database,
  schema,
  currentSql,
  schemaSummary,
  pendingAction,
  expanded = false,
  onToggleExpand,
  onInsertSql,
  onApplyAndRunSql,
  onOpenInNewTab,
  onCreateTicket
}) => {
  const navigate = useNavigate();
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;

  const [prompt, setPrompt] = useState('');
  const [loading, setLoading] = useState(false);
  const [showConfig, setShowConfig] = useState(false);
  const [canConfigureFromApi, setCanConfigureFromApi] = useState<boolean | undefined>(undefined);
  const [availableModels, setAvailableModels] = useState<AIModelProfileItem[]>([]);
  const [presets, setPresets] = useState<AIProviderPreset[]>([]);
  const [selectedModelId, setSelectedModelId] = useState<string>(() => {
    try {
      const saved = JSON.parse(localStorage.getItem('quesail_ai_model_prefs_v1') || '{}') as { selectedModelId?: string };
      return typeof saved.selectedModelId === 'string' ? saved.selectedModelId : '';
    } catch {
      return '';
    }
  });
  const [modelOverrides, setModelOverrides] = useState<Record<string, string>>(() => {
    try {
      const saved = JSON.parse(localStorage.getItem('quesail_ai_model_prefs_v1') || '{}') as { modelOverrides?: Record<string, string> };
      return saved.modelOverrides && typeof saved.modelOverrides === 'object' ? saved.modelOverrides : {};
    } catch {
      return {};
    }
  });
  const [reasoningOverrides, setReasoningOverrides] = useState<Record<string, string>>(() => {
    try {
      const saved = JSON.parse(localStorage.getItem('quesail_ai_model_prefs_v1') || '{}') as { reasoningOverrides?: Record<string, string> };
      return saved.reasoningOverrides && typeof saved.reasoningOverrides === 'object' ? saved.reasoningOverrides : {};
    } catch {
      return {};
    }
  });
  const [providerName, setProviderName] = useState('quesail-builtin-copilot');

  useEffect(() => {
    try {
      localStorage.setItem(
        'quesail_ai_model_prefs_v1',
        JSON.stringify({ selectedModelId, modelOverrides, reasoningOverrides })
      );
    } catch {
      // ignore storage quota errors
    }
  }, [selectedModelId, modelOverrides, reasoningOverrides]);
  const [cfgBaseUrl, setCfgBaseUrl] = useState('');
  const [cfgModel, setCfgModel] = useState('gpt-4o-mini');
  const [cfgApiKey, setCfgApiKey] = useState('');
  const [cfgTemp, setCfgTemp] = useState(0.2);
  const [hasApiKey, setHasApiKey] = useState(false);

  const INITIAL_WELCOME: ChatMsg = {
    id: 'welcome',
    role: 'assistant',
    provider: 'quesail-copilot',
    text: '你好，我是 Quesail AI DBA 助手。我会自动感知当前连接的表结构并在优化/解释时结合 EXPLAIN 执行计划，支持多轮追问、报错一键修复与转变更工单。'
  };

  const [messages, setMessages] = useState<ChatMsg[]>([INITIAL_WELCOME]);
  const [diffOpenIds, setDiffOpenIds] = useState<Record<string, boolean>>({});
  const [sessions, setSessions] = useState<AIChatSessionItem[]>([]);
  const [activeSessionId, setActiveSessionId] = useState<string>('');
  const [pinnedTables, setPinnedTables] = useState<string[]>([]);
  const [composerOp, setComposerOp] = useState<AiComposerOperation>('ask/auto');
  const [includeCurrentSql, setIncludeCurrentSql] = useState(true);
  const [includeSchema, setIncludeSchema] = useState(true);
  const [attachedFile, setAttachedFile] = useState<AiAttachedFile | null>(null);
  const assistantMode: 'chat' | 'agent' = composerOp.startsWith('agent/') ? 'agent' : 'chat';
  const abortRef = useRef<AbortController | null>(null);
  const lastActionIdRef = useRef<number | null>(null);
  const messagesRef = useRef<ChatMsg[]>(messages);
  messagesRef.current = messages;
  const chatListRef = useRef<HTMLDivElement | null>(null);
  const [historyOpen, setHistoryOpen] = useState(false);
  const [runbookOpen, setRunbookOpen] = useState(false);

  useEffect(() => {
    const el = chatListRef.current;
    if (el) el.scrollTop = el.scrollHeight;
  }, [messages, loading]);

  const availableTables = React.useMemo(() => {
    const names: string[] = [];
    const seen = new Set<string>();
    (schemaSummary || '').split('\n').forEach((line) => {
      const m = line.trim().match(/^([a-zA-Z0-9_."`[\]]+)\s*\(/);
      const name = m ? m[1] : line.trim().split(/[\s:]/)[0];
      if (name && name.length > 1 && !name.startsWith('#') && !name.startsWith('--') && !seen.has(name)) {
        seen.add(name);
        names.push(name);
      }
    });
    return names.slice(0, 60);
  }, [schemaSummary]);

  const estContextTokens = React.useMemo(() => {
    const histLen = messages.reduce((sum, m) => sum + m.text.length, 0);
    const sqlLen = includeCurrentSql ? (currentSql || '').length : 0;
    const schemaLen = includeSchema ? (schemaSummary || '').length : 0;
    const fileLen = attachedFile ? attachedFile.size : 0;
    return Math.ceil((sqlLen + schemaLen + fileLen + histLen + prompt.length) / 3);
  }, [currentSql, schemaSummary, messages, prompt, includeCurrentSql, includeSchema, attachedFile]);

  const refreshSessions = useCallback(async () => {
    try {
      const res = await aiMcpApi.listSessions({ assetId: asset?.id });
      setSessions(res.items || []);
    } catch {
      // ignore
    }
  }, [asset?.id]);

  useEffect(() => () => abortRef.current?.abort(), []);

  useEffect(() => {
    if (open) {
      void refreshSessions();
      aiMcpApi
        .listModels()
        .then((res) => {
          setCanConfigureFromApi(res.canConfigure);
          setPresets(res.presets || []);
          const usable = (res.models || []).filter((m) => m.enabled);
          setAvailableModels(usable);
          const def = usable.find((m) => m.isDefault) || usable[0];
          if (def) {
            setSelectedModelId((prev) => {
              const chosen = usable.find((m) => m.id === prev) || def;
              const override = (modelOverrides[chosen.id] || '').trim();
              setProviderName(override ? `${chosen.name} (${override})` : (chosen.name || chosen.model));
              return chosen.id;
            });
          } else {
            setSelectedModelId('');
            setProviderName('quesail-builtin-copilot');
          }
        })
        .catch(() => {
          // ignore
        });
      api
        .getAiConfig()
        .then((cfg) => {
          setCanConfigureFromApi(cfg.canConfigure);
          setCfgBaseUrl(cfg.baseUrl || '');
          setCfgModel(cfg.model || 'gpt-4o-mini');
          setCfgTemp(cfg.temperature ?? 0.2);
          setHasApiKey(cfg.hasApiKey);
        })
        .catch(() => {
          // ignore
        });
    }
  }, [open]);

  const sendRequest = useCallback(
    async (
      mode: AiChatRequest['mode'],
      customPrompt?: string,
      override?: { errorText?: string; sql?: string }
    ) => {
      const userText = (customPrompt ?? prompt).trim();
      if (!userText && mode === 'chat') return;
      const displayLabel =
        userText ||
        (mode === 'optimize'
          ? '请审查并优化当前编辑器 SQL'
          : mode === 'explain'
          ? '请解释当前 SQL 的语义与性能影响'
          : '请诊断当前 SQL 的报错并给出修复建议');

      const recentHistory = messagesRef.current
        .filter((m) => m.id !== 'welcome')
        .slice(-6)
        .map((m) => ({ role: m.role, content: m.text }));

      const userId = `u-${Date.now()}`;
      const assistantId = `a-${Date.now() + 1}`;
      setMessages((prev) => [
        ...prev,
        { id: userId, role: 'user', text: displayLabel },
        { id: assistantId, role: 'assistant', text: '', provider: providerName }
      ]);
      if (!customPrompt) setPrompt('');
      abortRef.current?.abort();
      const ac = new AbortController();
      abortRef.current = ac;
      setLoading(true);
      const filePrefix = attachedFile ? `[附加文件: ${attachedFile.name}]\n${attachedFile.content}\n\n` : '';
      const tablePrefix = pinnedTables.length > 0 ? `[引用对象: ${pinnedTables.map((t) => `@${t}`).join(', ')}]\n` : '';
      const effectivePrompt = `${filePrefix}${tablePrefix}${displayLabel}`;
      try {
        const reqPayload = {
          assetId: asset?.id,
          database,
          schema,
          mode,
          prompt: effectivePrompt,
          currentSql: override?.sql ?? (includeCurrentSql ? currentSql : ''),
          errorText: override?.errorText,
          schemaSummary: includeSchema ? schemaSummary : '',
          history: recentHistory,
          autoFetchContext: includeSchema,
          modelId: selectedModelId || undefined,
          modelName: selectedModelId && modelOverrides[selectedModelId]?.trim() ? modelOverrides[selectedModelId].trim() : undefined,
          reasoningEffort:
            selectedModelId && reasoningOverrides[selectedModelId]?.trim()
              ? reasoningOverrides[selectedModelId].trim()
              : undefined
        };
        const streamHandlers = {
          onMeta: (meta: Partial<{ provider: string; fallbackFrom: string; fallbackReason: string; context: AIChatExtendedContextMeta }>) => {
            if (meta.provider) setProviderName(meta.provider);
            setMessages((prev) =>
              prev.map((m) =>
                m.id === assistantId
                  ? {
                      ...m,
                      provider: meta.provider ?? m.provider,
                      fallbackFrom: meta.fallbackFrom ?? m.fallbackFrom,
                      fallbackReason: meta.fallbackReason ?? m.fallbackReason,
                      contextMeta: meta.context ?? m.contextMeta
                    }
                  : m
              )
            );
          },
          onStep: (step: AIAgentStepEvent) => {
            setMessages((prev) =>
              prev.map((m) => (m.id === assistantId ? { ...m, steps: [...(m.steps || []), step] } : m))
            );
          },
          onProposal: (prop: AIAgentProposalEvent) => {
            setMessages((prev) =>
              prev.map((m) => (m.id === assistantId ? { ...m, proposals: [...(m.proposals || []), prop] } : m))
            );
          },
          onDelta: (chunk: string) => {
            setMessages((prev) => prev.map((m) => (m.id === assistantId ? { ...m, text: m.text + chunk } : m)));
          },
          onDone: (res: { reply: string; suggestedSql?: string; provider: string; modelId?: string; fallbackFrom?: string; fallbackReason?: string; context?: AIChatExtendedContextMeta }) => {
            setProviderName(res.provider);
            const finalized = messagesRef.current.map((m) =>
              m.id === assistantId
                ? {
                    ...m,
                    text: res.reply || m.text,
                    suggestedSql: res.suggestedSql,
                    provider: res.provider,
                    fallbackFrom: res.fallbackFrom,
                    fallbackReason: res.fallbackReason,
                    contextMeta: res.context
                  }
                : m
            );
            setMessages(finalized);
            void aiMcpApi
              .saveSession({
                id: activeSessionId || undefined,
                assetId: asset?.id,
                assetName: asset?.assetName,
                database,
                schema,
                modelId: res.modelId || selectedModelId || undefined,
                messages: finalized.filter((m) => m.id !== 'welcome')
              })
              .then((saved) => {
                if (saved.session?.id) {
                  setActiveSessionId(saved.session.id);
                  void refreshSessions();
                }
              })
              .catch(() => {
                // non-fatal persistence
              });
          }
        };
        if (assistantMode === 'agent') {
          await aiMcpApi.agentStream(reqPayload, streamHandlers, ac.signal);
        } else {
          await aiMcpApi.chatStream(reqPayload, streamHandlers, ac.signal);
        }
      } catch (err) {
        if ((err as { name?: string })?.name === 'AbortError') {
          setMessages((prev) =>
            prev.map((m) => (m.id === assistantId ? { ...m, text: m.text || '已停止生成' } : m))
          );
        } else {
          setMessages((prev) => prev.filter((m) => m.id !== assistantId || m.text !== ''));
          showErrorModal({ key: 'ai-chat-request', title: 'AI SQL 助手请求失败', error: err, asset });
        }
      } finally {
        if (abortRef.current === ac) abortRef.current = null;
        setLoading(false);
      }
    },
    [activeSessionId, asset, assistantMode, attachedFile, currentSql, database, includeCurrentSql, includeSchema, pinnedTables, prompt, providerName, refreshSessions, schema, schemaSummary, selectedModelId]
  );

  useEffect(() => {
    if (!open || !pendingAction || pendingAction.id === lastActionIdRef.current) {
      return;
    }
    lastActionIdRef.current = pendingAction.id;
    const defaultPrompt =
      pendingAction.prompt ||
      (pendingAction.errorText
        ? `请诊断并修复以下执行报错：\n${pendingAction.errorText}`
        : '请诊断并修复当前 SQL');
    void sendRequest(pendingAction.mode, defaultPrompt, {
      errorText: pendingAction.errorText,
      sql: pendingAction.sql
    });
  }, [open, pendingAction, sendRequest]);

  const handleSaveConfig = async () => {
    try {
      const res = await api.saveAiConfig({
        provider: 'openai-compatible',
        baseUrl: cfgBaseUrl,
        model: cfgModel,
        apiKey: cfgApiKey || undefined,
        temperature: cfgTemp
      });
      setHasApiKey(res.hasApiKey);
      setCfgApiKey('');
      setShowConfig(false);
      message.success('AI 模型配置已加密保存（仅服务端 Vault 保存 API Key）');
    } catch (err) {
      showErrorModal({ key: 'ai-save-config', title: '保存 AI 模型配置失败', error: err });
    }
  };

  const canConfigure =
    canConfigureFromApi ?? (hasCapability('settings:manage') || hasCapability('ai:configure'));

  const activeSessionTitle = sessions.find((s) => s.id === activeSessionId)?.title;
  const settingsMenuItems: MenuProps['items'] = canConfigure
    ? [
        { key: 'admin-models', icon: <SettingOutlined />, label: '后台管理模型', onClick: () => navigate('/admin', { state: { tab: 'ai-models' } }) },
        { key: 'quick-config', icon: <CodeOutlined />, label: '快速配置模型', onClick: () => setShowConfig((s) => !s) }
      ]
    : [{ key: 'readonly-info', disabled: true, label: '模型配置仅管理员可用' }];

  const historyPopoverContent = (
    <div style={{ width: 270, maxHeight: 300, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 4 }}>
      <Typography.Text strong style={{ fontSize: 12, marginBottom: 2 }}>历史会话</Typography.Text>
      {sessions.length === 0 ? (
        <Typography.Text type="secondary" style={{ fontSize: 12, padding: '8px 0' }}>暂无保存的会话记录</Typography.Text>
      ) : (
        sessions.map((s) => (
          <div
            key={s.id}
            style={{
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'space-between',
              gap: 6,
              padding: '5px 8px',
              borderRadius: 6,
              cursor: 'pointer',
              background: s.id === activeSessionId ? c.accentSoft : 'transparent',
              border: `1px solid ${s.id === activeSessionId ? c.accentBorder : 'transparent'}`
            }}
            onClick={() => {
              setActiveSessionId(s.id);
              const restored = Array.isArray(s.messages) ? (s.messages as ChatMsg[]) : [];
              setMessages([INITIAL_WELCOME, ...restored]);
              setHistoryOpen(false);
            }}
          >
            <Typography.Text ellipsis style={{ fontSize: 12, flex: 1, minWidth: 0 }}>{s.title}</Typography.Text>
            <button
              type="button"
              className="qs-ai-icon-btn"
              style={{ width: 22, height: 22, flexShrink: 0 }}
              title="删除此会话"
              onClick={(e) => {
                e.stopPropagation();
                void (async () => {
                  await aiMcpApi.deleteSession(s.id);
                  if (activeSessionId === s.id) {
                    setActiveSessionId('');
                    setMessages([INITIAL_WELCOME]);
                  }
                  void refreshSessions();
                })();
              }}
            >
              <DeleteOutlined style={{ fontSize: 12, color: c.danger }} />
            </button>
          </div>
        ))
      )}
    </div>
  );

  return (
    <div
      style={{
        display: 'flex',
        flexDirection: 'column',
        width: '100%',
        height: '100%',
        minWidth: 0,
        minHeight: 0,
        background: c.bgSurface,
        borderLeft: `1px solid ${c.borderSubtle}`
      }}
    >
      {/* Sleek Single-Row Desktop-Style Header */}
      <div
        style={{
          height: 38,
          padding: '0 8px 0 12px',
          borderBottom: `1px solid ${c.borderSubtle}`,
          background: c.bgPanelHeader,
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          gap: 8,
          flexShrink: 0
        }}
      >
        <div style={{ display: 'flex', alignItems: 'center', gap: 6, flex: 1, minWidth: 0, overflow: 'hidden' }}>
          <RobotOutlined style={{ color: c.accent, fontSize: 14, flexShrink: 0 }} />
          <span
            title={activeSessionTitle || 'AI 助手'}
            style={{
              fontWeight: 600,
              fontSize: 13,
              color: c.textPrimary,
              whiteSpace: 'nowrap',
              overflow: 'hidden',
              textOverflow: 'ellipsis'
            }}
          >
            {activeSessionTitle || 'AI 助手'}
          </span>
        </div>

        <div style={{ display: 'flex', alignItems: 'center', gap: 2, flexShrink: 0 }}>
          <Tooltip title="新对话">
            <button
              type="button"
              className="qs-ai-icon-btn"
              onClick={() => {
                setActiveSessionId('');
                setMessages([INITIAL_WELCOME]);
              }}
            >
              <PlusOutlined style={{ fontSize: 13 }} />
            </button>
          </Tooltip>
          <Popover
            trigger="click"
            placement="bottomRight"
            open={historyOpen}
            onOpenChange={(v) => {
              setHistoryOpen(v);
              if (v) void refreshSessions();
            }}
            content={historyPopoverContent}
          >
            <Tooltip title="历史会话">
              <button type="button" className="qs-ai-icon-btn">
                <HistoryOutlined style={{ fontSize: 13 }} />
              </button>
            </Tooltip>
          </Popover>
          <Tooltip title="清空对话">
            <button type="button" className="qs-ai-icon-btn" onClick={() => setMessages([INITIAL_WELCOME])}>
              <ClearOutlined style={{ fontSize: 13 }} />
            </button>
          </Tooltip>
          {onToggleExpand && (
            <Tooltip title={expanded ? '恢复默认宽度' : '展开对话区域'}>
              <button type="button" className="qs-ai-icon-btn" onClick={onToggleExpand}>
                {expanded ? <CompressOutlined style={{ fontSize: 13 }} /> : <ExpandOutlined style={{ fontSize: 13 }} />}
              </button>
            </Tooltip>
          )}
          <Dropdown menu={{ items: settingsMenuItems }} trigger={['click']} placement="bottomRight">
            <Tooltip title="AI 设置">
              <button type="button" className="qs-ai-icon-btn">
                <SettingOutlined style={{ fontSize: 13 }} />
              </button>
            </Tooltip>
          </Dropdown>
          <Tooltip title="收起 AI 助手">
            <button type="button" className="qs-ai-icon-btn" onClick={onClose}>
              <CloseOutlined style={{ fontSize: 12 }} />
            </button>
          </Tooltip>
        </div>
      </div>

      <div
        style={{
          flex: 1,
          minHeight: 0,
          display: 'flex',
          flexDirection: 'column',
          gap: 8,
          padding: '8px 10px 6px',
          overflow: 'hidden'
        }}
      >
        {canConfigure && showConfig && (
          <div
            style={{
              padding: 10,
              border: `1px solid ${c.borderSubtle}`,
              background: c.bgSubtle
            }}
          >
            <Form layout="vertical" size="small">
              <Form.Item label="OpenAI 兼容接口地址 (如 DeepSeek / 通义 / 本地 Ollama)">
                <Input
                  placeholder="https://api.openai.com/v1 或 http://host.docker.internal:11434/v1"
                  value={cfgBaseUrl}
                  onChange={(e) => setCfgBaseUrl(e.target.value)}
                />
              </Form.Item>
              <Space style={{ width: '100%' }}>
                <Form.Item label="模型名" style={{ flex: 1 }}>
                  <Input value={cfgModel} onChange={(e) => setCfgModel(e.target.value)} />
                </Form.Item>
                <Form.Item label="Temperature">
                  <InputNumber min={0} max={1.5} step={0.1} value={cfgTemp} onChange={(v) => setCfgTemp(Number(v ?? 0.2))} />
                </Form.Item>
              </Space>
              <Form.Item label={hasApiKey ? 'API Key (已加密保存，留空保持不变)' : 'API Key'}>
                <Input.Password
                  placeholder="sk-..."
                  value={cfgApiKey}
                  onChange={(e) => setCfgApiKey(e.target.value)}
                />
              </Form.Item>
              <Button type="primary" size="small" onClick={() => void handleSaveConfig()}>
                加密保存配置
              </Button>
            </Form>
          </div>
        )}

        {/* Chat History */}
        <div style={{ display: 'flex', justifyContent: 'flex-end', flexShrink: 0 }}>
          <Button size="small" type="link" style={{ padding: '0 4px' }} onClick={() => setRunbookOpen((v) => !v)}>
            {runbookOpen ? '返回对话' : '排障剧本 (Runbook)'}
          </Button>
        </div>
        {runbookOpen ? (
          <div style={{ flex: 1, minHeight: 0, overflow: 'auto' }}>
            <AiRunbookAgentTab assetId={asset?.id} currentSql={currentSql} onSubmitDraftTicket={onCreateTicket} />
          </div>
        ) : (
        <div ref={chatListRef} style={{ flex: 1, minHeight: 0, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 8, paddingRight: 2 }}>
          {messages.map((m) => (
            <div
              key={m.id}
              style={{
                padding: '8px 10px',
                borderRadius: 8,
                border: `1px solid ${m.role === 'user' ? c.accentBorder : c.borderSubtle}`,
                background: m.role === 'user' ? c.accentSoft : c.bgSubtle
              }}
            >
              <div
                style={{
                  display: 'flex',
                  alignItems: 'center',
                  justifyContent: 'space-between',
                  gap: 6,
                  flexWrap: 'wrap',
                  fontSize: 11,
                  color: c.textMuted,
                  marginBottom: 4
                }}
              >
                <span>{m.role === 'user' ? '我' : `Quesail Copilot (${m.provider || 'assistant'})`}</span>
                {m.role === 'assistant' && m.contextMeta && (
                  <Space size={4}>
                    {(m.contextMeta.tablesCount ?? 0) > 0 && (
                      <Tag color="blue" style={{ margin: 0, fontSize: 10 }}>
                        已感知 {m.contextMeta.tablesCount} 张表
                      </Tag>
                    )}
                    {m.contextMeta.hasExplain && (
                      <Tag color="purple" style={{ margin: 0, fontSize: 10 }}>
                        已附带 EXPLAIN
                      </Tag>
                    )}
                    {(m.contextMeta.redactedCount ?? 0) > 0 && (
                      <Tag color="cyan" style={{ margin: 0, fontSize: 10 }}>
                        已脱敏 {m.contextMeta.redactedCount} 处
                      </Tag>
                    )}
                    {(m.contextMeta.ragMatches ?? 0) > 0 && (
                      <Tag color="geekblue" style={{ margin: 0, fontSize: 10 }}>
                        RAG 命中 {m.contextMeta.ragMatches} 条
                      </Tag>
                    )}
                    {m.fallbackFrom && (
                      <Tooltip title={`主模型 ${m.fallbackFrom} 调用失败，已自动切换至备用模型`}>
                        <Tag color="gold" style={{ margin: 0, fontSize: 10 }}>
                          备用模型接管
                        </Tag>
                      </Tooltip>
                    )}
                    {m.fallbackReason && (
                      <Tooltip title={`远端模型调用失败，已回退内置引擎：${m.fallbackReason}`}>
                        <Tag color="warning" style={{ margin: 0, fontSize: 10 }}>
                          已回退内置引擎
                        </Tag>
                      </Tooltip>
                    )}
                  </Space>
                )}
              </div>
              {m.role === 'assistant' && m.steps && m.steps.length > 0 && (
                <Collapse
                  size="small"
                  style={{ marginBottom: 8, background: c.bgSurface }}
                  items={[
                    {
                      key: 'steps',
                      label: (
                        <span style={{ fontSize: 11.5 }}>
                          已执行 {m.steps.length} 步自主探查
                        </span>
                      ),
                      children: (
                        <Space direction="vertical" size={4} style={{ width: '100%' }}>
                          {m.steps.map((st, idx) => (
                            <div
                              key={`${st.stepIndex}-${idx}`}
                              style={{
                                display: 'flex',
                                alignItems: 'center',
                                justifyContent: 'space-between',
                                gap: 6,
                                fontSize: 11.5,
                                padding: '3px 6px',
                                background: c.bgSubtle,
                                border: `1px solid ${c.borderSubtle}`
                              }}
                            >
                              <Space size={4} style={{ minWidth: 0 }}>
                                <Tag color={st.ok ? 'success' : 'error'} style={{ margin: 0, fontSize: 10 }}>
                                  {st.ok ? '成功' : '失败'}
                                </Tag>
                                <span className="qs-mono" style={{ fontWeight: 600 }}>{st.tool}</span>
                                <Typography.Text type="secondary" ellipsis style={{ maxWidth: 200, fontSize: 11 }}>
                                  {st.summary}
                                </Typography.Text>
                              </Space>
                              <Typography.Text type="secondary" style={{ fontSize: 10.5, flexShrink: 0 }}>
                                {st.elapsedMs} ms
                              </Typography.Text>
                            </div>
                          ))}
                        </Space>
                      )
                    }
                  ]}
                />
              )}
              {m.role === 'assistant' ? (
                <AiMessageRenderer text={m.text || (loading ? '正在生成' : '')} />
              ) : (
                <div style={{ whiteSpace: 'pre-wrap', fontSize: 12.5, lineHeight: 1.6, color: c.textPrimary }}>
                  {m.text}
                </div>
              )}
              {m.role === 'assistant' && m.proposals && m.proposals.length > 0 && (
                <Space direction="vertical" size={6} style={{ width: '100%', marginTop: 8 }}>
                  {m.proposals.map((prop, idx) => (
                    <div
                      key={`${prop.title}-${idx}`}
                      style={{
                        padding: 8,
                        background: c.bgSurface,
                        border: `1px solid ${c.accentBorder}`
                      }}
                    >
                      <Space size={6} style={{ marginBottom: 4 }}>
                        <Tag color="gold" style={{ margin: 0 }}>待确认变更提案</Tag>
                        <Typography.Text strong style={{ fontSize: 12 }}>{prop.title}</Typography.Text>
                      </Space>
                      {prop.reason && (
                        <div style={{ fontSize: 11.5, color: c.textMuted, marginBottom: 4 }}>{prop.reason}</div>
                      )}
                      <pre
                        className="qs-mono"
                        style={{
                          margin: 0,
                          padding: 6,
                          fontSize: 11.5,
                          background: c.bgSubtle,
                          border: `1px solid ${c.borderSubtle}`,
                          overflowX: 'auto'
                        }}
                      >
                        {prop.sql}
                      </pre>
                      <Space size={6} style={{ marginTop: 6 }}>
                        {onCreateTicket && (
                          <Button
                            size="small"
                            type="primary"
                            icon={<SafetyCertificateOutlined />}
                            onClick={() => onCreateTicket(prop.sql, prop.title)}
                          >
                            转为变更工单
                          </Button>
                        )}
                        <Button size="small" icon={<CodeOutlined />} onClick={() => onInsertSql(prop.sql)}>
                          插入当前编辑器
                        </Button>
                      </Space>
                    </div>
                  ))}
                </Space>
              )}
              {m.suggestedSql && (
                <div style={{ marginTop: 8 }}>
                  {diffOpenIds[m.id] && currentSql.trim() ? (
                    <SqlDiffPreview originalSql={currentSql} suggestedSql={m.suggestedSql} />
                  ) : (
                    <div style={{ height: 140, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                      <CodeMirrorEditor value={m.suggestedSql} language="sql" dialect={asset?.driverKey} readOnly />
                    </div>
                  )}
                  <Space size={6} wrap style={{ marginTop: 6 }}>
                    {currentSql.trim() && (
                      <Button
                        size="small"
                        icon={<DiffOutlined />}
                        onClick={() => setDiffOpenIds((prev) => ({ ...prev, [m.id]: !prev[m.id] }))}
                      >
                        {diffOpenIds[m.id] ? '查看建议 SQL' : '对比 SQL 差异'}
                      </Button>
                    )}
                    <Button size="small" icon={<CodeOutlined />} onClick={() => onInsertSql(m.suggestedSql!)}>
                      插入当前编辑器
                    </Button>
                    {onApplyAndRunSql && asset && canWriteAssetDirectly(asset, hasCapability('query:write_direct')) && (
                      <Button size="small" icon={<PlayCircleOutlined />} onClick={() => onApplyAndRunSql(m.suggestedSql!)}>
                        应用并运行
                      </Button>
                    )}
                    <Button
                      size="small"
                      type="primary"
                      icon={<PlusOutlined />}
                      onClick={() => onOpenInNewTab(m.suggestedSql!, 'AI 生成查询')}
                    >
                      新建查询页打开
                    </Button>
                    {onCreateTicket && (
                      <Button
                        size="small"
                        icon={<SafetyCertificateOutlined />}
                        onClick={() => onCreateTicket(m.suggestedSql!, 'AI 建议 SQL 变更')}
                      >
                        转变更工单
                      </Button>
                    )}
                  </Space>
                </div>
              )}
            </div>
          ))}
        </div>
        )}

        {/* Desktop-aligned Prompt Composer */}
        <AiComposerBox
          asset={asset}
          database={database}
          schema={schema}
          prompt={prompt}
          onChangePrompt={setPrompt}
          loading={loading}
          operation={composerOp}
          onChangeOperation={setComposerOp}
          availableTables={availableTables}
          pinnedTables={pinnedTables}
          onChangePinnedTables={setPinnedTables}
          includeCurrentSql={includeCurrentSql}
          onToggleIncludeCurrentSql={setIncludeCurrentSql}
          includeSchema={includeSchema}
          onToggleIncludeSchema={setIncludeSchema}
          attachedFile={attachedFile}
          onChangeAttachedFile={setAttachedFile}
          currentSqlLength={(currentSql || '').length}
          estContextTokens={estContextTokens}
          availableModels={availableModels}
          presets={presets}
          selectedModelId={selectedModelId}
          modelOverrides={modelOverrides}
          reasoningOverrides={reasoningOverrides}
          onSelectModel={(profileId, modelName) => {
            setSelectedModelId(profileId);
            const found = availableModels.find((m) => m.id === profileId);
            const trimmed = modelName.trim();
            setModelOverrides((prev) => {
              const next = { ...prev };
              if (!trimmed || trimmed === (found?.model || '')) {
                delete next[profileId];
              } else {
                next[profileId] = trimmed;
              }
              return next;
            });
            if (found) {
              setProviderName(trimmed && trimmed !== found.model ? `${found.name} (${trimmed})` : (found.name || found.model));
            }
          }}
          onChangeReasoning={(profileId, effort) => {
            setReasoningOverrides((prev) => {
              const next = { ...prev };
              if (!effort.trim()) delete next[profileId];
              else next[profileId] = effort.trim();
              return next;
            });
          }}
          providerName={providerName}
          canConfigure={canConfigure}
          onManageModels={() => navigate('/admin', { state: { tab: 'ai-models' } })}
          onSend={() => {
            const reqMode: AiChatRequest['mode'] =
              composerOp === 'ask/explain'
                ? 'explain'
                : composerOp === 'ask/optimize'
                ? 'optimize'
                : composerOp === 'ask/fix'
                ? 'fix_error'
                : 'generate_sql';
            void sendRequest(reqMode);
          }}
          onStop={() => abortRef.current?.abort()}
          onQuickAction={(mode) => void sendRequest(mode)}
        />
      </div>
    </div>
  );
};

export const AiAssistantPane = AiAssistantDrawer;
