import React, { useMemo } from 'react';
import { BrowserRouter, Navigate, Route, Routes, useLocation } from 'react-router-dom';
import { ConfigProvider, Spin } from 'antd';
import { I18nProvider, useI18n } from './i18n';
import { AppProvider, useApp } from './contexts/AppContext';
import { buildAntdThemeConfig } from './themes/tokens';
import { MainLayout } from './layouts/MainLayout';
import { ChangePasswordModal } from './components/ChangePasswordModal';
import { LoginPage } from './pages/LoginPage';
import { BootstrapPage } from './pages/BootstrapPage';
import { WorkbenchPage } from './pages/WorkbenchPage';
import { WorkflowsPage } from './pages/WorkflowsPage';
import { TicketsPage } from './pages/TicketsPage';
import { DiagnosticsPage } from './pages/DiagnosticsPage';
import { OpsPage } from './pages/OpsPage';
import { AuditPage } from './pages/AuditPage';
import { AdminPage } from './pages/AdminPage';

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

const ThemedRouter: React.FC = () => {
  const { themeSpec } = useApp();
  const { antdLocale } = useI18n();
  const antdThemeCfg = useMemo(() => buildAntdThemeConfig(themeSpec), [themeSpec]);

  return (
    <ConfigProvider theme={antdThemeCfg} locale={antdLocale}>
      <BrowserRouter>
        <Routes>
          <Route path="/login" element={<LoginPage />} />
          <Route path="/bootstrap" element={<BootstrapPage />} />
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
            <Route path="workflows" element={<WorkflowsPage />} />
            <Route path="diagnostics" element={<DiagnosticsPage />} />
            <Route path="ops" element={<OpsPage />} />
            <Route path="audit" element={<AuditPage />} />
            <Route path="admin/*" element={<AdminPage />} />
          </Route>
          <Route path="*" element={<Navigate to="/" replace />} />
        </Routes>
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
