import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Alert, Button, Card, Divider, Input, InputNumber, Menu, Popconfirm, Segmented, Select,
  Space, Spin, Switch, Tag, Typography, message
} from 'antd';
import type { MenuProps } from 'antd';
import {
  CodeOutlined, DashboardOutlined, DatabaseOutlined, FolderOutlined, FormatPainterOutlined,
  KeyOutlined, ReloadOutlined, SafetyOutlined, SaveOutlined, SearchOutlined, SettingOutlined,
  TableOutlined, UndoOutlined, UploadOutlined
} from '@ant-design/icons';
import { MyMcpTokensPanel } from './MyMcpTokensPanel';
import { api } from '../../api/client';
import { DEFAULT_PLATFORM_PREFERENCES, useApp } from '../../contexts/AppContext';
import { useI18n, type AppLanguage } from '../../i18n';
import type { QuesailThemeId } from '../../themes/tokens';
import type { PlatformPreferences, UserWorkbenchPreferences } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';
import { SQL_FORMAT_PRESETS } from '../workbench/sqlFormatPresets';

type PrefScope = 'personal' | 'platform';

const GOVERNANCE_GENERAL_KEYS = new Set<string>([
  'prodDefaultReadOnly',
  'piiMaskingEnabled',
  'recordQueryHistory',
  'queryHistoryRetentionDays'
]);

function mergePlatformWithPersonal(
  base: PlatformPreferences,
  personal: UserWorkbenchPreferences
): PlatformPreferences {
  return {
    general: {
      ...base.general,
      ...(personal.general || {}),
      prodDefaultReadOnly: base.general.prodDefaultReadOnly,
      piiMaskingEnabled: base.general.piiMaskingEnabled,
      recordQueryHistory: base.general.recordQueryHistory,
      queryHistoryRetentionDays: base.general.queryHistoryRetentionDays
    },
    editor: { ...base.editor, ...(personal.editor || {}) },
    queryResult: { ...base.queryResult, ...(personal.queryResult || {}) },
    formatting: { ...base.formatting, ...(personal.formatting || {}) },
    objectNavigation: { ...base.objectNavigation, ...(personal.objectNavigation || {}) },
    querySafety: { ...base.querySafety },
    optimizer: { ...base.optimizer, ...(personal.optimizer || {}) },
    ssh: { ...base.ssh, ...(personal.ssh || {}) }
  };
}

function diffSectionOverrides<T extends Record<string, unknown>>(
  draftSec: T,
  baseSec: T,
  excludeKeys?: Set<string>
): Partial<T> | undefined {
  const out: Record<string, unknown> = {};
  let hasAny = false;
  for (const key of Object.keys(draftSec)) {
    if (excludeKeys?.has(key)) continue;
    if (draftSec[key] !== baseSec[key]) {
      out[key] = draftSec[key];
      hasAny = true;
    }
  }
  return hasAny ? (out as Partial<T>) : undefined;
}

function buildUserOverridesFromDraft(
  draft: PlatformPreferences,
  base: PlatformPreferences
): UserWorkbenchPreferences {
  return {
    general: diffSectionOverrides(draft.general, base.general, GOVERNANCE_GENERAL_KEYS),
    editor: diffSectionOverrides(draft.editor, base.editor),
    queryResult: diffSectionOverrides(draft.queryResult, base.queryResult),
    formatting: diffSectionOverrides(draft.formatting, base.formatting),
    objectNavigation: diffSectionOverrides(draft.objectNavigation, base.objectNavigation),
    optimizer: diffSectionOverrides(draft.optimizer, base.optimizer),
    ssh: diffSectionOverrides(draft.ssh, base.ssh)
  };
}

type PrefCategoryKey =
  | 'general'
  | 'editor'
  | 'queryResult'
  | 'formatting'
  | 'objectNavigation'
  | 'querySafety'
  | 'optimizer'
  | 'ssh'
  | 'mcp';

const CATEGORY_ITEMS: Array<{ key: PrefCategoryKey; label: string; icon: React.ReactNode; keywords: string }> = [
  { key: 'general', label: '常规', icon: <SettingOutlined />, keywords: '主题 语言 历史 脱敏 只读 时区' },
  { key: 'editor', label: 'SQL 编辑器', icon: <CodeOutlined />, keywords: '字体 自动补全 缩进 换行 DDL 悬浮' },
  { key: 'queryResult', label: '查询与结果', icon: <TableOutlined />, keywords: '上限 分页 达梦 JSON 布局 复制 导出' },
  { key: 'formatting', label: 'SQL 格式化', icon: <FormatPainterOutlined />, keywords: '关键词 大小写 逗号 缩进 空行' },
  { key: 'objectNavigation', label: '对象导航', icon: <FolderOutlined />, keywords: '系统对象 注释 排序 隐藏前缀 元数据 行高' },
  { key: 'querySafety', label: 'SQL 执行安全', icon: <SafetyOutlined />, keywords: '生产 DML WHERE DDL 拦截 语句数 导出' },
  { key: 'optimizer', label: 'SQL 分析与优化', icon: <DashboardOutlined />, keywords: '优化器 内存 推下 连接 启发式' },
  { key: 'ssh', label: 'SSH', icon: <DatabaseOutlined />, keywords: '终端 光标 心跳 超时 高亮' },
  { key: 'mcp', label: '个人 MCP 令牌', icon: <KeyOutlined />, keywords: 'mcp token cursor claude codex 自助 令牌' }
];

const RowItem: React.FC<{
  label: string;
  desc?: string;
  control: React.ReactNode;
}> = ({ label, desc, control }) => (
  <div
    style={{
      display: 'flex',
      alignItems: 'center',
      justifyContent: 'space-between',
      gap: 16,
      padding: '10px 0',
      borderBottom: '1px solid var(--qs-borderSubtle)'
    }}
  >
    <div style={{ flex: 1, minWidth: 0 }}>
      <div style={{ fontSize: 13, fontWeight: 500, color: 'var(--qs-textPrimary)' }}>{label}</div>
      {desc && (
        <div style={{ fontSize: 12, color: 'var(--qs-textSecondary)', marginTop: 2 }}>{desc}</div>
      )}
    </div>
    <div style={{ flexShrink: 0 }}>{control}</div>
  </div>
);

export const PreferencesPanel: React.FC = () => {
  const {
    preferences,
    platformPreferences,
    setPreferences,
    refreshPreferences,
    hasUserPreferencesOverride,
    saveUserPreferences,
    resetUserPreferences,
    setThemeId,
    themeSpec,
    hasCapability
  } = useApp();
  const { setLang } = useI18n();
  const canManagePlatform = hasCapability('settings:manage');

  const [scope, setScope] = useState<PrefScope>('personal');
  const [activeCat, setActiveCat] = useState<PrefCategoryKey>('general');
  const [searchText, setSearchText] = useState('');
  const [draft, setDraft] = useState<PlatformPreferences>(DEFAULT_PLATFORM_PREFERENCES);
  const [loading, setLoading] = useState(false);
  const [saving, setSaving] = useState(false);
  const importInputRef = useRef<HTMLInputElement | null>(null);

  const isPersonalScope = scope === 'personal';
  const lockGovernanceFields = isPersonalScope;
  const canEditCurrentCategory = isPersonalScope
    ? activeCat !== 'querySafety'
    : canManagePlatform;

  const syncDraftForScope = useCallback(
    (targetScope: PrefScope, plat: PlatformPreferences, personalOverride?: UserWorkbenchPreferences) => {
      if (targetScope === 'platform') {
        setDraft(plat);
      } else if (personalOverride) {
        setDraft(mergePlatformWithPersonal(plat, personalOverride));
      } else {
        setDraft(preferences);
      }
    },
    [preferences]
  );

  const loadPreferences = useCallback(async () => {
    setLoading(true);
    try {
      const [platRes, userRes] = await Promise.all([api.getPreferences(), api.getMyPreferences()]);
      const plat = platRes?.preferences
        ? {
            general: { ...DEFAULT_PLATFORM_PREFERENCES.general, ...(platRes.preferences.general || {}) },
            editor: { ...DEFAULT_PLATFORM_PREFERENCES.editor, ...(platRes.preferences.editor || {}) },
            queryResult: { ...DEFAULT_PLATFORM_PREFERENCES.queryResult, ...(platRes.preferences.queryResult || {}) },
            formatting: { ...DEFAULT_PLATFORM_PREFERENCES.formatting, ...(platRes.preferences.formatting || {}) },
            objectNavigation: {
              ...DEFAULT_PLATFORM_PREFERENCES.objectNavigation,
              ...(platRes.preferences.objectNavigation || {})
            },
            querySafety: { ...DEFAULT_PLATFORM_PREFERENCES.querySafety, ...(platRes.preferences.querySafety || {}) },
            optimizer: { ...DEFAULT_PLATFORM_PREFERENCES.optimizer, ...(platRes.preferences.optimizer || {}) },
            ssh: { ...DEFAULT_PLATFORM_PREFERENCES.ssh, ...(platRes.preferences.ssh || {}) }
          }
        : DEFAULT_PLATFORM_PREFERENCES;
      setPreferences(plat);
      await refreshPreferences();
      syncDraftForScope(scope, plat, userRes?.preferences);
    } catch (err) {
      showErrorModal({ key: 'prefs-load', title: '加载首选项失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [refreshPreferences, scope, setPreferences, syncDraftForScope]);

  useEffect(() => {
    void loadPreferences();
    // Reload only when scope toggles (or on initial mount).
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [scope]);

  const patchSection = <K extends keyof PlatformPreferences>(
    section: K,
    patch: Partial<PlatformPreferences[K]>
  ) => {
    if (isPersonalScope && section === 'querySafety') {
      return;
    }
    setDraft((prev) => ({
      ...prev,
      [section]: {
        ...prev[section],
        ...patch
      }
    }));
  };

  const applyThemeAndLang = (p: PlatformPreferences) => {
    const t = p.general.themeMode;
    if (t === 'light' || t === 'dark' || t === 'light-yellow' || t === 'light-green') {
      setThemeId(t as QuesailThemeId);
    }
    const l = p.general.uiLanguage;
    if (
      l === 'zh_CN' ||
      l === 'zh_TW' ||
      l === 'en_US' ||
      l === 'fr_FR' ||
      l === 'de_DE' ||
      l === 'ja_JP' ||
      l === 'ko_KR' ||
      l === 'es_ES'
    ) {
      setLang(l as AppLanguage);
    }
  };

  const handleSave = async () => {
    setSaving(true);
    try {
      if (isPersonalScope) {
        const overrides = buildUserOverridesFromDraft(draft, platformPreferences);
        const saved = await saveUserPreferences(overrides);
        const effective = mergePlatformWithPersonal(platformPreferences, saved);
        setDraft(effective);
        applyThemeAndLang(effective);
        message.success('个人首选项已保存到当前账号');
      } else {
        const res = await api.savePreferences(draft);
        setDraft(res.preferences);
        setPreferences(res.preferences);
        applyThemeAndLang(res.preferences);
        message.success('平台默认首选项已保存并广播同步到所有在线工作台');
      }
    } catch (err) {
      showErrorModal({
        key: 'prefs-save',
        title: isPersonalScope ? '保存个人首选项失败' : '保存平台首选项失败',
        error: err
      });
    } finally {
      setSaving(false);
    }
  };

  const handleReset = async () => {
    setSaving(true);
    try {
      if (isPersonalScope) {
        await resetUserPreferences();
        setDraft(platformPreferences);
        applyThemeAndLang(platformPreferences);
      } else {
        const res = await api.resetPreferences();
        setDraft(res.preferences);
        setPreferences(res.preferences);
        applyThemeAndLang(res.preferences);
        message.success('已恢复为 Quesail 平台默认首选项');
      }
    } catch (err) {
      showErrorModal({
        key: 'prefs-reset',
        title: isPersonalScope ? '恢复平台默认失败' : '恢复默认首选项失败',
        error: err
      });
    } finally {
      setSaving(false);
    }
  };

  const handleExport = () => {
    const blob = new Blob([JSON.stringify(draft, null, 2)], { type: 'application/json;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `quesail-${isPersonalScope ? 'personal-' : ''}preferences-${Date.now()}.json`;
    a.click();
    URL.revokeObjectURL(url);
    message.success('已导出首选项 JSON 文件');
  };

  const handleImportFile = async (e: React.ChangeEvent<HTMLInputElement>) => {
    const file = e.target.files?.[0];
    e.target.value = '';
    if (!file) return;
    try {
      const text = await file.text();
      const parsed = JSON.parse(text) as Partial<PlatformPreferences>;
      const base = isPersonalScope ? platformPreferences : DEFAULT_PLATFORM_PREFERENCES;
      const merged: PlatformPreferences = {
        general: {
          ...base.general,
          ...(parsed.general || {}),
          ...(isPersonalScope
            ? {
                prodDefaultReadOnly: base.general.prodDefaultReadOnly,
                piiMaskingEnabled: base.general.piiMaskingEnabled,
                recordQueryHistory: base.general.recordQueryHistory,
                queryHistoryRetentionDays: base.general.queryHistoryRetentionDays
              }
            : {})
        },
        editor: { ...base.editor, ...(parsed.editor || {}) },
        queryResult: { ...base.queryResult, ...(parsed.queryResult || {}) },
        formatting: { ...base.formatting, ...(parsed.formatting || {}) },
        objectNavigation: { ...base.objectNavigation, ...(parsed.objectNavigation || {}) },
        querySafety: isPersonalScope ? { ...base.querySafety } : { ...base.querySafety, ...(parsed.querySafety || {}) },
        optimizer: { ...base.optimizer, ...(parsed.optimizer || {}) },
        ssh: { ...base.ssh, ...(parsed.ssh || {}) }
      };
      setDraft(merged);
      message.success('已载入首选项 JSON，请确认后点击「保存首选项」生效');
    } catch (err) {
      showErrorModal({ key: 'prefs-import', title: '导入首选项 JSON 失败', error: err });
    }
  };

  const filteredCategories = useMemo(() => {
    const q = searchText.trim().toLowerCase();
    if (!q) return CATEGORY_ITEMS;
    return CATEGORY_ITEMS.filter(
      (c) => c.label.toLowerCase().includes(q) || c.keywords.toLowerCase().includes(q) || c.key.toLowerCase().includes(q)
    );
  }, [searchText]);

  useEffect(() => {
    if (filteredCategories.length > 0 && !filteredCategories.some((c) => c.key === activeCat)) {
      setActiveCat(filteredCategories[0].key);
    }
  }, [filteredCategories, activeCat]);

  const menuItems: MenuProps['items'] = filteredCategories.map((c) => ({
    key: c.key,
    icon: c.icon,
    label: c.label
  }));

  const currentTitle = CATEGORY_ITEMS.find((c) => c.key === activeCat)?.label || '系统首选项';

  const renderCategoryBody = () => {
    switch (activeCat) {
      case 'general':
        return (
          <>
            <RowItem
              label="默认主题风格"
              desc="保存后同步切换当前界面主题，对齐桌面端 4 套内置主题"
              control={
                <Select
                  style={{ width: 180 }}
                  value={draft.general.themeMode}
                  onChange={(v) => patchSection('general', { themeMode: v })}
                  options={[
                    { value: 'light', label: '浅色 (Light)' },
                    { value: 'dark', label: '深色 (Dark)' },
                    { value: 'light-yellow', label: '暖米黄 (Light Yellow)' },
                    { value: 'light-green', label: '护眼绿 (Light Green)' }
                  ]}
                />
              }
            />
            <RowItem
              label="默认界面语言"
              desc="对齐桌面端 8 国语言切换"
              control={
                <Select
                  style={{ width: 180 }}
                  value={draft.general.uiLanguage}
                  onChange={(v) => patchSection('general', { uiLanguage: v })}
                  options={[
                    { value: 'zh_CN', label: '简体中文 (zh_CN)' },
                    { value: 'zh_TW', label: '繁體中文 (zh_TW)' },
                    { value: 'en_US', label: 'English (en_US)' },
                    { value: 'ja_JP', label: '日本語 (ja_JP)' },
                    { value: 'ko_KR', label: '한국어 (ko_KR)' },
                    { value: 'fr_FR', label: 'Français (fr_FR)' },
                    { value: 'de_DE', label: 'Deutsch (de_DE)' },
                    { value: 'es_ES', label: 'Español (es_ES)' }
                  ]}
                />
              }
            />
            <RowItem
              label="启动时恢复工作区标签页"
              desc="重新打开工作台时恢复上次编辑的查询草稿与结果布局"
              control={
                <Switch
                  checked={draft.general.restoreWorkspace}
                  onChange={(v) => patchSection('general', { restoreWorkspace: v })}
                />
              }
            />
            <RowItem
              label="生产环境默认只读（平台管控策略）"
              desc="新建或导入 Prod 环境资产时默认开启只读保护，写入需走工单审批"
              control={
                <Switch
                  disabled={lockGovernanceFields}
                  checked={draft.general.prodDefaultReadOnly}
                  onChange={(v) => patchSection('general', { prodDefaultReadOnly: v })}
                />
              }
            />
            <RowItem
              label="启用结果集动态脱敏（平台管控策略）"
              desc="对非特权角色按角色脱敏规则对手机号、身份证、邮箱等字段动态脱敏"
              control={
                <Switch
                  disabled={lockGovernanceFields}
                  checked={draft.general.piiMaskingEnabled}
                  onChange={(v) => patchSection('general', { piiMaskingEnabled: v })}
                />
              }
            />
            <RowItem
              label="记录 SQL 执行历史（平台审计策略）"
              desc="保存工作台执行记录以便审计与快速回溯"
              control={
                <Switch
                  disabled={lockGovernanceFields}
                  checked={draft.general.recordQueryHistory}
                  onChange={(v) => patchSection('general', { recordQueryHistory: v })}
                />
              }
            />
            <RowItem
              label="SQL 历史保留天数（平台审计策略）"
              desc="超过保留周期的查询历史将在清理任务中归档"
              control={
                <InputNumber
                  disabled={lockGovernanceFields}
                  min={1}
                  max={3650}
                  value={draft.general.queryHistoryRetentionDays}
                  onChange={(v) => patchSection('general', { queryHistoryRetentionDays: Number(v || 90) })}
                />
              }
            />
            <RowItem
              label="关闭未保存查询前确认"
              control={
                <Switch
                  checked={draft.general.confirmCloseUnsavedQueryTab}
                  onChange={(v) => patchSection('general', { confirmCloseUnsavedQueryTab: v })}
                />
              }
            />
            <RowItem
              label="显示环境安全高亮横幅"
              desc="在工作台与 SSH 终端强化展示开发 / 测试 / 生产环境标识与水印"
              control={
                <Switch
                  checked={draft.general.prominentConnectionColorBanner}
                  onChange={(v) => patchSection('general', { prominentConnectionColorBanner: v })}
                />
              }
            />
          </>
        );
      case 'editor':
        return (
          <>
            <RowItem
              label="编辑器字号 (px)"
              control={
                <InputNumber
                  min={10}
                  max={28}
                  value={draft.editor.editorFontSize}
                  onChange={(v) => patchSection('editor', { editorFontSize: Number(v || 13) })}
                />
              }
            />
            <RowItem
              label="缩进宽度 (Spaces)"
              control={
                <InputNumber
                  min={1}
                  max={8}
                  value={draft.editor.editorIndentWidth}
                  onChange={(v) => patchSection('editor', { editorIndentWidth: Number(v || 2) })}
                />
              }
            />
            <RowItem
              label="自动换行 (Word Wrap)"
              control={
                <Switch
                  checked={draft.editor.editorWordWrap}
                  onChange={(v) => patchSection('editor', { editorWordWrap: v })}
                />
              }
            />
            <RowItem
              label="显示缩进辅助线"
              control={
                <Switch
                  checked={draft.editor.showIndentGuides}
                  onChange={(v) => patchSection('editor', { showIndentGuides: v })}
                />
              }
            />
            <RowItem
              label="启用 C++ SQL 智能补全与诊断"
              desc="通过 WebSocket LSP 与后端 C++ Worker 联动提供表名、列名、关键字补全"
              control={
                <Switch
                  checked={draft.editor.editorCompletion}
                  onChange={(v) => patchSection('editor', { editorCompletion: v })}
                />
              }
            />
            <RowItem
              label="输入时自动触发补全弹窗"
              control={
                <Switch
                  checked={draft.editor.autoTriggerAutocomplete}
                  onChange={(v) => patchSection('editor', { autoTriggerAutocomplete: v })}
                />
              }
            />
            <RowItem
              label="按 Enter 键采纳补全建议"
              control={
                <Switch
                  checked={draft.editor.completionAcceptOnEnter}
                  onChange={(v) => patchSection('editor', { completionAcceptOnEnter: v })}
                />
              }
            />
            <RowItem
              label="触发补全最小前缀字符数"
              control={
                <InputNumber
                  min={1}
                  max={6}
                  value={draft.editor.completionMinPrefix}
                  onChange={(v) => patchSection('editor', { completionMinPrefix: Number(v || 1) })}
                />
              }
            />
            <RowItem
              label="补全防抖延迟 (ms)"
              control={
                <InputNumber
                  min={0}
                  max={2000}
                  step={50}
                  value={draft.editor.completionTriggerDelayMs}
                  onChange={(v) => patchSection('editor', { completionTriggerDelayMs: Number(v || 150) })}
                />
              }
            />
            <RowItem
              label="悬浮查看对象 DDL / 符号定义"
              control={
                <Switch
                  checked={draft.editor.hoverDdlPreview}
                  onChange={(v) => patchSection('editor', { hoverDdlPreview: v })}
                />
              }
            />
          </>
        );
      case 'queryResult':
        return (
          <>
            <RowItem
              label="默认查询缓存上限行数"
              desc="新建 SQL 查询标签页时的默认 MaxRows 上限（防止超大结果集拖垮浏览器）"
              control={
                <Select
                  style={{ width: 140 }}
                  value={draft.queryResult.queryRowLimit}
                  onChange={(v) => patchSection('queryResult', { queryRowLimit: Number(v) })}
                  options={[
                    { value: 200, label: '200 行' },
                    { value: 500, label: '500 行' },
                    { value: 1000, label: '1000 行' },
                    { value: 2000, label: '2000 行' },
                    { value: 5000, label: '5000 行' }
                  ]}
                />
              }
            />
            <RowItem
              label="表数据浏览默认每页行数"
              control={
                <Select
                  style={{ width: 140 }}
                  value={draft.queryResult.defaultTablePageSize}
                  onChange={(v) => patchSection('queryResult', { defaultTablePageSize: Number(v) })}
                  options={[
                    { value: 50, label: '50 行' },
                    { value: 100, label: '100 行' },
                    { value: 200, label: '200 行' },
                    { value: 500, label: '500 行' }
                  ]}
                />
              }
            />
            <RowItem
              label="查询结果默认分栏布局"
              control={
                <Select
                  style={{ width: 160 }}
                  value={draft.queryResult.querySplitLayout}
                  onChange={(v) => patchSection('queryResult', { querySplitLayout: v })}
                  options={[
                    { value: 'vertical', label: '结果在下方' },
                    { value: 'horizontal', label: '结果在右侧' }
                  ]}
                />
              }
            />
            <RowItem
              label="JSON 单元格默认美化缩进"
              control={
                <Switch
                  checked={draft.queryResult.prettyPrintJsonByDefault}
                  onChange={(v) => patchSection('queryResult', { prettyPrintJsonByDefault: v })}
                />
              }
            />
            <RowItem
              label="在表头显示字段类型"
              control={
                <Switch
                  checked={draft.queryResult.showColumnTypeInGridHeader}
                  onChange={(v) => patchSection('queryResult', { showColumnTypeInGridHeader: v })}
                />
              }
            />
            <RowItem
              label="显示结果行号列"
              control={
                <Switch
                  checked={draft.queryResult.showResultRowNumbers}
                  onChange={(v) => patchSection('queryResult', { showResultRowNumbers: v })}
                />
              }
            />
            <RowItem
              label="默认复制格式"
              control={
                <Select
                  style={{ width: 140 }}
                  value={draft.queryResult.defaultCopyFormat}
                  onChange={(v) => patchSection('queryResult', { defaultCopyFormat: v })}
                  options={[
                    { value: 'tsv', label: 'TSV (制表符)' },
                    { value: 'csv', label: 'CSV' },
                    { value: 'json', label: 'JSON' }
                  ]}
                />
              }
            />
            <RowItem
              label="达梦 DM8 VARCHAR 长度单位策略"
              desc="对应桌面端 damengVarcharUnit 配置"
              control={
                <Select
                  style={{ width: 140 }}
                  value={draft.queryResult.damengVarcharUnit}
                  onChange={(v) => patchSection('queryResult', { damengVarcharUnit: v })}
                  options={[
                    { value: 'auto', label: '自动保持' },
                    { value: 'CHAR', label: 'CHAR' },
                    { value: 'BYTE', label: 'BYTE' }
                  ]}
                />
              }
            />
          </>
        );
      case 'formatting':
        return (
          <>
            <RowItem
              label="格式化风格预设"
              control={
                <Select style={{ width: 180 }} value={draft.formatting.preset} onChange={(v) => patchSection('formatting', { preset: v })} options={[...SQL_FORMAT_PRESETS]} />
              }
            />
            <RowItem
              label="SQL 关键字大小写"
              control={
                <Select
                  style={{ width: 160 }}
                  value={draft.formatting.keywordCase}
                  onChange={(v) => patchSection('formatting', { keywordCase: v })}
                  options={[
                    { value: 'Upper', label: '全部大写' },
                    { value: 'Lower', label: '全部小写' },
                    { value: 'Preserve', label: '保留原样' }
                  ]}
                />
              }
            />
            <RowItem
              label="缩进空格数"
              control={
                <InputNumber
                  min={1}
                  max={8}
                  value={draft.formatting.indentWidth}
                  onChange={(v) => patchSection('formatting', { indentWidth: Number(v || 2) })}
                />
              }
            />
            <RowItem
              label="逗号放置风格"
              control={
                <Select
                  style={{ width: 160 }}
                  value={draft.formatting.commaStyle}
                  onChange={(v) => patchSection('formatting', { commaStyle: v })}
                  options={[
                    { value: 'Trailing', label: '行尾逗号 (Trailing)' },
                    { value: 'Leading', label: '行首逗号 (Leading)' }
                  ]}
                />
              }
            />
            <RowItem
              label="多条语句之间保留空行数"
              control={
                <InputNumber
                  min={0}
                  max={3}
                  value={draft.formatting.blankLinesBetweenStatements}
                  onChange={(v) => patchSection('formatting', { blankLinesBetweenStatements: Number(v ?? 1) })}
                />
              }
            />
            <RowItem label="过程体内保留空行上限" control={<InputNumber min={0} max={3} value={draft.formatting.routineMaxEmptyLines ?? 0} onChange={(v) => patchSection('formatting', { routineMaxEmptyLines: Number(v ?? 0) })} />} />
            <RowItem label="保存 SQL 时自动格式化" control={<Switch checked={Boolean(draft.formatting.formatOnSave)} onChange={(v) => patchSection('formatting', { formatOnSave: v })} />} />
          </>
        );
      case 'objectNavigation':
        return (
          <>
            <RowItem
              label="连接展开时自动加载补全元数据"
              control={
                <Switch
                  checked={draft.objectNavigation.autoMetadata}
                  onChange={(v) => patchSection('objectNavigation', { autoMetadata: v })}
                />
              }
            />
            <RowItem
              label="显示系统内部 Schema / 数据库"
              desc="关闭后将自动隐藏 CTISYS、SYS、SYSAUDITOR、SYSSSO、information_schema、pg_catalog 等系统目录"
              control={
                <Switch
                  checked={draft.objectNavigation.showSystemObjects}
                  onChange={(v) => patchSection('objectNavigation', { showSystemObjects: v })}
                />
              }
            />
            <RowItem
              label="显示对象树节点数量"
              desc="在表、视图、函数、列等目录节点旁展示已加载对象数量"
              control={
                <Switch
                  checked={draft.objectNavigation.showCounts}
                  onChange={(v) => patchSection('objectNavigation', { showCounts: v })}
                />
              }
            />
            <RowItem
              label="展开库 / Schema 时预加载对象数量"
              desc="自动后台统计下级「表 / 视图 / 函数」等目录数量（可能略微增加首次展开请求）"
              control={
                <Switch
                  checked={draft.objectNavigation.prefetchCounts}
                  disabled={!draft.objectNavigation.showCounts}
                  onChange={(v) => patchSection('objectNavigation', { prefetchCounts: v })}
                />
              }
            />
            <RowItem
              label="显示表估算行数"
              desc="当数据源返回表属性时在表节点旁展示估算行数（如 ~1.2K 行）"
              control={
                <Switch
                  checked={draft.objectNavigation.showTableRowCounts}
                  disabled={!draft.objectNavigation.showCounts}
                  onChange={(v) => patchSection('objectNavigation', { showTableRowCounts: v })}
                />
              }
            />
            <RowItem
              label="在对象树展示字段列表"
              control={
                <Switch
                  checked={draft.objectNavigation.showColumns}
                  onChange={(v) => patchSection('objectNavigation', { showColumns: v })}
                />
              }
            />
            <RowItem
              label="在对象树节点右侧展示注释"
              desc="实时控制左侧对象导航树是否渲染表/对象注释"
              control={
                <Switch
                  checked={draft.objectNavigation.showComments}
                  onChange={(v) => patchSection('objectNavigation', { showComments: v })}
                />
              }
            />
            <RowItem
              label="按字母顺序排序对象节点"
              control={
                <Switch
                  checked={draft.objectNavigation.sortObjectsAlphabetically}
                  onChange={(v) => patchSection('objectNavigation', { sortObjectsAlphabetically: v })}
                />
              }
            />
            <RowItem
              label="排序时忽略大小写"
              control={
                <Switch
                  checked={draft.objectNavigation.sortCaseInsensitive}
                  onChange={(v) => patchSection('objectNavigation', { sortCaseInsensitive: v })}
                />
              }
            />
            <RowItem
              label="目录单次最大加载对象数"
              control={
                <InputNumber
                  min={50}
                  max={20000}
                  step={100}
                  value={draft.objectNavigation.catalogObjectLimit}
                  onChange={(v) => patchSection('objectNavigation', { catalogObjectLimit: Number(v || 1000) })}
                />
              }
            />
            <RowItem
              label="隐藏指定前缀的数据表"
              desc="多个前缀用逗号分隔（例如 tmp_, bak_），隐藏后将不展示在对象树中"
              control={
                <Input
                  style={{ width: 220 }}
                  placeholder="例如 tmp_, bak_"
                  value={draft.objectNavigation.hiddenTablePrefixes}
                  onChange={(e) => patchSection('objectNavigation', { hiddenTablePrefixes: e.target.value })}
                />
              }
            />
          </>
        );
      case 'querySafety':
        return (
          <>
            {lockGovernanceFields && (
              <Alert
                type="info"
                showIcon
                style={{ marginBottom: 10 }}
                message="以下 SQL 执行安全围栏属于平台统一安全管控策略，仅可查看（如需全局调整请由管理员在「平台默认与安全策略」视图修改）"
              />
            )}
            <RowItem
              label="生产环境执行 DML 时强提醒"
              control={
                <Switch
                  disabled={lockGovernanceFields}
                  checked={draft.querySafety.promptOnProductionDml}
                  onChange={(v) => patchSection('querySafety', { promptOnProductionDml: v })}
                />
              }
            />
            <RowItem
              label="DDL 语句默认安全防护"
              control={
                <Select
                  disabled={lockGovernanceFields}
                  style={{ width: 160 }}
                  value={draft.querySafety.ddlGuard}
                  onChange={(v) => patchSection('querySafety', { ddlGuard: v })}
                  options={[
                    { value: 'allow', label: '允许执行' },
                    { value: 'confirm', label: '执行前确认' },
                    { value: 'block', label: '禁止直接执行' }
                  ]}
                />
              }
            />
            <RowItem
              label="强制 UPDATE / DELETE 包含 WHERE 条件"
              control={
                <Switch
                  disabled={lockGovernanceFields}
                  checked={draft.querySafety.requireWhereOnUpdateDelete}
                  onChange={(v) => patchSection('querySafety', { requireWhereOnUpdateDelete: v })}
                />
              }
            />
            <RowItem
              label="直接修改允许最大影响行数"
              control={
                <InputNumber
                  disabled={lockGovernanceFields}
                  min={1}
                  max={100000}
                  value={draft.querySafety.maxDirectAffectRows}
                  onChange={(v) => patchSection('querySafety', { maxDirectAffectRows: Number(v || 500) })}
                />
              }
            />
            <RowItem
              label="单次查询窗口最大语句数"
              control={
                <InputNumber
                  disabled={lockGovernanceFields}
                  min={1}
                  max={500}
                  value={draft.querySafety.queryStatementLimit}
                  onChange={(v) => patchSection('querySafety', { queryStatementLimit: Number(v || 20) })}
                />
              }
            />
            <RowItem
              label="禁用查询结果数据导出"
              control={
                <Switch
                  disabled={lockGovernanceFields}
                  checked={draft.querySafety.disableResultDataExport}
                  onChange={(v) => patchSection('querySafety', { disableResultDataExport: v })}
                />
              }
            />
          </>
        );
      case 'optimizer':
        return (
          <>
            <RowItem
              label="默认估算表行数 (Assumed Rows)"
              control={
                <InputNumber
                  min={100}
                  max={100000000}
                  step={1000}
                  value={draft.optimizer.assumedRows}
                  onChange={(v) => patchSection('optimizer', { assumedRows: Number(v || 10000) })}
                />
              }
            />
            <RowItem
              label="优化器代价预算内存 (MiB)"
              control={
                <InputNumber
                  min={8}
                  max={8192}
                  value={draft.optimizer.memoryMiB}
                  onChange={(v) => patchSection('optimizer', { memoryMiB: Number(v || 64) })}
                />
              }
            />
            <RowItem
              label="分析超时上限 (ms)"
              control={
                <InputNumber
                  min={50}
                  max={60000}
                  step={100}
                  value={draft.optimizer.timeMs}
                  onChange={(v) => patchSection('optimizer', { timeMs: Number(v || 2000) })}
                />
              }
            />
            <RowItem
              label="启用谓词下推 (Filter Pushdown)"
              control={
                <Switch
                  checked={draft.optimizer.filterPushdown}
                  onChange={(v) => patchSection('optimizer', { filterPushdown: v })}
                />
              }
            />
            <RowItem
              label="启用连接交换律重排 (Join Commute)"
              control={
                <Switch
                  checked={draft.optimizer.joinCommute}
                  onChange={(v) => patchSection('optimizer', { joinCommute: v })}
                />
              }
            />
            <RowItem
              label="启用连接结合律重排 (Join Associate)"
              control={
                <Switch
                  checked={draft.optimizer.joinAssociate}
                  onChange={(v) => patchSection('optimizer', { joinAssociate: v })}
                />
              }
            />
            <RowItem
              label="启用 HEP 启发式重写规则"
              control={
                <Switch
                  checked={draft.optimizer.hep}
                  onChange={(v) => patchSection('optimizer', { hep: v })}
                />
              }
            />
          </>
        );
      case 'ssh':
        return (
          <>
            <RowItem
              label="终端光标样式"
              control={
                <Select
                  style={{ width: 160 }}
                  value={draft.ssh.cursorStyle}
                  onChange={(v) => patchSection('ssh', { cursorStyle: v })}
                  options={[
                    { value: 'remote', label: '跟随远端' },
                    { value: 'block', label: '方块 (Block)' },
                    { value: 'bar', label: '竖线 (Bar)' },
                    { value: 'underline', label: '下划线 (Underline)' }
                  ]}
                />
              }
            />
            <RowItem
              label="光标闪烁"
              control={
                <Switch
                  checked={draft.ssh.cursorBlink}
                  onChange={(v) => patchSection('ssh', { cursorBlink: v })}
                />
              }
            />
            <RowItem
              label="KeepAlive 心跳间隔 (秒)"
              control={
                <InputNumber
                  min={5}
                  max={600}
                  value={draft.ssh.keepaliveIntervalSec}
                  onChange={(v) => patchSection('ssh', { keepaliveIntervalSec: Number(v || 30) })}
                />
              }
            />
            <RowItem
              label="连接握手超时 (秒)"
              control={
                <InputNumber
                  min={2}
                  max={120}
                  value={draft.ssh.connectTimeoutSec}
                  onChange={(v) => patchSection('ssh', { connectTimeoutSec: Number(v || 10) })}
                />
              }
            />
            <RowItem
              label="默认语义高亮预设"
              control={
                <Select
                  style={{ width: 160 }}
                  value={draft.ssh.defaultHighlightPreset}
                  onChange={(v) => patchSection('ssh', { defaultHighlightPreset: v })}
                  options={[
                    { value: 'ops', label: '运维日志高亮' },
                    { value: 'db', label: '数据库命令高亮' },
                    { value: 'minimal', label: '极简告警高亮' },
                    { value: 'off', label: '关闭高亮' }
                  ]}
                />
              }
            />
          </>
        );
      case 'mcp':
        return <MyMcpTokensPanel />;
    }
  };

  return (
    <Card
      size="small"
      title={
        <Space wrap size={8}>
          <SettingOutlined style={{ color: themeSpec.colors.accentText }} />
          <span>Quesail 首选项 (桌面端同源配置)</span>
          {isPersonalScope ? (
            <Tag color={hasUserPreferencesOverride ? 'blue' : 'default'}>
              {hasUserPreferencesOverride ? '个人配置（含自定义覆盖）' : '个人配置（跟随平台默认）'}
            </Tag>
          ) : (
            <Tag color="orange">平台默认与安全策略（全局生效）</Tag>
          )}
        </Space>
      }
      extra={
        <Space wrap size={6}>
          {canManagePlatform && (
            <Segmented
              size="small"
              value={scope}
              onChange={(v) => setScope(v as PrefScope)}
              options={[
                { label: '个人首选项', value: 'personal' },
                { label: '平台默认与安全策略', value: 'platform' }
              ]}
            />
          )}
          <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void loadPreferences()}>
            刷新
          </Button>
          <Button size="small" onClick={handleExport}>
            导出 JSON
          </Button>
          <Button size="small" icon={<UploadOutlined />} onClick={() => importInputRef.current?.click()}>
            导入配置 JSON
          </Button>
          <Popconfirm
            title={
              isPersonalScope
                ? '确认清除个人覆盖配置并恢复跟随平台默认？'
                : '确认将所有平台默认首选项恢复为 Quesail 出厂默认值？'
            }
            okText="确认恢复"
            cancelText="取消"
            onConfirm={() => void handleReset()}
          >
            <Button size="small" icon={<UndoOutlined />} loading={saving}>
              {isPersonalScope ? '恢复平台默认' : '恢复出厂默认'}
            </Button>
          </Popconfirm>
          <Button
            size="small"
            type="primary"
            icon={<SaveOutlined />}
            loading={saving}
            disabled={!canEditCurrentCategory}
            onClick={() => void handleSave()}
          >
            {isPersonalScope ? '保存个人首选项' : '保存平台默认'}
          </Button>
        </Space>
      }
    >
      <input
        ref={importInputRef}
        type="file"
        accept=".json"
        style={{ display: 'none' }}
        onChange={(e) => void handleImportFile(e)}
      />

      {!isPersonalScope && (
        <Alert
          type="warning"
          showIcon
          style={{ marginBottom: 12 }}
          message="当前处于管理员全局模式：保存将更新全平台默认首选项、审计及 SQL 安全管控策略，并同步到所有未单独覆盖该项的在线工作台。"
        />
      )}

      <div
        style={{
          display: 'flex',
          minHeight: 500,
          border: '1px solid var(--qs-borderSubtle)',
          borderRadius: 6,
          overflow: 'hidden',
          background: 'var(--qs-bgSurface)'
        }}
      >
        <div
          style={{
            width: 196,
            flexShrink: 0,
            borderRight: '1px solid var(--qs-borderSubtle)',
            background: 'var(--qs-bgCanvas)',
            padding: 8
          }}
        >
          <Input
            size="small"
            allowClear
            prefix={<SearchOutlined />}
            placeholder="搜索设置分类"
            value={searchText}
            onChange={(e) => setSearchText(e.target.value)}
            style={{ marginBottom: 8 }}
          />
          <Menu
            mode="inline"
            selectedKeys={[activeCat]}
            items={menuItems}
            onClick={(info) => setActiveCat(info.key as PrefCategoryKey)}
            style={{ borderInlineEnd: 'none', background: 'transparent' }}
          />
        </div>

        <div style={{ flex: 1, minWidth: 0, padding: '14px 18px', overflowY: 'auto' }}>
          <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between' }}>
            <Typography.Title level={5} style={{ margin: 0 }}>
              {currentTitle}
            </Typography.Title>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              同步包含于桌面端配置包 (/api/v1/sync/desktop-bundle)
            </Typography.Text>
          </div>
          <Divider style={{ margin: '10px 0 6px' }} />
          {loading ? (
            <div style={{ padding: 48, textAlign: 'center' }}>
              <Spin />
            </div>
          ) : (
            <div>{renderCategoryBody()}</div>
          )}
        </div>
      </div>
    </Card>
  );
};
