import React, { Suspense, lazy, useEffect, useMemo } from 'react';
import { BrowserRouter, Navigate, Route, Routes, useLocation, useNavigate } from 'react-router-dom';
import { Button, ConfigProvider, Result, Spin } from 'antd';
import { I18nProvider, useI18n } from './i18n';
import { AppProvider, useApp } from './contexts/AppContext';
import { buildAntdThemeConfig } from './themes/tokens';
import { installGlobalTableEnhancer } from './utils/globalTableEnhancer';
import { MainLayout } from './layouts/MainLayout';
import { ChangePasswordModal } from './components/ChangePasswordModal';
import { LoginPage } from './pages/LoginPage';
import { BootstrapPage } from './pages/BootstrapPage';
import { WorkbenchPage } from './pages/WorkbenchPage';
const WorkflowsPage = lazy(() => import('./pages/WorkflowsPage').then((m) => ({ default: m.WorkflowsPage })));
const TicketsPage = lazy(() => import('./pages/TicketsPage').then((m) => ({ default: m.TicketsPage })));
const DiagnosticsPage = lazy(() => import('./pages/DiagnosticsPage').then((m) => ({ default: m.DiagnosticsPage })));
const OpsPage = lazy(() => import('./pages/OpsPage').then((m) => ({ default: m.OpsPage })));
const AuditPage = lazy(() => import('./pages/AuditPage').then((m) => ({ default: m.AuditPage })));
const AdminPage = lazy(() => import('./pages/AdminPage').then((m) => ({ default: m.AdminPage })));
const PreferencesPage = lazy(() => import('./pages/PreferencesPage').then((m) => ({ default: m.PreferencesPage })));
const ShareSnapshotPage = lazy(() => import('./pages/ShareSnapshotPage').then((m) => ({ default: m.ShareSnapshotPage })));
const MobileTicketApprovePage = lazy(() => import('./pages/MobileTicketApprovePage').then((m) => ({ default: m.MobileTicketApprovePage })));

const RouteFallback: React.FC = () => (
  <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center', padding: 32 }}>
    <Spin size="large" />
  </div>
);

const RequireAuth: React.FC<{ children: React.ReactNode }> = ({ children }) => {
  const { user, authChecked, health } = useApp();
  const location = useLocation();
  if (!authChecked) {
    return (
      <div style={{ height: '100vh', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
        <Spin size="large" />
      </div>
    );
  }
  if (!user) {
    const from = `${location.pathname}${location.search}`;
    return (
      <Navigate
        to={health?.bootstrapRequired ? '/bootstrap' : '/login'}
        replace
        state={{ from }}
      />
    );
  }
  if (user.mustResetPw) {
    return <ChangePasswordModal forced />;
  }
  return <>{children}</>;
};

const RequireRouteAccess: React.FC<{
  menuId?: string;
  requireAdmin?: boolean;
  children: React.ReactNode;
}> = ({ menuId, requireAdmin, children }) => {
  const { user, canAccessAdmin, canAccessMenu } = useApp();
  const navigate = useNavigate();
  const allowed = Boolean(
    user && (requireAdmin ? canAccessAdmin : menuId ? canAccessMenu(menuId) : true)
  );
  if (!allowed) {
    return (
      <div
        style={{
          height: '100%',
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'center',
          padding: 24
        }}
      >
        <Result
          status="403"
          title="无权访问该页面"
          subTitle={
            requireAdmin
              ? '您当前角色没有后台管理权限，如需开通请联系平台管理员。'
              : '您当前角色未被授予该功能模块的访问权限。'
          }
          extra={
            <Button type="primary" onClick={() => navigate('/', { replace: true })}>
              返回工作台
            </Button>
          }
        />
      </div>
    );
  }
  return <>{children}</>;
};

const ThemedRouter: React.FC = () => {
  const { themeSpec, user } = useApp();
  const { antdLocale } = useI18n();
  const antdThemeCfg = useMemo(() => buildAntdThemeConfig(themeSpec), [themeSpec]);

  useEffect(() => installGlobalTableEnhancer(), []);

  useEffect(() => {
    const userLabel = user?.displayName?.trim() || user?.username?.trim();
    document.title = userLabel ? `Quesail Platform - ${userLabel}` : 'Quesail Platform';
  }, [user?.displayName, user?.username]);

  return (
    <ConfigProvider theme={antdThemeCfg} locale={antdLocale}>
      <BrowserRouter>
        <Suspense fallback={<RouteFallback />}>
        <Routes>
          <Route path="/login" element={<LoginPage />} />
          <Route path="/bootstrap" element={<BootstrapPage />} />
          <Route path="/m/tickets" element={<RequireAuth><MobileTicketApprovePage /></RequireAuth>} />
          <Route path="/m/tickets/:ticketId" element={<RequireAuth><MobileTicketApprovePage /></RequireAuth>} />
          <Route
            path="/"
            element={
              <RequireAuth>
                <MainLayout />
              </RequireAuth>
            }
          >
            <Route index element={<WorkbenchPage />} />
            <Route path="tickets" element={<TicketsPage />} />
            <Route path="preferences" element={<PreferencesPage />} />
            <Route path="share/:shareId" element={<ShareSnapshotPage />} />
            <Route
              path="workflows"
              element={
                <RequireRouteAccess menuId="workflows">
                  <WorkflowsPage />
                </RequireRouteAccess>
              }
            />
            <Route
              path="diagnostics"
              element={
                <RequireRouteAccess menuId="diagnostics">
                  <DiagnosticsPage />
                </RequireRouteAccess>
              }
            />
            <Route
              path="ops"
              element={
                <RequireRouteAccess menuId="ops">
                  <OpsPage />
                </RequireRouteAccess>
              }
            />
            <Route
              path="audit"
              element={
                <RequireRouteAccess menuId="audit">
                  <AuditPage />
                </RequireRouteAccess>
              }
            />
            <Route
              path="admin/*"
              element={
                <RequireRouteAccess requireAdmin>
                  <AdminPage />
                </RequireRouteAccess>
              }
            />
          </Route>
          <Route path="*" element={<Navigate to="/" replace />} />
        </Routes>
        </Suspense>
      </BrowserRouter>
    </ConfigProvider>
  );
};

export const App: React.FC = () => {
  return (
    <I18nProvider>
      <AppProvider>
        <ThemedRouter />
      </AppProvider>
    </I18nProvider>
  );
};

export default App;
