import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Col,
  Form,
  Input,
  InputNumber,
  Row,
  Select,
  Space,
  Switch,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CloudServerOutlined,
  KeyOutlined,
  SafetyCertificateOutlined,
  SaveOutlined,
  SendOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import type {
  AuthProviderConfig,
  NotificationChannel,
  SecurityPolicy,
  SiemConfig,
  SiemStats
} from '../../types/api';
import { showErrorModal } from '../ErrorDialog';
import { EnterpriseSsoOrgSyncPanel } from './EnterpriseSsoOrgSyncPanel';

interface SsoSecurityPanelProps {
  channels?: NotificationChannel[];
}

export const SsoSecurityPanel: React.FC<SsoSecurityPanelProps> = ({ channels = [] }) => {
  const [loading, setLoading] = useState(false);
  const [savingAuth, setSavingAuth] = useState(false);
  const [savingPolicy, setSavingPolicy] = useState(false);
  const [currentIp, setCurrentIp] = useState('');

  const [providers, setProviders] = useState<AuthProviderConfig>({
    ldap: {
      enabled: false,
      host: '',
      port: 389,
      useTls: false,
      baseDn: '',
      bindUserFmt: 'uid=%s,ou=users,dc=corp,dc=local',
      roleMapping: {},
      defaultRole: 'dev_reader'
    },
    oidc: {
      enabled: false,
      issuer: '',
      clientId: '',
      clientSecret: '',
      tokenEndpoint: '',
      userInfoUrl: '',
      redirectUri: typeof window !== 'undefined' ? `${window.location.origin}/login` : '',
      roleMapping: {},
      defaultRole: 'dev_reader'
    }
  });
  const [ldapRoleMapText, setLdapRoleMapText] = useState('{}');
  const [oidcRoleMapText, setOidcRoleMapText] = useState('{}');

  const [policy, setPolicy] = useState<SecurityPolicy>({
    ipAllowlistEnabled: false,
    ipAllowlistCidrs: [],
    enforceMfaForAdmins: false,
    enforceMfaAllUsers: false,
    requireMfaForSensitiveOps: false,
    mfaStepUpTtlMinutes: 15,
    exportRateLimitPerHour: 20,
    maxQueryRowsAlert: 50000,
    notifyChannelId: ''
  });
  const [cidrText, setCidrText] = useState('');

  const [siemConfig, setSiemConfig] = useState<SiemConfig>({
    enabled: false,
    syslogEnabled: false,
    syslogProtocol: 'udp',
    syslogAddr: '',
    syslogFormat: 'rfc5424',
    webhookEnabled: false,
    webhookUrl: '',
    webhookToken: '',
    webhookTokenSet: false,
    minRiskLevel: 'medium',
    opKinds: []
  });
  const [siemStats, setSiemStats] = useState<SiemStats>({
    sentTotal: 0,
    failedTotal: 0,
    droppedTotal: 0,
    lastSentMs: 0
  });
  const [savingSiem, setSavingSiem] = useState(false);
  const [testingSiem, setTestingSiem] = useState(false);

  const loadAll = useCallback(async () => {
    setLoading(true);
    try {
      const [provRes, secRes, siemRes] = await Promise.all([
        api.getAuthProviders(),
        api.getSecurityPolicy(),
        api.getSiemConfig().catch(() => null)
      ]);
      setProviders({
        ldap: { ...provRes.ldap, roleMapping: provRes.ldap?.roleMapping || {} },
        oidc: { ...provRes.oidc, roleMapping: provRes.oidc?.roleMapping || {}, clientSecret: '' }
      });
      setLdapRoleMapText(JSON.stringify(provRes.ldap?.roleMapping || {}, null, 2));
      setOidcRoleMapText(JSON.stringify(provRes.oidc?.roleMapping || {}, null, 2));
      setPolicy(secRes.policy);
      setCidrText((secRes.policy.ipAllowlistCidrs || []).join('\n'));
      setCurrentIp(secRes.currentIp || '');
      if (siemRes) {
        setSiemConfig({ ...siemRes.config, webhookToken: '' });
        setSiemStats(siemRes.stats);
      }
    } catch (err) {
      showErrorModal({ key: 'sso-sec-load', title: '加载 SSO 与安全策略失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadAll();
  }, [loadAll]);

  const handleSaveProviders = async () => {
    let ldapMap: Record<string, string> = {};
    let oidcMap: Record<string, string> = {};
    try {
      ldapMap = JSON.parse(ldapRoleMapText || '{}');
      oidcMap = JSON.parse(oidcRoleMapText || '{}');
    } catch {
      message.error('角色映射必须为合法 JSON 对象格式');
      return;
    }
    setSavingAuth(true);
    try {
      await api.saveAuthProviders({
        ldap: { ...providers.ldap, roleMapping: ldapMap },
        oidc: { ...providers.oidc, roleMapping: oidcMap }
      });
      message.success('企业 LDAP / OIDC 身份认证配置已保存');
      await loadAll();
    } catch (err) {
      showErrorModal({ key: 'sso-save', title: '保存企业认证配置失败', error: err });
    } finally {
      setSavingAuth(false);
    }
  };

  const handleSavePolicy = async () => {
    const cidrs = cidrText
      .split(/[\n,;]+/)
      .map((s) => s.trim())
      .filter(Boolean);
    setSavingPolicy(true);
    try {
      const res = await api.saveSecurityPolicy({
        ...policy,
        ipAllowlistCidrs: cidrs
      });
      setPolicy(res.policy);
      setCidrText((res.policy.ipAllowlistCidrs || []).join('\n'));
      message.success('安全风控与 IP 白名单策略已生效');
    } catch (err) {
      showErrorModal({ key: 'sec-pol-save', title: '保存安全风控策略失败', error: err });
    } finally {
      setSavingPolicy(false);
    }
  };

  const handleSaveSiem = async () => {
    setSavingSiem(true);
    try {
      const res = await api.updateSiemConfig(siemConfig);
      setSiemConfig({ ...res.config, webhookToken: '' });
      setSiemStats(res.stats);
      message.success('SIEM 实时审计推送配置已保存');
    } catch (err) {
      showErrorModal({ key: 'siem-save', title: '保存 SIEM 配置失败', error: err });
    } finally {
      setSavingSiem(false);
    }
  };

  const handleTestSiem = async () => {
    setTestingSiem(true);
    try {
      const res = await api.testSiemForwarder();
      setSiemStats(res.stats);
      const summary = Object.entries(res.outcomes || {})
        .map(([k, v]) => `${k}: ${v}`)
        .join('；');
      const hasErr = Object.values(res.outcomes || {}).some((v) => String(v).startsWith('error'));
      if (hasErr) {
        message.warning(`SIEM 测试存在异常：${summary}`);
      } else {
        message.success(`SIEM 测试事件已发送（${summary || 'ok'}）`);
      }
    } catch (err) {
      showErrorModal({ key: 'siem-test', title: '测试 SIEM 推送失败', error: err });
    } finally {
      setTestingSiem(false);
    }
  };

  return (
    <Card size="small" loading={loading} title="企业身份联合认证 (SSO / LDAP) 与访问风控">
      <Tabs
        items={[
          {
            key: 'risk',
            label: (
              <Space size={6}>
                <SafetyCertificateOutlined />
                <span>IP 白名单与防拖库风控</span>
              </Space>
            ),
            children: (
              <Space direction="vertical" size={14} style={{ width: '100%' }}>
                <Alert
                  type="info"
                  showIcon
                  message={`您当前的请求来源 IP 为 ${currentIp || '-'}。启用 IP 白名单前请确认该 IP 或所属 CIDR 网段已在允许列表中，防止管理员自身被锁定。`}
                />
                <Form layout="vertical" size="small">
                  <Row gutter={16}>
                    <Col span={6}>
                      <Form.Item label="启用全局 API IP 白名单校验">
                        <Switch
                          checked={policy.ipAllowlistEnabled}
                          onChange={(v) => setPolicy((p) => ({ ...p, ipAllowlistEnabled: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={6}>
                      <Form.Item label="管理员强制开启 MFA">
                        <Switch
                          checked={policy.enforceMfaForAdmins}
                          onChange={(v) => setPolicy((p) => ({ ...p, enforceMfaForAdmins: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={6}>
                      <Form.Item label="全员强制开启 MFA">
                        <Switch
                          checked={policy.enforceMfaAllUsers}
                          onChange={(v) => setPolicy((p) => ({ ...p, enforceMfaAllUsers: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={6}>
                      <Form.Item label="敏感操作二次 MFA 校验">
                        <Switch
                          checked={Boolean(policy.requireMfaForSensitiveOps)}
                          onChange={(v) => setPolicy((p) => ({ ...p, requireMfaForSensitiveOps: v }))}
                        />
                      </Form.Item>
                    </Col>
                  </Row>
                  {policy.requireMfaForSensitiveOps && (
                    <Row gutter={16}>
                      <Col span={8}>
                        <Form.Item label="Step-Up MFA 免重验有效期（分钟）">
                          <InputNumber
                            min={1}
                            max={120}
                            style={{ width: '100%' }}
                            value={policy.mfaStepUpTtlMinutes ?? 15}
                            onChange={(v) => setPolicy((p) => ({ ...p, mfaStepUpTtlMinutes: Number(v ?? 15) }))}
                          />
                        </Form.Item>
                      </Col>
                    </Row>
                  )}

                  <Form.Item
                    label={
                      <Space size={8}>
                        <span>允许访问的 IP / CIDR 网段清单 (每行一条)</span>
                        {currentIp && (
                          <Button
                            size="small"
                            type="link"
                            style={{ padding: 0, height: 'auto' }}
                            onClick={() =>
                              setCidrText((prev) =>
                                prev.includes(currentIp) ? prev : `${prev ? `${prev}\n` : ''}${currentIp}/32`
                              )
                            }
                          >
                            加入当前 IP ({currentIp}/32)
                          </Button>
                        )}
                      </Space>
                    }
                  >
                    <Input.TextArea
                      rows={4}
                      className="qs-mono"
                      placeholder={'10.0.0.0/8\n192.168.1.0/24\n127.0.0.1/32'}
                      value={cidrText}
                      onChange={(e) => setCidrText(e.target.value)}
                    />
                  </Form.Item>

                  <Row gutter={16}>
                    <Col span={8}>
                      <Form.Item label="单用户每小时导出次数预警阈值">
                        <InputNumber
                          min={1}
                          max={1000}
                          style={{ width: '100%' }}
                          value={policy.exportRateLimitPerHour}
                          onChange={(v) => setPolicy((p) => ({ ...p, exportRateLimitPerHour: Number(v ?? 20) }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={8}>
                      <Form.Item label="单次查询大结果集预警行数阈值">
                        <InputNumber
                          min={100}
                          max={500000}
                          step={1000}
                          style={{ width: '100%' }}
                          value={policy.maxQueryRowsAlert}
                          onChange={(v) => setPolicy((p) => ({ ...p, maxQueryRowsAlert: Number(v ?? 50000) }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={8}>
                      <Form.Item label="防拖库告警通知渠道">
                        <Select
                          allowClear
                          placeholder="仅写审计日志"
                          value={policy.notifyChannelId || undefined}
                          onChange={(v) => setPolicy((p) => ({ ...p, notifyChannelId: v || '' }))}
                          options={channels.map((ch) => ({ value: ch.id, label: `${ch.name} (${ch.kind})` }))}
                        />
                      </Form.Item>
                    </Col>
                  </Row>

                  <Button type="primary" icon={<SaveOutlined />} loading={savingPolicy} onClick={() => void handleSavePolicy()}>
                    保存安全风控策略
                  </Button>
                </Form>
              </Space>
            )
          },
          {
            key: 'oidc',
            label: (
              <Space size={6}>
                <KeyOutlined />
                <span>OIDC / OAuth2 单点登录</span>
                {providers.oidc.enabled && <Tag color="green">已启用</Tag>}
              </Space>
            ),
            children: (
              <Form layout="vertical" size="small">
                <Form.Item label="启用 OIDC / OAuth2 企业单点登录">
                  <Switch
                    checked={providers.oidc.enabled}
                    onChange={(v) => setProviders((p) => ({ ...p, oidc: { ...p.oidc, enabled: v } }))}
                  />
                </Form.Item>
                <Row gutter={16}>
                  <Col span={12}>
                    <Form.Item label="Issuer URL (如 Keycloak /飞书/Okta)">
                      <Input
                        placeholder="https://sso.example.com/realms/main/protocol/openid-connect"
                        value={providers.oidc.issuer}
                        onChange={(e) => setProviders((p) => ({ ...p, oidc: { ...p.oidc, issuer: e.target.value } }))}
                      />
                    </Form.Item>
                  </Col>
                  <Col span={12}>
                    <Form.Item label="Redirect URI (回调地址)">
                      <Input
                        value={providers.oidc.redirectUri}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, oidc: { ...p.oidc, redirectUri: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                </Row>
                <Row gutter={16}>
                  <Col span={8}>
                    <Form.Item label="Client ID">
                      <Input
                        value={providers.oidc.clientId}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, oidc: { ...p.oidc, clientId: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                  <Col span={8}>
                    <Form.Item label="Client Secret (留空保持不变)">
                      <Input.Password
                        value={providers.oidc.clientSecret || ''}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, oidc: { ...p.oidc, clientSecret: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                  <Col span={8}>
                    <Form.Item label="默认映射角色 Code">
                      <Input
                        value={providers.oidc.defaultRole}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, oidc: { ...p.oidc, defaultRole: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                </Row>
                <Row gutter={16}>
                  <Col span={12}>
                    <Form.Item label="Token Endpoint">
                      <Input
                        value={providers.oidc.tokenEndpoint}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, oidc: { ...p.oidc, tokenEndpoint: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                  <Col span={12}>
                    <Form.Item label="UserInfo URL">
                      <Input
                        value={providers.oidc.userInfoUrl}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, oidc: { ...p.oidc, userInfoUrl: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                </Row>
                <Form.Item label="外部组到平台角色映射 JSON">
                  <Input.TextArea
                    rows={3}
                    className="qs-mono"
                    value={oidcRoleMapText}
                    onChange={(e) => setOidcRoleMapText(e.target.value)}
                  />
                </Form.Item>
                <Button type="primary" icon={<SaveOutlined />} loading={savingAuth} onClick={() => void handleSaveProviders()}>
                  保存 OIDC 与 LDAP 配置
                </Button>
              </Form>
            )
          },
          {
            key: 'ldap',
            label: (
              <Space size={6}>
                <Typography.Text>LDAP / Active Directory</Typography.Text>
                {providers.ldap.enabled && <Tag color="green">已启用</Tag>}
              </Space>
            ),
            children: (
              <Form layout="vertical" size="small">
                <Row gutter={16}>
                  <Col span={12}>
                    <Form.Item label="启用 LDAP / AD 认证">
                      <Switch
                        checked={providers.ldap.enabled}
                        onChange={(v) => setProviders((p) => ({ ...p, ldap: { ...p.ldap, enabled: v } }))}
                      />
                    </Form.Item>
                  </Col>
                  <Col span={12}>
                    <Form.Item label="使用 LDAPS (TLS 636)">
                      <Switch
                        checked={providers.ldap.useTls}
                        onChange={(v) => setProviders((p) => ({ ...p, ldap: { ...p.ldap, useTls: v } }))}
                      />
                    </Form.Item>
                  </Col>
                </Row>
                <Row gutter={16}>
                  <Col span={10}>
                    <Form.Item label="LDAP 主机地址">
                      <Input
                        placeholder="ldap.corp.local"
                        value={providers.ldap.host}
                        onChange={(e) => setProviders((p) => ({ ...p, ldap: { ...p.ldap, host: e.target.value } }))}
                      />
                    </Form.Item>
                  </Col>
                  <Col span={6}>
                    <Form.Item label="端口">
                      <InputNumber
                        min={1}
                        max={65535}
                        style={{ width: '100%' }}
                        value={providers.ldap.port}
                        onChange={(v) => setProviders((p) => ({ ...p, ldap: { ...p.ldap, port: Number(v ?? 389) } }))}
                      />
                    </Form.Item>
                  </Col>
                  <Col span={8}>
                    <Form.Item label="默认映射角色 Code">
                      <Input
                        value={providers.ldap.defaultRole}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, ldap: { ...p.ldap, defaultRole: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                </Row>
                <Row gutter={16}>
                  <Col span={12}>
                    <Form.Item label="Base DN">
                      <Input
                        placeholder="dc=corp,dc=local"
                        value={providers.ldap.baseDn}
                        onChange={(e) => setProviders((p) => ({ ...p, ldap: { ...p.ldap, baseDn: e.target.value } }))}
                      />
                    </Form.Item>
                  </Col>
                  <Col span={12}>
                    <Form.Item label="Bind User 格式 (含 %s)">
                      <Input
                        placeholder="uid=%s,ou=users,dc=corp,dc=local"
                        value={providers.ldap.bindUserFmt}
                        onChange={(e) =>
                          setProviders((p) => ({ ...p, ldap: { ...p.ldap, bindUserFmt: e.target.value } }))
                        }
                      />
                    </Form.Item>
                  </Col>
                </Row>
                <Form.Item label="LDAP 组到平台角色映射 JSON">
                  <Input.TextArea
                    rows={3}
                    className="qs-mono"
                    value={ldapRoleMapText}
                    onChange={(e) => setLdapRoleMapText(e.target.value)}
                  />
                </Form.Item>
                <Button type="primary" icon={<SaveOutlined />} loading={savingAuth} onClick={() => void handleSaveProviders()}>
                  保存 LDAP 与 OIDC 配置
                </Button>
              </Form>
            )
          },
          {
            key: 'siem',
            label: (
              <Space size={6}>
                <CloudServerOutlined />
                <span>SIEM 实时外推</span>
                {siemConfig.enabled && <Tag color="green">已启用</Tag>}
              </Space>
            ),
            children: (
              <Space direction="vertical" size={14} style={{ width: '100%' }}>
                <Alert
                  type="info"
                  showIcon
                  message="实时将不可篡改的 SHA-256 哈希链审计事件推送至企业 Syslog (RFC 5424 / CEF) 或 HTTP Webhook (ELK / Splunk / SLS)"
                  description={`累计成功推送 ${siemStats.sentTotal} 次 · 失败 ${siemStats.failedTotal} 次 · 队列丢弃 ${siemStats.droppedTotal} 次${siemStats.lastError ? ` · 最近错误：${siemStats.lastError}` : ''}`}
                />
                <Form layout="vertical" size="small">
                  <Row gutter={16}>
                    <Col span={8}>
                      <Form.Item label="启用 SIEM 异步外推">
                        <Switch
                          checked={siemConfig.enabled}
                          onChange={(v) => setSiemConfig((c) => ({ ...c, enabled: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={8}>
                      <Form.Item label="最低推送风险级别">
                        <Select
                          value={siemConfig.minRiskLevel}
                          onChange={(v) => setSiemConfig((c) => ({ ...c, minRiskLevel: v }))}
                          options={[
                            { value: 'low', label: 'LOW (全量推送)' },
                            { value: 'medium', label: 'MEDIUM 及以上' },
                            { value: 'high', label: '仅 HIGH 高危事件' }
                          ]}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={8}>
                      <Form.Item label="过滤操作类型（留空为全部）">
                        <Select
                          mode="multiple"
                          allowClear
                          placeholder="全部审计类型"
                          value={siemConfig.opKinds}
                          onChange={(vals) => setSiemConfig((c) => ({ ...c, opKinds: vals }))}
                          options={[
                            { value: 'login', label: '登录认证' },
                            { value: 'query', label: 'SQL 查询' },
                            { value: 'ticket', label: '工单审批与执行' },
                            { value: 'ssh_cmd', label: 'SSH 堡垒机' },
                            { value: 'break_glass', label: '紧急提权' },
                            { value: 'governance', label: '敏感数据治理' },
                            { value: 'rbac', label: 'RBAC 与安全策略' }
                          ]}
                        />
                      </Form.Item>
                    </Col>
                  </Row>

                  <Row gutter={16}>
                    <Col span={6}>
                      <Form.Item label="启用 Syslog 输出">
                        <Switch
                          checked={siemConfig.syslogEnabled}
                          onChange={(v) => setSiemConfig((c) => ({ ...c, syslogEnabled: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={6}>
                      <Form.Item label="Syslog 传输协议">
                        <Select
                          value={siemConfig.syslogProtocol}
                          onChange={(v) => setSiemConfig((c) => ({ ...c, syslogProtocol: v }))}
                          options={[
                            { value: 'udp', label: 'UDP' },
                            { value: 'tcp', label: 'TCP' }
                          ]}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={6}>
                      <Form.Item label="Syslog 格式">
                        <Select
                          value={siemConfig.syslogFormat}
                          onChange={(v) => setSiemConfig((c) => ({ ...c, syslogFormat: v }))}
                          options={[
                            { value: 'rfc5424', label: 'RFC 5424' },
                            { value: 'cef', label: 'ArcSight CEF' }
                          ]}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={6}>
                      <Form.Item label="Syslog 服务端地址 (host:port)">
                        <Input
                          className="qs-mono"
                          placeholder="10.0.10.20:514"
                          value={siemConfig.syslogAddr}
                          onChange={(e) => setSiemConfig((c) => ({ ...c, syslogAddr: e.target.value }))}
                        />
                      </Form.Item>
                    </Col>
                  </Row>

                  <Row gutter={16}>
                    <Col span={6}>
                      <Form.Item label="启用 HTTP Webhook 输出">
                        <Switch
                          checked={siemConfig.webhookEnabled}
                          onChange={(v) => setSiemConfig((c) => ({ ...c, webhookEnabled: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={10}>
                      <Form.Item label="Webhook Endpoint URL">
                        <Input
                          className="qs-mono"
                          placeholder="https://siem.example.com/ingest"
                          value={siemConfig.webhookUrl}
                          onChange={(e) => setSiemConfig((c) => ({ ...c, webhookUrl: e.target.value }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={8}>
                      <Form.Item label="Bearer Token（留空保持不变）">
                        <Input.Password
                          placeholder={siemConfig.webhookTokenSet ? '已配置 Token（输入可覆盖）' : '可选'}
                          value={siemConfig.webhookToken || ''}
                          onChange={(e) => setSiemConfig((c) => ({ ...c, webhookToken: e.target.value }))}
                        />
                      </Form.Item>
                    </Col>
                  </Row>

                  <Space>
                    <Button type="primary" icon={<SaveOutlined />} loading={savingSiem} onClick={() => void handleSaveSiem()}>
                      保存 SIEM 配置
                    </Button>
                    <Button icon={<SendOutlined />} loading={testingSiem} onClick={() => void handleTestSiem()}>
                      测试推送
                    </Button>
                  </Space>
                </Form>
              </Space>
            )
          },
          {
            key: 'enterprise-im-saml',
            label: 'IM 扫码 SSO / SAML 2.0 / 组织同步',
            children: <EnterpriseSsoOrgSyncPanel />
          }
        ]}
      />
    </Card>
  );
};
