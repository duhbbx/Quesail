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
import { KeyOutlined, SafetyCertificateOutlined, SaveOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import type { AuthProviderConfig, NotificationChannel, SecurityPolicy } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';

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
    exportRateLimitPerHour: 20,
    maxQueryRowsAlert: 50000,
    notifyChannelId: ''
  });
  const [cidrText, setCidrText] = useState('');

  const loadAll = useCallback(async () => {
    setLoading(true);
    try {
      const [provRes, secRes] = await Promise.all([
        api.getAuthProviders(),
        api.getSecurityPolicy()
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
                    <Col span={8}>
                      <Form.Item label="启用全局 API IP 白名单校验">
                        <Switch
                          checked={policy.ipAllowlistEnabled}
                          onChange={(v) => setPolicy((p) => ({ ...p, ipAllowlistEnabled: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={8}>
                      <Form.Item label="管理员强制开启 MFA">
                        <Switch
                          checked={policy.enforceMfaForAdmins}
                          onChange={(v) => setPolicy((p) => ({ ...p, enforceMfaForAdmins: v }))}
                        />
                      </Form.Item>
                    </Col>
                    <Col span={8}>
                      <Form.Item label="全员强制开启 MFA">
                        <Switch
                          checked={policy.enforceMfaAllUsers}
                          onChange={(v) => setPolicy((p) => ({ ...p, enforceMfaAllUsers: v }))}
                        />
                      </Form.Item>
                    </Col>
                  </Row>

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
          }
        ]}
      />
    </Card>
  );
};
