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
  const [pubProviders, setPubProviders] = useState<PublicAuthProviders | null>(null);

  useEffect(() => {
    void api
      .getPublicAuthProviders()
      .then((res) => setPubProviders(res))
      .catch(() => {
        // ignore discovery error on unauthenticated page
      });
  }, []);

  useEffect(() => {
    const params = new URLSearchParams(location.search);
    const code = params.get('code');
    if (!code) return;
    setAuthSource('oidc');
    setLoading(true);
    void api
      .login({
        authSource: 'oidc',
        code,
        redirectUri: `${window.location.origin}/login`
      })
      .then((res) => {
        setAccessToken(res.accessToken);
        setUser(res.user);
        navigate('/', { replace: true });
      })
      .catch((err) => {
        showErrorModal({ key: 'oidc-callback-failed', title: 'OIDC 单点登录回调失败', error: err });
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
                type={pubProviders?.oidcEnabled ? 'info' : 'warning'}
                showIcon
                message="OIDC / OAuth2 单点登录"
                description={
                  pubProviders?.oidcEnabled
                    ? '已就绪：点击下方按钮将跳转至企业身份提供商（Keycloak / 飞书 / Okta）完成授权并自动映射角色。'
                    : '平台管理员尚未启用 OIDC 提供商配置，请在「系统管理 → SSO 与安全风控」中开启。'
                }
              />
              {pubProviders?.enforceMfaAllUsers && (
                <Tag color="gold">当前租户已开启全员 MFA 强校验要求</Tag>
              )}
              <Button
                type="primary"
                block
                size="large"
                loading={loading}
                disabled={!pubProviders?.oidcEnabled || !pubProviders?.oidcAuthorizeUrl}
                onClick={() => {
                  if (!pubProviders?.oidcAuthorizeUrl) return;
                  const url = new URL(pubProviders.oidcAuthorizeUrl);
                  if (pubProviders.oidcClientId) url.searchParams.set('client_id', pubProviders.oidcClientId);
                  url.searchParams.set(
                    'redirect_uri',
                    pubProviders.oidcRedirectUri || `${window.location.origin}/login`
                  );
                  url.searchParams.set('response_type', 'code');
                  url.searchParams.set('scope', 'openid profile email');
                  window.location.href = url.toString();
                }}
              >
                前往企业 SSO 登录
              </Button>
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
