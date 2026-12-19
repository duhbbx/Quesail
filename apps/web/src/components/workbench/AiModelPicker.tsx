import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import { Button, Dropdown, Input, Popover, Tooltip, Typography } from 'antd';
import type { InputRef, MenuProps } from 'antd';
import {
  CheckOutlined,
  CloseOutlined,
  ControlOutlined,
  DownOutlined,
  EditOutlined,
  ReloadOutlined,
  RightOutlined,
  RobotOutlined,
  SearchOutlined,
  SettingOutlined
} from '@ant-design/icons';
import { aiMcpApi, type AIModelProfileItem, type AIProviderPreset } from '../../api/aiMcpClient';
import { useApp } from '../../contexts/AppContext';

const DISCOVERY_TTL_MS = 5 * 60 * 1000;

interface DiscoveryEntry {
  status: 'idle' | 'loading' | 'done' | 'error';
  models: string[];
  fetchedAt: number;
  error?: string;
}

const discoveryCache = new Map<string, DiscoveryEntry>();
const discoveryInFlight = new Map<string, Promise<DiscoveryEntry>>();

const REASONING_OPTIONS: Array<{ value: string; label: string; shortLabel: string }> = [
  { value: '', label: '提供商默认', shortLabel: '提供商默认' },
  { value: 'low', label: '低 (low)', shortLabel: 'low' },
  { value: 'medium', label: '中 (medium)', shortLabel: 'medium' },
  { value: 'high', label: '高 (high)', shortLabel: 'high' },
  { value: 'xhigh', label: '极高 (xhigh)', shortLabel: 'xhigh' }
];

export interface AiModelPickerProps {
  availableModels: AIModelProfileItem[];
  presets: AIProviderPreset[];
  selectedModelId: string;
  modelOverrides: Record<string, string>;
  reasoningOverrides: Record<string, string>;
  canConfigure: boolean;
  disabled?: boolean;
  onSelectModel: (profileId: string, modelName: string) => void;
  onChangeReasoning: (profileId: string, effort: string) => void;
  onManageModels: () => void;
}

function getProviderTitle(profile: AIModelProfileItem, presets: AIProviderPreset[]): string {
  const key = (profile.providerPreset || '').toLowerCase();
  const preset = presets.find((p) => p.id.toLowerCase() === key);
  if (preset?.title) return preset.title.replace(/\s*\(.*?\)\s*/g, '').trim();
  if (key.includes('deepseek')) return 'DeepSeek';
  if (key.includes('anthropic') || profile.apiStyle === 'anthropic_messages') return 'Anthropic';
  if (key.includes('openai') || profile.apiStyle === 'openai_responses') return 'OpenAI';
  if (key.includes('gemini')) return 'Gemini';
  if (key.includes('kimi') || key.includes('moonshot')) return 'Kimi';
  if (key.includes('qwen')) return 'Qwen';
  if (key.includes('zhipu') || key.includes('glm')) return 'GLM';
  if (key.includes('minimax')) return 'MiniMax';
  if (key.includes('ollama')) return 'Ollama';
  return 'API';
}

function formatGroupLabel(profile: AIModelProfileItem, presets: AIProviderPreset[]): string {
  const providerTitle = getProviderTitle(profile, presets);
  if (!profile.name || profile.name.toLowerCase() === providerTitle.toLowerCase()) {
    return profile.name || providerTitle;
  }
  return `${profile.name} · ${providerTitle}`;
}

export const AiProviderBadge: React.FC<{ profile?: AIModelProfileItem | null; size?: number }> = ({
  profile,
  size = 14
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;
  const key = `${profile?.providerPreset || ''} ${profile?.name || ''} ${profile?.model || ''}`.toLowerCase();

  if (!profile) {
    return <RobotOutlined style={{ fontSize: size - 1, color: c.accent }} />;
  }
  if (key.includes('deepseek')) {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <path
          d="M21.4 8.2c-.5-.2-.9.2-1.2.6-.5.6-1.1 1-1.9 1-1.4 0-2.5-1.1-3.3-2.2-.8-1.1-1.8-2.3-3.4-2.8-1.3-.4-2.8-.2-4.1.5-2.6 1.4-4.2 4.1-4.1 7.1 0 3.7 2.8 6.8 6.6 7.3 3.4.4 6.6-1.1 8.5-3.8 1-1.4 1.6-3 1.9-4.7.3-.9 1.3-1.8 1.4-2.5.1-.2-.1-.4-.4-.5z"
          fill="#4D6BFE"
        />
        <circle cx="9.2" cy="11.4" r="1.2" fill="#ffffff" />
        <path d="M12.5 13.8c1.1.7 2.5.8 3.6.2" stroke="#ffffff" strokeWidth="1.4" strokeLinecap="round" />
      </svg>
    );
  }
  if (key.includes('anthropic') || key.includes('claude') || profile.apiStyle === 'anthropic_messages') {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <path d="M12 3l1.9 6.2L20 12l-6.1 2.8L12 21l-1.9-6.2L4 12l6.1-2.8L12 3z" fill="#D97757" />
      </svg>
    );
  }
  if (key.includes('gemini')) {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <path d="M12 2c1.4 5.4 4.6 8.6 10 10-5.4 1.4-8.6 4.6-10 10-1.4-5.4-4.6-8.6-10-10 5.4-1.4 8.6-4.6 10-10z" fill="#4285F4" />
      </svg>
    );
  }
  if (key.includes('openai') || key.includes('gpt') || profile.apiStyle === 'openai_responses') {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <circle cx="12" cy="12" r="8.5" stroke={c.textPrimary} strokeWidth="1.8" strokeDasharray="4 2" />
        <circle cx="12" cy="12" r="3" fill={c.textPrimary} />
      </svg>
    );
  }
  if (key.includes('qwen')) {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <rect x="3" y="3" width="18" height="18" rx="5" fill="#615CED" />
        <path d="M8.5 12l3.5-3.5 3.5 3.5-3.5 3.5L8.5 12z" fill="#ffffff" />
      </svg>
    );
  }
  if (key.includes('ollama')) {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <circle cx="12" cy="12" r="9" stroke={c.textPrimary} strokeWidth="1.8" />
        <circle cx="9" cy="11" r="1.2" fill={c.textPrimary} />
        <circle cx="15" cy="11" r="1.2" fill={c.textPrimary} />
        <path d="M9.5 15c1.5 1 3.5 1 5 0" stroke={c.textPrimary} strokeWidth="1.5" strokeLinecap="round" />
      </svg>
    );
  }
  if (key.includes('kimi') || key.includes('moonshot')) {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <path d="M16.5 17.5A7.5 7.5 0 019.5 5a7.5 7.5 0 107 12.5z" fill="#0EA5E9" />
      </svg>
    );
  }
  if (key.includes('zhipu') || key.includes('glm')) {
    return (
      <svg width={size} height={size} viewBox="0 0 24 24" fill="none" aria-hidden="true" style={{ flexShrink: 0 }}>
        <rect x="3" y="3" width="18" height="18" rx="5" fill="#3B82F6" />
        <path d="M8 9h8l-8 6h8" stroke="#ffffff" strokeWidth="1.8" strokeLinecap="round" strokeLinejoin="round" />
      </svg>
    );
  }
  return <RobotOutlined style={{ fontSize: size - 1, color: c.accent }} />;
};

function fetchProfileModels(profileId: string, force = false): Promise<DiscoveryEntry> {
  const existing = discoveryCache.get(profileId);
  if (!force && existing && existing.status === 'done' && Date.now() - existing.fetchedAt < DISCOVERY_TTL_MS) {
    return Promise.resolve(existing);
  }
  const pending = discoveryInFlight.get(profileId);
  if (pending) return pending;

  const loadingEntry: DiscoveryEntry = {
    status: 'loading',
    models: existing?.models || [],
    fetchedAt: existing?.fetchedAt || 0
  };
  discoveryCache.set(profileId, loadingEntry);

  const req = aiMcpApi
    .discoverModels({ modelId: profileId })
    .then((res) => {
      const entry: DiscoveryEntry = {
        status: res.ok ? 'done' : 'error',
        models: Array.isArray(res.models) ? res.models.filter(Boolean) : [],
        fetchedAt: Date.now(),
        error: res.ok ? undefined : res.error || '获取失败'
      };
      discoveryCache.set(profileId, entry);
      return entry;
    })
    .catch((err: unknown) => {
      const entry: DiscoveryEntry = {
        status: 'error',
        models: existing?.models || [],
        fetchedAt: Date.now(),
        error: err instanceof Error ? err.message : '获取失败'
      };
      discoveryCache.set(profileId, entry);
      return entry;
    })
    .finally(() => {
      discoveryInFlight.delete(profileId);
    });

  discoveryInFlight.set(profileId, req);
  return req;
}

export const AiModelPicker: React.FC<AiModelPickerProps> = ({
  availableModels,
  presets,
  selectedModelId,
  modelOverrides,
  reasoningOverrides,
  canConfigure,
  disabled = false,
  onSelectModel,
  onChangeReasoning,
  onManageModels
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [open, setOpen] = useState(false);
  const [search, setSearch] = useState('');
  const [collapsedMap, setCollapsedMap] = useState<Record<string, boolean>>({});
  const [manualProfileId, setManualProfileId] = useState<string | null>(null);
  const [manualInput, setManualInput] = useState('');
  const [discoveryVersion, setDiscoveryVersion] = useState(0);
  const searchInputRef = useRef<InputRef | null>(null);

  const activeProfile = useMemo(
    () => availableModels.find((m) => m.id === selectedModelId) || availableModels.find((m) => m.isDefault) || availableModels[0] || null,
    [availableModels, selectedModelId]
  );

  const activeModelText = useMemo(() => {
    if (!activeProfile) return '内置引擎';
    const override = (modelOverrides[activeProfile.id] || '').trim();
    return override || activeProfile.model || '提供商默认模型';
  }, [activeProfile, modelOverrides]);

  const activeReasoning = activeProfile ? (reasoningOverrides[activeProfile.id] || '') : '';
  const showReasoningFooter = Boolean(activeProfile && activeProfile.apiStyle !== 'anthropic_messages');
  const activeReasoningLabel =
    REASONING_OPTIONS.find((o) => o.value === activeReasoning)?.shortLabel || activeReasoning || '提供商默认';

  const triggerDiscovery = useCallback(
    (profileIds: string[], force = false) => {
      let kicked = false;
      profileIds.forEach((id) => {
        const cached = discoveryCache.get(id);
        if (!force && cached && cached.status === 'done' && Date.now() - cached.fetchedAt < DISCOVERY_TTL_MS) {
          return;
        }
        kicked = true;
        void fetchProfileModels(id, force).then(() => {
          setDiscoveryVersion((v) => v + 1);
        });
      });
      if (kicked) setDiscoveryVersion((v) => v + 1);
    },
    []
  );

  useEffect(() => {
    if (!open) {
      setManualProfileId(null);
      setManualInput('');
      return;
    }
    const timer = window.setTimeout(() => searchInputRef.current?.focus(), 60);
    if (availableModels.length > 0) {
      triggerDiscovery(availableModels.map((m) => m.id), false);
    }
    return () => window.clearTimeout(timer);
  }, [open, availableModels, triggerDiscovery]);

  const reasoningMenuItems = useMemo<MenuProps['items']>(() => {
    if (!activeProfile) return [];
    return REASONING_OPTIONS.map((opt) => ({
      key: opt.value || '__default__',
      label: (
        <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 16 }}>
          <span>{opt.label}</span>
          {activeReasoning === opt.value && <CheckOutlined style={{ color: c.accent, fontSize: 11 }} />}
        </div>
      ),
      onClick: () => onChangeReasoning(activeProfile.id, opt.value)
    }));
  }, [activeProfile, activeReasoning, c.accent, onChangeReasoning]);

  const q = search.trim().toLowerCase();

  const groupedEntries = useMemo(() => {
    // Depend on discoveryVersion so cache updates re-render choices.
    void discoveryVersion;
    return availableModels
      .map((profile) => {
        const groupLabel = formatGroupLabel(profile, presets);
        const discovered = discoveryCache.get(profile.id);
        const override = (modelOverrides[profile.id] || '').trim();
        const choices: string[] = [];
        const addChoice = (val: string) => {
          if (!choices.includes(val)) choices.push(val);
        };
        addChoice(profile.model || '');
        if (discovered?.models) {
          discovered.models.forEach((m) => {
            if (m && m.trim()) addChoice(m.trim());
          });
        }
        if (override) addChoice(override);
        // Hide empty "提供商默认模型" placeholder only if real models exist and it's not active.
        const activeEff = override || profile.model || '';
        const normalizedChoices = choices.filter((ch) => ch !== '' || choices.length === 1 || activeEff === '');

        const groupMatches = !q || groupLabel.toLowerCase().includes(q);
        const visibleChoices = groupMatches
          ? normalizedChoices
          : normalizedChoices.filter((ch) => (ch || '提供商默认模型').toLowerCase().includes(q));
        const manualMatches = !q || groupMatches || '手动输入模型 id'.includes(q);

        if (!groupMatches && visibleChoices.length === 0) return null;
        return {
          profile,
          groupLabel,
          discovered,
          choices: visibleChoices,
          activeEff,
          manualMatches
        };
      })
      .filter((x): x is NonNullable<typeof x> => Boolean(x));
  }, [availableModels, presets, modelOverrides, q, discoveryVersion]);

  const handleConfirmManual = (profileId: string) => {
    onSelectModel(profileId, manualInput.trim());
    setManualProfileId(null);
    setManualInput('');
    setOpen(false);
  };

  const popoverContent = (
    <div style={{ width: 312, display: 'flex', flexDirection: 'column', margin: '-6px -8px' }}>
      {/* Search Bar */}
      <div style={{ padding: '8px 10px 6px' }}>
        <Input
          ref={searchInputRef}
          size="middle"
          allowClear
          prefix={<SearchOutlined style={{ color: c.textMuted, fontSize: 13 }} />}
          placeholder="搜索模型或提供商"
          value={search}
          onChange={(e) => setSearch(e.target.value)}
          style={{ borderRadius: 8 }}
        />
      </div>

      {/* Grouped Collapsible Profile List */}
      <div style={{ maxHeight: 300, overflowY: 'auto', padding: '0 8px 6px' }}>
        {availableModels.length === 0 ? (
          <div style={{ padding: '10px 8px', display: 'flex', flexDirection: 'column', gap: 6 }}>
            <div
              style={{
                display: 'flex',
                alignItems: 'center',
                justifyContent: 'space-between',
                padding: '7px 10px',
                borderRadius: 8,
                background: c.accentSoft,
                color: c.accentText,
                fontWeight: 600,
                fontSize: 12.5
              }}
            >
              <span>内置引擎 · quesail-builtin-copilot</span>
              <CheckOutlined style={{ color: c.accent, fontSize: 12 }} />
            </div>
            <Typography.Text type="secondary" style={{ fontSize: 11.5, paddingInline: 4 }}>
              暂无已启用的外部模型配置
            </Typography.Text>
          </div>
        ) : groupedEntries.length === 0 ? (
          <div style={{ padding: '18px 10px', textAlign: 'center' }}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              未找到匹配的模型或提供商
            </Typography.Text>
          </div>
        ) : (
          groupedEntries.map(({ profile, groupLabel, discovered, choices, activeEff, manualMatches }, idx) => {
            const isCollapsed = Boolean(collapsedMap[profile.id]) && !q;
            const isLoading = discovered?.status === 'loading';
            const isError = discovered?.status === 'error';
            return (
              <div
                key={profile.id}
                style={{
                  borderTop: idx > 0 ? `1px solid ${c.borderSubtle}` : undefined,
                  paddingTop: idx > 0 ? 6 : 2,
                  marginTop: idx > 0 ? 6 : 0
                }}
              >
                {/* Group Header */}
                <div
                  style={{
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'space-between',
                    gap: 6,
                    padding: '4px 6px',
                    borderRadius: 6,
                    cursor: 'pointer'
                  }}
                  onClick={() => setCollapsedMap((prev) => ({ ...prev, [profile.id]: !prev[profile.id] }))}
                >
                  <div style={{ display: 'flex', alignItems: 'center', gap: 6, minWidth: 0, flex: 1 }}>
                    <span style={{ color: c.textMuted, fontSize: 10, flexShrink: 0 }}>
                      {isCollapsed ? <RightOutlined /> : <DownOutlined />}
                    </span>
                    <AiProviderBadge profile={profile} size={15} />
                    <span
                      style={{
                        fontSize: 12.5,
                        fontWeight: 600,
                        color: c.textPrimary,
                        overflow: 'hidden',
                        textOverflow: 'ellipsis',
                        whiteSpace: 'nowrap'
                      }}
                      title={groupLabel}
                    >
                      {groupLabel}
                    </span>
                  </div>
                  <div
                    style={{ flexShrink: 0, display: 'flex', alignItems: 'center', gap: 4 }}
                    onClick={(e) => e.stopPropagation()}
                  >
                    {isLoading ? (
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                        正在获取
                      </Typography.Text>
                    ) : (
                      <Tooltip title={isError ? `拉取失败：${discovered?.error || ''}（点击重试）` : '重新拉取模型列表'}>
                        <Button
                          type="text"
                          size="small"
                          icon={<ReloadOutlined style={{ fontSize: 11, color: isError ? c.warning : c.textMuted }} />}
                          onClick={() => triggerDiscovery([profile.id], true)}
                          style={{ width: 20, height: 20, minWidth: 20, padding: 0 }}
                        />
                      </Tooltip>
                    )}
                  </div>
                </div>

                {/* Model Rows */}
                {!isCollapsed && (
                  <div style={{ paddingLeft: 18, paddingTop: 2, display: 'flex', flexDirection: 'column', gap: 1 }}>
                    {choices.map((modelVal) => {
                      const label = modelVal || '提供商默认模型';
                      const isActive = activeProfile?.id === profile.id && activeEff === modelVal;
                      return (
                        <button
                          key={modelVal || '__default__'}
                          type="button"
                          onClick={() => {
                            onSelectModel(profile.id, modelVal);
                            setOpen(false);
                          }}
                          style={{
                            width: '100%',
                            border: 'none',
                            display: 'flex',
                            alignItems: 'center',
                            justifyContent: 'space-between',
                            gap: 8,
                            padding: '6px 10px',
                            borderRadius: 8,
                            background: isActive ? c.accentSoft : 'transparent',
                            color: isActive ? c.accentText : c.textPrimary,
                            fontWeight: isActive ? 600 : 400,
                            fontSize: 12.5,
                            textAlign: 'left',
                            cursor: 'pointer',
                            transition: 'background 0.12s ease'
                          }}
                          onMouseEnter={(e) => {
                            if (!isActive) e.currentTarget.style.background = c.bgHover;
                          }}
                          onMouseLeave={(e) => {
                            if (!isActive) e.currentTarget.style.background = 'transparent';
                          }}
                          title={label}
                        >
                          <span
                            style={{
                              overflow: 'hidden',
                              textOverflow: 'ellipsis',
                              whiteSpace: 'nowrap',
                              minWidth: 0
                            }}
                          >
                            {label}
                          </span>
                          {isActive && <CheckOutlined style={{ color: c.accent, fontSize: 12, flexShrink: 0 }} />}
                        </button>
                      );
                    })}

                    {/* Manual Model ID Row / Inline Input */}
                    {manualMatches && (
                      manualProfileId === profile.id ? (
                        <div style={{ display: 'flex', alignItems: 'center', gap: 4, padding: '4px 6px' }}>
                          <Input
                            size="small"
                            autoFocus
                            value={manualInput}
                            placeholder="模型 ID（留空恢复配置）"
                            onChange={(e) => setManualInput(e.target.value)}
                            onKeyDown={(e) => {
                              if (e.key === 'Enter') {
                                e.preventDefault();
                                handleConfirmManual(profile.id);
                              } else if (e.key === 'Escape') {
                                e.preventDefault();
                                setManualProfileId(null);
                              }
                            }}
                            style={{ flex: 1, fontSize: 12 }}
                          />
                          <Button
                            size="small"
                            type="primary"
                            icon={<CheckOutlined style={{ fontSize: 11 }} />}
                            onClick={() => handleConfirmManual(profile.id)}
                            title="确认模型 ID"
                            style={{ width: 24, height: 24, minWidth: 24, padding: 0 }}
                          />
                          <Button
                            size="small"
                            icon={<CloseOutlined style={{ fontSize: 11 }} />}
                            onClick={() => setManualProfileId(null)}
                            title="取消"
                            style={{ width: 24, height: 24, minWidth: 24, padding: 0 }}
                          />
                        </div>
                      ) : (
                        <button
                          type="button"
                          onClick={() => {
                            setManualProfileId(profile.id);
                            setManualInput(modelOverrides[profile.id] ?? profile.model ?? '');
                          }}
                          style={{
                            width: '100%',
                            border: 'none',
                            background: 'transparent',
                            color: c.textPrimary,
                            display: 'flex',
                            alignItems: 'center',
                            gap: 8,
                            padding: '6px 10px',
                            borderRadius: 8,
                            fontSize: 12.5,
                            textAlign: 'left',
                            cursor: 'pointer'
                          }}
                          onMouseEnter={(e) => {
                            e.currentTarget.style.background = c.bgHover;
                          }}
                          onMouseLeave={(e) => {
                            e.currentTarget.style.background = 'transparent';
                          }}
                        >
                          <EditOutlined style={{ color: c.accent, fontSize: 12 }} />
                          <span>手动输入模型 ID</span>
                        </button>
                      )
                    )}
                  </div>
                )}
              </div>
            );
          })
        )}
      </div>

      {/* Footer Bar: Reasoning Effort + Manage Models */}
      {(showReasoningFooter || canConfigure) && (
        <div
          style={{
            borderTop: `1px solid ${c.borderSubtle}`,
            padding: '6px 10px 4px',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            gap: 8
          }}
        >
          {showReasoningFooter ? (
            <Dropdown menu={{ items: reasoningMenuItems }} trigger={['click']} placement="topLeft">
              <Button
                type="text"
                size="small"
                icon={<ControlOutlined style={{ fontSize: 12, color: c.accent }} />}
                style={{ fontSize: 12, color: c.textSecondary, paddingInline: 4 }}
              >
                推理强度 · {activeReasoningLabel}
              </Button>
            </Dropdown>
          ) : (
            <span />
          )}
          {canConfigure && (
            <Button
              type="text"
              size="small"
              icon={<SettingOutlined style={{ fontSize: 12 }} />}
              onClick={() => {
                setOpen(false);
                onManageModels();
              }}
              style={{ fontSize: 12, color: c.textSecondary, paddingInline: 4 }}
            >
              管理模型
            </Button>
          )}
        </div>
      )}
    </div>
  );

  const triggerTooltip = activeProfile
    ? `${activeProfile.name} · ${activeModelText}${activeReasoning ? ` · 推理强度 ${activeReasoning}` : ''}`
    : '内置引擎 (quesail-builtin-copilot)';

  return (
    <Popover
      open={open}
      onOpenChange={(next) => {
        if (!disabled) setOpen(next);
      }}
      trigger="click"
      placement="topRight"
      arrow={false}
      content={popoverContent}
      styles={{ container: { padding: '10px 12px', borderRadius: 12 } }}
    >
      <Tooltip title={open ? undefined : triggerTooltip}>
        <button
          type="button"
          disabled={disabled}
          style={{
            height: 26,
            borderRadius: 13,
            border: `1px solid ${open ? c.accent : c.border}`,
            background: open ? c.bgHover : c.bgSurface,
            color: c.textPrimary,
            padding: '0 8px',
            display: 'inline-flex',
            alignItems: 'center',
            gap: 5,
            maxWidth: 152,
            cursor: disabled ? 'not-allowed' : 'pointer',
            fontSize: 12,
            lineHeight: 1,
            transition: 'background 0.12s ease, border-color 0.12s ease',
            opacity: disabled ? 0.6 : 1
          }}
          onMouseEnter={(e) => {
            if (!disabled && !open) e.currentTarget.style.background = c.bgHover;
          }}
          onMouseLeave={(e) => {
            if (!disabled && !open) e.currentTarget.style.background = c.bgSurface;
          }}
        >
          <AiProviderBadge profile={activeProfile} size={14} />
          <span
            style={{
              maxWidth: 100,
              overflow: 'hidden',
              textOverflow: 'ellipsis',
              whiteSpace: 'nowrap',
              fontSize: 12
            }}
          >
            {activeModelText}
          </span>
          <DownOutlined style={{ fontSize: 9, color: c.textMuted, flexShrink: 0 }} />
        </button>
      </Tooltip>
    </Popover>
  );
};
