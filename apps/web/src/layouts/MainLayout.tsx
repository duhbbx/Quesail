import React, { useEffect, useMemo, useState } from 'react';
import { Outlet, useLocation, useNavigate } from 'react-router-dom';
import {
  Avatar,
  Badge,
  Button,
  Dropdown,
  Layout,
  Space,
  Tag,
  Tooltip,
  Typography
} from 'antd';
import type { MenuProps } from 'antd';
import {
  ApiOutlined,
  AppstoreOutlined,
  AuditOutlined,
  BellOutlined,
  BgColorsOutlined,
  BookOutlined,
  BranchesOutlined,
  CheckOutlined,
  CloudSyncOutlined,
  CodeOutlined,
  ConsoleSqlOutlined,
  DashboardOutlined,
  DatabaseOutlined,
  DeploymentUnitOutlined,
  DiffOutlined,
  ExperimentOutlined,
  FileTextOutlined,
  GithubOutlined,
  GlobalOutlined,
  ImportOutlined,
  KeyOutlined,
  LinkOutlined,
  LogoutOutlined,
  PlusOutlined,
  RobotOutlined,
  SafetyCertificateOutlined,
  SearchOutlined,
  SettingOutlined,
  SwapOutlined,
  ShareAltOutlined,
  UserOutlined
} from '@ant-design/icons';
import { useApp } from '../contexts/AppContext';
import { useI18n, type AppLanguage } from '../i18n';
import { QUESAIL_THEMES, type QuesailThemeId } from '../themes/tokens';
import { resolveEngineFamily } from '../utils/engineProfiles';
import { EnvBadge } from '../components/EnvBadge';
import { ChangePasswordModal } from '../components/ChangePasswordModal';
import { RequestAccessModal } from '../components/RequestAccessModal';
import { SubmitTicketModal } from '../components/SubmitTicketModal';
import { NotificationCenterDrawer } from '../components/NotificationCenterDrawer';
import { ImportQuesailModal } from '../components/workbench/ImportQuesailModal';

const { Content } = Layout;

export const MainLayout: React.FC = () => {
  const navigate = useNavigate();
  const location = useLocation();
  const {
    user,
    health,
    themeId,
    setThemeId,
    themeSpec,
    assets,
    activeAsset,
    setImportModalOpen,
    setAccessRequestModalOpen,
    changePasswordModalOpen,
    setChangePasswordModalOpen,
    triggerNewQuery,
    pendingApprovalCount,
    unreadRejectedTicketCount,
    pendingAccessRequestCount,
    unreadNotificationCount,
    hasCapability,
    canAccessAdmin,
    canAccessMenu,
    logout
  } = useApp();
  const { lang, setLang, t } = useI18n();
  const [notificationDrawerOpen, setNotificationDrawerOpen] = useState(false);
  const canManageAssets = hasCapability('assets:manage');
  const hasSqlAsset = useMemo(
    () =>
      assets.some(
        (a) => a.assetKind === 'database' && resolveEngineFamily(a.driverKey, a.assetKind) === 'sql'
      ),
    [assets]
  );

  const navItems = useMemo(() => {
    const all = [
      { key: '/', menuId: 'workbench', icon: <DatabaseOutlined style={{ fontSize: 15 }} />, label: t('nav.workbench') },
      { key: '/tickets', menuId: 'tickets', icon: <FileTextOutlined style={{ fontSize: 15 }} />, label: t('nav.tickets') },
      { key: '/workflows', menuId: 'workflows', icon: <ShareAltOutlined style={{ fontSize: 15 }} />, label: t('nav.workflows') },
      { key: '/diagnostics', menuId: 'diagnostics', icon: <DashboardOutlined style={{ fontSize: 15 }} />, label: t('nav.diagnostics') },
      { key: '/ops', menuId: 'ops', icon: <CodeOutlined style={{ fontSize: 15 }} />, label: t('nav.ops') },
      { key: '/audit', menuId: 'audit', icon: <AuditOutlined style={{ fontSize: 15 }} />, label: t('nav.audit') },
      { key: '/admin', menuId: 'admin', icon: <SettingOutlined style={{ fontSize: 15 }} />, label: t('nav.admin') }
    ];
    return all.filter((item) => canAccessMenu(item.menuId));
  }, [canAccessMenu, t]);

  const selectedKey = useMemo(() => {
    if (location.pathname.startsWith('/admin')) return '/admin';
    const found = navItems.find((m) => m.key !== '/' && location.pathname.startsWith(m.key));
    return found ? found.key : '/';
  }, [location.pathname, navItems]);

  const isWorkbenchRoute = location.pathname === '/';
  const isFullBleedRoute =
    isWorkbenchRoute ||
    location.pathname.startsWith('/admin') ||
    location.pathname.startsWith('/diagnostics');

  useEffect(() => {
    const onOpenTicket = (ev: Event) => {
      const detail = (ev as CustomEvent<{ ticketId?: string }>).detail;
      if (detail?.ticketId) {
        navigate('/tickets', { state: { openTicketId: detail.ticketId, ts: Date.now() } });
      }
    };
    window.addEventListener('quesail:open-ticket', onOpenTicket);
    return () => window.removeEventListener('quesail:open-ticket', onOpenTicket);
  }, [navigate]);

  const handleNewQueryClick = () => {
    if (isWorkbenchRoute) {
      triggerNewQuery();
    } else {
      navigate('/', { state: { newQuery: true } });
    }
  };

  const handleCommandPaletteClick = () => {
    if (isWorkbenchRoute) {
      window.dispatchEvent(new CustomEvent('quesail:open-palette'));
    } else {
      navigate('/', { state: { openPalette: true } });
    }
  };

  const handleSshOpsClick = () => {
    if (isWorkbenchRoute) {
      window.dispatchEvent(new CustomEvent('quesail:open-ssh-ops'));
    } else {
      navigate('/', { state: { openSshOps: true } });
    }
  };

  const handleAiClick = () => {
    if (isWorkbenchRoute) {
      window.dispatchEvent(new CustomEvent('quesail:open-ai'));
    } else {
      navigate('/', { state: { openAi: true } });
    }
  };

  const handleOpenWorkbenchTool = (
    tool:
      | 'query_library'
      | 'er_diagram'
      | 'schema_compare'
      | 'data_generator'
      | 'data_compare'
      | 'object_search'
      | 'migration'
      | 'data_tasks'
  ) => {
    if (isWorkbenchRoute) {
      window.dispatchEvent(new CustomEvent('quesail:open-tool', { detail: { tool } }));
    } else {
      navigate('/', { state: { openTool: tool } });
    }
  };

  const workbenchToolsMenuItems: MenuProps['items'] = [
    {
      key: 'query_library',
      icon: <BookOutlined />,
      label: '查询库',
      onClick: () => handleOpenWorkbenchTool('query_library')
    },
    {
      key: 'object_search',
      icon: <SearchOutlined />,
      label: '全局对象搜索',
      onClick: () => handleOpenWorkbenchTool('object_search')
    },
    {
      key: 'er_diagram',
      icon: <DeploymentUnitOutlined />,
      label: 'ER 模型图',
      onClick: () => handleOpenWorkbenchTool('er_diagram')
    },
    {
      key: 'schema_compare',
      icon: <DiffOutlined />,
      label: '结构对比与同步',
      onClick: () => handleOpenWorkbenchTool('schema_compare')
    },
    {
      key: 'data_compare',
      icon: <SwapOutlined />,
      label: '数据对比与同步',
      onClick: () => handleOpenWorkbenchTool('data_compare')
    },
    {
      key: 'migration',
      icon: <CloudSyncOutlined />,
      label: '异构迁移与评估',
      onClick: () => handleOpenWorkbenchTool('migration')
    },
    {
      key: 'data_tasks',
      icon: <BranchesOutlined />,
      label: '数据任务与血缘',
      onClick: () => handleOpenWorkbenchTool('data_tasks')
    },
    {
      key: 'data_generator',
      icon: <ExperimentOutlined />,
      label: '数据生成器',
      onClick: () => handleOpenWorkbenchTool('data_generator')
    },
    { type: 'divider' },
    {
      key: 'ai_assistant',
      icon: <RobotOutlined />,
      label: 'AI SQL 助手',
      onClick: handleAiClick
    },
    {
      key: 'cmd_palette',
      icon: <SearchOutlined />,
      label: '命令面板 (⌘K)',
      onClick: handleCommandPaletteClick
    },
    { type: 'divider' },
    {
      key: 'preferences',
      icon: <SettingOutlined />,
      label: '首选项',
      onClick: () => navigate('/preferences')
    },
    ...(canAccessAdmin
      ? [
          {
            key: 'drivers',
            icon: <ApiOutlined />,
            label: '驱动与运行时',
            onClick: () => navigate('/admin', { state: { tab: 'drivers' } })
          }
        ]
      : [])
  ];

  const connectionMenuItems: MenuProps['items'] = [
    ...(canManageAssets
      ? [
          {
            key: 'new-conn',
            icon: <PlusOutlined />,
            label: '新建连接',
            onClick: () => navigate('/admin', { state: { tab: 'assets', openCreateAsset: true } })
          },
          {
            key: 'import-quesail',
            icon: <ImportOutlined />,
            label: '导入本地 Quesail 连接',
            onClick: () => setImportModalOpen(true)
          },
          { type: 'divider' as const },
          {
            key: 'manage-conn',
            icon: <SettingOutlined />,
            label: '管理连接',
            onClick: () => navigate('/admin', { state: { tab: 'assets' } })
          },
          {
            key: 'drivers-runtime',
            icon: <ApiOutlined />,
            label: '驱动与运行时',
            onClick: () => navigate('/admin', { state: { tab: 'drivers' } })
          }
        ]
      : [
          {
            key: 'request-access',
            icon: <SafetyCertificateOutlined />,
            label: '申请数据库权限',
            onClick: () => setAccessRequestModalOpen(true)
          }
        ])
  ];

  const isSqlite = health?.sqliteSingleNodeWarning || health?.dbDriver === 'sqlite';

  return (
    <Layout style={{ height: '100vh', width: '100%', overflow: 'hidden', display: 'flex', flexDirection: 'row' }}>
      <div style={{ flex: 1, minWidth: 0, height: '100%', display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
      {/* Top QuickEntryBar (Desktop Quesail Qt Ribbon Style) */}
      <header className="qs-quick-bar">
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            gap: 4,
            minWidth: 0,
            flex: 1,
            height: '100%',
            paddingRight: 8,
            overflowX: 'auto',
            overflowY: 'hidden'
          }}
        >
          <div
            onClick={() => navigate('/')}
            style={{
              display: 'flex',
              alignItems: 'center',
              gap: 6,
              padding: '0 6px',
              cursor: 'pointer',
              flexShrink: 0
            }}
            title="Quesail Platform"
          >
            <img src="/quesail-logo.svg" alt="Quesail" style={{ width: 24, height: 24, flexShrink: 0 }} />
          </div>

          <Dropdown menu={{ items: connectionMenuItems }} trigger={['click']}>
            <button type="button" className="qs-quick-btn">
              <LinkOutlined style={{ fontSize: 15, color: themeSpec.colors.accent }} />
              <span>连接</span>
            </button>
          </Dropdown>

          {hasSqlAsset && (
            <Tooltip title="新建 SQL 查询">
              <button type="button" className="qs-quick-btn" onClick={handleNewQueryClick}>
                <ConsoleSqlOutlined style={{ fontSize: 15, color: themeSpec.colors.accent }} />
                <span>新建查询</span>
              </button>
            </Tooltip>
          )}

          <Dropdown menu={{ items: workbenchToolsMenuItems }} trigger={['click']}>
            <button type="button" className="qs-quick-btn">
              <AppstoreOutlined style={{ fontSize: 15, color: themeSpec.colors.accent }} />
              <span>工具</span>
            </button>
          </Dropdown>

          <button type="button" className="qs-quick-btn" onClick={handleAiClick}>
            <RobotOutlined style={{ fontSize: 15, color: themeSpec.colors.accent }} />
            <span>AI 助手</span>
          </button>

          <div
            style={{
              width: 1,
              height: 28,
              background: themeSpec.colors.borderSubtle,
              margin: '0 4px',
              flexShrink: 0
            }}
          />

          {navItems.map((item) => {
            const active = selectedKey === item.key;
            const pendingCount =
              item.key === '/tickets'
                ? pendingApprovalCount + unreadRejectedTicketCount
                : item.key === '/admin'
                ? pendingAccessRequestCount
                : 0;
            const tooltipTitle =
              item.key === '/admin'
                ? `您有 ${pendingAccessRequestCount} 条待处理的库权限申请`
                : item.key === '/tickets'
                ? [
                    pendingApprovalCount > 0 ? `${pendingApprovalCount} 条待审批工单` : '',
                    unreadRejectedTicketCount > 0 ? `${unreadRejectedTicketCount} 条被驳回工单未读` : ''
                  ]
                    .filter(Boolean)
                    .join('，') || '工单审批'
                : item.label;
            const btn = (
              <button
                key={item.key}
                type="button"
                className="qs-quick-btn"
                data-active={active ? 'true' : 'false'}
                onClick={() => (item.key === '/ops' ? handleSshOpsClick() : navigate(item.key))}
                style={
                  active
                    ? {
                        backgroundColor: themeSpec.colors.accentSoft,
                        borderColor: themeSpec.colors.accentBorder,
                        color: themeSpec.colors.accent
                      }
                    : undefined
                }
              >
                <span style={{ color: active ? themeSpec.colors.accent : themeSpec.colors.textSecondary, lineHeight: 1 }}>
                  {item.icon}
                </span>
                <span>{item.label}</span>
              </button>
            );
            if (pendingCount <= 0) {
              return btn;
            }
            return (
              <Tooltip key={item.key} title={tooltipTitle}>
                <Badge
                  count={pendingCount}
                  size="small"
                  overflowCount={99}
                  color={themeSpec.colors.danger}
                  style={{ backgroundColor: themeSpec.colors.danger }}
                  offset={[-5, 6]}
                >
                  {btn}
                </Badge>
              </Tooltip>
            );
          })}
        </div>

        <Space size={8} style={{ flexShrink: 0 }}>
          <Tooltip title={unreadNotificationCount > 0 ? `消息中心（${unreadNotificationCount} 条未读）` : '消息中心'}>
            <Badge
              count={unreadNotificationCount}
              size="small"
              overflowCount={99}
              color={themeSpec.colors.danger}
              style={{ backgroundColor: themeSpec.colors.danger }}
              offset={[-2, 4]}
            >
              <Button
                size="small"
                type="text"
                icon={<BellOutlined />}
                aria-label="消息中心"
                onClick={() => setNotificationDrawerOpen(true)}
              />
            </Badge>
          </Tooltip>

          <Tooltip title="首选项">
            <Button
              size="small"
              type={location.pathname.startsWith('/preferences') ? 'primary' : 'text'}
              ghost={location.pathname.startsWith('/preferences')}
              icon={<SettingOutlined />}
              aria-label="首选项"
              onClick={() => navigate('/preferences')}
            />
          </Tooltip>

          <Tooltip title="GitHub 项目地址">
            <Button
              size="small"
              type="text"
              icon={<GithubOutlined />}
              aria-label="GitHub 项目地址"
              href="https://github.com/duhbbx/Quesail"
              target="_blank"
              rel="noopener noreferrer"
            />
          </Tooltip>

          <Dropdown
            menu={{
              items: [
                {
                  key: 'theme-submenu',
                  icon: <BgColorsOutlined />,
                  label: '背景主题',
                  children: Object.values(QUESAIL_THEMES).map((th) => ({
                    key: `theme-${th.id}`,
                    icon: themeId === th.id ? <CheckOutlined style={{ color: themeSpec.colors.accent }} /> : <span style={{ display: 'inline-block', width: 14 }} />,
                    label: lang === 'en_US' ? th.nameEn : th.nameZh,
                    onClick: () => setThemeId(th.id as QuesailThemeId)
                  }))
                },
                {
                  key: 'lang-submenu',
                  icon: <GlobalOutlined />,
                  label: t('layout.language'),
                  children: (
                    [
                      ['zh_CN', '简体中文'],
                      ['zh_TW', '繁體中文'],
                      ['en_US', 'English'],
                      ['ja_JP', '日本語']
                    ] as const
                  ).map(([code, lbl]) => ({
                    key: `lang-${code}`,
                    icon: lang === code ? <CheckOutlined style={{ color: themeSpec.colors.accent }} /> : <span style={{ display: 'inline-block', width: 14 }} />,
                    label: lbl,
                    onClick: () => setLang(code as AppLanguage)
                  }))
                },
                { type: 'divider' },
                {
                  key: 'mobile-approve',
                  icon: <FileTextOutlined />,
                  label: t('nav.mobileApprove'),
                  onClick: () => navigate('/m/tickets')
                },
                {
                  key: 'preferences',
                  icon: <SettingOutlined />,
                  label: t('nav.preferences'),
                  onClick: () => navigate('/preferences')
                },
                {
                  key: 'change-password',
                  icon: <KeyOutlined />,
                  label: t('layout.changePassword'),
                  onClick: () => setChangePasswordModalOpen(true)
                },
                { type: 'divider' },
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
            <Space size={6} style={{ cursor: 'pointer', padding: '2px 4px', borderRadius: 6 }}>
              <Avatar
                size={24}
                icon={<UserOutlined />}
                style={{ backgroundColor: themeSpec.colors.accent }}
              />
              <Typography.Text style={{ fontSize: 12.5, maxWidth: 110 }} ellipsis>
                {user?.displayName || user?.username}
              </Typography.Text>
            </Space>
          </Dropdown>
        </Space>
      </header>

      {/* Center Content */}
      <Content
        style={
          isFullBleedRoute
            ? {
                padding: 0,
                overflow: 'hidden',
                display: 'flex',
                flexDirection: 'column',
                flex: 1,
                minWidth: 0,
                minHeight: 0
              }
            : {
                padding: 12,
                overflow: 'auto',
                display: 'flex',
                flexDirection: 'column',
                flex: 1,
                minWidth: 0,
                minHeight: 0
              }
        }
      >
        <Outlet />
      </Content>

      {/* Bottom StatusBar */}
      <footer className="qs-status-bar">
        <Space size={8} style={{ minWidth: 0, overflow: 'hidden' }}>
          <Space size={5} style={{ minWidth: 0 }}>
            <ApiOutlined style={{ color: activeAsset ? themeSpec.colors.success : themeSpec.colors.textMuted }} />
            <Typography.Text style={{ fontSize: 11.5 }} ellipsis>
              {activeAsset
                ? `${activeAsset.assetName} · ${activeAsset.driverKey} · ${
                    activeAsset.endpointHidden || !activeAsset.host
                      ? '地址已隐藏'
                      : activeAsset.port > 0
                      ? `${activeAsset.host}:${activeAsset.port}`
                      : activeAsset.host
                  }`
                : '未选择连接'}
            </Typography.Text>
          </Space>

          {health?.dbDriver && (
            <Tooltip title={isSqlite ? t('common.sqliteWarning') : `MetaDB: ${health.dbDriver}`}>
              <Tag
                color={isSqlite ? 'warning' : 'default'}
                style={{ margin: 0, fontSize: 11, lineHeight: '16px', padding: '0 6px', cursor: 'help' }}
              >
                MetaDB: {health.dbDriver.toUpperCase()}
              </Tag>
            </Tooltip>
          )}

          <Tag
            color={health?.workerStatus && health.workerStatus !== 'ok' ? 'warning' : 'success'}
            style={{ margin: 0, fontSize: 11, lineHeight: '16px', padding: '0 6px' }}
          >
            {health?.workerStatus ? `Worker: ${health.workerStatus}` : 'Worker OK'}
          </Tag>
        </Space>

        <Space size={8} style={{ flexShrink: 0 }}>
          <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
            共 {assets.length} 个连接
          </Typography.Text>
          {activeAsset && <EnvBadge env={activeAsset.envTier} style={{ fontSize: 11, lineHeight: '16px', padding: '0 6px' }} />}
          <Button
            size="small"
            type="text"
            icon={<SearchOutlined style={{ fontSize: 11 }} />}
            onClick={handleCommandPaletteClick}
            style={{
              height: 20,
              padding: '0 6px',
              fontSize: 11,
              color: themeSpec.colors.accentText,
              backgroundColor: themeSpec.colors.accentSoft,
              border: `1px solid ${themeSpec.colors.accentBorder}`
            }}
          >
            ⌘K
          </Button>
        </Space>
      </footer>
      </div>
      <div id="qs-ai-dock-host" style={{ display: 'flex', flexShrink: 0, height: '100%', minHeight: 0 }} />

      {canManageAssets && <ImportQuesailModal />}
      <RequestAccessModal />
      <SubmitTicketModal />
      <ChangePasswordModal
        open={changePasswordModalOpen}
        onClose={() => setChangePasswordModalOpen(false)}
      />
      <NotificationCenterDrawer
        open={notificationDrawerOpen}
        onClose={() => setNotificationDrawerOpen(false)}
      />
    </Layout>
  );
};
