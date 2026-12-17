import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Empty,
  Input,
  Modal,
  Radio,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { ApiOutlined, CopyOutlined, KeyOutlined, StopOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { showErrorModal } from '../ErrorDialog';
import type { AssetItem, WireProxyToken } from '../../types/api';

interface Props {
  open: boolean;
  assets: AssetItem[];
  defaultAssetId?: string;
  onClose: () => void;
}

const SUPPORTED_PROXY_DRIVERS = ['postgres', 'mysql', 'mariadb', 'tidb', 'redis'];

function isProxyCompatibleDriver(driverKey: string): boolean {
  const d = driverKey.toLowerCase();
  return SUPPORTED_PROXY_DRIVERS.some((k) => d.includes(k));
}

export const WireProxyConnectModal: React.FC<Props> = ({ open, assets, defaultAssetId, onClose }) => {
  const proxyAssets = useMemo(
    () => assets.filter((a) => a.assetKind === 'database' && isProxyCompatibleDriver(a.driverKey)),
    [assets]
  );

  const [assetId, setAssetId] = useState<string>('');
  const [database, setDatabase] = useState<string>('');
  const [accessMode, setAccessMode] = useState<'read' | 'write'>('read');
  const [expireHours, setExpireHours] = useState<number>(4);
  const [minting, setMinting] = useState(false);

  const [issued, setIssued] = useState<{
    rawToken: string;
    proxyHost: string;
    proxyPort: number;
    cliSnippet: string;
  } | null>(null);

  const [tokens, setTokens] = useState<WireProxyToken[]>([]);

  useEffect(() => {
    if (open) {
      setAssetId(defaultAssetId && proxyAssets.some((a) => a.id === defaultAssetId) ? defaultAssetId : proxyAssets[0]?.id || '');
      setIssued(null);
    }
  }, [open, defaultAssetId, proxyAssets]);

  const loadMyTokens = useCallback(async () => {
    try {
      const res = await api.listWireProxyTokens({ mine: true });
      setTokens(res.items || []);
    } catch {
      // ignore
    }
  }, []);

  useEffect(() => {
    if (open) {
      void loadMyTokens();
    }
  }, [open, loadMyTokens]);

  const handleMint = async () => {
    if (!assetId) {
      message.warning('请选择支持 Wire Proxy 的数据源 (PostgreSQL / MySQL / Redis)');
      return;
    }
    setMinting(true);
    try {
      const res = await api.createWireProxyToken({
        assetId,
        database: database.trim() || undefined,
        accessMode,
        expireHours
      });
      setIssued({
        rawToken: res.rawToken,
        proxyHost: res.proxyHost,
        proxyPort: res.proxyPort,
        cliSnippet: res.cliSnippet
      });
      message.success('已签发零密码代理临时凭据');
      await loadMyTokens();
    } catch (err) {
      showErrorModal({ key: 'wp-mint', title: '签发零密码代理凭据失败', error: err });
    } finally {
      setMinting(false);
    }
  };

  const copyText = (v: string) => {
    navigator.clipboard?.writeText(v).then(() => message.success('已复制到剪贴板'));
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      footer={null}
      width={720}
      title={
        <Space>
          <ApiOutlined />
          <span>零密码协议代理连接 (PostgreSQL / MySQL / Redis)</span>
        </Space>
      }
    >
      <Space orientation="vertical" size={14} style={{ width: '100%' }}>
        <Alert
          type="info"
          showIcon
          title="真实数据库账密永不下发到客户端"
          description="签发短时效令牌后，可使用本地 psql / mysql / redis-cli / Navicat 连接 Quesail Wire Proxy 端口；只读模式下任意写操作与 DDL 将在协议层直接拦截并返回标准数据库错误。"
        />

        <Space wrap size={10} style={{ width: '100%' }}>
          <Select
            showSearch
            style={{ width: 260 }}
            popupMatchSelectWidth={false}
            placeholder="选择数据源"
            value={assetId || undefined}
            onChange={setAssetId}
            optionFilterProp="label"
            options={proxyAssets.map((a) => ({
              value: a.id,
              label: `${a.assetName} (${a.driverKey} / ${a.envTier})`
            }))}
          />
          <Input
            style={{ width: 150 }}
            placeholder="目标库名 (可选)"
            value={database}
            onChange={(e) => setDatabase(e.target.value)}
          />
          <Radio.Group value={accessMode} onChange={(e) => setAccessMode(e.target.value)}>
            <Radio.Button value="read">只读</Radio.Button>
            <Radio.Button value="write">读写</Radio.Button>
          </Radio.Group>
          <Select
            style={{ width: 110 }}
            value={expireHours}
            onChange={setExpireHours}
            options={[
              { value: 1, label: '1 小时' },
              { value: 4, label: '4 小时' },
              { value: 24, label: '24 小时' },
              { value: 72, label: '72 小时' }
            ]}
          />
          <Button type="primary" icon={<KeyOutlined />} loading={minting} onClick={handleMint}>
            生成零密码命令
          </Button>
        </Space>

        {issued && (
          <Space orientation="vertical" size={8} style={{ width: '100%' }}>
            <Tag color="green">
              代理端点：{issued.proxyHost}:{issued.proxyPort} (临时令牌仅展示一次)
            </Tag>
            <Space.Compact style={{ width: '100%' }}>
              <Input readOnly value={issued.cliSnippet} className="qs-mono" />
              <Button type="primary" icon={<CopyOutlined />} onClick={() => copyText(issued.cliSnippet)}>
                复制连接命令
              </Button>
            </Space.Compact>
          </Space>
        )}

        <div>
          <Typography.Text strong style={{ display: 'block', marginBottom: 8 }}>
            我的代理凭据记录
          </Typography.Text>
          <Table
            rowKey="id"
            size="small"
            pagination={{ pageSize: 5 }}
            locale={{ emptyText: <Empty description="暂无已签发的临时代理凭据" /> }}
            dataSource={tokens}
            columns={[
              { title: '前缀', dataIndex: 'tokenPrefix', width: 120, render: (v: string) => <span className="qs-mono">{v}...</span> },
              { title: '数据源', key: 'asset', render: (_, t) => `${t.assetName || t.assetId} (${t.protocolKind})` },
              { title: '模式', dataIndex: 'accessMode', width: 70, render: (v: string) => <Tag>{v}</Tag> },
              {
                title: '状态',
                dataIndex: 'tokenState',
                width: 85,
                render: (v: string) => <Tag color={v === 'active' ? 'green' : 'default'}>{v}</Tag>
              },
              { title: '过期时间', dataIndex: 'expireMs', width: 150, render: (v: number) => new Date(v).toLocaleString() },
              {
                title: '操作',
                width: 80,
                render: (_, t) =>
                  t.tokenState === 'active' ? (
                    <Button
                      size="small"
                      danger
                      icon={<StopOutlined />}
                      onClick={async () => {
                        await api.revokeWireProxyToken(t.id);
                        message.success('已吊销');
                        await loadMyTokens();
                      }}
                    >
                      吊销
                    </Button>
                  ) : null
              }
            ]}
          />
        </div>
      </Space>
    </Modal>
  );
};
