import React, { createContext, useContext, useEffect, useState, useCallback, useMemo } from 'react';
import {
  api,
  getAccessToken,
  getOfflineMode,
  setAccessToken,
  setOfflineMode,
  subscribeOfflineMode
} from '../api/client';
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
  offlineMode: boolean;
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
  importModalOpen: boolean;
  setImportModalOpen: (open: boolean) => void;
  triggerNewQuery: () => void;
  hasCapability: (cap: string) => boolean;
  logout: () => void;
}

const AppContext = createContext<AppContextValue | null>(null);

export const AppProvider: React.FC<{ children: React.ReactNode }> = ({ children }) => {
  const [user, setUser] = useState<AuthUser | null>(null);
  const [authChecked, setAuthChecked] = useState(false);
  const [health, setHealth] = useState<HealthResponse | null>(null);
  const [offlineMode, setOfflineState] = useState<boolean>(getOfflineMode());
  const [assets, setAssets] = useState<AssetItem[]>([]);
  const [projects, setProjects] = useState<ProjectItem[]>([]);
  const [activeAssetId, setActiveAssetId] = useState<string | null>(null);
  const [envPolicies, setEnvPolicies] = useState<EnvPolicyItem[]>([]);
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

  useEffect(() => subscribeOfflineMode(setOfflineState), []);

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
      if (token || getOfflineMode()) {
        try {
          const me = await api.me();
          if (active) {
            setUser(me);
            await Promise.all([refreshAssets(), refreshProjects(), refreshEnvPolicies()]);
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
  }, [refreshAssets, refreshProjects, refreshEnvPolicies]);

  useEffect(() => {
    if (user) {
      void refreshAssets();
      void refreshProjects();
      void refreshEnvPolicies();
    }
  }, [user, refreshAssets, refreshProjects, refreshEnvPolicies]);

  const hasCapability = useCallback(
    (cap: string) => Boolean(user?.isSuperAdmin || user?.roles?.includes('super_admin') || user?.rawCapabilities?.includes(cap)),
    [user]
  );

  const logout = useCallback(() => {
    setAccessToken(null);
    setOfflineMode(false);
    setUser(null);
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
      offlineMode,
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
      offlineMode,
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
