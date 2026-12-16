import React, { useMemo, useState } from 'react';
import { Outlet, useLocation, useNavigate } from 'react-router-dom';
import {
  Alert,
  Avatar,
  Dropdown,
  Layout,
  Menu,
  Select,
  Space,
  Tag,
  Typography
} from 'antd';
import {
  AuditOutlined,
  BgColorsOutlined,
  CodeOutlined,
  DashboardOutlined,
  DatabaseOutlined,
  FileTextOutlined,
  GlobalOutlined,
  LogoutOutlined,
  SettingOutlined,
  ShareAltOutlined,
  UserOutlined
} from '@ant-design/icons';
import { useApp } from '../contexts/AppContext';
import { useI18n, type AppLanguage } from '../i18n';
import { QUESAIL_THEMES, type QuesailThemeId } from '../themes/tokens';
import { EnvBadge } from '../components/EnvBadge';

const { Header, Sider, Content } = Layout;

export const MainLayout: React.FC = () => {
  const [collapsed, setCollapsed] = useState(false);
  const navigate = useNavigate();
  const location = useLocation();
  const {
    user,
    health,
    offlineMode,
    themeId,
    setThemeId,
    themeSpec,
    assets,
    activeAssetId,
    setActiveAssetId,
    activeAsset,
    logout
  } = useApp();
  const { lang, setLang, t } = useI18n();

  const allowedMenus = user?.permissions?.menus || [
    'workbench',
    'tickets',
    'workflows',
    'diagnostics',
    'ops',
    'audit',
    'admin'
  ];

  const menuItems = useMemo(() => {
    const all = [
      { key: '/', menuId: 'workbench', icon: <DatabaseOutlined />, label: t('nav.workbench') },
      { key: '/tickets', menuId: 'tickets', icon: <FileTextOutlined />, label: t('nav.tickets') },
      { key: '/workflows', menuId: 'workflows', icon: <ShareAltOutlined />, label: t('nav.workflows') },
      { key: '/diagnostics', menuId: 'diagnostics', icon: <DashboardOutlined />, label: t('nav.diagnostics') },
      { key: '/ops', menuId: 'ops', icon: <CodeOutlined />, label: t('nav.ops') },
      { key: '/audit', menuId: 'audit', icon: <AuditOutlined />, label: t('nav.audit') },
      { key: '/admin', menuId: 'admin', icon: <SettingOutlined />, label: t('nav.admin') }
    ];
    return all
      .filter((item) => allowedMenus.includes(item.menuId) || user?.roles.includes('super_admin'))
      .map(({ key, icon, label }) => ({ key, icon, label }));
  }, [allowedMenus, t, user]);

  const selectedKey = useMemo(() => {
    if (location.pathname.startsWith('/admin')) return '/admin';
    const found = menuItems.find((m) => m.key !== '/' && location.pathname.startsWith(m.key));
    return found ? found.key : '/';
  }, [location.pathname, menuItems]);

  return (
    <Layout style={{ height: '100vh', overflow: 'hidden' }}>
      <Sider
        collapsible
        collapsed={collapsed}
        onCollapse={setCollapsed}
        width={220}
        theme={themeSpec.isDark ? 'dark' : 'light'}
        style={{ borderRight: `1px solid ${themeSpec.colors.borderSubtle}` }}
      >
        <div
          style={{
            height: 52,
            display: 'flex',
            alignItems: 'center',
            gap: 10,
            padding: collapsed ? '0 20px' : '0 16px',
            borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`
          }}
        >
          <img src="/quesail-logo.svg" alt="Quesail" style={{ width: 28, height: 28, flexShrink: 0 }} />
          {!collapsed && (
            <Typography.Text strong style={{ fontSize: 15, whiteSpace: 'nowrap' }}>
              Quesail Platform
            </Typography.Text>
          )}
        </div>
        <Menu
          mode="inline"
          selectedKeys={[selectedKey]}
          items={menuItems}
          onClick={({ key }) => navigate(key)}
          style={{ borderInlineEnd: 0, paddingTop: 6 }}
        />
      </Sider>

      <Layout style={{ minWidth: 0, overflow: 'hidden' }}>
        <Header
          style={{
            height: 52,
            lineHeight: '52px',
            padding: '0 16px',
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`
          }}
        >
          <Space size={10}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              {t('header.activeAsset')}:
            </Typography.Text>
            <Select
              size="small"
              style={{ width: 250 }}
              value={activeAssetId || undefined}
              onChange={(val) => setActiveAssetId(val)}
              options={assets.map((a) => ({
                value: a.id,
                label: (
                  <Space size={6}>
                    <EnvBadge env={a.envTier} />
                    <span>{a.assetName}</span>
                    <Typography.Text type="secondary" style={{ fontSize: 11 }}>
                      ({a.driverKey})
                    </Typography.Text>
                  </Space>
                )
              }))}
            />
            {activeAsset && <EnvBadge env={activeAsset.envTier} />}
            {health?.dbDriver && (
              <Tag style={{ marginInlineEnd: 0 }}>
                MetaDB: {health.dbDriver.toUpperCase()}
              </Tag>
            )}
          </Space>

          <Space size={12}>
            <Space size={4}>
              <BgColorsOutlined style={{ color: themeSpec.colors.textSecondary }} />
              <Select
                size="small"
                value={themeId}
                onChange={(val) => setThemeId(val as QuesailThemeId)}
                style={{ width: 128 }}
                options={Object.values(QUESAIL_THEMES).map((th) => ({
                  value: th.id,
                  label: lang === 'en_US' ? th.nameEn : th.nameZh
                }))}
              />
            </Space>

            <Space size={4}>
              <GlobalOutlined style={{ color: themeSpec.colors.textSecondary }} />
              <Select
                size="small"
                value={lang}
                onChange={(val) => setLang(val as AppLanguage)}
                style={{ width: 98 }}
                options={[
                  { value: 'zh_CN', label: '简体中文' },
                  { value: 'en_US', label: 'English' }
                ]}
              />
            </Space>

            <Dropdown
              menu={{
                items: [
                  {
                    key: 'logout',
                    icon: <LogoutOutlined />,
                    label: t('header.logout'),
                    onClick: () => {
                      logout();
                      navigate('/login');
                    }
                  }
                ]
              }}
            >
              <Space style={{ cursor: 'pointer' }}>
                <Avatar size="small" icon={<UserOutlined />} style={{ backgroundColor: themeSpec.colors.accent }} />
                <Typography.Text style={{ fontSize: 13 }}>
                  {user?.displayName || user?.username}
                </Typography.Text>
              </Space>
            </Dropdown>
          </Space>
        </Header>

        {(offlineMode || health?.sqliteSingleNodeWarning || health?.dbDriver === 'sqlite') && (
          <div style={{ padding: '6px 14px 0', display: 'flex', flexDirection: 'column', gap: 6 }}>
            {offlineMode && (
              <Alert type="info" showIcon banner message={t('common.offlineDemoBanner')} />
            )}
            {(health?.sqliteSingleNodeWarning || health?.dbDriver === 'sqlite') && (
              <Alert type="warning" showIcon banner message={t('common.sqliteWarning')} />
            )}
          </div>
        )}

        <Content
          style={{
            padding: 14,
            overflow: 'auto',
            display: 'flex',
            flexDirection: 'column',
            flex: 1,
            minHeight: 0
          }}
        >
          <Outlet />
        </Content>
      </Layout>
    </Layout>
  );
};
