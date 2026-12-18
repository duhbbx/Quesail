import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Form,
  Input,
  Select,
  Space,
  Switch,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CloudSyncOutlined,
  CodeOutlined,
  DownloadOutlined,
  KeyOutlined,
  ReloadOutlined,
  SafetyCertificateOutlined
} from '@ant-design/icons';
import { ApiError, api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, ExternalKmsConfig, TerraformExportResult } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { MfaStepUpModal } from '../MfaStepUpModal';

interface KmsVaultPanelProps {
  assets: AssetItem[];
}

export const KmsVaultPanel: React.FC<KmsVaultPanelProps> = ({ assets }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [kmsCfg, setKmsCfg] = useState<ExternalKmsConfig>({
    enabled: false,
    addr: '',
    namespace: '',
    mountPath: 'secret',
    pathPrefix: 'quesail/assets',
    syncPamRotations: true
  });
  const [tokenInput, setTokenInput] = useState('');
  const [savingKms, setSavingKms] = useState(false);
  const [testingKms, setTestingKms] = useState(false);

  const [syncAssetId, setSyncAssetId] = useState<string>(assets[0]?.id || '');
  const [syncDir, setSyncDir] = useState<'push' | 'pull'>('push');
  const [syncing, setSyncing] = useState(false);
  const [mfaOpen, setMfaOpen] = useState(false);

  const [tfData, setTfData] = useState<TerraformExportResult | null>(null);
  const [loadingTf, setLoadingTf] = useState(false);

  const loadKms = useCallback(async () => {
    try {
      const res = await api.getExternalKmsConfig();
      if (res?.config) setKmsCfg(res.config);
    } catch (err) {
      showErrorModal({ key: 'kms-load', title: '加载外部 Vault KMS 配置失败', error: err });
    }
  }, []);

  const loadTerraform = useCallback(async () => {
    setLoadingTf(true);
    try {
      const res = await api.exportTerraformHCL();
      setTfData(res);
    } catch (err) {
      showErrorModal({ key: 'tf-load', title: '导出 Terraform HCL 失败', error: err });
    } finally {
      setLoadingTf(false);
    }
  }, []);

  useEffect(() => {
    void loadKms();
    void loadTerraform();
  }, [loadKms, loadTerraform]);

  const handleSaveKms = async () => {
    setSavingKms(true);
    try {
      const res = await api.saveExternalKmsConfig({
        ...kmsCfg,
        token: tokenInput.trim() || undefined
      });
      setKmsCfg(res.config);
      setTokenInput('');
      message.success('已保存外部 HashiCorp Vault KMS 配置');
    } catch (err) {
      showErrorModal({ key: 'kms-save', title: '保存 Vault KMS 配置失败', error: err });
    } finally {
      setSavingKms(false);
    }
  };

  const handleTestKms = async () => {
    setTestingKms(true);
    try {
      const res = await api.testExternalKms();
      message.success(res.message || 'Vault 连通性测试通过');
    } catch (err) {
      showErrorModal({ key: 'kms-test', title: 'Vault 连通性测试失败', error: err });
    } finally {
      setTestingKms(false);
    }
  };

  const handleSyncAsset = async () => {
    if (!syncAssetId) return;
    setSyncing(true);
    try {
      await api.syncAssetKms(syncAssetId, syncDir);
      message.success(syncDir === 'push' ? '已将资产凭据安全推送写入 Vault KV v2' : '已从 Vault KV v2 拉取凭据并更新本地密文库');
    } catch (err) {
      if (err instanceof ApiError && err.status === 403 && err.code === 'mfa_required') {
        setMfaOpen(true);
        return;
      }
      showErrorModal({ key: 'kms-sync', title: 'KMS 双向同步失败', error: err });
    } finally {
      setSyncing(false);
    }
  };

  const downloadFile = (filename: string, content: string) => {
    const blob = new Blob([content], { type: 'text/plain;charset=utf-8' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
    URL.revokeObjectURL(url);
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Tabs
        items={[
          {
            key: 'vault',
            label: (
              <Space size={6}>
                <KeyOutlined />
                <span>HashiCorp Vault / KMS 托管</span>
              </Space>
            ),
            children: (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
                <Alert
                  type="info"
                  showIcon
                  message="外部 HashiCorp Vault KV v2 密钥引擎集成"
                  description="启用后，可在 PAM 改密轮换成功时自动双写至 Vault KV v2，并支持对单个资产凭据执行受 Step-Up MFA 保护的推送/拉取双向同步。"
                />
                <Card
                  size="small"
                  title="Vault 服务配置"
                  extra={
                    kmsCfg.tokenSet ? <Tag color="green">Token 已加密存储</Tag> : <Tag>未设置 Token</Tag>
                  }
                >
                  <Form layout="vertical">
                    <Space size={24} wrap style={{ marginBottom: 12 }}>
                      <Space size={8}>
                        <Switch checked={kmsCfg.enabled} onChange={(v) => setKmsCfg((prev) => ({ ...prev, enabled: v }))} />
                        <Typography.Text>启用外部 Vault KMS</Typography.Text>
                      </Space>
                      <Space size={8}>
                        <Switch
                          checked={kmsCfg.syncPamRotations}
                          onChange={(v) => setKmsCfg((prev) => ({ ...prev, syncPamRotations: v }))}
                        />
                        <Typography.Text>PAM 改密后自动双写同步至 Vault</Typography.Text>
                      </Space>
                    </Space>
                    <Space style={{ width: '100%' }} size={12} wrap>
                      <Form.Item label="Vault 地址" style={{ width: 280 }}>
                        <Input
                          value={kmsCfg.addr}
                          onChange={(e) => setKmsCfg((prev) => ({ ...prev, addr: e.target.value }))}
                          placeholder="https://vault.internal:8200"
                        />
                      </Form.Item>
                      <Form.Item label="KV v2 Mount Path" style={{ width: 150 }}>
                        <Input
                          value={kmsCfg.mountPath}
                          onChange={(e) => setKmsCfg((prev) => ({ ...prev, mountPath: e.target.value }))}
                          placeholder="secret"
                        />
                      </Form.Item>
                      <Form.Item label="Path Prefix" style={{ width: 190 }}>
                        <Input
                          value={kmsCfg.pathPrefix}
                          onChange={(e) => setKmsCfg((prev) => ({ ...prev, pathPrefix: e.target.value }))}
                          placeholder="quesail/assets"
                        />
                      </Form.Item>
                      <Form.Item label="Namespace (可选)" style={{ width: 150 }}>
                        <Input
                          value={kmsCfg.namespace || ''}
                          onChange={(e) => setKmsCfg((prev) => ({ ...prev, namespace: e.target.value }))}
                          placeholder="admin"
                        />
                      </Form.Item>
                    </Space>
                    <Form.Item label="Vault Token（留空保留当前已加密 Token）">
                      <Input.Password
                        value={tokenInput}
                        onChange={(e) => setTokenInput(e.target.value)}
                        placeholder="hvs.xxxxx"
                      />
                    </Form.Item>
                    <Space>
                      <Button type="primary" loading={savingKms} onClick={() => void handleSaveKms()}>
                        保存配置
                      </Button>
                      <Button loading={testingKms} onClick={() => void handleTestKms()}>
                        测试 Vault 连通性
                      </Button>
                    </Space>
                  </Form>
                </Card>

                <Card size="small" title="资产密钥手动推拉同步（Step-Up MFA 保护）">
                  <Space wrap>
                    <Select
                      showSearch
                      optionFilterProp="label"
                      style={{ width: 260 }}
                      value={syncAssetId || undefined}
                      onChange={setSyncAssetId}
                      options={assets.map((a) => ({
                        value: a.id,
                        label: `${a.assetName} (${a.driverKey} / ${a.envTier})`
                      }))}
                    />
                    <Select
                      style={{ width: 190 }}
                      value={syncDir}
                      onChange={setSyncDir}
                      options={[
                        { value: 'push', label: '推送到 Vault KV v2' },
                        { value: 'pull', label: '从 Vault 拉取覆写本地' }
                      ]}
                    />
                    <Button
                      type="primary"
                      icon={<CloudSyncOutlined />}
                      loading={syncing}
                      disabled={!syncAssetId}
                      onClick={() => void handleSyncAsset()}
                    >
                      立即同步
                    </Button>
                  </Space>
                </Card>
              </Space>
            )
          },
          {
            key: 'terraform',
            label: (
              <Space size={6}>
                <CodeOutlined />
                <span>Terraform IaC 导出</span>
              </Space>
            ),
            children: (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
                <Card
                  size="small"
                  title={
                    <Space size={8}>
                      <SafetyCertificateOutlined style={{ color: c.accent }} />
                      <span>Terraform Provider & 零明文密钥 HCL 快照</span>
                      {tfData?.counts && (
                        <Tag color="blue">
                          {`${tfData.counts.projects} 项目 · ${tfData.counts.assets} 资产 · ${tfData.counts.pamPolicies} PAM 策略`}
                        </Tag>
                      )}
                    </Space>
                  }
                  extra={
                    <Space size={8}>
                      <Button size="small" icon={<ReloadOutlined spin={loadingTf} />} onClick={() => void loadTerraform()}>
                        重新生成
                      </Button>
                      <Button
                        size="small"
                        icon={<DownloadOutlined />}
                        disabled={!tfData?.mainTf}
                        onClick={() => tfData && downloadFile('main.tf', tfData.mainTf)}
                      >
                        下载 main.tf
                      </Button>
                      <Button
                        size="small"
                        icon={<DownloadOutlined />}
                        disabled={!tfData?.variablesTf}
                        onClick={() => tfData && downloadFile('variables.tf', tfData.variablesTf)}
                      >
                        下载 variables.tf
                      </Button>
                    </Space>
                  }
                >
                  <Space direction="vertical" size={10} style={{ width: '100%' }}>
                    <Alert
                      type="success"
                      showIcon
                      message="密码占位符已自动外置至敏感变量"
                      description="所有导出 HCL 中的数据库/主机密码均引用 TF_VAR_asset_pw_* 敏感变量占位符，绝不在 main.tf 或 Git 仓库中包含任何明文凭据。配套 Provider SDK 位于 deploy/terraform/terraform-provider-quesail/。"
                    />
                    <Typography.Text strong style={{ fontSize: 12.5 }}>
                      main.tf
                    </Typography.Text>
                    <div style={{ height: 320, border: `1px solid ${c.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
                      <CodeMirrorEditor value={tfData?.mainTf || '# 加载中'} language="text" readOnly />
                    </div>
                  </Space>
                </Card>
              </Space>
            )
          }
        ]}
      />

      <MfaStepUpModal
        open={mfaOpen}
        opLabel="外部 KMS 资产密钥双向同步"
        onCancel={() => setMfaOpen(false)}
        onSuccess={() => {
          setMfaOpen(false);
          void handleSyncAsset();
        }}
      />
    </Space>
  );
};
