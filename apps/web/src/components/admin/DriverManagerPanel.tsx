import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Input,
  Popconfirm,
  Select,
  Space,
  Statistic,
  Table,
  Tag,
  Tooltip,
  Typography,
  message
} from 'antd';
import {
  ApiOutlined,
  CheckCircleOutlined,
  CloudDownloadOutlined,
  DeleteOutlined,
  ExclamationCircleOutlined,
  ReloadOutlined,
  UploadOutlined
} from '@ant-design/icons';
import { api, isAuthExpiredError } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { DriverCatalogItem, DriverRuntimeInfo } from '../../types/api';
import { DbDriverIcon } from '../DbDriverIcon';
import { showErrorModal } from '../ErrorDialog';

export interface DriverManagerPanelProps {
  initialDriverKey?: string;
}

function formatBytes(bytes?: number): string {
  const val = Number(bytes || 0);
  if (val <= 0) return '0 B';
  if (val < 1024) return `${val} B`;
  if (val < 1024 * 1024) return `${(val / 1024).toFixed(1)} KB`;
  return `${(val / (1024 * 1024)).toFixed(2)} MB`;
}

const TIER_LABELS: Record<string, string> = {
  builtin_native: '内置原生',
  builtin_protocol: '内置协议',
  worker_component: '独立组件',
  managed_jdbc: '托管 JDBC',
  vendor_jdbc: '厂商 JDBC'
};

export const DriverManagerPanel: React.FC<DriverManagerPanelProps> = ({ initialDriverKey }) => {
  const { themeSpec, hasCapability } = useApp();
  const canManageAssets = hasCapability('assets:manage');

  const [runtime, setRuntime] = useState<DriverRuntimeInfo | null>(null);
  const [drivers, setDrivers] = useState<DriverCatalogItem[]>([]);
  const [loading, setLoading] = useState(false);

  const [searchText, setSearchText] = useState(initialDriverKey || '');
  const [tierFilter, setTierFilter] = useState<string>('all');
  const [statusFilter, setStatusFilter] = useState<string>('all');
  const [mirrorUrl, setMirrorUrl] = useState('');

  const [busyKey, setBusyKey] = useState<string | null>(null);
  const uploadTargetKeyRef = useRef<string | null>(null);
  const fileInputRef = useRef<HTMLInputElement>(null);

  useEffect(() => {
    if (initialDriverKey) {
      setSearchText(initialDriverKey);
    }
  }, [initialDriverKey]);

  const loadDrivers = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.listDrivers();
      setRuntime(res.runtime || null);
      setDrivers(Array.isArray(res.drivers) ? res.drivers : []);
    } catch (err) {
      if (!isAuthExpiredError(err)) {
        showErrorModal({ key: 'drivers-list-load', title: '加载驱动目录失败', error: err });
      }
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadDrivers();
  }, [loadDrivers]);

  const filteredDrivers = useMemo(() => {
    const q = searchText.trim().toLowerCase();
    return drivers.filter((d) => {
      if (tierFilter !== 'all' && d.tier !== tierFilter) return false;
      if (statusFilter === 'ready' && d.status !== 'ready') return false;
      if (statusFilter === 'missing' && d.status === 'ready') return false;
      if (!q) return true;
      return (
        d.driverKey.toLowerCase().includes(q) ||
        d.displayName.toLowerCase().includes(q) ||
        d.displayNameEn.toLowerCase().includes(q) ||
        (d.jarName || '').toLowerCase().includes(q) ||
        (d.mavenArtifact || '').toLowerCase().includes(q)
      );
    });
  }, [drivers, searchText, tierFilter, statusFilter]);

  const handleTriggerUpload = (driverKey: string) => {
    if (!canManageAssets) {
      message.warning('当前账号缺少资产管理权限 (assets:manage)');
      return;
    }
    uploadTargetKeyRef.current = driverKey;
    fileInputRef.current?.click();
  };

  const handleFileSelected = async (e: React.ChangeEvent<HTMLInputElement>) => {
    const file = e.target.files?.[0];
    const targetKey = uploadTargetKeyRef.current;
    e.target.value = '';
    uploadTargetKeyRef.current = null;
    if (!file || !targetKey) return;

    if (!file.name.toLowerCase().endsWith('.jar')) {
      showErrorModal({ key: 'driver-invalid-jar', title: '驱动文件格式无效', error: '请选择扩展名为 .jar 的官方 JDBC 驱动文件' });
      return;
    }

    setBusyKey(targetKey);
    try {
      const res = await api.uploadDriverJar(targetKey, file);
      setRuntime(res.runtime);
      setDrivers((prev) => prev.map((d) => (d.driverKey === res.driver.driverKey ? res.driver : d)));
      message.success(`已为 ${res.driver.displayName} 安装驱动 ${res.driver.jarName}`);
    } catch (err) {
      if (!isAuthExpiredError(err)) {
        showErrorModal({ key: `driver-upload:${targetKey}`, title: '上传驱动 JAR 失败', error: err });
      }
    } finally {
      setBusyKey(null);
    }
  };

  const handleDownloadJar = async (row: DriverCatalogItem) => {
    if (!canManageAssets) {
      message.warning('当前账号缺少资产管理权限 (assets:manage)');
      return;
    }
    setBusyKey(row.driverKey);
    try {
      const res = await api.downloadDriverJar(row.driverKey, mirrorUrl.trim() || undefined);
      setRuntime(res.runtime);
      setDrivers((prev) => prev.map((d) => (d.driverKey === res.driver.driverKey ? res.driver : d)));
      message.success(`已下载并安装 ${res.driver.displayName} 驱动 (${res.driver.jarName})`);
    } catch (err) {
      if (!isAuthExpiredError(err)) {
        showErrorModal({ key: `driver-download:${row.driverKey}`, title: `在线下载 ${row.displayName} 驱动失败`, error: err });
      }
    } finally {
      setBusyKey(null);
    }
  };

  const handleDeleteJar = async (row: DriverCatalogItem) => {
    if (!canManageAssets) return;
    setBusyKey(row.driverKey);
    try {
      const res = await api.deleteDriverJar(row.driverKey);
      setRuntime(res.runtime);
      setDrivers((prev) => prev.map((d) => (d.driverKey === res.driver.driverKey ? res.driver : d)));
      message.success(`已移除 ${row.displayName} 本地驱动 JAR`);
    } catch (err) {
      if (!isAuthExpiredError(err)) {
        showErrorModal({ key: `driver-delete:${row.driverKey}`, title: `移除 ${row.displayName} 驱动失败`, error: err });
      }
    } finally {
      setBusyKey(null);
    }
  };

  const missingRuntime = runtime && (!runtime.javaAvailable || !runtime.jdbcBridgeAvailable);

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <input
        ref={fileInputRef}
        type="file"
        accept=".jar"
        style={{ display: 'none' }}
        onChange={handleFileSelected}
      />

      {/* Runtime Environment Strip */}
      <Card
        size="small"
        title={
          <Space size={6}>
            <ApiOutlined style={{ color: themeSpec.colors.accentText }} />
            <span>驱动与 Java 运行时环境</span>
          </Space>
        }
        extra={
          <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadDrivers()}>
            刷新状态
          </Button>
        }
      >
        <Space wrap size={16} style={{ width: '100%', justifyContent: 'space-between' }}>
          <Space wrap size={24}>
            <Statistic
              title="Java 运行时 (JRE 17+)"
              value={runtime?.javaAvailable ? runtime.javaVersion || '已就绪' : '未检测到'}
              prefix={
                runtime?.javaAvailable ? (
                  <CheckCircleOutlined style={{ color: themeSpec.colors.success }} />
                ) : (
                  <ExclamationCircleOutlined style={{ color: themeSpec.colors.warning }} />
                )
              }
              valueStyle={{
                fontSize: 15,
                color: runtime?.javaAvailable ? themeSpec.colors.success : themeSpec.colors.warning
              }}
            />
            <Statistic
              title="JDBC 桥接组件"
              value={runtime?.jdbcBridgeAvailable ? '已就绪' : '当前镜像未包含'}
              prefix={
                runtime?.jdbcBridgeAvailable ? (
                  <CheckCircleOutlined style={{ color: themeSpec.colors.success }} />
                ) : (
                  <ExclamationCircleOutlined style={{ color: themeSpec.colors.warning }} />
                )
              }
              valueStyle={{
                fontSize: 15,
                color: runtime?.jdbcBridgeAvailable ? themeSpec.colors.success : themeSpec.colors.warning
              }}
            />
            <Statistic
              title="驱动存储占用"
              value={formatBytes(runtime?.totalBytes)}
              valueStyle={{ fontSize: 15 }}
            />
          </Space>

          {runtime?.driversDir && (
            <div style={{ maxWidth: 380 }}>
              <Typography.Text type="secondary" style={{ fontSize: 12, display: 'block' }}>
                服务端驱动持久化目录
              </Typography.Text>
              <Typography.Text className="qs-mono" style={{ fontSize: 12 }} copyable>
                {runtime.driversDir}
              </Typography.Text>
            </div>
          )}
        </Space>

        {missingRuntime && (
          <Alert
            type="warning"
            showIcon
            style={{ marginTop: 12 }}
            message="当前容器/宿主环境缺少完整 JDBC 桥接或 JRE 运行时"
            description="使用达梦 DM8、金仓、GaussDB 等 JDBC 驱动需部署 Full 镜像（含 OpenJDK 17 与 quesail-jdbc-bridge.jar）；内置 PostgreSQL / MySQL / SQLite / ClickHouse / Redis 等原生协议驱动不受影响。"
          />
        )}
      </Card>

      {/* Driver Catalog Table */}
      <Card
        size="small"
        title={`驱动目录 (${filteredDrivers.length} / ${drivers.length})`}
        extra={
          <Space wrap size={8}>
            <Input.Search
              allowClear
              size="small"
              placeholder="搜索驱动名、key 或 JAR 文件"
              value={searchText}
              onChange={(e) => setSearchText(e.target.value)}
              style={{ width: 220 }}
            />
            <Select
              size="small"
              value={tierFilter}
              onChange={setTierFilter}
              style={{ width: 126 }}
              options={[
                { value: 'all', label: '全部分类' },
                { value: 'builtin_native', label: '内置原生' },
                { value: 'builtin_protocol', label: '内置协议' },
                { value: 'worker_component', label: '独立组件' },
                { value: 'managed_jdbc', label: '托管 JDBC' },
                { value: 'vendor_jdbc', label: '厂商 JDBC' }
              ]}
            />
            <Select
              size="small"
              value={statusFilter}
              onChange={setStatusFilter}
              style={{ width: 118 }}
              options={[
                { value: 'all', label: '全部状态' },
                { value: 'ready', label: '已就绪' },
                { value: 'missing', label: '缺少驱动' }
              ]}
            />
            <Input
              size="small"
              allowClear
              placeholder="可选 Maven 镜像地址 (如阿里云)"
              value={mirrorUrl}
              onChange={(e) => setMirrorUrl(e.target.value)}
              style={{ width: 220 }}
            />
          </Space>
        }
      >
        <Table<DriverCatalogItem>
          rowKey="driverKey"
          size="small"
          loading={loading}
          scroll={{ x: 'max-content' }}
          pagination={{ pageSize: 20, showSizeChanger: true }}
          dataSource={filteredDrivers}
          columns={[
            {
              title: '驱动名称',
              dataIndex: 'displayName',
              render: (_: unknown, row) => (
                <Space size={8}>
                  <DbDriverIcon driverKey={row.driverKey} size={18} />
                  <div>
                    <Typography.Text strong style={{ fontSize: 13 }}>
                      {row.displayName}
                    </Typography.Text>
                    <div>
                      <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 11 }}>
                        {row.driverKey}
                      </Typography.Text>
                    </div>
                  </div>
                </Space>
              )
            },
            {
              title: '接口 / 分类',
              dataIndex: 'interface',
              width: 165,
              render: (iface: string, row) => (
                <Space size={4}>
                  <Tag>{iface}</Tag>
                  <Tag
                    style={{
                      backgroundColor: themeSpec.colors.bgSubtle,
                      borderColor: themeSpec.colors.border,
                      color: themeSpec.colors.textSecondary
                    }}
                  >
                    {TIER_LABELS[row.tier] || row.tier}
                  </Tag>
                </Space>
              )
            },
            {
              title: '状态',
              dataIndex: 'status',
              width: 110,
              render: (st: string) => {
                if (st === 'ready') {
                  return <Tag color="success">已就绪</Tag>;
                }
                if (st === 'missing_runtime') {
                  return <Tag color="error">缺少运行时</Tag>;
                }
                if (st === 'missing_worker') {
                  return <Tag color="error">缺少组件</Tag>;
                }
                return <Tag color="warning">缺少 JAR</Tag>;
              }
            },
            {
              title: '驱动版本',
              dataIndex: 'driverVersion',
              width: 145,
              render: (ver: string | undefined) =>
                ver ? (
                  <Typography.Text className="qs-mono" style={{ fontSize: 12 }}>
                    {ver}
                  </Typography.Text>
                ) : (
                  <Tag color="warning">未安装</Tag>
                )
            },
            {
              title: '已安装驱动文件',
              dataIndex: 'jarName',
              render: (jarName: string | undefined, row) =>
                row.installed ? (
                  <Tooltip title={row.jarPath}>
                    <Space size={6}>
                      <Typography.Text className="qs-mono" style={{ fontSize: 12 }}>
                        {jarName}
                      </Typography.Text>
                      <Tag>{formatBytes(row.jarSizeBytes)}</Tag>
                    </Space>
                  </Tooltip>
                ) : (
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    {row.notes || '—'}
                  </Typography.Text>
                )
            },
            {
              title: '操作',
              key: 'actions',
              width: 240,
              render: (_: unknown, row) => {
                const supportsJar = row.interface === 'JDBC' || row.downloadable;
                if (!supportsJar) {
                  return (
                    <Typography.Text type={row.status === 'ready' ? 'secondary' : 'danger'} style={{ fontSize: 12 }}>
                      {row.status === 'ready' ? '开箱即用' : '缺少独立组件'}
                    </Typography.Text>
                  );
                }
                const isBusy = busyKey === row.driverKey;
                return (
                  <Space size={6}>
                    <Button
                      size="small"
                      icon={<UploadOutlined />}
                      disabled={!canManageAssets}
                      loading={isBusy}
                      onClick={() => handleTriggerUpload(row.driverKey)}
                    >
                      {row.installed ? '替换 JAR' : '上传 JAR'}
                    </Button>
                    {row.downloadable && (
                      <Button
                        size="small"
                        type="primary"
                        ghost
                        icon={<CloudDownloadOutlined />}
                        disabled={!canManageAssets}
                        loading={isBusy}
                        onClick={() => void handleDownloadJar(row)}
                      >
                        在线下载
                      </Button>
                    )}
                    {row.installed && (
                      <Popconfirm
                        title={`移除 ${row.displayName} 本地驱动 JAR`}
                        okText="移除"
                        cancelText="取消"
                        onConfirm={() => void handleDeleteJar(row)}
                      >
                        <Button
                          size="small"
                          danger
                          icon={<DeleteOutlined />}
                          disabled={!canManageAssets}
                          loading={isBusy}
                        >
                          移除
                        </Button>
                      </Popconfirm>
                    )}
                  </Space>
                );
              }
            }
          ]}
        />
      </Card>
    </Space>
  );
};
