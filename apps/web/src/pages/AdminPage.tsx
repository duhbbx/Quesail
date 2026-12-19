import React, { useEffect, useMemo, useRef, useState } from 'react';
import { useLocation, useNavigate } from 'react-router-dom';
import {
  Alert,
  Badge,
  Button,
  Card,
  Checkbox,
  Descriptions,
  Form,
  Input,
  InputNumber,
  Menu,
  Modal,
  Popconfirm,
  Progress,
  Result,
  Segmented,
  Select,
  Slider,
  Space,
  Statistic,
  Switch,
  Table,
  Tag,
  Tooltip,
  Typography,
  Watermark,
  message
} from 'antd';
import type { MenuProps } from 'antd';
import {
  ApiOutlined, BellOutlined, BgColorsOutlined, BranchesOutlined, CheckCircleOutlined, CloseCircleOutlined,
  CloudDownloadOutlined, CloudServerOutlined, CodeOutlined, CopyOutlined, DashboardOutlined, DatabaseOutlined,
  DeleteOutlined, EditOutlined, FireOutlined, FolderOutlined, ImportOutlined, KeyOutlined, LockOutlined,
  PlusOutlined, RadarChartOutlined, ReloadOutlined, RobotOutlined, SafetyCertificateOutlined, SafetyOutlined,
  SaveOutlined, SearchOutlined, SendOutlined, SettingOutlined, StopOutlined, TeamOutlined, ThunderboltOutlined, UserOutlined
} from '@ant-design/icons';
import { api } from '../api/client';
import { sqlLspClient } from '../api/sqlLspClient';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import type {
  AssetDiagnosticResult,
  AssetItem,
  DesktopSyncBundle,
  EnvPolicyItem,
  HaClusterStatus,
  MfaSetupResponse,
  MfaStatusResponse,
  NotificationChannel,
  ProjectItem,
  RoleItem,
  RolePermissionMatrix,
  SshCmdRule,
  UserItem,
  WatermarkStyleConfig,
  WatermarkTone
} from '../types/api';
import { CodeMirrorEditor } from '../components/CodeMirrorEditor';
import { DriverManagerPanel } from '../components/admin/DriverManagerPanel';
import { AssetConnectionModal } from '../components/admin/AssetConnectionModal';
import { UserGrantsDrawer } from '../components/admin/UserGrantsDrawer';
import { AccessRequestsPanel } from '../components/admin/AccessRequestsPanel';
import { SqlLintRulesPanel } from '../components/admin/SqlLintRulesPanel';
import { SensitiveDataPanel } from '../components/admin/SensitiveDataPanel';
import { BreakGlassPanel } from '../components/admin/BreakGlassPanel';
import { NotificationChannelsPanel } from '../components/admin/NotificationChannelsPanel';
import { WireProxyEdgePanel } from '../components/admin/WireProxyEdgePanel';
import { GitOpsPanel } from '../components/admin/GitOpsPanel';
import { PamVaultPanel } from '../components/admin/PamVaultPanel';
import { BackupDrillPanel } from '../components/admin/BackupDrillPanel';
import { KmsVaultPanel } from '../components/admin/KmsVaultPanel';
import { SsoSecurityPanel } from '../components/admin/SsoSecurityPanel';
import { DataAccessPolicyPanel } from '../components/admin/DataAccessPolicyPanel';
import { OpenApiExplorerPanel } from '../components/admin/OpenApiExplorerPanel';
import { AiModelAdminPanel } from '../components/admin/AiModelAdminPanel';
import { McpGovernancePanel } from '../components/admin/McpGovernancePanel';
import { showErrorModal } from '../components/ErrorDialog';
import { validateStrongPassword } from '../components/ChangePasswordModal';
import { DbDriverIcon } from '../components/DbDriverIcon';
import { EnvBadge } from '../components/EnvBadge';
import {
  DEFAULT_WATERMARK_STYLE,
  buildWatermarkLines,
  normalizeWatermarkStyle,
  resolveWatermarkColor,
  withWatermarkStyle
} from '../utils/watermark';

function generateStrongInitialPassword(length = 16): string {
  const upper = 'ABCDEFGHJKLMNPQRSTUVWXYZ';
  const lower = 'abcdefghijkmnopqrstuvwxyz';
  const digits = '23456789';
  const symbols = '!@#$%^&*-_=+?';
  const all = upper + lower + digits + symbols;
  const chars: string[] = [];
  const randBytes = new Uint32Array(length * 2);
  crypto.getRandomValues(randBytes);
  let idx = 0;
  const pick = (set: string) => set[randBytes[idx++ % randBytes.length] % set.length];
  [upper, lower, digits, symbols].forEach((set) => {
    for (let i = 0; i < 3; i++) chars.push(pick(set));
  });
  while (chars.length < length) chars.push(pick(all));
  for (let i = chars.length - 1; i > 0; i--) {
    const j = randBytes[(idx++ + i) % randBytes.length] % (i + 1);
    const tmp = chars[i];
    chars[i] = chars[j];
    chars[j] = tmp;
  }
  return chars.join('');
}

const ALL_MENUS = [
  { label: 'SQL 工作台', value: 'workbench' },
  { label: '工单中心', value: 'tickets' },
  { label: '审批流编排', value: 'workflows' },
  { label: '健康巡检与慢 SQL', value: 'diagnostics' },
  { label: 'SSH / SFTP / 运维', value: 'ops' },
  { label: '审计与录屏回放', value: 'audit' },
  { label: '治理后台', value: 'admin' }
];

export const AdminPage: React.FC = () => {
  const location = useLocation();
  const navigate = useNavigate();
  const {
    user,
    assets: appAssets,
    projects: appProjects,
    themeSpec,
    refreshAssets,
    refreshProjects,
    refreshEnvPolicies,
    pendingAccessRequestCount,
    refreshPendingAccessRequestCount,
    setImportModalOpen,
    hasCapability,
    canAccessAdmin
  } = useApp();
  const { t } = useI18n();
  const canManageAssets = hasCapability('assets:manage');

  const [activeTab, setActiveTab] = useState<string>('users');
  const [driverFilterKey, setDriverFilterKey] = useState<string | undefined>(undefined);
  const [users, setUsers] = useState<UserItem[]>([]);
  const [roles, setRoles] = useState<RoleItem[]>([]);
  const [projects, setProjects] = useState<ProjectItem[]>([]);
  const [assets, setAssets] = useState<AssetItem[]>([]);
  const [envPolicies, setEnvPolicies] = useState<EnvPolicyItem[]>([]);
  const [sshRules, setSshRules] = useState<SshCmdRule[]>([]);

  // Modals & Drawers
  const [userModalOpen, setUserModalOpen] = useState(false);
  const [editingUser, setEditingUser] = useState<UserItem | null>(null);
  const [grantDrawerUser, setGrantDrawerUser] = useState<UserItem | null>(null);
  const [userSaving, setUserSaving] = useState(false);
  const [userForm] = Form.useForm();
  const userAuthSource = Form.useWatch('authSource', userForm);
  const [diagByAsset, setDiagByAsset] = useState<Record<string, AssetDiagnosticResult>>({});
  const [probingAssetIds, setProbingAssetIds] = useState<Record<string, boolean>>({});
  const [testingAssetIds, setTestingAssetIds] = useState<Record<string, boolean>>({});
  const [batchProbing, setBatchProbing] = useState(false);
  const [batchTesting, setBatchTesting] = useState(false);
  const [wmPreviewTier, setWmPreviewTier] = useState<'prod' | 'test' | 'dev'>('prod');
  const [savingEnvTier, setSavingEnvTier] = useState<string | null>(null);
  const [batchProgress, setBatchProgress] = useState<{
    mode: 'test' | 'probe';
    done: number;
    total: number;
    ok: number;
    fail: number;
  } | null>(null);
  const batchAbortRef = useRef(false);
  const [selectedAssetRowKeys, setSelectedAssetRowKeys] = useState<React.Key[]>([]);
  const [assetSearch, setAssetSearch] = useState('');
  const [assetKindFilter, setAssetKindFilter] = useState<string | undefined>(undefined);
  const [assetDriverFilter, setAssetDriverFilter] = useState<string | undefined>(undefined);
  const [assetEnvFilter, setAssetEnvFilter] = useState<string | undefined>(undefined);
  const [assetProjectFilter, setAssetProjectFilter] = useState<string | undefined>(undefined);
  const [assetStatusFilter, setAssetStatusFilter] = useState<
    'conn_ok' | 'conn_fail' | 'conn_untested' | 'ping_ok' | 'ping_fail' | 'driver_missing' | 'no_secret' | undefined
  >(undefined);
  const [editingRole, setEditingRole] = useState<RoleItem | null>(null);
  const [projModalOpen, setProjModalOpen] = useState(false);
  const [projForm] = Form.useForm();
  const [assetModalOpen, setAssetModalOpen] = useState(false);
  const [editingAsset, setEditingAsset] = useState<AssetItem | null>(null);
  const [ruleModalOpen, setRuleModalOpen] = useState(false);
  const [ruleForm] = Form.useForm();

  // Group 5 sub-tabs state
  const [channels, setChannels] = useState<NotificationChannel[]>([]);
  const [channelModalOpen, setChannelModalOpen] = useState(false);
  const [editingChannel, setEditingChannel] = useState<NotificationChannel | null>(null);
  const [channelForm] = Form.useForm();

  const [mfaStatus, setMfaStatus] = useState<MfaStatusResponse | null>(null);
  const [mfaSetupData, setMfaSetupData] = useState<MfaSetupResponse | null>(null);
  const [mfaVerifyCode, setMfaVerifyCode] = useState('');
  const [mfaRecoveryCodes, setMfaRecoveryCodes] = useState<string[]>([]);
  const [mfaLoading, setMfaLoading] = useState(false);

  const [syncBundle, setSyncBundle] = useState<DesktopSyncBundle | null>(null);
  const [syncLoading, setSyncLoading] = useState(false);

  const [metricsText, setMetricsText] = useState('');
  const [haStatus, setHaStatus] = useState<HaClusterStatus | null>(null);
  const [metricsLoading, setMetricsLoading] = useState(false);

  const loadAll = async () => {
    const [u, r, p, a, ep, sr, chRes, mfaRes] = await Promise.all([
      api.listUsers().catch(() => ({ items: [] as UserItem[] })),
      api.listRoles().catch(() => ({ items: [] as RoleItem[] })),
      api.listProjects().catch(() => ({ items: [] as ProjectItem[] })),
      api.listAssets().catch(() => ({ items: [] as AssetItem[] })),
      api.listEnvPolicies().catch(() => ({ items: [] as EnvPolicyItem[] })),
      api.listSshCmdRules().catch(() => ({ items: [] as SshCmdRule[] })),
      api.listNotificationChannels().catch(() => ({ items: [] as NotificationChannel[] })),
      api.getMfaStatus().catch(() => null)
    ]);
    setUsers(u.items);
    setRoles(r.items);
    setProjects(p.items);
    setAssets(a.items);
    setDiagByAsset((prev) => {
      const next = { ...prev };
      a.items.forEach((it) => {
        if (it.lastDiag) {
          next[it.id] = it.lastDiag;
        }
      });
      return next;
    });
    setEnvPolicies(ep.items);
    setSshRules(sr.items);
    setChannels(chRes.items);
    setMfaStatus(mfaRes);
  };

  const loadDesktopSyncBundle = async () => {
    setSyncLoading(true);
    try {
      const bundle = await api.getDesktopSyncBundle();
      setSyncBundle(bundle);
    } catch (err) {
      showErrorModal({ key: 'admin-desktop-sync', title: '拉取桌面端同步包失败', error: err });
    } finally {
      setSyncLoading(false);
    }
  };

  const loadPrometheusMetrics = async () => {
    setMetricsLoading(true);
    try {
      const [txt, ha] = await Promise.all([
        api.getPrometheusMetrics(),
        api.getHaStatus().catch(() => null)
      ]);
      setMetricsText(txt);
      if (ha) setHaStatus(ha);
    } catch (err) {
      showErrorModal({ key: 'admin-metrics', title: '获取运行指标失败', error: err });
    } finally {
      setMetricsLoading(false);
    }
  };

  const parsedMetricsSummary = React.useMemo(() => {
    if (!metricsText) return [];
    const lines = metricsText
      .split('\n')
      .map((l) => l.trim())
      .filter((l) => l && !l.startsWith('#'));
    return lines.slice(0, 8).map((l) => {
      const lastSpace = l.lastIndexOf(' ');
      const name = lastSpace > 0 ? l.slice(0, lastSpace) : l;
      const val = lastSpace > 0 ? l.slice(lastSpace + 1) : '';
      return { name, val };
    });
  }, [metricsText]);

  useEffect(() => {
    if (!canAccessAdmin) return;
    void loadAll();
  }, [canAccessAdmin]);

  // Keep AdminPage lists synced when assets/projects change via ImportQuesailModal
  useEffect(() => {
    if (appAssets.length > 0) setAssets(appAssets);
  }, [appAssets]);

  useEffect(() => {
    if (appProjects.length > 0) setProjects(appProjects);
  }, [appProjects]);

  const openCreateAssetModal = () => {
    if (!canManageAssets) {
      message.warning('当前账号缺少资产管理权限 (assets:manage)');
      return;
    }
    setEditingAsset(null);
    setAssetModalOpen(true);
  };

  const openEditAssetModal = (asset: AssetItem) => {
    if (!canManageAssets) {
      message.warning('当前账号缺少资产管理权限 (assets:manage)');
      return;
    }
    setEditingAsset(asset);
    setAssetModalOpen(true);
  };

  const validatePasswordRule = (val: string) => {
    const err = validateStrongPassword(val);
    if (err) {
      return Promise.reject(new Error(err));
    }
    return Promise.resolve();
  };

  const openCreateUserModal = () => {
    setEditingUser(null);
    userForm.resetFields();
    userForm.setFieldsValue({
      authSource: 'local',
      mustResetPw: true,
      password: generateStrongInitialPassword(16),
      roleIds: []
    });
    setUserModalOpen(true);
  };

  const openEditUserModal = (u: UserItem) => {
    setEditingUser(u);
    userForm.resetFields();
    const matchedRoleIds = (u.roleIds && u.roleIds.length > 0 ? u.roleIds : u.roles || [])
      .map((ref) => {
        const byIdOrCode = roles.find((r) => r.id === ref || r.roleCode === ref);
        return byIdOrCode ? byIdOrCode.id : ref;
      })
      .filter(Boolean);
    userForm.setFieldsValue({
      username: u.username,
      displayName: u.displayName,
      email: u.email || '',
      authSource: u.authSource || 'local',
      isActive: u.isActive,
      mustResetPw: u.mustResetPw,
      roleIds: matchedRoleIds,
      resetPassword: ''
    });
    setUserModalOpen(true);
  };

  const handleSelectSection = (key: string) => {
    setActiveTab(key);
    if (key === 'desktop-sync' && !syncBundle) {
      void loadDesktopSyncBundle();
    } else if (key === 'metrics' && !metricsText) {
      void loadPrometheusMetrics();
    }
  };

  // Support navigation state from QuickEntryBar or CatalogTreePane
  useEffect(() => {
    if (!canAccessAdmin) return;
    const state = location.state as {
      tab?: string;
      driverKey?: string;
      openCreateAsset?: boolean;
      editAssetId?: string;
    } | null;
    if (!state) return;
    if (state.driverKey) {
      setDriverFilterKey(state.driverKey);
    }
    if (state.tab) {
      handleSelectSection(state.tab);
    }
    if (state.openCreateAsset) {
      handleSelectSection('assets');
      if (canManageAssets) {
        openCreateAssetModal();
      } else {
        message.warning('当前账号缺少资产管理权限 (assets:manage)');
      }
      navigate('.', { replace: true, state: null });
    } else if (state.editAssetId) {
      const target = assets.find((a) => a.id === state.editAssetId) || appAssets.find((a) => a.id === state.editAssetId);
      if (target) {
        handleSelectSection('assets');
        if (canManageAssets) {
          openEditAssetModal(target);
        } else {
          message.warning('当前账号缺少资产管理权限 (assets:manage)');
        }
        navigate('.', { replace: true, state: null });
      }
    } else if (state.tab) {
      navigate('.', { replace: true, state: null });
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [location.state, assets, appAssets, canManageAssets]);

  const saveRoleMatrix = async () => {
    if (!editingRole) return;
    await api.updateRole(editingRole.id, { roleName: editingRole.roleName, perms: editingRole.perms });
    message.success('四层 RBAC 权限矩阵已保存');
    setEditingRole(null);
    await loadAll();
  };

  const menuItems: MenuProps['items'] = useMemo(
    () => [
      {
        type: 'group',
        key: 'org-rbac',
        label: '组织与权限',
        children: [
          { key: 'users', icon: <UserOutlined />, label: t('admin.tabUsers') },
          {
            key: 'access-requests',
            icon: <SafetyCertificateOutlined />,
            label: (
              <Space size={6}>
                <span>库权限申请</span>
                {pendingAccessRequestCount > 0 && (
                  <Badge count={pendingAccessRequestCount} size="small" />
                )}
              </Space>
            )
          },
          { key: 'roles', icon: <TeamOutlined />, label: t('admin.tabRoles') },
          { key: 'projects', icon: <FolderOutlined />, label: t('admin.tabProjects') },
          { key: 'break-glass', icon: <FireOutlined />, label: '临时提权与紧急通道' },
          { key: 'pam', icon: <KeyOutlined />, label: 'PAM 改密托管' },
          { key: 'kms-iac', icon: <SafetyCertificateOutlined />, label: 'Vault 密钥托管与 IaC' }
        ]
      },
      {
        type: 'group',
        key: 'assets-security',
        label: '资产与安全策略',
        children: [
          { key: 'assets', icon: <DatabaseOutlined />, label: t('admin.tabAssets') },
          { key: 'drivers', icon: <ApiOutlined />, label: '驱动与运行时' },
          { key: 'wire-proxy-edge', icon: <CloudServerOutlined />, label: '零密码代理与内网网关' },
          { key: 'env-policies', icon: <SafetyOutlined />, label: t('admin.tabEnvPolicies') },
          { key: 'sensitive-data', icon: <LockOutlined />, label: '敏感数据与脱敏' },
          { key: 'data-access-policies', icon: <LockOutlined />, label: '行列级访问控制' },
          { key: 'sql-lint', icon: <CodeOutlined />, label: 'SQL 规范规则' },
          { key: 'gitops', icon: <BranchesOutlined />, label: 'GitOps 流水线' },
          { key: 'backup-drills', icon: <RadarChartOutlined />, label: '备份恢复演练' },
          { key: 'ssh-rules', icon: <CodeOutlined />, label: t('admin.tabSshRules') }
        ]
      },
      {
        type: 'group',
        key: 'notify-auth',
        label: '通知与认证',
        children: [
          { key: 'notifications', icon: <BellOutlined />, label: '通知渠道' },
          { key: 'sso-security', icon: <SafetyCertificateOutlined />, label: 'SSO 与安全风控' },
          { key: 'mfa', icon: <SafetyCertificateOutlined />, label: 'MFA 二次验证' }
        ]
      },
      {
        type: 'group',
        key: 'ai-mcp',
        label: 'AI 与 MCP 治理',
        children: [
          { key: 'ai-models', icon: <RobotOutlined />, label: 'AI 模型配置' },
          { key: 'mcp-governance', icon: <ApiOutlined />, label: 'MCP 与连接权限' }
        ]
      },
      {
        type: 'group',
        key: 'platform-ops',
        label: '系统与可观测',
        children: [
          { key: 'desktop-sync', icon: <CloudDownloadOutlined />, label: '桌面端同步包' },
          { key: 'metrics', icon: <DashboardOutlined />, label: 'Prometheus 指标' },
          { key: 'openapi', icon: <ApiOutlined />, label: 'OpenAPI 接口文档' }
        ]
      }
    ],
    [t, pendingAccessRequestCount]
  );

  const handleProbeSingleAsset = async (asset: AssetItem) => {
    setProbingAssetIds((prev) => ({ ...prev, [asset.id]: true }));
    try {
      const diag = await api.probeAsset(asset.id);
      setDiagByAsset((prev) => ({ ...prev, [asset.id]: diag }));
      if (diag.ok) {
        message.success(`${asset.assetName}: ${diag.message}`);
      } else {
        showErrorModal({
          key: `admin-probe:${asset.id}`,
          title: `${asset.assetName} 网络探测未通过`,
          error: diag.message || '网络探测未通过',
          asset,
          canManageAssets,
          onEditAsset: canManageAssets ? openEditAssetModal : undefined,
          onOpenDrivers: (drvKey) => {
            setDriverFilterKey(drvKey || asset.driverKey);
            handleSelectSection('drivers');
          }
        });
      }
    } catch (err) {
      showErrorModal({
        key: `admin-probe:${asset.id}`,
        title: `${asset.assetName} 网络探测失败`,
        error: err,
        asset,
        canManageAssets,
        onEditAsset: canManageAssets ? openEditAssetModal : undefined
      });
    } finally {
      setProbingAssetIds((prev) => ({ ...prev, [asset.id]: false }));
    }
  };

  const handleTestSingleAsset = async (asset: AssetItem) => {
    setTestingAssetIds((prev) => ({ ...prev, [asset.id]: true }));
    try {
      const diag = await api.testAsset(asset.id);
      setDiagByAsset((prev) => ({ ...prev, [asset.id]: diag }));
      if (diag.ok) {
        message.success(`${asset.assetName}: ${diag.message}${diag.latencyMs ? ` (${diag.latencyMs}ms)` : ''}`);
      } else {
        showErrorModal({
          key: `admin-test:${asset.id}`,
          title: `${asset.assetName} 连接测试未通过`,
          error: diag.message || '连接测试未通过',
          asset,
          canManageAssets,
          onEditAsset: canManageAssets ? openEditAssetModal : undefined,
          onOpenDrivers: (drvKey) => {
            setDriverFilterKey(drvKey || asset.driverKey);
            handleSelectSection('drivers');
          }
        });
      }
    } catch (err) {
      showErrorModal({
        key: `admin-test:${asset.id}`,
        title: `${asset.assetName} 连接测试失败`,
        error: err,
        asset,
        canManageAssets,
        onEditAsset: canManageAssets ? openEditAssetModal : undefined,
        onOpenDrivers: (drvKey) => {
          setDriverFilterKey(drvKey || asset.driverKey);
          handleSelectSection('drivers');
        }
      });
    } finally {
      setTestingAssetIds((prev) => ({ ...prev, [asset.id]: false }));
    }
  };

  const projectNameById = useMemo(() => {
    const map = new Map<string, string>();
    projects.forEach((p) => map.set(p.id, p.projName));
    return map;
  }, [projects]);

  const assetDriverOptions = useMemo(() => {
    const counts = new Map<string, number>();
    assets.forEach((a) => {
      const k = (a.driverKey || '').trim();
      if (!k) return;
      counts.set(k, (counts.get(k) || 0) + 1);
    });
    return Array.from(counts.entries())
      .sort(([a], [b]) => a.localeCompare(b))
      .map(([drv, count]) => ({ value: drv, label: `${drv} (${count})` }));
  }, [assets]);

  const filteredAssets = useMemo(() => {
    const q = assetSearch.trim().toLowerCase();
    return assets.filter((a) => {
      if (assetKindFilter && a.assetKind !== assetKindFilter) return false;
      if (assetDriverFilter && a.driverKey !== assetDriverFilter) return false;
      if (assetEnvFilter && a.envTier !== assetEnvFilter) return false;
      if (assetProjectFilter) {
        if (assetProjectFilter === '__none__') {
          if (a.projectId && projectNameById.has(a.projectId)) return false;
        } else if (a.projectId !== assetProjectFilter) {
          return false;
        }
      }
      if (assetStatusFilter) {
        const diag = diagByAsset[a.id];
        const drv = diag?.driver || a.driverInfo;
        const isLocal = ['sqlite', 'duckdb'].includes((a.driverKey || '').toLowerCase());
        switch (assetStatusFilter) {
          case 'conn_ok':
            if (!diag?.connTested || !diag.connOk) return false;
            break;
          case 'conn_fail':
            if (!diag?.connTested || diag.connOk) return false;
            break;
          case 'conn_untested':
            if (diag?.connTested) return false;
            break;
          case 'ping_ok':
            if (!diag?.pingOk) return false;
            break;
          case 'ping_fail':
            if (!diag || diag.pingOk) return false;
            break;
          case 'driver_missing':
            if (!drv || drv.hasDriver) return false;
            break;
          case 'no_secret':
            if (a.hasSecret !== false || isLocal) return false;
            break;
          default:
            break;
        }
      }
      if (!q) return true;
      const projName = a.projectId ? projectNameById.get(a.projectId) || '' : '';
      const haystack = [
        a.assetName,
        a.driverKey,
        a.assetKind,
        a.envTier,
        a.endpointHidden ? '' : a.host,
        !a.endpointHidden && a.port > 0 ? String(a.port) : '',
        a.dbName || '',
        a.username || '',
        projName
      ]
        .join(' ')
        .toLowerCase();
      return haystack.includes(q);
    });
  }, [
    assets,
    assetSearch,
    assetKindFilter,
    assetDriverFilter,
    assetEnvFilter,
    assetProjectFilter,
    assetStatusFilter,
    diagByAsset,
    projectNameById
  ]);

  const hasAssetFilters = Boolean(
    assetSearch.trim() ||
      assetKindFilter ||
      assetDriverFilter ||
      assetEnvFilter ||
      assetProjectFilter ||
      assetStatusFilter
  );

  const selectedAssetsList = useMemo(() => {
    if (selectedAssetRowKeys.length === 0) return [];
    const selectedSet = new Set(selectedAssetRowKeys.map(String));
    return assets.filter((a) => selectedSet.has(a.id));
  }, [assets, selectedAssetRowKeys]);

  const assetDiagSummary = useMemo(() => {
    let connOk = 0;
    let connFail = 0;
    let connUntested = 0;
    let driverMissing = 0;
    filteredAssets.forEach((a) => {
      const diag = diagByAsset[a.id];
      const drv = diag?.driver || a.driverInfo;
      if (drv && !drv.hasDriver) driverMissing += 1;
      if (!diag || !diag.connTested) {
        connUntested += 1;
      } else if (diag.connOk) {
        connOk += 1;
      } else {
        connFail += 1;
      }
    });
    return { connOk, connFail, connUntested, driverMissing };
  }, [filteredAssets, diagByAsset]);

  const resetAssetFilters = () => {
    setAssetSearch('');
    setAssetKindFilter(undefined);
    setAssetDriverFilter(undefined);
    setAssetEnvFilter(undefined);
    setAssetProjectFilter(undefined);
    setAssetStatusFilter(undefined);
  };

  const runBatchAssetDiagnostics = async (includeConnTest: boolean) => {
    const targets = selectedAssetsList.length > 0 ? selectedAssetsList : filteredAssets;
    if (targets.length === 0) {
      message.info('当前没有可检测的资产');
      return;
    }

    batchAbortRef.current = false;
    const setBusy = includeConnTest ? setBatchTesting : setBatchProbing;
    const setRowBusy = includeConnTest ? setTestingAssetIds : setProbingAssetIds;
    const mode: 'test' | 'probe' = includeConnTest ? 'test' : 'probe';
    const chunkSize = includeConnTest ? 8 : 16;

    setBusy(true);
    setBatchProgress({ mode, done: 0, total: targets.length, ok: 0, fail: 0 });

    let done = 0;
    let okCount = 0;
    let failCount = 0;
    let aborted = false;

    try {
      for (let i = 0; i < targets.length; i += chunkSize) {
        if (batchAbortRef.current) {
          aborted = true;
          break;
        }
        const chunk = targets.slice(i, i + chunkSize);
        const ids = chunk.map((a) => a.id);
        setRowBusy((prev) => {
          const next = { ...prev };
          ids.forEach((id) => {
            next[id] = true;
          });
          return next;
        });

        try {
          const res = await api.batchProbeAssets({ assetIds: ids, includeConnTest });
          const items = res.items || {};
          setDiagByAsset((prev) => ({ ...prev, ...items }));
          chunk.forEach((a) => {
            const d = items[a.id];
            const passed = includeConnTest ? Boolean(d?.connOk) : Boolean(d?.pingOk && d?.driver?.hasDriver);
            if (passed) {
              okCount += 1;
            } else {
              failCount += 1;
            }
          });
          done += chunk.length;
          setBatchProgress({ mode, done, total: targets.length, ok: okCount, fail: failCount });
        } finally {
          setRowBusy((prev) => {
            const next = { ...prev };
            ids.forEach((id) => {
              next[id] = false;
            });
            return next;
          });
        }
      }

      if (aborted) {
        message.warning(
          `已中止批量${includeConnTest ? '连接测试' : '探测'}：已完成 ${done}/${targets.length}，成功 ${okCount}，失败 ${failCount}`
        );
      } else if (failCount > 0) {
        message.warning(
          `批量${includeConnTest ? '连接测试' : '探测'}完成：共 ${targets.length} 个，成功 ${okCount} 个，失败 ${failCount} 个`
        );
      } else {
        message.success(
          `批量${includeConnTest ? '连接测试' : '探测'}完成：${targets.length} 个资产全部通过`
        );
      }
    } catch (err) {
      showErrorModal({
        key: includeConnTest ? 'admin-batch-test' : 'admin-batch-probe',
        title: includeConnTest ? '批量连接测试失败' : '批量资产探测失败',
        error: err
      });
    } finally {
      setBusy(false);
    }
  };

  const handleBatchProbe = () => runBatchAssetDiagnostics(false);
  const handleBatchTestConnections = () => runBatchAssetDiagnostics(true);

  const renderActiveSection = () => {
    switch (activeTab) {
      case 'users':
        return (
          <Card
            size="small"
            title={t('admin.tabUsers')}
            extra={
              <Button type="primary" size="small" icon={<PlusOutlined />} onClick={openCreateUserModal}>
                新建用户
              </Button>
            }
          >
            <Table
              rowKey="id"
              size="small"
              scroll={{ x: 'max-content' }}
              dataSource={users}
              columns={[
                { title: '用户名', dataIndex: 'username' },
                { title: '显示名称', dataIndex: 'displayName' },
                {
                  title: '邮箱',
                  dataIndex: 'email',
                  render: (email?: string) =>
                    email ? (
                      <span className="qs-mono" style={{ fontSize: 12 }}>
                        {email}
                      </span>
                    ) : (
                      <Tag color="warning">未配置</Tag>
                    )
                },
                { title: '认证源', dataIndex: 'authSource', render: (s: string) => <Tag>{s.toUpperCase()}</Tag> },
                {
                  title: '密码状态',
                  dataIndex: 'mustResetPw',
                  render: (must: boolean) =>
                    must ? (
                      <Tag color="warning" icon={<KeyOutlined />}>
                        首次登录需改密
                      </Tag>
                    ) : (
                      <Tag color="success">正常</Tag>
                    )
                },
                {
                  title: '角色',
                  dataIndex: 'roleNames',
                  render: (names: string[] | undefined, u) => {
                    const labels =
                      names && names.length > 0
                        ? names
                        : (u.roleIds ?? u.roles ?? [])
                            .map((ref) => roles.find((r) => r.id === ref || r.roleCode === ref)?.roleName || ref)
                            .filter(Boolean);
                    if (labels.length === 0) {
                      return <Typography.Text type="secondary">未分配</Typography.Text>;
                    }
                    return (
                      <Space wrap size={4}>
                        {labels.map((n) => (
                          <Tag key={n} color="blue" style={{ marginInlineEnd: 0 }}>
                            {n}
                          </Tag>
                        ))}
                      </Space>
                    );
                  }
                },
                {
                  title: '启用',
                  dataIndex: 'isActive',
                  render: (active: boolean, u) => (
                    <Switch
                      size="small"
                      checked={active}
                      onChange={async (checked) => {
                        try {
                          await api.updateUser(u.id, { isActive: checked });
                          message.success(`已${checked ? '启用' : '停用'}用户 ${u.username}`);
                          await loadAll();
                        } catch (err) {
                          showErrorModal({ key: `admin-user-status:${u.id}`, title: '更新用户状态失败', error: err });
                        }
                      }}
                    />
                  )
                },
                {
                  title: t('common.actions'),
                  render: (_, u) => (
                    <Space size={6}>
                      <Button size="small" icon={<EditOutlined />} onClick={() => openEditUserModal(u)}>
                        编辑与授权
                      </Button>
                      <Button
                        size="small"
                        icon={<SafetyCertificateOutlined />}
                        onClick={() => setGrantDrawerUser(u)}
                      >
                        分配库权限
                      </Button>
                    </Space>
                  )
                }
              ]}
            />
          </Card>
        );
      case 'access-requests':
        return (
          <AccessRequestsPanel
            assets={assets}
            onPendingCountChange={() => void refreshPendingAccessRequestCount()}
          />
        );
      case 'roles':
        return (
          <Card
            size="small"
            title={t('admin.tabRoles')}
            extra={
              <Button
                type="primary"
                size="small"
                icon={<PlusOutlined />}
                onClick={async () => {
                  const created = await api.createRole({
                    roleCode: `custom_${Date.now().toString().slice(-4)}`,
                    roleName: '自定义业务角色'
                  });
                  await loadAll();
                  setEditingRole(created);
                }}
              >
                新建自定义角色
              </Button>
            }
          >
            <Table
              rowKey="id"
              size="small"
              scroll={{ x: 'max-content' }}
              dataSource={roles}
              columns={[
                { title: '角色标识', dataIndex: 'roleCode', render: (c: string) => <span className="qs-mono">{c}</span> },
                { title: '角色名称', dataIndex: 'roleName' },
                {
                  title: '类型',
                  dataIndex: 'isBuiltin',
                  render: (b: boolean) => <Tag color={b ? 'gold' : 'green'}>{b ? '内置' : '自定义'}</Tag>
                },
                {
                  title: '可访问菜单',
                  render: (_, r) => r.perms.menus.map((m) => <Tag key={m}>{m}</Tag>)
                },
                {
                  title: t('common.actions'),
                  render: (_, r) => (
                    <Button size="small" onClick={() => setEditingRole(JSON.parse(JSON.stringify(r)) as RoleItem)}>
                      配置四层权限矩阵
                    </Button>
                  )
                }
              ]}
            />
          </Card>
        );
      case 'projects':
        return (
          <Card
            size="small"
            title={t('admin.tabProjects')}
            extra={
              <Button type="primary" size="small" icon={<PlusOutlined />} onClick={() => setProjModalOpen(true)}>
                新建项目空间
              </Button>
            }
          >
            <Table
              rowKey="id"
              size="small"
              dataSource={projects}
              columns={[
                { title: '项目代码', dataIndex: 'projCode', render: (c: string) => <span className="qs-mono">{c}</span> },
                { title: '项目名称', dataIndex: 'projName' },
                { title: '说明', dataIndex: 'remark' },
                { title: '成员数', dataIndex: 'memberCount' }
              ]}
            />
          </Card>
        );
      case 'assets':
        return (
          <Card
            size="small"
            title={t('admin.tabAssets')}
            extra={
              <Space size={8} wrap>
                {canManageAssets && (
                  <Button
                    size="small"
                    icon={<ThunderboltOutlined />}
                    loading={batchTesting}
                    disabled={batchProbing || filteredAssets.length === 0}
                    onClick={() => void handleBatchTestConnections()}
                  >
                    {selectedAssetsList.length > 0
                      ? `一键测试已选 (${selectedAssetsList.length})`
                      : hasAssetFilters
                      ? `一键测试筛选 (${filteredAssets.length})`
                      : `一键测试连接 (${assets.length})`}
                  </Button>
                )}
                {canManageAssets && (batchTesting || batchProbing) && (
                  <Button
                    size="small"
                    danger
                    icon={<StopOutlined />}
                    onClick={() => {
                      batchAbortRef.current = true;
                    }}
                  >
                    停止
                  </Button>
                )}
                {canManageAssets && (
                  <Button
                    size="small"
                    icon={<RadarChartOutlined />}
                    loading={batchProbing}
                    disabled={batchTesting || filteredAssets.length === 0}
                    onClick={() => void handleBatchProbe()}
                  >
                    批量探测 (DNS / Ping)
                  </Button>
                )}
                {canManageAssets && (
                  <Button size="small" icon={<ImportOutlined />} onClick={() => setImportModalOpen(true)}>
                    导入 Quesail 连接
                  </Button>
                )}
                {canManageAssets && (
                  <Button type="primary" size="small" icon={<PlusOutlined />} onClick={openCreateAssetModal}>
                    新增资产
                  </Button>
                )}
              </Space>
            }
          >
            {!canManageAssets && (
              <Alert
                type="warning"
                showIcon
                style={{ marginBottom: 12 }}
                message="当前账号缺少 assets:manage 权限"
                description="仅可只读查看已授权的连接摘要；新建、导入、编辑或删除连接资产均已禁用。"
              />
            )}

            {/* Search & Multi-Facet Filter Bar */}
            <div
              style={{
                display: 'flex',
                flexDirection: 'column',
                gap: 8,
                padding: '8px 10px',
                marginBottom: 10,
                borderRadius: 6,
                background: themeSpec.colors.bgSubtle,
                border: `1px solid ${themeSpec.colors.borderSubtle}`
              }}
            >
              <div style={{ display: 'flex', flexWrap: 'wrap', alignItems: 'center', gap: 8 }}>
                <Input
                  size="small"
                  allowClear
                  prefix={<SearchOutlined />}
                  placeholder="搜索名称、主机、端口、库名、驱动或项目"
                  value={assetSearch}
                  onChange={(e) => setAssetSearch(e.target.value)}
                  style={{ width: 260 }}
                />
                <Select
                  size="small"
                  allowClear
                  placeholder="资产类别"
                  value={assetKindFilter}
                  onChange={setAssetKindFilter}
                  style={{ width: 120 }}
                  options={[
                    { value: 'database', label: '数据库' },
                    { value: 'ssh', label: 'SSH 主机' },
                    { value: 'k8s', label: 'Kubernetes' },
                    { value: 'object_storage', label: '对象存储' }
                  ]}
                />
                <Select
                  size="small"
                  allowClear
                  showSearch
                  placeholder="驱动类型"
                  value={assetDriverFilter}
                  onChange={setAssetDriverFilter}
                  style={{ width: 150 }}
                  options={assetDriverOptions}
                />
                <Select
                  size="small"
                  allowClear
                  placeholder="环境分级"
                  value={assetEnvFilter}
                  onChange={setAssetEnvFilter}
                  style={{ width: 115 }}
                  options={[
                    { value: 'dev', label: '开发 (dev)' },
                    { value: 'test', label: '测试 (test)' },
                    { value: 'staging', label: '预发 (staging)' },
                    { value: 'prod', label: '生产 (prod)' }
                  ]}
                />
                <Select
                  size="small"
                  allowClear
                  showSearch
                  optionFilterProp="label"
                  placeholder="所属项目"
                  value={assetProjectFilter}
                  onChange={setAssetProjectFilter}
                  style={{ width: 150 }}
                  options={[
                    ...projects.map((p) => ({ value: p.id, label: p.projName })),
                    { value: '__none__', label: '未归属项目' }
                  ]}
                />
                <Select
                  size="small"
                  allowClear
                  placeholder="状态筛选"
                  value={assetStatusFilter}
                  onChange={setAssetStatusFilter}
                  style={{ width: 145 }}
                  options={[
                    { value: 'conn_ok', label: '连接测试成功' },
                    { value: 'conn_fail', label: '连接测试失败' },
                    { value: 'conn_untested', label: '尚未测试连接' },
                    { value: 'ping_ok', label: '网络探测可达' },
                    { value: 'ping_fail', label: '网络探测不通' },
                    { value: 'driver_missing', label: '缺少驱动' },
                    { value: 'no_secret', label: '未设密码/凭据' }
                  ]}
                />
                {hasAssetFilters && (
                  <Button size="small" onClick={resetAssetFilters}>
                    重置筛选
                  </Button>
                )}
              </div>

              <div style={{ display: 'flex', flexWrap: 'wrap', alignItems: 'center', justifyContent: 'space-between', gap: 8 }}>
                <Space size={6} wrap>
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    显示 {filteredAssets.length} / {assets.length} 个资产
                  </Typography.Text>
                  {assetDiagSummary.connOk > 0 && (
                    <Tag
                      color="success"
                      style={{ margin: 0, cursor: 'pointer' }}
                      onClick={() => setAssetStatusFilter((prev) => (prev === 'conn_ok' ? undefined : 'conn_ok'))}
                    >
                      连接成功 {assetDiagSummary.connOk}
                    </Tag>
                  )}
                  {assetDiagSummary.connFail > 0 && (
                    <Tag
                      color="error"
                      style={{ margin: 0, cursor: 'pointer' }}
                      onClick={() => setAssetStatusFilter((prev) => (prev === 'conn_fail' ? undefined : 'conn_fail'))}
                    >
                      连接失败 {assetDiagSummary.connFail}
                    </Tag>
                  )}
                  {assetDiagSummary.driverMissing > 0 && (
                    <Tag
                      color="warning"
                      style={{ margin: 0, cursor: 'pointer' }}
                      onClick={() =>
                        setAssetStatusFilter((prev) => (prev === 'driver_missing' ? undefined : 'driver_missing'))
                      }
                    >
                      缺驱动 {assetDiagSummary.driverMissing}
                    </Tag>
                  )}
                  <Tag
                    style={{ margin: 0, cursor: 'pointer' }}
                    onClick={() =>
                      setAssetStatusFilter((prev) => (prev === 'conn_untested' ? undefined : 'conn_untested'))
                    }
                  >
                    未测 {assetDiagSummary.connUntested}
                  </Tag>
                </Space>

                {selectedAssetsList.length > 0 && (
                  <Space size={6}>
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      已勾选 {selectedAssetsList.length} 项
                    </Typography.Text>
                    <Button size="small" type="link" style={{ padding: 0, height: 'auto' }} onClick={() => setSelectedAssetRowKeys([])}>
                      清空勾选
                    </Button>
                  </Space>
                )}
              </div>
            </div>

            {(batchTesting || batchProbing) && batchProgress && (
              <div
                style={{
                  display: 'flex',
                  alignItems: 'center',
                  gap: 12,
                  padding: '6px 10px',
                  marginBottom: 10,
                  borderRadius: 6,
                  background: themeSpec.colors.bgSubtle,
                  border: `1px solid ${themeSpec.colors.borderSubtle}`
                }}
              >
                <Typography.Text strong style={{ fontSize: 12, flexShrink: 0 }}>
                  {batchProgress.mode === 'test' ? '正在批量测试连接' : '正在批量探测网络'}
                </Typography.Text>
                <div style={{ flex: 1, minWidth: 160 }}>
                  <Progress
                    percent={batchProgress.total > 0 ? Math.round((batchProgress.done / batchProgress.total) * 100) : 0}
                    size="small"
                    status="active"
                  />
                </div>
                <Typography.Text type="secondary" style={{ fontSize: 12, flexShrink: 0 }}>
                  已完成 {batchProgress.done} / {batchProgress.total} · 成功 {batchProgress.ok} · 失败 {batchProgress.fail}
                </Typography.Text>
              </div>
            )}

            <Table
              rowKey="id"
              size="small"
              scroll={{ x: 'max-content' }}
              dataSource={filteredAssets}
              rowSelection={
                canManageAssets
                  ? {
                      selectedRowKeys: selectedAssetRowKeys,
                      onChange: (keys) => setSelectedAssetRowKeys(keys)
                    }
                  : undefined
              }
              pagination={{
                pageSize: 20,
                showSizeChanger: true,
                pageSizeOptions: ['10', '20', '50', '100'],
                showTotal: (totalCount) => `共 ${totalCount} 条`
              }}
              columns={[
                {
                  title: '资产名称',
                  dataIndex: 'assetName',
                  render: (name: string, a) => (
                    <Space size={6}>
                      <DbDriverIcon driverKey={a.driverKey} assetKind={a.assetKind} size={16} />
                      <span>{name}</span>
                      {(a.hideEndpoint || a.endpointHidden) && (
                        <Tag color="gold" style={{ margin: 0 }}>
                          地址保密
                        </Tag>
                      )}
                      {a.assetKind === 'database' &&
                        a.hasSecret === false &&
                        !['sqlite', 'duckdb'].includes((a.driverKey || '').toLowerCase()) && (
                          <Tooltip title="该连接尚未保存密码（可能自桌面端导入），请点击右侧「编辑」补充密码">
                            <Tag
                              color="warning"
                              style={{ margin: 0, cursor: canManageAssets ? 'pointer' : 'default' }}
                              onClick={() => {
                                if (canManageAssets) openEditAssetModal(a);
                              }}
                            >
                              未设密码
                            </Tag>
                          </Tooltip>
                        )}
                      {(a.assetKind === 'ssh' || a.driverKey === 'ssh') && a.hasSecret === false && (
                        <Tooltip title="该 SSH 主机尚未配置密码或私钥，请点击右侧「编辑」设置认证凭据">
                          <Tag
                            color="warning"
                            style={{ margin: 0, cursor: canManageAssets ? 'pointer' : 'default' }}
                            onClick={() => {
                              if (canManageAssets) openEditAssetModal(a);
                            }}
                          >
                            未设凭据
                          </Tag>
                        </Tooltip>
                      )}
                    </Space>
                  )
                },
                { title: '类别 / 驱动', render: (_, a) => `${a.assetKind} / ${a.driverKey}` },
                {
                  title: '驱动与版本',
                  render: (_, a) => {
                    const drv = diagByAsset[a.id]?.driver || a.driverInfo;
                    if (!drv) {
                      return <Typography.Text type="secondary">-</Typography.Text>;
                    }
                    return (
                      <Tooltip title={drv.message || drv.jarName || ''}>
                        <Space size={4}>
                          <Tag
                            color={drv.hasDriver ? 'success' : 'error'}
                            style={{ margin: 0, cursor: drv.hasDriver ? 'default' : 'pointer' }}
                            onClick={() => {
                              if (!drv.hasDriver) {
                                setDriverFilterKey(drv.driverKey || a.driverKey);
                                handleSelectSection('drivers');
                              }
                            }}
                          >
                            {drv.hasDriver ? '有驱动' : '缺驱动'}
                          </Tag>
                          <span className="qs-mono" style={{ fontSize: 11.5 }}>
                            {drv.driverVersion || '—'}
                          </span>
                        </Space>
                      </Tooltip>
                    );
                  }
                },
                { title: '环境分级', dataIndex: 'envTier', render: (e) => <EnvBadge env={e} /> },
                {
                  title: '主机地址 & DNS',
                  render: (_, a) => {
                    const diag = diagByAsset[a.id];
                    const hostStr =
                      a.endpointHidden || !a.host ? (
                        <Typography.Text type="secondary">地址已隐藏</Typography.Text>
                      ) : (
                        <span className="qs-mono">{a.port > 0 ? `${a.host}:${a.port}` : a.host}</span>
                      );
                    const dnsTag = !diag ? null : diag.dnsStatus === 'local' ? (
                      <Tag style={{ margin: 0 }}>本地</Tag>
                    ) : diag.dnsStatus === 'ip_literal' ? (
                      <Tag color="blue" style={{ margin: 0 }}>
                        IP 直连
                      </Tag>
                    ) : diag.dnsStatus === 'ok' ? (
                      <Tooltip
                        title={
                          diag.dnsResolved?.length
                            ? `解析结果: ${diag.dnsResolved.join(', ')}`
                            : 'DNS 解析成功'
                        }
                      >
                        <Tag color="success" style={{ margin: 0 }}>
                          DNS {diag.dnsLatencyMs ?? 0}ms
                        </Tag>
                      </Tooltip>
                    ) : (
                      <Tooltip title={diag.dnsError || 'DNS 解析失败'}>
                        <Tag color="error" style={{ margin: 0 }}>
                          DNS 失败
                        </Tag>
                      </Tooltip>
                    );
                    return (
                      <Space size={6}>
                        {hostStr}
                        {dnsTag}
                      </Space>
                    );
                  }
                },
                {
                  title: 'Ping 连通性',
                  render: (_, a) => {
                    const diag = diagByAsset[a.id];
                    if (!diag) {
                      return <Tag style={{ margin: 0 }}>未探测</Tag>;
                    }
                    if (diag.pingOk) {
                      return (
                        <Tooltip title={diag.pingMethod === 'local' ? '本地引擎无需网络 Ping' : `TCP 握手耗时 ${diag.pingLatencyMs ?? 0}ms`}>
                          <Tag color="success" icon={<CheckCircleOutlined />} style={{ margin: 0 }}>
                            {diag.pingMethod === 'local' ? '本地可达' : `通 · ${diag.pingLatencyMs ?? 0}ms`}
                          </Tag>
                        </Tooltip>
                      );
                    }
                    return (
                      <Tooltip title={diag.pingError || '端口不可达'}>
                        <Tag color="error" icon={<CloseCircleOutlined />} style={{ margin: 0 }}>
                          不通
                        </Tag>
                      </Tooltip>
                    );
                  }
                },
                {
                  title: '连接测试',
                  render: (_, a) => {
                    const diag = diagByAsset[a.id];
                    if (!diag || !diag.connTested) {
                      return <Tag style={{ margin: 0 }}>未测试</Tag>;
                    }
                    if (diag.connOk) {
                      return (
                        <Tooltip title={diag.serverVersion ? `${diag.connMessage} · ${diag.serverVersion}` : diag.connMessage}>
                          <Tag color="success" style={{ margin: 0 }}>
                            成功 · {diag.connLatencyMs ?? diag.latencyMs ?? 0}ms
                          </Tag>
                        </Tooltip>
                      );
                    }
                    return (
                      <Tooltip title={`${diag.connMessage || '连接失败'}（点击查看详情）`}>
                        <Tag
                          color="error"
                          style={{ margin: 0, cursor: 'pointer' }}
                          onClick={() =>
                            showErrorModal({
                              key: `admin-test:${a.id}`,
                              title: `${a.assetName} 连接测试失败`,
                              error: diag.connMessage || '连接失败',
                              asset: a,
                              canManageAssets,
                              onEditAsset: canManageAssets ? openEditAssetModal : undefined,
                              onOpenDrivers: (drvKey) => {
                                setDriverFilterKey(drvKey || a.driverKey);
                                handleSelectSection('drivers');
                              }
                            })
                          }
                        >
                          失败
                        </Tag>
                      </Tooltip>
                    );
                  }
                },
                {
                  title: 'SSH 录屏开关',
                  dataIndex: 'recEnabled',
                  render: (rec: -1 | 0 | 1, a) =>
                    a.assetKind === 'ssh' ? (
                      <Select
                        size="small"
                        style={{ width: 120 }}
                        disabled={!canManageAssets}
                        value={rec}
                        onChange={async (val) => {
                          await api.updateAsset(a.id, { recEnabled: val });
                          await Promise.all([loadAll(), refreshAssets()]);
                          message.success('录屏策略已更新');
                        }}
                        options={[
                          { value: -1, label: '跟随环境策略' },
                          { value: 1, label: '强制开启' },
                          { value: 0, label: '关闭' }
                        ]}
                      />
                    ) : (
                      '-'
                    )
                },
                {
                  title: t('common.actions'),
                  render: (_, a) => (
                    <Space size={6}>
                      <Button
                        size="small"
                        icon={<RadarChartOutlined />}
                        loading={Boolean(probingAssetIds[a.id])}
                        onClick={() => void handleProbeSingleAsset(a)}
                      >
                        探测
                      </Button>
                      <Button
                        size="small"
                        icon={<ApiOutlined />}
                        loading={Boolean(testingAssetIds[a.id])}
                        onClick={() => void handleTestSingleAsset(a)}
                      >
                        测试连接
                      </Button>
                      {canManageAssets && (
                        <Button
                          size="small"
                          icon={<EditOutlined />}
                          onClick={() => openEditAssetModal(a)}
                        >
                          {t('common.edit')}
                        </Button>
                      )}
                      {canManageAssets && (
                        <Popconfirm
                          title="确认删除该资产？"
                          onConfirm={async () => {
                            await api.deleteAsset(a.id);
                            await Promise.all([loadAll(), refreshAssets()]);
                          }}
                        >
                          <Button size="small" danger>
                            {t('common.delete')}
                          </Button>
                        </Popconfirm>
                      )}
                    </Space>
                  )
                }
              ]}
            />
          </Card>
        );
      case 'env-policies': {
        const activeWmPolicy =
          envPolicies.find((x) => x.envTier === wmPreviewTier) ||
          envPolicies[0] || {
            id: '',
            envTier: wmPreviewTier,
            watermarkOn: wmPreviewTier === 'prod',
            watermarkText: wmPreviewTier === 'prod' ? t('common.prodWatermarkPrefix') : `${wmPreviewTier.toUpperCase()} 环境`,
            requireTicket: wmPreviewTier === 'prod',
            allowDirectDdl: wmPreviewTier === 'dev',
            sshRecDefault: wmPreviewTier === 'prod',
            exportRowCap: 1000,
            policy: {},
            updatedMs: 0
          };
        const activeWmStyle = normalizeWatermarkStyle(activeWmPolicy);
        const updateActivePolicy = (updater: (prevPolicy: EnvPolicyItem) => EnvPolicyItem) => {
          setEnvPolicies((prev) =>
            prev.map((x) => (x.envTier === activeWmPolicy.envTier ? updater(x) : x))
          );
        };
        const patchActiveWmStyle = (patch: Partial<WatermarkStyleConfig>) => {
          updateActivePolicy((prevPolicy) => withWatermarkStyle(prevPolicy, patch));
        };
        const previewLines = buildWatermarkLines({
          prefix: activeWmPolicy.watermarkText || (activeWmPolicy.envTier === 'prod' ? t('common.prodWatermarkPrefix') : `${activeWmPolicy.envTier.toUpperCase()} 环境`),
          assetName: `demo-${activeWmPolicy.envTier}-pg`,
          username: user?.username || 'admin',
          style: activeWmStyle
        });
        const previewColor = resolveWatermarkColor(activeWmStyle.tone, activeWmStyle.opacity, themeSpec);

        return (
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            <Card size="small" title={t('admin.tabEnvPolicies')}>
              <Table
                rowKey="envTier"
                size="small"
                scroll={{ x: 'max-content' }}
                pagination={false}
                dataSource={envPolicies}
                columns={[
                  { title: '环境分级', dataIndex: 'envTier', render: (e) => <EnvBadge env={e} /> },
                  {
                    title: '全局防呆水印',
                    dataIndex: 'watermarkOn',
                    render: (v: boolean, p) => (
                      <Switch
                        size="small"
                        checked={v}
                        onChange={(checked) =>
                          setEnvPolicies((prev) =>
                            prev.map((x) => (x.envTier === p.envTier ? { ...x, watermarkOn: checked } : x))
                          )
                        }
                      />
                    )
                  },
                  {
                    title: '水印样式摘要',
                    render: (_, p) => {
                      const st = normalizeWatermarkStyle(p);
                      return (
                        <Space size={6}>
                          {p.watermarkOn ? (
                            <Tag color="blue" style={{ margin: 0 }}>
                              {Math.round(st.opacity * 100)}% · {st.fontSize}px · {st.rotate}°
                            </Tag>
                          ) : (
                            <Tag style={{ margin: 0 }}>已关闭</Tag>
                          )}
                          <Button
                            size="small"
                            type="link"
                            style={{ padding: 0, height: 'auto' }}
                            onClick={() => setWmPreviewTier(p.envTier)}
                          >
                            配置水印
                          </Button>
                        </Space>
                      );
                    }
                  },
                  {
                    title: '强制工单变更',
                    dataIndex: 'requireTicket',
                    render: (v: boolean, p) => (
                      <Switch
                        size="small"
                        checked={v}
                        onChange={(checked) =>
                          setEnvPolicies((prev) =>
                            prev.map((x) => (x.envTier === p.envTier ? { ...x, requireTicket: checked } : x))
                          )
                        }
                      />
                    )
                  },
                  {
                    title: '允许直接 DDL',
                    dataIndex: 'allowDirectDdl',
                    render: (v: boolean, p) => (
                      <Switch
                        size="small"
                        checked={v}
                        onChange={(checked) =>
                          setEnvPolicies((prev) =>
                            prev.map((x) => (x.envTier === p.envTier ? { ...x, allowDirectDdl: checked } : x))
                          )
                        }
                      />
                    )
                  },
                  {
                    title: 'SSH 默认录屏',
                    dataIndex: 'sshRecDefault',
                    render: (v: boolean, p) => (
                      <Switch
                        size="small"
                        checked={v}
                        onChange={(checked) =>
                          setEnvPolicies((prev) =>
                            prev.map((x) => (x.envTier === p.envTier ? { ...x, sshRecDefault: checked } : x))
                          )
                        }
                      />
                    )
                  },
                  {
                    title: '禁止自审 (SoD)',
                    dataIndex: 'forbidSelfApproval',
                    render: (_: unknown, p) => (
                      <Switch
                        size="small"
                        checked={Boolean(p.forbidSelfApproval ?? p.policy?.forbidSelfApproval)}
                        onChange={(checked) =>
                          setEnvPolicies((prev) =>
                            prev.map((x) =>
                              x.envTier === p.envTier
                                ? {
                                    ...x,
                                    forbidSelfApproval: checked,
                                    policy: { ...(x.policy || {}), forbidSelfApproval: checked }
                                  }
                                : x
                            )
                          )
                        }
                      />
                    )
                  },
                  {
                    title: '直接导出上限',
                    dataIndex: 'exportRowCap',
                    render: (v: number, p) => (
                      <InputNumber
                        size="small"
                        value={v}
                        onChange={(val) =>
                          setEnvPolicies((prev) =>
                            prev.map((x) => (x.envTier === p.envTier ? { ...x, exportRowCap: val || 1000 } : x))
                          )
                        }
                      />
                    )
                  },
                  {
                    title: t('common.actions'),
                    render: (_, p) => (
                      <Button
                        size="small"
                        type="primary"
                        icon={<SaveOutlined />}
                        loading={savingEnvTier === p.envTier}
                        onClick={async () => {
                          setSavingEnvTier(p.envTier);
                          try {
                            await api.updateEnvPolicy(p);
                            await refreshEnvPolicies();
                            message.success(`${p.envTier.toUpperCase()} 环境策略已保存`);
                          } finally {
                            setSavingEnvTier(null);
                          }
                        }}
                      >
                        {t('common.save')}
                      </Button>
                    )
                  }
                ]}
              />
            </Card>

            <Card
              size="small"
              title={
                <Space size={8}>
                  <BgColorsOutlined style={{ color: themeSpec.colors.accent }} />
                  <span>防呆水印样式配置与实时预览</span>
                </Space>
              }
              extra={
                <Space size={8} wrap>
                  <Segmented
                    size="small"
                    value={wmPreviewTier}
                    onChange={(val) => setWmPreviewTier(val as 'prod' | 'test' | 'dev')}
                    options={[
                      { value: 'prod', label: '生产 (prod)' },
                      { value: 'test', label: '测试 (test)' },
                      { value: 'dev', label: '开发 (dev)' }
                    ]}
                  />
                  <Button
                    size="small"
                    onClick={() => patchActiveWmStyle({ ...DEFAULT_WATERMARK_STYLE })}
                  >
                    恢复默认样式
                  </Button>
                  <Button
                    size="small"
                    type="primary"
                    icon={<SaveOutlined />}
                    loading={savingEnvTier === activeWmPolicy.envTier}
                    onClick={async () => {
                      setSavingEnvTier(activeWmPolicy.envTier);
                      try {
                        await api.updateEnvPolicy(activeWmPolicy);
                        await refreshEnvPolicies();
                        message.success(`${activeWmPolicy.envTier.toUpperCase()} 水印配置已保存并全员生效`);
                      } finally {
                        setSavingEnvTier(null);
                      }
                    }}
                  >
                    保存当前环境水印
                  </Button>
                </Space>
              }
            >
              <div style={{ display: 'flex', flexWrap: 'wrap', gap: 16, alignItems: 'stretch' }}>
                {/* Left Controls */}
                <div
                  style={{
                    flex: '1 1 380px',
                    maxWidth: 460,
                    display: 'flex',
                    flexDirection: 'column',
                    gap: 12,
                    padding: 12,
                    borderRadius: 6,
                    background: themeSpec.colors.bgSubtle,
                    border: `1px solid ${themeSpec.colors.borderSubtle}`
                  }}
                >
                  <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', gap: 8 }}>
                    <Space size={8}>
                      <EnvBadge env={activeWmPolicy.envTier} />
                      <Typography.Text strong style={{ fontSize: 13 }}>
                        启用当前环境全局水印
                      </Typography.Text>
                    </Space>
                    <Switch
                      size="small"
                      checked={activeWmPolicy.watermarkOn}
                      onChange={(checked) =>
                        updateActivePolicy((prevPolicy) => ({ ...prevPolicy, watermarkOn: checked }))
                      }
                    />
                  </div>

                  <div>
                    <Typography.Text type="secondary" style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>
                      水印前缀文案
                    </Typography.Text>
                    <Input
                      size="small"
                      maxLength={64}
                      placeholder={t('common.prodWatermarkPrefix')}
                      value={activeWmPolicy.watermarkText || ''}
                      onChange={(e) =>
                        updateActivePolicy((prevPolicy) => ({ ...prevPolicy, watermarkText: e.target.value }))
                      }
                    />
                  </div>

                  <div>
                    <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 2 }}>
                      <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                        水印深度（透明度）
                      </Typography.Text>
                      <InputNumber
                        size="small"
                        min={2}
                        max={45}
                        step={1}
                        addonAfter="%"
                        style={{ width: 92 }}
                        value={Math.round(activeWmStyle.opacity * 100)}
                        onChange={(val) => {
                          if (typeof val === 'number') {
                            patchActiveWmStyle({ opacity: Math.min(0.45, Math.max(0.02, val / 100)) });
                          }
                        }}
                      />
                    </div>
                    <Slider
                      min={2}
                      max={45}
                      step={1}
                      value={Math.round(activeWmStyle.opacity * 100)}
                      onChange={(val) => patchActiveWmStyle({ opacity: val / 100 })}
                    />
                  </div>

                  <div>
                    <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 2 }}>
                      <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                        字体大小
                      </Typography.Text>
                      <InputNumber
                        size="small"
                        min={10}
                        max={32}
                        step={1}
                        addonAfter="px"
                        style={{ width: 92 }}
                        value={activeWmStyle.fontSize}
                        onChange={(val) => {
                          if (typeof val === 'number') patchActiveWmStyle({ fontSize: val });
                        }}
                      />
                    </div>
                    <Slider
                      min={10}
                      max={32}
                      step={1}
                      value={activeWmStyle.fontSize}
                      onChange={(val) => patchActiveWmStyle({ fontSize: val })}
                    />
                  </div>

                  <div>
                    <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 2 }}>
                      <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                        旋转角度
                      </Typography.Text>
                      <InputNumber
                        size="small"
                        min={-90}
                        max={90}
                        step={1}
                        addonAfter="°"
                        style={{ width: 92 }}
                        value={activeWmStyle.rotate}
                        onChange={(val) => {
                          if (typeof val === 'number') patchActiveWmStyle({ rotate: val });
                        }}
                      />
                    </div>
                    <Slider
                      min={-90}
                      max={90}
                      step={1}
                      value={activeWmStyle.rotate}
                      onChange={(val) => patchActiveWmStyle({ rotate: val })}
                    />
                  </div>

                  <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 10 }}>
                    <div>
                      <Typography.Text type="secondary" style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>
                        字重
                      </Typography.Text>
                      <Select
                        size="small"
                        style={{ width: '100%' }}
                        value={activeWmStyle.fontWeight}
                        onChange={(val) => patchActiveWmStyle({ fontWeight: val })}
                        options={[
                          { value: 400, label: '400 常规' },
                          { value: 500, label: '500 中等' },
                          { value: 600, label: '600 半粗' },
                          { value: 700, label: '700 加粗' }
                        ]}
                      />
                    </div>
                    <div>
                      <Typography.Text type="secondary" style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>
                        水印色调
                      </Typography.Text>
                      <Select
                        size="small"
                        style={{ width: '100%' }}
                        value={activeWmStyle.tone}
                        onChange={(val) => patchActiveWmStyle({ tone: val as WatermarkTone })}
                        options={[
                          { value: 'danger', label: '警示红 (Danger)' },
                          { value: 'warning', label: '告警橙 (Warning)' },
                          { value: 'accent', label: '主题蓝 (Accent)' },
                          { value: 'neutral', label: '中性灰 (Neutral)' }
                        ]}
                      />
                    </div>
                  </div>

                  <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr 1fr', gap: 10 }}>
                    <div>
                      <Typography.Text type="secondary" style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>
                        横向间距
                      </Typography.Text>
                      <InputNumber
                        size="small"
                        min={40}
                        max={400}
                        addonAfter="px"
                        style={{ width: '100%' }}
                        value={activeWmStyle.gapX}
                        onChange={(val) => {
                          if (typeof val === 'number') patchActiveWmStyle({ gapX: val });
                        }}
                      />
                    </div>
                    <div>
                      <Typography.Text type="secondary" style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>
                        纵向间距
                      </Typography.Text>
                      <InputNumber
                        size="small"
                        min={40}
                        max={400}
                        addonAfter="px"
                        style={{ width: '100%' }}
                        value={activeWmStyle.gapY}
                        onChange={(val) => {
                          if (typeof val === 'number') patchActiveWmStyle({ gapY: val });
                        }}
                      />
                    </div>
                    <div>
                      <Typography.Text type="secondary" style={{ fontSize: 12, display: 'block', marginBottom: 4 }}>
                        叠加层级
                      </Typography.Text>
                      <InputNumber
                        size="small"
                        min={1}
                        max={100}
                        style={{ width: '100%' }}
                        value={activeWmStyle.zIndex}
                        onChange={(val) => {
                          if (typeof val === 'number') patchActiveWmStyle({ zIndex: val });
                        }}
                      />
                    </div>
                  </div>

                  <div style={{ display: 'flex', flexWrap: 'wrap', gap: 12, paddingTop: 2 }}>
                    <Checkbox
                      checked={activeWmStyle.showUserAsset}
                      onChange={(e) => patchActiveWmStyle({ showUserAsset: e.target.checked })}
                    >
                      显示连接名与操作人
                    </Checkbox>
                    <Checkbox
                      checked={activeWmStyle.showTimestamp}
                      onChange={(e) => patchActiveWmStyle({ showTimestamp: e.target.checked })}
                    >
                      显示时间戳
                    </Checkbox>
                  </div>
                </div>

                {/* Right Live WYSIWYG Preview */}
                <div
                  style={{
                    flex: '1 1 360px',
                    minWidth: 320,
                    minHeight: 340,
                    display: 'flex',
                    flexDirection: 'column',
                    borderRadius: 6,
                    overflow: 'hidden',
                    border: `1px solid ${themeSpec.colors.border}`,
                    background: themeSpec.colors.bgSurface
                  }}
                >
                  <div
                    style={{
                      padding: '8px 12px',
                      background: themeSpec.colors.bgPanelHeader,
                      borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
                      display: 'flex',
                      alignItems: 'center',
                      justifyContent: 'space-between',
                      gap: 8
                    }}
                  >
                    <Space size={6}>
                      <EnvBadge env={activeWmPolicy.envTier} />
                      <Typography.Text strong style={{ fontSize: 12.5 }}>
                        工作台实时水印预览
                      </Typography.Text>
                    </Space>
                    <Tag color={activeWmPolicy.watermarkOn ? 'success' : 'default'} style={{ margin: 0 }}>
                      {activeWmPolicy.watermarkOn ? '已启用' : '未启用（仅预览样式）'}
                    </Tag>
                  </div>

                  <Watermark
                    content={previewLines}
                    gap={[activeWmStyle.gapX, activeWmStyle.gapY]}
                    rotate={activeWmStyle.rotate}
                    zIndex={activeWmStyle.zIndex}
                    font={{
                      color: previewColor,
                      fontSize: activeWmStyle.fontSize,
                      fontWeight: activeWmStyle.fontWeight
                    }}
                    style={{ flex: 1, minHeight: 290, display: 'flex', flexDirection: 'column' }}
                  >
                    <div
                      style={{
                        flex: 1,
                        padding: 16,
                        display: 'flex',
                        flexDirection: 'column',
                        justifyContent: 'space-between',
                        background: themeSpec.editor.background
                      }}
                    >
                      <div style={{ display: 'flex', flexDirection: 'column', gap: 6 }}>
                        <Typography.Text className="qs-mono" style={{ fontSize: 12.5, color: themeSpec.editor.foreground }}>
                          SELECT order_no, customer_id, status, amount_cents
                        </Typography.Text>
                        <Typography.Text className="qs-mono" style={{ fontSize: 12.5, color: themeSpec.editor.foreground }}>
                          FROM public.orders
                        </Typography.Text>
                        <Typography.Text className="qs-mono" style={{ fontSize: 12.5, color: themeSpec.editor.foreground }}>
                          WHERE created_at &gt;= CURRENT_DATE - INTERVAL &apos;7 days&apos;
                        </Typography.Text>
                        <Typography.Text className="qs-mono" style={{ fontSize: 12.5, color: themeSpec.editor.foreground }}>
                          ORDER BY id DESC LIMIT 100;
                        </Typography.Text>
                      </div>

                      <div
                        style={{
                          marginTop: 18,
                          padding: 10,
                          borderRadius: 4,
                          border: `1px solid ${themeSpec.colors.borderSubtle}`,
                          background: themeSpec.colors.bgSubtle
                        }}
                      >
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                          当前参数：透明度 {Math.round(activeWmStyle.opacity * 100)}% · 字号 {activeWmStyle.fontSize}px · 字重{' '}
                          {activeWmStyle.fontWeight} · 角度 {activeWmStyle.rotate}° · 间距 {activeWmStyle.gapX}×
                          {activeWmStyle.gapY}px · 层级 z={activeWmStyle.zIndex}
                        </Typography.Text>
                      </div>
                    </div>
                  </Watermark>
                </div>
              </div>
            </Card>
          </Space>
        );
      }
      case 'sql-lint':
        return <SqlLintRulesPanel />;
      case 'ssh-rules':
        return (
          <Card
            size="small"
            title={t('admin.tabSshRules')}
            extra={
              <Button type="primary" size="small" icon={<PlusOutlined />} onClick={() => setRuleModalOpen(true)}>
                新增 SSH 高危拦截规则
              </Button>
            }
          >
            <Table
              rowKey="id"
              size="small"
              scroll={{ x: 'max-content' }}
              dataSource={sshRules}
              columns={[
                { title: '规则名称', dataIndex: 'ruleName' },
                { title: 'RE2 正则表达式', dataIndex: 'pattern', render: (p: string) => <span className="qs-mono">{p}</span> },
                { title: '适用环境', dataIndex: 'envTier', render: (e: string) => <Tag>{e}</Tag> },
                {
                  title: '动作',
                  dataIndex: 'actionMode',
                  render: (m: string) => <Tag color={m === 'block' ? 'red' : m === 'confirm' ? 'orange' : 'blue'}>{m.toUpperCase()}</Tag>
                },
                {
                  title: '启用',
                  dataIndex: 'isEnabled',
                  render: (v: boolean, r) => (
                    <Switch
                      size="small"
                      checked={v}
                      onChange={async (checked) => {
                        await api.saveSshCmdRule({ ...r, isEnabled: checked });
                        await loadAll();
                      }}
                    />
                  )
                }
              ]}
            />
          </Card>
        );
      case 'break-glass':
        return <BreakGlassPanel roles={roles} />;
      case 'sensitive-data':
        return <SensitiveDataPanel assets={assets} roles={roles} />;
      case 'data-access-policies':
        return <DataAccessPolicyPanel assets={assets} roles={roles} users={users} />;
      case 'wire-proxy-edge':
        return <WireProxyEdgePanel />;
      case 'sso-security':
        return <SsoSecurityPanel channels={channels} />;
      case 'openapi':
        return <OpenApiExplorerPanel />;
      case 'ai-models':
        return <AiModelAdminPanel roles={roles} />;
      case 'mcp-governance':
        return <McpGovernancePanel assets={assets} users={users} />;
      case 'notifications':
        return (
          <>
          <Card
            size="small"
            title="通知渠道 (飞书 / 钉钉 / 企微)"
            extra={
              <Button
                type="primary"
                size="small"
                icon={<PlusOutlined />}
                onClick={() => {
                  setEditingChannel(null);
                  channelForm.resetFields();
                  channelForm.setFieldsValue({ kind: 'feishu', isEnabled: true });
                  setChannelModalOpen(true);
                }}
              >
                新增通知渠道
              </Button>
            }
          >
            <Table
              rowKey="id"
              size="small"
              scroll={{ x: 'max-content' }}
              dataSource={channels}
              columns={[
                { title: '渠道名称', dataIndex: 'name', width: 180 },
                {
                  title: '平台类型',
                  dataIndex: 'kind',
                  width: 120,
                  render: (k: string) => <Tag color="blue">{k.toUpperCase()}</Tag>
                },
                {
                  title: 'Webhook 地址',
                  dataIndex: 'webhookUrl',
                  ellipsis: true,
                  render: (u: string) => <span className="qs-mono">{u}</span>
                },
                {
                  title: '启用',
                  dataIndex: 'isEnabled',
                  width: 80,
                  render: (v: boolean, ch) => (
                    <Switch
                      size="small"
                      checked={v}
                      onChange={async (checked) => {
                        await api.saveNotificationChannel({ ...ch, isEnabled: checked });
                        await loadAll();
                      }}
                    />
                  )
                },
                {
                  title: t('common.actions'),
                  width: 230,
                  render: (_, ch) => (
                    <Space size={4}>
                      <Button
                        size="small"
                        icon={<SendOutlined />}
                        onClick={async () => {
                          try {
                            const res = await api.testNotificationChannel(ch.id);
                            if (res.ok) message.success(res.message);
                            else showErrorModal({ key: `admin-channel-test:${ch.id}`, title: '测试通知发送未通过', error: res.message || '测试发送失败' });
                          } catch (err) {
                            showErrorModal({ key: `admin-channel-test:${ch.id}`, title: '测试通知发送失败', error: err });
                          }
                        }}
                      >
                        测试发送
                      </Button>
                      <Button
                        size="small"
                        icon={<EditOutlined />}
                        onClick={() => {
                          setEditingChannel(ch);
                          channelForm.resetFields();
                          channelForm.setFieldsValue({
                            name: ch.name,
                            kind: ch.kind,
                            webhookUrl: ch.webhookUrl,
                            secret: ch.secret,
                            isEnabled: ch.isEnabled
                          });
                          setChannelModalOpen(true);
                        }}
                      >
                        编辑
                      </Button>
                      <Popconfirm
                        title={`确认删除渠道 "${ch.name}"？`}
                        onConfirm={async () => {
                          await api.deleteNotificationChannel(ch.id);
                          message.success('已删除通知渠道');
                          await loadAll();
                        }}
                      >
                        <Button size="small" danger icon={<DeleteOutlined />} />
                      </Popconfirm>
                    </Space>
                  )
                }
              ]}
            />
          </Card>
          <NotificationChannelsPanel channels={channels} />
          </>
        );
      case 'mfa':
        return (
          <Card size="small" title="账号 TOTP 多因素认证管理">
            <Space direction="vertical" style={{ width: '100%' }} size={14}>
              <Descriptions bordered size="small" column={3}>
                <Descriptions.Item label="MFA 状态">
                  <Tag color={mfaStatus?.enabled ? 'success' : 'default'}>
                    {mfaStatus?.enabled ? '已启用 TOTP 保护' : '未启用'}
                  </Tag>
                </Descriptions.Item>
                <Descriptions.Item label="签发机构">{mfaStatus?.issuer || 'Quesail Platform'}</Descriptions.Item>
                <Descriptions.Item label="绑定账号">{mfaStatus?.account || '-'}</Descriptions.Item>
              </Descriptions>

              {!mfaStatus?.enabled ? (
                <Space direction="vertical" style={{ width: '100%' }} size={12}>
                  <Space>
                    <Button
                      type="primary"
                      loading={mfaLoading}
                      onClick={async () => {
                        setMfaLoading(true);
                        try {
                          const setup = await api.setupMfa();
                          setMfaSetupData(setup);
                          setMfaRecoveryCodes([]);
                          message.success('已生成新的 TOTP 密钥，请在验证器 App 中绑定并输入验证码');
                        } catch (err) {
                          showErrorModal({ key: 'admin-mfa-setup', title: '初始化 MFA 失败', error: err });
                        } finally {
                          setMfaLoading(false);
                        }
                      }}
                    >
                      生成 TOTP 绑定密钥
                    </Button>
                  </Space>

                  {mfaSetupData && (
                    <Card size="small" title="第二步：绑定身份验证器并验证">
                      <Space direction="vertical" style={{ width: '100%' }} size={10}>
                        <div>
                          <Typography.Text strong>Base32 密钥：</Typography.Text>
                          <Tag className="qs-mono" color="blue">
                            {mfaSetupData.secret}
                          </Tag>
                        </div>
                        <div>
                          <Typography.Text strong>Otpauth URI：</Typography.Text>
                          <Input className="qs-mono" readOnly value={mfaSetupData.otpauthUrl} size="small" />
                        </div>
                        <Space>
                          <Input
                            size="small"
                            className="qs-mono"
                            style={{ width: 180 }}
                            maxLength={6}
                            placeholder="输入 6 位动态验证码"
                            value={mfaVerifyCode}
                            onChange={(e) => setMfaVerifyCode(e.target.value)}
                          />
                          <Button
                            size="small"
                            type="primary"
                            loading={mfaLoading}
                            onClick={async () => {
                              if (!mfaVerifyCode.trim()) {
                                message.warning('请输入 6 位动态验证码');
                                return;
                              }
                              setMfaLoading(true);
                              try {
                                const res = await api.verifyMfa(mfaVerifyCode.trim());
                                if (res.verified || res.enabled) {
                                  message.success('MFA 二次验证已成功启用');
                                  setMfaRecoveryCodes(res.recoveryCodes || []);
                                  setMfaSetupData(null);
                                  setMfaVerifyCode('');
                                  const st = await api.getMfaStatus();
                                  setMfaStatus(st);
                                } else {
                                  showErrorModal({ key: 'admin-mfa-verify', title: 'MFA 验证码校验未通过', error: '验证码校验未通过，请核对手机验证器时间与当前 6 位数字' });
                                }
                              } catch (err) {
                                showErrorModal({ key: 'admin-mfa-verify', title: 'MFA 校验失败', error: err });
                              } finally {
                                setMfaLoading(false);
                              }
                            }}
                          >
                            验证并启用 MFA
                          </Button>
                        </Space>
                      </Space>
                    </Card>
                  )}
                </Space>
              ) : (
                <Space>
                  <Input
                    size="small"
                    className="qs-mono"
                    style={{ width: 180 }}
                    maxLength={6}
                    placeholder="输入当前验证码确认"
                    value={mfaVerifyCode}
                    onChange={(e) => setMfaVerifyCode(e.target.value)}
                  />
                  <Popconfirm
                    title="确认停用当前账号的 MFA 二次验证？"
                    onConfirm={async () => {
                      setMfaLoading(true);
                      try {
                        await api.disableMfa(mfaVerifyCode.trim());
                        setMfaVerifyCode('');
                        const st = await api.getMfaStatus();
                        setMfaStatus(st);
                        message.success('已停用 MFA 二次验证');
                      } catch (err) {
                        showErrorModal({ key: 'admin-mfa-disable', title: '停用 MFA 失败', error: err });
                      } finally {
                        setMfaLoading(false);
                      }
                    }}
                  >
                    <Button danger size="small" loading={mfaLoading}>
                      停用 MFA
                    </Button>
                  </Popconfirm>
                </Space>
              )}

              {mfaRecoveryCodes.length > 0 && (
                <Alert
                  type="warning"
                  showIcon
                  message="请妥善保存以下一次性恢复码（仅展示一次）"
                  description={
                    <Space wrap style={{ marginTop: 6 }}>
                      {mfaRecoveryCodes.map((code) => (
                        <Tag key={code} className="qs-mono">
                          {code}
                        </Tag>
                      ))}
                    </Space>
                  }
                />
              )}
            </Space>
          </Card>
        );
      case 'desktop-sync':
        return (
          <Card
            size="small"
            title="Quesail Desktop 配置同步包 (AES 元数据脱敏导出)"
            extra={
              <Space size={6}>
                <Button
                  size="small"
                  icon={<ReloadOutlined spin={syncLoading} />}
                  onClick={() => void loadDesktopSyncBundle()}
                >
                  拉取同步包
                </Button>
                <Button
                  size="small"
                  icon={<CopyOutlined />}
                  disabled={!syncBundle}
                  onClick={() => {
                    if (!syncBundle) return;
                    navigator.clipboard?.writeText(JSON.stringify(syncBundle, null, 2));
                    message.success('已复制同步包 JSON');
                  }}
                >
                  复制 JSON
                </Button>
                <Button
                  size="small"
                  type="primary"
                  icon={<CloudDownloadOutlined />}
                  disabled={!syncBundle}
                  onClick={() => {
                    if (!syncBundle) return;
                    const blob = new Blob([JSON.stringify(syncBundle, null, 2)], {
                      type: 'application/json;charset=utf-8'
                    });
                    const url = URL.createObjectURL(blob);
                    const a = document.createElement('a');
                    a.href = url;
                    a.download = `quesail-desktop-bundle-${Date.now()}.json`;
                    a.click();
                    URL.revokeObjectURL(url);
                  }}
                >
                  下载同步包
                </Button>
              </Space>
            }
          >
            <Space direction="vertical" style={{ width: '100%' }} size={10}>
              {syncBundle && (
                <Space wrap size={14}>
                  <Statistic title="协议版本" value={String(syncBundle.version || '2.0')} />
                  <Statistic
                    title="连接分组数"
                    value={Array.isArray(syncBundle.groups) ? syncBundle.groups.length : 0}
                  />
                  <Statistic
                    title="同步资产数"
                    value={Array.isArray(syncBundle.connections) ? syncBundle.connections.length : 0}
                  />
                </Space>
              )}
              <div style={{ height: 340, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                <CodeMirrorEditor
                  value={syncBundle ? JSON.stringify(syncBundle, null, 2) : '// 点击「拉取同步包」获取最新桌面端同步配置'}
                  language="json"
                  readOnly
                />
              </div>
            </Space>
          </Card>
        );
      case 'metrics': {
        const lspStats = sqlLspClient.getStats();
        return (
          <Space direction="vertical" style={{ width: '100%' }} size={12}>
            <Card
              size="small"
              title="集群高可用状态与 Worker UDS 多路复用通道"
              extra={
                <Button
                  size="small"
                  type="primary"
                  icon={<ReloadOutlined spin={metricsLoading} />}
                  onClick={() => void loadPrometheusMetrics()}
                >
                  刷新指标
                </Button>
              }
            >
              {haStatus ? (
                <Space direction="vertical" size={12} style={{ width: '100%' }}>
                  <Space wrap size={16}>
                    <Statistic title="当前副本 Node ID" value={haStatus.nodeId} />
                    <Statistic
                      title="控制面存储与 HA 状态"
                      value={haStatus.dbDriver.toUpperCase()}
                      suffix={
                        <Tag color={haStatus.haReady ? 'green' : 'gold'} style={{ marginLeft: 6 }}>
                          {haStatus.haReady ? '多副本 HA 就绪' : 'SQLite 单节点'}
                        </Tag>
                      }
                    />
                    <Statistic title="SSE 在线订阅" value={haStatus.sseSubscribers} />
                    <Statistic title="Goroutines" value={haStatus.goroutines} />
                    <Statistic title="运行时长 (s)" value={Math.round(haStatus.uptimeSec)} />
                    <Statistic title="分布式租约锁数" value={haStatus.distLocks.length} />
                    <Statistic
                      title="录制存储后端"
                      value={(haStatus.storageBackend || 'local').toUpperCase()}
                      suffix={
                        haStatus.s3Bucket ? (
                          <Tag color="blue" style={{ marginLeft: 6 }}>
                            {haStatus.s3Bucket}
                          </Tag>
                        ) : undefined
                      }
                    />
                    <Statistic
                      title="跨副本 Redis 总线"
                      value={
                        haStatus.redisBus?.enabled
                          ? haStatus.redisBus.connected
                            ? '已连接'
                            : '重连中'
                          : '未启用'
                      }
                      suffix={
                        haStatus.redisBus?.enabled ? (
                          <Tag color={haStatus.redisBus.connected ? 'green' : 'orange'} style={{ marginLeft: 6 }}>
                            发 {haStatus.redisBus.publishedTotal} / 收 {haStatus.redisBus.receivedTotal}
                          </Tag>
                        ) : undefined
                      }
                    />
                  </Space>

                  <div>
                    <Space size={8} style={{ marginBottom: 6 }}>
                      <Typography.Text strong style={{ fontSize: 12.5 }}>
                        Go ↔ C++ quesail-worker UDS 持久化多路复用通道
                      </Typography.Text>
                      <Tag color={lspStats.connected ? 'green' : 'default'}>
                        浏览器 SQL LSP WS: {lspStats.connected ? '已连接' : 'HTTP 降级'} (打开文档 {lspStats.openDocs})
                      </Tag>
                    </Space>
                    <Table
                      rowKey="name"
                      size="small"
                      pagination={false}
                      dataSource={haStatus.workerPool?.lanes || []}
                      columns={[
                        {
                          title: '通道名称',
                          dataIndex: 'name',
                          render: (v: string) => <Tag color={v === 'fast' ? 'blue' : 'purple'}>{v}</Tag>
                        },
                        {
                          title: '连接状态',
                          dataIndex: 'connected',
                          render: (ok: boolean) => <Tag color={ok ? 'green' : 'default'}>{ok ? '长连接在线' : '按需懒建连'}</Tag>
                        },
                        { title: '当前并发 InFlight', dataIndex: 'inFlight' },
                        { title: '累计调用', dataIndex: 'totalCalls' },
                        { title: '错误数', dataIndex: 'totalErrors' },
                        { title: '重连次数', dataIndex: 'reconnects' }
                      ]}
                    />
                  </div>

                  {haStatus.distLocks.length > 0 && (
                    <div>
                      <Typography.Text strong style={{ fontSize: 12.5 }}>
                        分布式协调租约锁 (sys_dist_lock)
                      </Typography.Text>
                      <Table
                        rowKey="lockKey"
                        size="small"
                        pagination={false}
                        style={{ marginTop: 6 }}
                        dataSource={haStatus.distLocks}
                        columns={[
                          { title: '锁键名', dataIndex: 'lockKey', render: (k: string) => <span className="qs-mono">{k}</span> },
                          { title: '持有节点', dataIndex: 'ownerId', render: (o: string) => <Tag>{o}</Tag> },
                          {
                            title: '租约过期时间',
                            dataIndex: 'leaseUntilMs',
                            render: (ms: number) => new Date(ms).toLocaleString()
                          }
                        ]}
                      />
                    </div>
                  )}
                </Space>
              ) : (
                <Typography.Text type="secondary">点击右上角「刷新指标」加载集群高可用与 UDS 多路复用状态</Typography.Text>
              )}
            </Card>

            <Card size="small" title="Prometheus /metrics 实时运行时观测快照">
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                {parsedMetricsSummary.length > 0 && (
                  <Space wrap size={10}>
                    {parsedMetricsSummary.map((m) => (
                      <Card key={m.name} size="small">
                        <Statistic
                          title={<span className="qs-mono" style={{ fontSize: 11 }}>{m.name}</span>}
                          value={m.val}
                          valueStyle={{ fontSize: 15 }}
                        />
                      </Card>
                    ))}
                  </Space>
                )}
                <div style={{ height: 340, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  <CodeMirrorEditor
                    value={metricsText || '# 点击「刷新指标」读取 /metrics 文本'}
                    language="text"
                    readOnly
                  />
                </div>
              </Space>
            </Card>
          </Space>
        );
      }
      case 'gitops':
        return (
          <GitOpsPanel
            assets={assets}
            onOpenTicket={(ticketId) => navigate('/tickets', { state: { openTicketId: ticketId } })}
          />
        );
      case 'pam':
        return <PamVaultPanel assets={assets} />;
      case 'backup-drills':
        return <BackupDrillPanel assets={assets} />;
      case 'kms-iac':
        return <KmsVaultPanel assets={assets} />;
      case 'drivers':
        return <DriverManagerPanel initialDriverKey={driverFilterKey} />;
      default:
        return null;
    }
  };

  if (!canAccessAdmin) {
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
          title="无权访问后台管理"
          subTitle="您当前角色没有后台管理权限，如需开通请联系平台管理员。"
          extra={
            <Button type="primary" onClick={() => navigate('/', { replace: true })}>
              返回工作台
            </Button>
          }
        />
      </div>
    );
  }

  return (
    <div
      style={{
        display: 'flex',
        flex: 1,
        minWidth: 0,
        minHeight: 0,
        overflow: 'hidden',
        background: themeSpec.colors.bgCanvas
      }}
    >
      <aside
        style={{
          width: 220,
          flexShrink: 0,
          display: 'flex',
          flexDirection: 'column',
          minHeight: 0,
          background: themeSpec.colors.bgSurface,
          borderRight: `1px solid ${themeSpec.colors.borderSubtle}`
        }}
      >
        <div
          style={{
            padding: '12px 14px',
            borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
            display: 'flex',
            alignItems: 'center',
            gap: 8
          }}
        >
          <SettingOutlined style={{ color: themeSpec.colors.accentText }} />
          <Typography.Text strong style={{ fontSize: 13.5 }}>
            {t('admin.title')}
          </Typography.Text>
        </div>

        <div style={{ flex: 1, minHeight: 0, overflowY: 'auto', padding: '4px 8px 12px' }}>
          <Menu
            mode="inline"
            className="qs-admin-menu"
            selectedKeys={[activeTab]}
            items={menuItems}
            onClick={({ key }) => handleSelectSection(String(key))}
          />
        </div>
      </aside>

      <main
        style={{
          flex: 1,
          minWidth: 0,
          minHeight: 0,
          overflowY: 'auto',
          padding: 14,
          display: 'flex',
          flexDirection: 'column',
          gap: 12
        }}
      >
        {renderActiveSection()}
      </main>

      {/* 4-Layer RBAC Matrix Builder Modal */}
      <Modal
        title={editingRole ? `四层 RBAC 权限矩阵配置 · ${editingRole.roleName}` : ''}
        width={760}
        open={Boolean(editingRole)}
        onCancel={() => setEditingRole(null)}
        onOk={saveRoleMatrix}
      >
        {editingRole && (
          <Space direction="vertical" style={{ width: '100%' }} size={14}>
            <Card size="small" title="第 1 层：菜单与管理权">
              <Checkbox.Group
                options={ALL_MENUS}
                value={editingRole.perms.menus}
                onChange={(vals) =>
                  setEditingRole({
                    ...editingRole,
                    perms: { ...editingRole.perms, menus: vals as string[] }
                  })
                }
              />
            </Card>

            <Card size="small" title="第 2 层：资产范围通配规则 (Project / Asset / DB / Table)">
              {editingRole.perms.assetScopes.map((sc, idx) => (
                <Space key={idx} style={{ marginBottom: 6 }}>
                  <Input
                    addonBefore="Project"
                    size="small"
                    value={sc.projectId}
                    onChange={(e) => {
                      const next = [...editingRole.perms.assetScopes];
                      next[idx] = { ...sc, projectId: e.target.value };
                      setEditingRole({ ...editingRole, perms: { ...editingRole.perms, assetScopes: next } });
                    }}
                  />
                  <Input
                    addonBefore="Asset"
                    size="small"
                    value={sc.assetPattern}
                    onChange={(e) => {
                      const next = [...editingRole.perms.assetScopes];
                      next[idx] = { ...sc, assetPattern: e.target.value };
                      setEditingRole({ ...editingRole, perms: { ...editingRole.perms, assetScopes: next } });
                    }}
                  />
                  <Input
                    addonBefore="Table"
                    size="small"
                    value={sc.tablePattern}
                    onChange={(e) => {
                      const next = [...editingRole.perms.assetScopes];
                      next[idx] = { ...sc, tablePattern: e.target.value };
                      setEditingRole({ ...editingRole, perms: { ...editingRole.perms, assetScopes: next } });
                    }}
                  />
                </Space>
              ))}
            </Card>

            <Card size="small" title="第 3 层：操作能力权">
              <Space wrap size={16}>
                {(
                  [
                    ['canQuery', '只读查询'],
                    ['canExport', '结果导出'],
                    ['canSubmitTicket', '提交工单'],
                    ['canExecuteTicket', '执行工单'],
                    ['canUseSsh', 'Web SSH 终端'],
                    ['canSftpRead', 'SFTP 下载'],
                    ['canSftpWrite', 'SFTP 上传/修改'],
                    ['canServerOps', '服务器运维探测'],
                    ['canKillSession', '终止阻塞会话']
                  ] as Array<[keyof RolePermissionMatrix['capabilities'], string]>
                ).map(([capKey, label]) => (
                  <Checkbox
                    key={capKey}
                    checked={Boolean(editingRole.perms.capabilities[capKey])}
                    onChange={(e) =>
                      setEditingRole({
                        ...editingRole,
                        perms: {
                          ...editingRole.perms,
                          capabilities: {
                            ...editingRole.perms.capabilities,
                            [capKey]: e.target.checked
                          }
                        }
                      })
                    }
                  >
                    {label}
                  </Checkbox>
                ))}
              </Space>
            </Card>

            <Card size="small" title="第 4 层：动态数据脱敏规则">
              <Space direction="vertical" style={{ width: '100%' }}>
                {editingRole.perms.maskingRules.map((mr, i) => (
                  <Space key={i}>
                    <Input
                      size="small"
                      addonBefore="列通配"
                      value={mr.fieldPattern}
                      onChange={(e) => {
                        const next = [...editingRole.perms.maskingRules];
                        next[i] = { ...mr, fieldPattern: e.target.value };
                        setEditingRole({ ...editingRole, perms: { ...editingRole.perms, maskingRules: next } });
                      }}
                    />
                    <Select
                      size="small"
                      value={mr.strategy}
                      style={{ width: 150 }}
                      onChange={(val) => {
                        const next = [...editingRole.perms.maskingRules];
                        next[i] = { ...mr, strategy: val };
                        setEditingRole({ ...editingRole, perms: { ...editingRole.perms, maskingRules: next } });
                      }}
                      options={[
                        { value: 'phone', label: '手机号掩码' },
                        { value: 'id_card', label: '身份证掩码' },
                        { value: 'email', label: '邮箱掩码' },
                        { value: 'bank_card', label: '银行卡掩码' },
                        { value: 'secret', label: '密钥隐藏' },
                        { value: 'full_mask', label: '全掩码' }
                      ]}
                    />
                  </Space>
                ))}
                <Button
                  size="small"
                  icon={<PlusOutlined />}
                  onClick={() =>
                    setEditingRole({
                      ...editingRole,
                      perms: {
                        ...editingRole.perms,
                        maskingRules: [
                          ...editingRole.perms.maskingRules,
                          { fieldPattern: '*secret*', strategy: 'secret' }
                        ]
                      }
                    })
                  }
                >
                  添加脱敏规则
                </Button>
              </Space>
            </Card>
          </Space>
        )}
      </Modal>

      {/* Create / Edit User & Role Assignment Modal */}
      <Modal
        title={editingUser ? `编辑用户与授予角色 · ${editingUser.username}` : '新建平台用户'}
        open={userModalOpen}
        confirmLoading={userSaving}
        okText={editingUser ? '保存修改' : '创建用户'}
        onCancel={() => {
          setUserModalOpen(false);
          setEditingUser(null);
          userForm.resetFields();
        }}
        onOk={async () => {
          let vals: {
            username: string;
            displayName: string;
            email: string;
            authSource?: 'local' | 'ldap' | 'oidc';
            password?: string;
            resetPassword?: string;
            mustResetPw?: boolean;
            isActive?: boolean;
            roleIds?: string[];
          };
          try {
            vals = await userForm.validateFields();
          } catch {
            return;
          }
          setUserSaving(true);
          try {
            if (editingUser) {
              await api.updateUser(editingUser.id, {
                displayName: vals.displayName.trim(),
                email: vals.email.trim(),
                isActive: vals.isActive,
                mustResetPw: vals.mustResetPw,
                roleIds: vals.roleIds || [],
                replaceRoles: true,
                ...(vals.resetPassword ? { resetPassword: vals.resetPassword } : {})
              });
              message.success(`已更新用户 ${editingUser.username} 的信息与角色`);
            } else {
              const res = await api.createUser({
                username: vals.username.trim(),
                displayName: vals.displayName.trim(),
                email: vals.email.trim(),
                authSource: vals.authSource || 'local',
                password: vals.password,
                mustResetPw: vals.mustResetPw ?? true,
                roleIds: vals.roleIds || []
              });
              const shownPw = res.initialPassword || vals.password || '';
              if ((vals.authSource || 'local') === 'local' && shownPw) {
                Modal.success({
                  title: `用户 ${res.user.username} 已创建`,
                  content: (
                    <Space direction="vertical" style={{ width: '100%' }} size={8}>
                      <Typography.Text>
                        已启用首次登录强制修改密码，请将以下高强度初始密码安全传达给用户：
                      </Typography.Text>
                      <Space>
                        <Typography.Text code className="qs-mono">
                          {shownPw}
                        </Typography.Text>
                        <Button
                          size="small"
                          icon={<CopyOutlined />}
                          onClick={async () => {
                            await navigator.clipboard?.writeText(shownPw);
                            message.success('已复制初始密码');
                          }}
                        >
                          复制
                        </Button>
                      </Space>
                    </Space>
                  )
                });
              } else {
                message.success(`用户 ${vals.username.trim()} 已创建`);
              }
            }
            userForm.resetFields();
            setUserModalOpen(false);
            setEditingUser(null);
            await loadAll();
          } catch (err) {
            showErrorModal({ key: 'admin-save-user', title: '保存用户失败', error: err });
          } finally {
            setUserSaving(false);
          }
        }}
      >
        <Form
          form={userForm}
          layout="vertical"
          initialValues={{ authSource: 'local', mustResetPw: true, roleIds: [] }}
        >
          <Form.Item name="username" label="用户名" rules={[{ required: true, message: '请输入用户名' }]}>
            <Input disabled={Boolean(editingUser)} placeholder="例如：zhangsan" />
          </Form.Item>
          <Form.Item name="displayName" label="显示名称" rules={[{ required: true, message: '请输入显示名称' }]}>
            <Input placeholder="例如：张三" />
          </Form.Item>
          <Form.Item
            name="email"
            label="邮箱"
            rules={[
              { required: true, message: '请输入邮箱地址' },
              { type: 'email', message: '请输入有效邮箱地址' }
            ]}
          >
            <Input placeholder="user@company.com" />
          </Form.Item>
          <Form.Item name="authSource" label="认证方式">
            <Select
              disabled={Boolean(editingUser)}
              options={[
                { value: 'local', label: 'Local (本地密码)' },
                { value: 'ldap', label: 'LDAP' },
                { value: 'oidc', label: 'OIDC' }
              ]}
            />
          </Form.Item>
          <Form.Item name="roleIds" label="授予角色">
            <Select
              mode="multiple"
              allowClear
              placeholder="选择一个或多个角色"
              options={roles.map((r) => ({
                value: r.id,
                label: `${r.roleName} (${r.roleCode})`
              }))}
            />
          </Form.Item>
          {!editingUser ? (
            <>
              <Form.Item
                name="password"
                label="初始密码"
                extra="至少 10 位，需包含大写字母、小写字母、数字、特殊符号中的至少三类"
                rules={[
                  {
                    validator: async (_, value: string | undefined) => {
                      const source = userAuthSource || 'local';
                      if (source !== 'local') return;
                      if (!value) {
                        throw new Error('请输入初始密码');
                      }
                      await validatePasswordRule(value);
                    }
                  }
                ]}
              >
                <Input.Password
                  placeholder="自动生成 16 位高强度初始密码"
                  addonAfter={
                    <Space size={4}>
                      <Button
                        size="small"
                        type="link"
                        style={{ padding: 0, height: 'auto' }}
                        onClick={() => {
                          userForm.setFieldValue('password', generateStrongInitialPassword(16));
                        }}
                      >
                        重新生成
                      </Button>
                      <Button
                        size="small"
                        type="link"
                        style={{ padding: 0, height: 'auto' }}
                        onClick={async () => {
                          const pw = String(userForm.getFieldValue('password') || '');
                          if (!pw) return;
                          await navigator.clipboard?.writeText(pw);
                          message.success('已复制初始密码');
                        }}
                      >
                        复制
                      </Button>
                    </Space>
                  }
                />
              </Form.Item>
              <Form.Item name="mustResetPw" label="首次登录强制修改密码" valuePropName="checked">
                <Switch />
              </Form.Item>
            </>
          ) : (
            <>
              <Form.Item name="isActive" label="账号启用状态" valuePropName="checked">
                <Switch />
              </Form.Item>
              <Form.Item name="mustResetPw" label="下次登录强制修改密码" valuePropName="checked">
                <Switch />
              </Form.Item>
              <Form.Item
                name="resetPassword"
                label="重置密码（可选）"
                extra="重置密码后默认要求用户下次登录先修改密码"
                rules={[
                  {
                    validator: async (_, value: string | undefined) => {
                      if (!value) return;
                      await validatePasswordRule(value);
                    }
                  }
                ]}
              >
                <Input.Password placeholder="留空则保持原密码不变" />
              </Form.Item>
            </>
          )}
        </Form>
      </Modal>

      {/* Create Project Modal */}
      <Modal
        title="新建项目空间"
        open={projModalOpen}
        onCancel={() => setProjModalOpen(false)}
        onOk={async () => {
          const vals = await projForm.validateFields();
          await api.createProject(vals);
          projForm.resetFields();
          setProjModalOpen(false);
          await Promise.all([loadAll(), refreshProjects()]);
        }}
      >
        <Form form={projForm} layout="vertical">
          <Form.Item name="projCode" label="项目标识" rules={[{ required: true }]}>
            <Input placeholder="payments-core" />
          </Form.Item>
          <Form.Item name="projName" label="项目名称" rules={[{ required: true }]}>
            <Input />
          </Form.Item>
          <Form.Item name="remark" label="备注说明">
            <Input.TextArea rows={2} />
          </Form.Item>
        </Form>
      </Modal>

      {/* Create / Edit Asset Modal */}
      <AssetConnectionModal
        open={assetModalOpen}
        editingAsset={editingAsset}
        projects={projects}
        onClose={() => {
          setAssetModalOpen(false);
          setEditingAsset(null);
        }}
        onSaved={async () => {
          await Promise.all([loadAll(), refreshAssets()]);
        }}
      />

      {/* Create SSH Rule Modal */}
      <Modal
        title="新增 SSH 高危命令拦截规则"
        open={ruleModalOpen}
        onCancel={() => setRuleModalOpen(false)}
        onOk={async () => {
          const vals = await ruleForm.validateFields();
          await api.saveSshCmdRule({ ...vals, isEnabled: true });
          ruleForm.resetFields();
          setRuleModalOpen(false);
          await loadAll();
        }}
      >
        <Form form={ruleForm} layout="vertical" initialValues={{ envTier: 'prod', actionMode: 'confirm' }}>
          <Form.Item name="ruleName" label="规则名称" rules={[{ required: true }]}>
            <Input />
          </Form.Item>
          <Form.Item name="pattern" label="RE2 正则表达式" rules={[{ required: true }]}>
            <Input className="qs-mono" placeholder="iptables\s+-F" />
          </Form.Item>
          <Space>
            <Form.Item name="envTier" label="适用环境" style={{ width: 180 }}>
              <Select
                options={[
                  { value: '*', label: '全部环境 (*)' },
                  { value: 'prod', label: '生产 (prod)' },
                  { value: 'test', label: '测试 (test)' },
                  { value: 'dev', label: '开发 (dev)' }
                ]}
              />
            </Form.Item>
            <Form.Item name="actionMode" label="触发动作" style={{ width: 180 }}>
              <Select
                options={[
                  { value: 'block', label: '强制阻断 (block)' },
                  { value: 'confirm', label: '二次确认 (confirm)' },
                  { value: 'warn', label: '仅警告 (warn)' }
                ]}
              />
            </Form.Item>
          </Space>
          <Form.Item name="remark" label="提示说明">
            <Input />
          </Form.Item>
        </Form>
      </Modal>

      {/* Notification Channel Modal */}
      <Modal
        title={editingChannel ? `编辑通知渠道 · ${editingChannel.name}` : '新增 IM 通知渠道'}
        open={channelModalOpen}
        onCancel={() => setChannelModalOpen(false)}
        onOk={async () => {
          const vals = await channelForm.validateFields();
          await api.saveNotificationChannel({
            id: editingChannel?.id,
            name: vals.name,
            kind: vals.kind,
            webhookUrl: vals.webhookUrl,
            secret: vals.secret || undefined,
            isEnabled: vals.isEnabled ?? true
          });
          setChannelModalOpen(false);
          message.success('通知渠道已保存');
          await loadAll();
        }}
      >
        <Form form={channelForm} layout="vertical">
          <Form.Item name="name" label="渠道名称" rules={[{ required: true }]}>
            <Input placeholder="例如：核心交易告警飞书群" />
          </Form.Item>
          <Form.Item name="kind" label="平台类型" rules={[{ required: true }]}>
            <Select
              options={[
                { value: 'feishu', label: '飞书 (Feishu / Lark)' },
                { value: 'dingtalk', label: '钉钉 (DingTalk)' },
                { value: 'wecom', label: '企业微信 (WeCom)' },
                { value: 'webhook', label: '通用 Webhook' }
              ]}
            />
          </Form.Item>
          <Form.Item name="webhookUrl" label="Webhook URL" rules={[{ required: true }]}>
            <Input className="qs-mono" placeholder="https://open.feishu.cn/open-apis/bot/v2/hook/..." />
          </Form.Item>
          <Form.Item name="secret" label="加签密钥 (可选)">
            <Input.Password placeholder="钉钉/飞书签名密钥（可选）" />
          </Form.Item>
          <Form.Item name="isEnabled" label="启用状态" valuePropName="checked">
            <Switch />
          </Form.Item>
        </Form>
      </Modal>

      <UserGrantsDrawer
        user={grantDrawerUser}
        assets={assets}
        onClose={() => setGrantDrawerUser(null)}
      />
    </div>
  );
};
