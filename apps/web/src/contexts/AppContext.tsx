import React, { createContext, useContext, useEffect, useState, useCallback, useMemo, useRef } from 'react';
import { message } from 'antd';
import {
  api,
  getAccessToken,
  setAccessToken
} from '../api/client';
import { realtimeEvents, type RealtimeStatus } from '../api/realtime';
import { sqlLspClient } from '../api/sqlLspClient';
import type { AssetItem, AuthUser, EnvPolicyItem, HealthResponse, ProjectItem } from '../types/api';
import {
  QUESAIL_THEMES,
  applyThemeCssVariables,
  type QuesailThemeId,
  type QuesailThemeSpec
} from '../themes/tokens';

const THEME_STORAGE_KEY = 'quesail_web_theme';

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
  pendingApprovalCount: number;
  refreshPendingApprovalCount: () => Promise<void>;
  realtimeStatus: RealtimeStatus;
  importModalOpen: boolean;
  setImportModalOpen: (open: boolean) => void;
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
  const [pendingApprovalCount, setPendingApprovalCount] = useState(0);
  const [realtimeStatus, setRealtimeStatus] = useState<RealtimeStatus>('idle');
  const [importModalOpen, setImportModalOpen] = useState(false);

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

  const refreshPendingApprovalCount = useCallback(async () => {
    if (!getAccessToken()) {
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
            await Promise.all([refreshAssets(), refreshProjects(), refreshEnvPolicies(), refreshPendingApprovalCount()]);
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
  }, [refreshAssets, refreshProjects, refreshEnvPolicies, refreshPendingApprovalCount]);

  useEffect(() => {
    if (user) {
      void refreshAssets();
      void refreshProjects();
      void refreshEnvPolicies();
      void refreshPendingApprovalCount();
    }
  }, [user, refreshAssets, refreshProjects, refreshEnvPolicies, refreshPendingApprovalCount]);

  useEffect(() => {
    if (!user) {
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
    const unsubRevoked = realtimeEvents.on('auth.revoked', () => {
      setAccessToken(null);
      setUser(null);
      setPendingApprovalCount(0);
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
      unsubRevoked();
    };
  }, [user]);

  useEffect(() => {
    const onAuthExpired = () => {
      const wasSignedIn = Boolean(userRef.current);
      setAccessToken(null);
      setUser(null);
      setPendingApprovalCount(0);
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
    setAccessToken(null);
    setUser(null);
    setPendingApprovalCount(0);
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
      pendingApprovalCount,
      refreshPendingApprovalCount,
      realtimeStatus,
      importModalOpen,
      setImportModalOpen,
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
      pendingApprovalCount,
      refreshPendingApprovalCount,
      realtimeStatus,
      importModalOpen,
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
