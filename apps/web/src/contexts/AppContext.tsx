import React, { createContext, useContext, useEffect, useState, useCallback, useMemo, useRef } from 'react';
import { message } from 'antd';
import {
  api,
  getAccessToken,
  setAccessToken
} from '../api/client';
import { realtimeEvents, type RealtimeStatus } from '../api/realtime';
import { sqlLspClient } from '../api/sqlLspClient';
import type {
  AssetItem,
  AuthUser,
  EnvPolicyItem,
  HealthResponse,
  PlatformPreferences,
  ProjectItem
} from '../types/api';
import {
  QUESAIL_THEMES,
  applyThemeCssVariables,
  type QuesailThemeId,
  type QuesailThemeSpec
} from '../themes/tokens';

const THEME_STORAGE_KEY = 'quesail_web_theme';

export const DEFAULT_PLATFORM_PREFERENCES: PlatformPreferences = {
  general: {
    themeMode: 'light',
    uiLanguage: 'zh_CN',
    restoreWorkspace: true,
    prodDefaultReadOnly: true,
    piiMaskingEnabled: true,
    recordQueryHistory: true,
    queryHistoryRetentionDays: 90,
    displayTimezone: 'System',
    confirmCloseUnsavedQueryTab: true,
    prominentConnectionColorBanner: true
  },
  editor: {
    editorFontFamily: '',
    editorFontSize: 13,
    editorIndentWidth: 2,
    editorWordWrap: false,
    showIndentGuides: true,
    editorCompletion: true,
    autoTriggerAutocomplete: true,
    completionAcceptOnEnter: true,
    completionMinPrefix: 1,
    completionTriggerDelayMs: 150,
    uppercaseKeywordsOnSpace: false,
    completionQualifyWithAlias: false,
    formatSqlOnSave: false,
    hoverDdlPreview: true,
    sqlLineCommentInsertSpace: true
  },
  queryResult: {
    queryRowLimit: 1000,
    defaultTablePageSize: 100,
    querySplitLayout: 'vertical',
    multiResultLayout: 'tabs',
    prettyPrintJsonByDefault: true,
    showGridColumnComments: true,
    showColumnTypeInGridHeader: false,
    showResultRowNumbers: true,
    defaultCopyFormat: 'tsv',
    displayBinaryAsHex: false,
    damengVarcharUnit: 'auto',
    useMonospaceGridFont: false,
    compactDataGridHeader: false,
    lastExportFormat: 'csv'
  },
  formatting: {
    preset: 'Readable',
    keywordCase: 'Upper',
    indentWidth: 2,
    useTabs: false,
    commaStyle: 'Trailing',
    blankLinesBetweenStatements: 1
  },
  objectNavigation: {
    autoMetadata: true,
    showSystemObjects: true,
    showColumns: true,
    showCounts: true,
    showComments: false,
    showTableRowCounts: true,
    sortObjectsAlphabetically: true,
    sortCaseInsensitive: true,
    autoRefreshOnExpand: false,
    catalogObjectLimit: 1000,
    hiddenTablePrefixes: '',
    navigatorRowHeightPx: 24,
    navigatorFontSizePt: 13
  },
  querySafety: {
    promptOnProductionDml: true,
    ddlGuard: 'confirm',
    requireWhereOnUpdateDelete: true,
    maxDirectAffectRows: 500,
    queryStatementLimit: 20,
    sqlFileStatementLimit: 2000,
    disableResultDataExport: false
  },
  optimizer: {
    assumedRows: 10000,
    memoryMiB: 64,
    timeMs: 2000,
    filterPushdown: true,
    joinCommute: true,
    joinAssociate: true,
    hep: true
  },
  ssh: {
    cursorStyle: 'block',
    cursorBlink: true,
    keepaliveIntervalSec: 30,
    connectTimeoutSec: 10,
    defaultHighlightPreset: 'ops'
  }
};

interface AppContextValue {
  user: AuthUser | null;
  setUser: (u: AuthUser | null) => void;
  authChecked: boolean;
  health: HealthResponse | null;
  themeId: QuesailThemeId;
  themeSpec: QuesailThemeSpec;
  setThemeId: (id: QuesailThemeId) => void;
  assets: AssetItem[];
  refreshAssets: () => Promise<void>;
  projects: ProjectItem[];
  refreshProjects: () => Promise<void>;
  activeAssetId: string | null;
  setActiveAssetId: (id: string | null) => void;
  activeAsset: AssetItem | null;
  envPolicies: EnvPolicyItem[];
  refreshEnvPolicies: () => Promise<void>;
  preferences: PlatformPreferences;
  setPreferences: (prefs: PlatformPreferences) => void;
  refreshPreferences: () => Promise<void>;
  pendingApprovalCount: number;
  refreshPendingApprovalCount: () => Promise<void>;
  pendingAccessRequestCount: number;
  refreshPendingAccessRequestCount: () => Promise<void>;
  realtimeStatus: RealtimeStatus;
  importModalOpen: boolean;
  setImportModalOpen: (open: boolean) => void;
  accessRequestModalOpen: boolean;
  setAccessRequestModalOpen: (open: boolean) => void;
  changePasswordModalOpen: boolean;
  setChangePasswordModalOpen: (open: boolean) => void;
  triggerNewQuery: () => void;
  hasCapability: (cap: string) => boolean;
  logout: () => void;
}

const AppContext = createContext<AppContextValue | null>(null);

export const AppProvider: React.FC<{ children: React.ReactNode }> = ({ children }) => {
  const [user, setUser] = useState<AuthUser | null>(null);
  const userRef = useRef<AuthUser | null>(null);
  userRef.current = user;
  const [authChecked, setAuthChecked] = useState(false);
  const [health, setHealth] = useState<HealthResponse | null>(null);
  const [assets, setAssets] = useState<AssetItem[]>([]);
  const [projects, setProjects] = useState<ProjectItem[]>([]);
  const [activeAssetId, setActiveAssetId] = useState<string | null>(null);
  const [envPolicies, setEnvPolicies] = useState<EnvPolicyItem[]>([]);
  const [preferences, setPreferences] = useState<PlatformPreferences>(DEFAULT_PLATFORM_PREFERENCES);
  const [pendingApprovalCount, setPendingApprovalCount] = useState(0);
  const [pendingAccessRequestCount, setPendingAccessRequestCount] = useState(0);
  const [realtimeStatus, setRealtimeStatus] = useState<RealtimeStatus>('idle');
  const [importModalOpen, setImportModalOpen] = useState(false);
  const [accessRequestModalOpen, setAccessRequestModalOpen] = useState(false);
  const [changePasswordModalOpen, setChangePasswordModalOpen] = useState(false);

  const [themeId, setThemeIdState] = useState<QuesailThemeId>(() => {
    const saved = localStorage.getItem(THEME_STORAGE_KEY) as QuesailThemeId | null;
    return saved && saved in QUESAIL_THEMES ? saved : 'light';
  });

  const themeSpec = QUESAIL_THEMES[themeId];

  useEffect(() => {
    applyThemeCssVariables(themeSpec);
  }, [themeSpec]);

  const setThemeId = useCallback((next: QuesailThemeId) => {
    localStorage.setItem(THEME_STORAGE_KEY, next);
    setThemeIdState(next);
  }, []);

  const refreshAssets = useCallback(async () => {
    try {
      const res = await api.listAssets();
      const items = Array.isArray(res?.items) ? res.items : [];
      setAssets(items);
      setActiveAssetId((prev) => {
        if (prev && items.some((a) => a.id === prev)) return prev;
        return items[0]?.id ?? null;
      });
    } catch {
      // handled gracefully
    }
  }, []);

  const refreshProjects = useCallback(async () => {
    try {
      const res = await api.listProjects();
      setProjects(Array.isArray(res?.items) ? res.items : []);
    } catch {
      // ignore
    }
  }, []);

  const refreshEnvPolicies = useCallback(async () => {
    try {
      const res = await api.listEnvPolicies();
      setEnvPolicies(Array.isArray(res?.items) ? res.items : []);
    } catch {
      // ignore
    }
  }, []);

  const refreshPreferences = useCallback(async () => {
    if (!getAccessToken() || userRef.current?.mustResetPw) {
      return;
    }
    try {
      const res = await api.getPreferences();
      if (res?.preferences) {
        setPreferences(res.preferences);
      }
    } catch {
      // keep fallback defaults
    }
  }, []);

  const refreshPendingApprovalCount = useCallback(async () => {
    if (!getAccessToken() || userRef.current?.mustResetPw) {
      setPendingApprovalCount(0);
      return;
    }
    try {
      const res = await api.getPendingApprovalCount();
      setPendingApprovalCount(Number(res?.count || 0));
    } catch {
      // ignore
    }
  }, []);

  const refreshPendingAccessRequestCount = useCallback(async () => {
    if (!getAccessToken() || userRef.current?.mustResetPw) {
      setPendingAccessRequestCount(0);
      return;
    }
    try {
      const res = await api.getPendingAccessRequestCount();
      setPendingAccessRequestCount(Number(res?.count || 0));
    } catch {
      // ignore
    }
  }, []);

  const triggerNewQuery = useCallback(() => {
    window.dispatchEvent(new CustomEvent('quesail:new-query'));
  }, []);

  useEffect(() => {
    let active = true;
    (async () => {
      try {
        const h = await api.health();
        if (active) setHealth(h);
      } catch {
        // ignore
      }
      const token = getAccessToken();
      if (token) {
        try {
          const me = await api.me();
          if (active) {
            setUser(me);
            if (!me.mustResetPw) {
              await Promise.all([
                refreshAssets(),
                refreshProjects(),
                refreshEnvPolicies(),
                refreshPreferences(),
                refreshPendingApprovalCount(),
                refreshPendingAccessRequestCount()
              ]);
            }
          }
        } catch {
          setAccessToken(null);
        }
      }
      if (active) setAuthChecked(true);
    })();
    return () => {
      active = false;
    };
  }, [refreshAssets, refreshProjects, refreshEnvPolicies, refreshPreferences, refreshPendingApprovalCount, refreshPendingAccessRequestCount]);

  useEffect(() => {
    if (user && !user.mustResetPw) {
      void refreshAssets();
      void refreshProjects();
      void refreshEnvPolicies();
      void refreshPreferences();
      void refreshPendingApprovalCount();
      void refreshPendingAccessRequestCount();
    }
  }, [user, refreshAssets, refreshProjects, refreshEnvPolicies, refreshPreferences, refreshPendingApprovalCount, refreshPendingAccessRequestCount]);

  useEffect(() => {
    if (!user || user.mustResetPw) {
      realtimeEvents.stop();
      sqlLspClient.disconnect();
      return;
    }

    const unsubStatus = realtimeEvents.onStatus((st) => setRealtimeStatus(st));
    const unsubPending = realtimeEvents.on<{ count?: number }>('ticket.pending_count', (payload) => {
      if (payload && typeof payload.count === 'number') {
        setPendingApprovalCount(payload.count);
      }
    });
    const unsubAccessPending = realtimeEvents.on<{ count?: number }>('access_request.pending_count', (payload) => {
      if (payload && typeof payload.count === 'number') {
        setPendingAccessRequestCount(payload.count);
      }
    });
    const unsubGrantsUpdated = realtimeEvents.on('grants.updated', () => {
      void refreshAssets();
      message.info({
        key: 'quesail-grants-updated',
        content: '管理员已更新您的数据库访问权限，连接列表已刷新',
        duration: 4
      });
    });
    const unsubPrefsUpdated = realtimeEvents.on<{ preferences?: PlatformPreferences }>('preferences.updated', (payload) => {
      if (payload?.preferences) {
        setPreferences(payload.preferences);
      } else {
        void refreshPreferences();
      }
    });
    const unsubRevoked = realtimeEvents.on('auth.revoked', () => {
      setAccessToken(null);
      setUser(null);
      setPendingApprovalCount(0);
      setPendingAccessRequestCount(0);
      realtimeEvents.stop();
      sqlLspClient.disconnect();
      message.warning({
        key: 'quesail-auth-expired',
        content: '当前账号登录已失效或已被停用，请重新登录',
        duration: 4
      });
    });

    realtimeEvents.start();
    sqlLspClient.connect();

    return () => {
      unsubStatus();
      unsubPending();
      unsubAccessPending();
      unsubGrantsUpdated();
      unsubPrefsUpdated();
      unsubRevoked();
    };
  }, [user, refreshAssets, refreshPreferences]);

  useEffect(() => {
    const onAuthExpired = () => {
      const wasSignedIn = Boolean(userRef.current);
      setAccessToken(null);
      setUser(null);
      setPendingApprovalCount(0);
      setPendingAccessRequestCount(0);
      realtimeEvents.stop();
      sqlLspClient.disconnect();
      if (wasSignedIn) {
        message.warning({
          key: 'quesail-auth-expired',
          content: '登录状态已过期，请重新登录',
          duration: 3
        });
      }
    };
    window.addEventListener('quesail:auth-expired', onAuthExpired);
    return () => window.removeEventListener('quesail:auth-expired', onAuthExpired);
  }, []);

  const hasCapability = useCallback(
    (cap: string) => Boolean(user?.isSuperAdmin || user?.roles?.includes('super_admin') || user?.rawCapabilities?.includes(cap)),
    [user]
  );

  const logout = useCallback(() => {
    void api.logout();
    setAccessToken(null);
    setUser(null);
    setAssets([]);
    setProjects([]);
    setPendingApprovalCount(0);
    setPendingAccessRequestCount(0);
    setAccessRequestModalOpen(false);
    setChangePasswordModalOpen(false);
    realtimeEvents.stop();
    sqlLspClient.disconnect();
  }, []);

  const activeAsset = useMemo(
    () => assets.find((a) => a.id === activeAssetId) || null,
    [assets, activeAssetId]
  );

  const value = useMemo(
    () => ({
      user,
      setUser,
      authChecked,
      health,
      themeId,
      themeSpec,
      setThemeId,
      assets,
      refreshAssets,
      projects,
      refreshProjects,
      activeAssetId,
      setActiveAssetId,
      activeAsset,
      envPolicies,
      refreshEnvPolicies,
      preferences,
      setPreferences,
      refreshPreferences,
      pendingApprovalCount,
      refreshPendingApprovalCount,
      pendingAccessRequestCount,
      refreshPendingAccessRequestCount,
      realtimeStatus,
      importModalOpen,
      setImportModalOpen,
      accessRequestModalOpen,
      setAccessRequestModalOpen,
      changePasswordModalOpen,
      setChangePasswordModalOpen,
      triggerNewQuery,
      hasCapability,
      logout
    }),
    [
      user,
      authChecked,
      health,
      themeId,
      themeSpec,
      setThemeId,
      assets,
      refreshAssets,
      projects,
      refreshProjects,
      activeAssetId,
      activeAsset,
      envPolicies,
      refreshEnvPolicies,
      preferences,
      refreshPreferences,
      pendingApprovalCount,
      refreshPendingApprovalCount,
      pendingAccessRequestCount,
      refreshPendingAccessRequestCount,
      realtimeStatus,
      importModalOpen,
      accessRequestModalOpen,
      changePasswordModalOpen,
      triggerNewQuery,
      hasCapability,
      logout
    ]
  );

  return <AppContext.Provider value={value}>{children}</AppContext.Provider>;
};

export function useApp(): AppContextValue {
  const ctx = useContext(AppContext);
  if (!ctx) throw new Error('useApp must be used inside AppProvider');
  return ctx;
}
