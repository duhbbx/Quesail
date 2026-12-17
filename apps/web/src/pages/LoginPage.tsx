import React, { useState } from 'react';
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
  Typography
} from 'antd';
import { LockOutlined, UserOutlined } from '@ant-design/icons';
import { api, setAccessToken } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { useI18n, type AppLanguage } from '../i18n';
import { QUESAIL_THEMES, type QuesailThemeId } from '../themes/tokens';
import { showErrorModal } from '../components/ErrorDialog';

export const LoginPage: React.FC = () => {
  const navigate = useNavigate();
  const location = useLocation();
  const { setUser, health, themeId, setThemeId, themeSpec } = useApp();
  const { lang, setLang, t } = useI18n();
  const [authSource, setAuthSource] = useState<'local' | 'ldap' | 'oidc'>('local');
  const [loading, setLoading] = useState(false);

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
                type="info"
                message="OIDC / OAuth2 单点登录"
                description="点击下方按钮将跳转至企业身份提供商（Keycloak / Azure AD / Okta）完成授权并自动映射内部角色。"
              />
              <Button
                type="primary"
                block
                size="large"
                onClick={() => {
                  window.location.href = '/api/v1/auth/oidc/authorize';
                }}
              >
                {t('auth.oidc')}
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
