import React, { createContext, useContext, useEffect, useState, useCallback, useMemo, useRef } from 'react';
import { Button, message, notification } from 'antd';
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
  ObjectDiffItem,
  PlatformPreferences,
  ProjectItem,
  TicketKind,
  UserNotificationItem,
  UserWorkbenchPreferences
} from '../types/api';
import {
  QUESAIL_THEMES,
  applyThemeCssVariables,
  type QuesailThemeId,
  type QuesailThemeSpec
} from '../themes/tokens';

const THEME_STORAGE_KEY = 'quesail_web_theme';

const ADMIN_CAPABILITIES = [
  'users:manage',
  'roles:manage',
  'projects:manage',
  'assets:manage',
  'policies:manage',
  'ssh_rules:manage',
  'settings:manage',
  'ai:configure'
];

export interface TicketModalPrefill {
  kind?: TicketKind;
  assetId?: string;
  database?: string;
  schema?: string;
  title?: string;
  sql?: string;
  rollbackSql?: string;
  reason?: string;
  objectHints?: ObjectDiffItem[];
  parentTicketId?: string;
  parentTicketNo?: string;
  previousRejectionRemark?: string;
}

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
    blankLinesBetweenStatements: 1,
    routineMaxEmptyLines: 0,
    formatOnSave: false
  },
  objectNavigation: {
    autoMetadata: true,
    showSystemObjects: true,
    showColumns: true,
    showCounts: true,
    prefetchCounts: true,
    showComments: false,
    showTableRowCounts: false,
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
  platformPreferences: PlatformPreferences;
  setPreferences: (prefs: PlatformPreferences) => void;
  refreshPreferences: () => Promise<void>;
  userPreferences: UserWorkbenchPreferences;
  hasUserPreferencesOverride: boolean;
  updateUserPreferences: (patch: UserWorkbenchPreferences) => Promise<void>;
  saveUserPreferences: (prefs: UserWorkbenchPreferences) => Promise<UserWorkbenchPreferences>;
  resetUserPreferences: () => Promise<void>;
  pendingApprovalCount: number;
  refreshPendingApprovalCount: () => Promise<void>;
  unreadRejectedTicketCount: number;
  unreadRejectedTicketIds: string[];
  ackRejectedTickets: (payload?: { ticketId?: string; ticketIds?: string[]; all?: boolean }) => Promise<void>;
  unreadNotificationCount: number;
  notifications: UserNotificationItem[];
  notificationsLoading: boolean;
  refreshNotifications: () => Promise<void>;
  markNotificationsRead: (payload?: { ids?: string[]; all?: boolean }) => Promise<void>;
  pendingAccessRequestCount: number;
  refreshPendingAccessRequestCount: () => Promise<void>;
  realtimeStatus: RealtimeStatus;
  importModalOpen: boolean;
  setImportModalOpen: (open: boolean) => void;
  accessRequestModalOpen: boolean;
  setAccessRequestModalOpen: (open: boolean) => void;
  changePasswordModalOpen: boolean;
  setChangePasswordModalOpen: (open: boolean) => void;
  ticketModalPrefill: TicketModalPrefill | null;
  openTicketModal: (prefill: TicketModalPrefill) => void;
  closeTicketModal: () => void;
  triggerNewQuery: () => void;
  hasCapability: (cap: string) => boolean;
  canAccessAdmin: boolean;
  canAccessMenu: (menuId: string) => boolean;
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
  const [platformPreferences, setPlatformPreferences] = useState<PlatformPreferences>(DEFAULT_PLATFORM_PREFERENCES);
  const [userPreferences, setUserPreferences] = useState<UserWorkbenchPreferences>({});
  const [pendingApprovalCount, setPendingApprovalCount] = useState(0);
  const prevPendingApprovalRef = useRef<number | null>(null);
  const [unreadRejectedTicketCount, setUnreadRejectedTicketCount] = useState(0);
  const [unreadRejectedTicketIds, setUnreadRejectedTicketIds] = useState<string[]>([]);
  const [unreadNotificationCount, setUnreadNotificationCount] = useState(0);
  const [notifications, setNotifications] = useState<UserNotificationItem[]>([]);
  const [notificationsLoading, setNotificationsLoading] = useState(false);
  const [pendingAccessRequestCount, setPendingAccessRequestCount] = useState(0);
  const [realtimeStatus, setRealtimeStatus] = useState<RealtimeStatus>('idle');
  const [importModalOpen, setImportModalOpen] = useState(false);
  const [accessRequestModalOpen, setAccessRequestModalOpen] = useState(false);
  const [changePasswordModalOpen, setChangePasswordModalOpen] = useState(false);
  const [ticketModalPrefill, setTicketModalPrefill] = useState<TicketModalPrefill | null>(null);

  const openTicketModal = useCallback((prefill: TicketModalPrefill) => {
    setTicketModalPrefill(prefill);
  }, []);

  const closeTicketModal = useCallback(() => {
    setTicketModalPrefill(null);
  }, []);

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
    const uid = userRef.current?.id;
    const localKey = uid ? `quesail_user_prefs_v1:${uid}` : '';
    if (localKey) {
      try {
        const cached = localStorage.getItem(localKey);
        if (cached) {
          const parsed = JSON.parse(cached) as UserWorkbenchPreferences;
          if (parsed && typeof parsed === 'object') {
            setUserPreferences(parsed);
          }
        }
      } catch {
        // ignore storage errors
      }
    }
    try {
      const [platRes, userRes] = await Promise.allSettled([api.getPreferences(), api.getMyPreferences()]);
      if (platRes.status === 'fulfilled' && platRes.value?.preferences) {
        const p = platRes.value.preferences;
        setPlatformPreferences({
          general: { ...DEFAULT_PLATFORM_PREFERENCES.general, ...(p.general || {}) },
          editor: { ...DEFAULT_PLATFORM_PREFERENCES.editor, ...(p.editor || {}) },
          queryResult: { ...DEFAULT_PLATFORM_PREFERENCES.queryResult, ...(p.queryResult || {}) },
          formatting: { ...DEFAULT_PLATFORM_PREFERENCES.formatting, ...(p.formatting || {}) },
          objectNavigation: { ...DEFAULT_PLATFORM_PREFERENCES.objectNavigation, ...(p.objectNavigation || {}) },
          querySafety: { ...DEFAULT_PLATFORM_PREFERENCES.querySafety, ...(p.querySafety || {}) },
          optimizer: { ...DEFAULT_PLATFORM_PREFERENCES.optimizer, ...(p.optimizer || {}) },
          ssh: { ...DEFAULT_PLATFORM_PREFERENCES.ssh, ...(p.ssh || {}) }
        });
      }
      if (userRes.status === 'fulfilled' && userRes.value?.preferences) {
        const uPrefs = userRes.value.preferences;
        setUserPreferences(uPrefs);
        if (localKey) {
          try {
            localStorage.setItem(localKey, JSON.stringify(uPrefs));
          } catch {
            // ignore
          }
        }
      }
    } catch {
      // keep fallback defaults
    }
  }, []);

  const preferences = useMemo<PlatformPreferences>(() => {
    const ug = userPreferences.general || {};
    return {
      general: {
        ...platformPreferences.general,
        ...ug,
        // Platform governance controls stay strictly admin-managed.
        prodDefaultReadOnly: platformPreferences.general.prodDefaultReadOnly,
        piiMaskingEnabled: platformPreferences.general.piiMaskingEnabled,
        recordQueryHistory: platformPreferences.general.recordQueryHistory,
        queryHistoryRetentionDays: platformPreferences.general.queryHistoryRetentionDays
      },
      editor: {
        ...platformPreferences.editor,
        ...(userPreferences.editor || {})
      },
      queryResult: {
        ...platformPreferences.queryResult,
        ...(userPreferences.queryResult || {})
      },
      formatting: {
        ...platformPreferences.formatting,
        ...(userPreferences.formatting || {})
      },
      objectNavigation: {
        ...platformPreferences.objectNavigation,
        ...(userPreferences.objectNavigation || {})
      },
      querySafety: platformPreferences.querySafety,
      optimizer: {
        ...platformPreferences.optimizer,
        ...(userPreferences.optimizer || {})
      },
      ssh: {
        ...platformPreferences.ssh,
        ...(userPreferences.ssh || {})
      }
    };
  }, [platformPreferences, userPreferences]);

  const setPreferences = useCallback((prefs: PlatformPreferences) => {
    setPlatformPreferences(prefs);
  }, []);

  const hasUserPreferencesOverride = useMemo(() => {
    const sections = [
      userPreferences.general,
      userPreferences.editor,
      userPreferences.queryResult,
      userPreferences.formatting,
      userPreferences.objectNavigation,
      userPreferences.optimizer,
      userPreferences.ssh
    ];
    return sections.some((sec) => Boolean(sec && Object.values(sec).some((v) => v !== undefined)));
  }, [userPreferences]);

  const persistLocalUserPreferences = useCallback((prefs: UserWorkbenchPreferences) => {
    setUserPreferences(prefs);
    const uid = userRef.current?.id;
    if (uid) {
      try {
        localStorage.setItem(`quesail_user_prefs_v1:${uid}`, JSON.stringify(prefs));
      } catch {
        // ignore
      }
    }
  }, []);

  const saveUserPreferences = useCallback(
    async (next: UserWorkbenchPreferences): Promise<UserWorkbenchPreferences> => {
      persistLocalUserPreferences(next);
      if (!getAccessToken() || userRef.current?.mustResetPw) {
        return next;
      }
      const res = await api.saveMyPreferences(next);
      const saved = res?.preferences ?? next;
      persistLocalUserPreferences(saved);
      return saved;
    },
    [persistLocalUserPreferences]
  );

  const updateUserPreferences = useCallback(
    async (patch: UserWorkbenchPreferences) => {
      const mergeSection = <T extends object>(
        cur: Partial<T> | undefined,
        delta: Partial<T> | undefined
      ): Partial<T> | undefined =>
        cur || delta ? ({ ...(cur || {}), ...(delta || {}) } as Partial<T>) : undefined;

      const next: UserWorkbenchPreferences = {
        general: mergeSection(userPreferences.general, patch.general),
        editor: mergeSection(userPreferences.editor, patch.editor),
        queryResult: mergeSection(userPreferences.queryResult, patch.queryResult),
        formatting: mergeSection(userPreferences.formatting, patch.formatting),
        objectNavigation: mergeSection(userPreferences.objectNavigation, patch.objectNavigation),
        optimizer: mergeSection(userPreferences.optimizer, patch.optimizer),
        ssh: mergeSection(userPreferences.ssh, patch.ssh)
      };
      try {
        await saveUserPreferences(next);
      } catch {
        message.warning('同步个人显示首选项到服务端失败');
      }
    },
    [saveUserPreferences, userPreferences]
  );

  const resetUserPreferences = useCallback(async () => {
    setUserPreferences({});
    const uid = userRef.current?.id;
    if (uid) {
      try {
        localStorage.removeItem(`quesail_user_prefs_v1:${uid}`);
      } catch {
        // ignore
      }
    }
    if (!getAccessToken() || userRef.current?.mustResetPw) {
      message.success('已恢复平台默认显示设置');
      return;
    }
    try {
      await api.resetMyPreferences();
      message.success('已恢复平台默认显示设置');
    } catch {
      message.warning('重置服务端个人显示首选项失败');
    }
  }, []);

  const refreshPendingApprovalCount = useCallback(async () => {
    if (!getAccessToken() || userRef.current?.mustResetPw) {
      prevPendingApprovalRef.current = null;
      setPendingApprovalCount(0);
      setUnreadRejectedTicketCount(0);
      setUnreadRejectedTicketIds([]);
      return;
    }
    try {
      const res = await api.getPendingApprovalCount();
      const nextCount = Number(res?.pendingCount ?? res?.count ?? 0);
      prevPendingApprovalRef.current = nextCount;
      setPendingApprovalCount(nextCount);
      const nextRejIds = Array.isArray(res?.rejectedTicketIds) ? res.rejectedTicketIds : [];
      setUnreadRejectedTicketIds(nextRejIds);
      setUnreadRejectedTicketCount(
        typeof res?.rejectedCount === 'number' ? res.rejectedCount : nextRejIds.length
      );
    } catch {
      // ignore
    }
  }, []);

  const ackRejectedTickets = useCallback(
    async (payload?: { ticketId?: string; ticketIds?: string[]; all?: boolean }) => {
      if (!getAccessToken() || userRef.current?.mustResetPw) {
        return;
      }
      try {
        const res = await api.ackTicketNotifications(payload);
        const ids = Array.isArray(res?.rejectedTicketIds) ? res.rejectedTicketIds : [];
        setUnreadRejectedTicketIds(ids);
        setUnreadRejectedTicketCount(
          typeof res?.rejectedCount === 'number' ? res.rejectedCount : ids.length
        );
      } catch {
        // ignore
      }
    },
    []
  );

  const refreshNotifications = useCallback(async () => {
    if (!getAccessToken() || userRef.current?.mustResetPw) {
      setNotifications([]);
      setUnreadNotificationCount(0);
      return;
    }
    setNotificationsLoading(true);
    try {
      const res = await api.listNotifications({ limit: 80 });
      setNotifications(res.items);
      setUnreadNotificationCount(res.unreadCount);
    } catch {
      // ignore
    } finally {
      setNotificationsLoading(false);
    }
  }, []);

  const markNotificationsRead = useCallback(
    async (payload?: { ids?: string[]; all?: boolean }) => {
      if (!getAccessToken() || userRef.current?.mustResetPw) {
        return;
      }
      try {
        const res = await api.markNotificationsRead(payload);
        setUnreadNotificationCount(res.unreadCount);
        if (payload?.all || !payload?.ids?.length) {
          setNotifications((prev) => prev.map((n) => ({ ...n, isRead: true })));
        } else {
          const idSet = new Set(payload.ids);
          setNotifications((prev) =>
            prev.map((n) => (idSet.has(n.id) ? { ...n, isRead: true } : n))
          );
        }
      } catch {
        // ignore
      }
    },
    []
  );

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
                refreshPendingAccessRequestCount(),
                refreshNotifications()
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
  }, [refreshAssets, refreshProjects, refreshEnvPolicies, refreshPreferences, refreshPendingApprovalCount, refreshPendingAccessRequestCount, refreshNotifications]);

  useEffect(() => {
    if (user && !user.mustResetPw) {
      void refreshAssets();
      void refreshProjects();
      void refreshEnvPolicies();
      void refreshPreferences();
      void refreshPendingApprovalCount();
      void refreshPendingAccessRequestCount();
      void refreshNotifications();
    }
  }, [user, refreshAssets, refreshProjects, refreshEnvPolicies, refreshPreferences, refreshPendingApprovalCount, refreshPendingAccessRequestCount, refreshNotifications]);

  useEffect(() => {
    if (!user || user.mustResetPw) {
      prevPendingApprovalRef.current = null;
      setUnreadRejectedTicketCount(0);
      setUnreadRejectedTicketIds([]);
      setUnreadNotificationCount(0);
      setNotifications([]);
      realtimeEvents.stop();
      sqlLspClient.disconnect();
      return;
    }

    const unsubStatus = realtimeEvents.onStatus((st) => setRealtimeStatus(st));
    const unsubPending = realtimeEvents.on<{ count?: number }>('ticket.pending_count', (payload) => {
      if (payload && typeof payload.count === 'number') {
        const nextCount = payload.count;
        if (prevPendingApprovalRef.current !== null && nextCount > prevPendingApprovalRef.current) {
          notification.info({
            key: 'quesail-new-ticket-approval',
            message: '收到新的工单审批任务',
            description: `您当前有 ${nextCount} 条待审批工单，请前往顶部「工单审批」查看处理。`,
            placement: 'topRight',
            duration: 6
          });
        }
        prevPendingApprovalRef.current = nextCount;
        setPendingApprovalCount(nextCount);
      }
    });
    const unsubRejectedCount = realtimeEvents.on<{ count?: number; ticketIds?: string[] }>(
      'ticket.rejected_count',
      (payload) => {
        if (!payload) return;
        const ids = Array.isArray(payload.ticketIds) ? payload.ticketIds : [];
        setUnreadRejectedTicketIds(ids);
        setUnreadRejectedTicketCount(typeof payload.count === 'number' ? payload.count : ids.length);
      }
    );
    const unsubRejected = realtimeEvents.on<{
      ticketId?: string;
      ticketNo?: string;
      title?: string;
      approverName?: string;
      remark?: string;
    }>('ticket.rejected', (payload) => {
      if (!payload?.ticketId) return;
      const key = `quesail-ticket-rejected-${payload.ticketId}`;
      const descParts = [
        payload.title ? `工单「${payload.title}」` : '',
        payload.approverName ? `由 ${payload.approverName} 驳回` : '已被审批人驳回',
        payload.remark ? `，原因：${payload.remark}` : ''
      ].filter(Boolean);
      notification.error({
        key,
        message: `工单 ${payload.ticketNo || ''} 审批被驳回`,
        description: descParts.join(''),
        placement: 'topRight',
        duration: 8,
        btn: (
          <Button
            type="primary"
            danger
            size="small"
            onClick={() => {
              notification.destroy(key);
              window.dispatchEvent(
                new CustomEvent('quesail:open-ticket', { detail: { ticketId: payload.ticketId } })
              );
            }}
          >
            查看详情
          </Button>
        )
      });
    });
    const unsubNotifCount = realtimeEvents.on<{ count?: number }>(
      'notification.unread_count',
      (payload) => {
        if (payload && typeof payload.count === 'number') {
          setUnreadNotificationCount(payload.count);
        }
      }
    );
    const unsubNotifNew = realtimeEvents.on<{ notification?: UserNotificationItem }>(
      'notification.new',
      (payload) => {
        if (payload?.notification?.id) {
          setNotifications((prev) => {
            if (prev.some((x) => x.id === payload.notification!.id)) return prev;
            return [payload.notification!, ...prev].slice(0, 80);
          });
        }
      }
    );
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
        setPlatformPreferences(payload.preferences);
      } else {
        void refreshPreferences();
      }
    });
    const unsubEnvPolicies = realtimeEvents.on('env_policies.updated', () => {
      void refreshEnvPolicies();
    });
    const unsubRevoked = realtimeEvents.on('auth.revoked', () => {
      setAccessToken(null);
      setUser(null);
      prevPendingApprovalRef.current = null;
      setPendingApprovalCount(0);
      setUnreadRejectedTicketCount(0);
      setUnreadRejectedTicketIds([]);
      setUnreadNotificationCount(0);
      setNotifications([]);
      setPendingAccessRequestCount(0);
      realtimeEvents.stop();
      sqlLspClient.disconnect();
      message.warning({
        key: 'quesail-auth-expired',
        content: '当前账号登录已失效或已被停用，请重新登录',
        duration: 4
      });
    });

    realtimeEvents.start(user.id);
    sqlLspClient.connect();

    const handleVisibilityChange = () => {
      if (document.visibilityState === 'visible' && realtimeEvents.getStatus() !== 'connected') {
        void refreshPendingApprovalCount();
      }
    };
    document.addEventListener('visibilitychange', handleVisibilityChange);

    return () => {
      document.removeEventListener('visibilitychange', handleVisibilityChange);
      unsubStatus();
      unsubPending();
      unsubRejectedCount();
      unsubRejected();
      unsubNotifCount();
      unsubNotifNew();
      unsubAccessPending();
      unsubGrantsUpdated();
      unsubPrefsUpdated();
      unsubEnvPolicies();
      unsubRevoked();
    };
  }, [user, refreshAssets, refreshEnvPolicies, refreshPreferences, refreshPendingApprovalCount]);

  useEffect(() => {
    const onAuthExpired = () => {
      const wasSignedIn = Boolean(userRef.current);
      setAccessToken(null);
      setUser(null);
      prevPendingApprovalRef.current = null;
      setPendingApprovalCount(0);
      setUnreadRejectedTicketCount(0);
      setUnreadRejectedTicketIds([]);
      setUnreadNotificationCount(0);
      setNotifications([]);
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

  const canAccessAdmin = useMemo(
    () =>
      Boolean(
        user &&
          (user.isSuperAdmin ||
            user.roles?.includes('super_admin') ||
            user.permissions?.menus?.includes('admin') ||
            ADMIN_CAPABILITIES.some((cap) => hasCapability(cap)))
      ),
    [user, hasCapability]
  );

  const canAccessMenu = useCallback(
    (menuId: string): boolean => {
      if (!user) return false;
      if (user.isSuperAdmin || user.roles?.includes('super_admin')) return true;
      if (menuId === 'admin') return canAccessAdmin;
      const menus = user.permissions?.menus || [];
      if (menuId === 'ops') {
        return menus.some((m) => m === 'ops' || m === 'ssh' || m === 'sftp' || m === 'server_ops');
      }
      return menus.includes(menuId);
    },
    [user, canAccessAdmin]
  );

  const logout = useCallback(() => {
    void api.logout();
    setAccessToken(null);
    setUser(null);
    setAssets([]);
    setProjects([]);
    setUserPreferences({});
    prevPendingApprovalRef.current = null;
    setPendingApprovalCount(0);
    setUnreadRejectedTicketCount(0);
    setUnreadRejectedTicketIds([]);
    setUnreadNotificationCount(0);
    setNotifications([]);
    setPendingAccessRequestCount(0);
    setAccessRequestModalOpen(false);
    setChangePasswordModalOpen(false);
    setTicketModalPrefill(null);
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
      platformPreferences,
      setPreferences,
      refreshPreferences,
      userPreferences,
      hasUserPreferencesOverride,
      updateUserPreferences,
      saveUserPreferences,
      resetUserPreferences,
      pendingApprovalCount,
      refreshPendingApprovalCount,
      unreadRejectedTicketCount,
      unreadRejectedTicketIds,
      ackRejectedTickets,
      unreadNotificationCount,
      notifications,
      notificationsLoading,
      refreshNotifications,
      markNotificationsRead,
      pendingAccessRequestCount,
      refreshPendingAccessRequestCount,
      realtimeStatus,
      importModalOpen,
      setImportModalOpen,
      accessRequestModalOpen,
      setAccessRequestModalOpen,
      changePasswordModalOpen,
      setChangePasswordModalOpen,
      ticketModalPrefill,
      openTicketModal,
      closeTicketModal,
      triggerNewQuery,
      hasCapability,
      canAccessAdmin,
      canAccessMenu,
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
      platformPreferences,
      setPreferences,
      refreshPreferences,
      userPreferences,
      hasUserPreferencesOverride,
      updateUserPreferences,
      saveUserPreferences,
      resetUserPreferences,
      pendingApprovalCount,
      refreshPendingApprovalCount,
      unreadRejectedTicketCount,
      unreadRejectedTicketIds,
      ackRejectedTickets,
      unreadNotificationCount,
      notifications,
      notificationsLoading,
      refreshNotifications,
      markNotificationsRead,
      pendingAccessRequestCount,
      refreshPendingAccessRequestCount,
      realtimeStatus,
      importModalOpen,
      accessRequestModalOpen,
      changePasswordModalOpen,
      ticketModalPrefill,
      openTicketModal,
      closeTicketModal,
      triggerNewQuery,
      hasCapability,
      canAccessAdmin,
      canAccessMenu,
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
