import React, { useEffect, useState } from 'react';
import { useLocation, useNavigate } from 'react-router-dom';
import {
  Alert,
  Button,
  Card,
  Divider,
  Form,
  Input,
  Segmented,
  Select,
  Space,
  Tag,
  Typography
} from 'antd';
import { LockOutlined, UserOutlined } from '@ant-design/icons';
import { api, setAccessToken } from '../api/client';
import { enterpriseNextApi, type PublicEnterpriseSSO } from '../api/enterpriseNextClient';
import { useApp } from '../contexts/AppContext';
import { useI18n, type AppLanguage } from '../i18n';
import { QUESAIL_THEMES, type QuesailThemeId } from '../themes/tokens';
import type { PublicAuthProviders } from '../types/api';
import { showErrorModal } from '../components/ErrorDialog';

export const LoginPage: React.FC = () => {
  const navigate = useNavigate();
  const location = useLocation();
  const { setUser, health, themeId, setThemeId, themeSpec } = useApp();
  const { lang, setLang, t } = useI18n();
  const [authSource, setAuthSource] = useState<'local' | 'ldap' | 'oidc'>('local');
  const [loading, setLoading] = useState(false);
  const [pubProviders, setPubProviders] = useState<PublicEnterpriseSSO | null>(null);
  const [legacyProviders, setLegacyProviders] = useState<PublicAuthProviders | null>(null);

  useEffect(() => {
    void api
      .getPublicAuthProviders()
      .then((res) => setLegacyProviders(res))
      .catch(() => {});
    void enterpriseNextApi
      .getPublicEnterpriseSSO()
      .then((res) => setPubProviders(res))
      .catch(() => {});
  }, []);

  useEffect(() => {
    const params = new URLSearchParams(location.search);
    const ssoToken = params.get('sso_token');
    if (ssoToken) {
      setAccessToken(ssoToken);
      void api.me().then((u) => {
        setUser(u);
        navigate('/', { replace: true });
      }).catch(() => {});
      return;
    }
    const imProv = params.get('im_provider') as 'feishu' | 'dingtalk' | 'wecom' | null;
    const code = params.get('code');
    if (!code) return;
    setAuthSource('oidc');
    setLoading(true);
    const loginPromise = imProv
      ? enterpriseNextApi.loginIMCallback(imProv, code)
      : api.login({
          authSource: 'oidc',
          code,
          redirectUri: `${window.location.origin}/login`
        });
    void loginPromise
      .then((res) => {
        setAccessToken(res.accessToken);
        setUser(res.user);
        navigate('/', { replace: true });
      })
      .catch((err) => {
        showErrorModal({ key: 'oidc-callback-failed', title: '企业单点登录回调失败', error: err });
      })
      .finally(() => setLoading(false));
  }, [location.search, navigate, setUser]);

  const onFinish = async (values: { username: string; password: string }) => {
    setLoading(true);
    try {
      const res = await api.login({
        username: values.username,
        password: values.password,
        authSource
      });
      setAccessToken(res.accessToken);
      setUser(res.user);
      const from = (location.state as { from?: string } | null)?.from;
      const target = from && !from.startsWith('/login') && !from.startsWith('/bootstrap') ? from : '/';
      navigate(target, { replace: true });
    } catch (err) {
      showErrorModal({ key: 'login-failed', title: '登录失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  return (
    <div
      style={{
        minHeight: '100vh',
        display: 'flex',
        flexDirection: 'column',
        alignItems: 'center',
        justifyContent: 'center',
        background: themeSpec.colors.bgCanvas,
        padding: 24
      }}
    >
      <div style={{ position: 'fixed', top: 16, right: 20 }}>
        <Space>
          <Select
            size="small"
            value={themeId}
            onChange={(v) => setThemeId(v as QuesailThemeId)}
            style={{ width: 120 }}
            options={Object.values(QUESAIL_THEMES).map((th) => ({
              value: th.id,
              label: lang === 'en_US' ? th.nameEn : th.nameZh
            }))}
          />
          <Select
            size="small"
            value={lang}
            onChange={(v) => setLang(v as AppLanguage)}
            style={{ width: 96 }}
            options={[
              { value: 'zh_CN', label: '简体中文' },
              { value: 'en_US', label: 'English' }
            ]}
          />
        </Space>
      </div>

      <Card style={{ width: 420, boxShadow: '0 8px 28px rgba(0,0,0,0.08)' }}>
        <Space direction="vertical" style={{ width: '100%' }} size={16}>
          <Space align="center" size={12}>
            <img src="/quesail-logo.svg" alt="Quesail" style={{ width: 38, height: 38 }} />
            <div>
              <Typography.Title level={4} style={{ margin: 0 }}>
                {t('auth.loginTitle')}
              </Typography.Title>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                {t('app.tagline')}
              </Typography.Text>
            </div>
          </Space>

          {(health?.sqliteSingleNodeWarning || health?.dbDriver === 'sqlite') && (
            <Alert type="warning" showIcon message={t('common.sqliteWarning')} />
          )}

          <Segmented
            block
            value={authSource}
            onChange={(v) => setAuthSource(v as 'local' | 'ldap' | 'oidc')}
            options={[
              { label: t('auth.local'), value: 'local' },
              { label: t('auth.ldap'), value: 'ldap' },
              { label: t('auth.oidc'), value: 'oidc' }
            ]}
          />

          {authSource === 'oidc' ? (
            <Space direction="vertical" style={{ width: '100%' }} size={12}>
              <Alert
                type={legacyProviders?.oidcEnabled || pubProviders?.feishu.enabled || pubProviders?.dingtalk.enabled || pubProviders?.wecom.enabled || pubProviders?.saml.enabled ? 'info' : 'warning'}
                showIcon
                message="企业统一身份认证 (OIDC / IM 扫码 / SAML 2.0)"
                description={
                  legacyProviders?.oidcEnabled
                    ? '已就绪：可使用 OIDC 或下方启用的飞书 / 钉钉 / 企业微信 / SAML 2.0 登录。'
                    : '可使用下方启用的飞书 / 钉钉 / 企业微信扫码或 SAML 2.0 单点登录；管理员可在「安全与审计 → SSO」配置。'
                }
              />
              {legacyProviders?.enforceMfaAllUsers && (
                <Tag color="gold">当前租户已开启全员 MFA 强校验要求</Tag>
              )}
              {legacyProviders?.oidcEnabled && legacyProviders?.oidcAuthorizeUrl && (
                <Button
                  type="primary"
                  block
                  size="large"
                  loading={loading}
                  onClick={() => {
                    const url = new URL(legacyProviders.oidcAuthorizeUrl!);
                    if (legacyProviders.oidcClientId) url.searchParams.set('client_id', legacyProviders.oidcClientId);
                    url.searchParams.set(
                      'redirect_uri',
                      legacyProviders.oidcRedirectUri || `${window.location.origin}/login`
                    );
                    url.searchParams.set('response_type', 'code');
                    url.searchParams.set('scope', 'openid profile email');
                    window.location.href = url.toString();
                  }}
                >
                  前往 OIDC SSO 登录
                </Button>
              )}
              <Space wrap style={{ width: '100%', justifyContent: 'center' }}>
                {pubProviders?.feishu.enabled && pubProviders.feishu.authorizeUrl && (
                  <Button onClick={() => { window.location.href = pubProviders.feishu.authorizeUrl; }}>
                    飞书扫码登录
                  </Button>
                )}
                {pubProviders?.dingtalk.enabled && pubProviders.dingtalk.authorizeUrl && (
                  <Button onClick={() => { window.location.href = pubProviders.dingtalk.authorizeUrl; }}>
                    钉钉扫码登录
                  </Button>
                )}
                {pubProviders?.wecom.enabled && pubProviders.wecom.authorizeUrl && (
                  <Button onClick={() => { window.location.href = pubProviders.wecom.authorizeUrl; }}>
                    企业微信扫码登录
                  </Button>
                )}
                {pubProviders?.saml.enabled && pubProviders.saml.ssoUrl && (
                  <Button onClick={() => { window.location.href = pubProviders.saml.ssoUrl; }}>
                    SAML 2.0 单点登录
                  </Button>
                )}
              </Space>
            </Space>
          ) : (
            <Form layout="vertical" onFinish={onFinish} initialValues={{ username: 'admin', password: '' }}>
              <Form.Item
                name="username"
                label={t('auth.username')}
                rules={[{ required: true, message: '请输入用户名' }]}
              >
                <Input prefix={<UserOutlined />} size="large" placeholder="admin" />
              </Form.Item>
              <Form.Item
                name="password"
                label={t('auth.password')}
                rules={[{ required: true, message: '请输入密码' }]}
              >
                <Input.Password prefix={<LockOutlined />} size="large" placeholder="••••••••" />
              </Form.Item>
              <Button type="primary" htmlType="submit" block size="large" loading={loading}>
                {t('auth.loginBtn')}
              </Button>
            </Form>
          )}

          <Divider style={{ margin: '4px 0' }} />

          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
            <Button type="link" size="small" style={{ padding: 0 }} onClick={() => navigate('/bootstrap')}>
              {t('auth.goBootstrap')}
            </Button>
          </div>
        </Space>
      </Card>
    </div>
  );
};
