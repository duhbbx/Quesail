import React, { useState } from 'react';
import { useNavigate } from 'react-router-dom';
import { Alert, Button, Card, Form, Input, Space, Typography, message } from 'antd';
import { SafetyCertificateOutlined } from '@ant-design/icons';
import { api, setAccessToken } from '../api/client';
import { validateStrongPassword } from '../components/ChangePasswordModal';
import { useApp } from '../contexts/AppContext';
import { useI18n } from '../i18n';
import { showErrorModal } from '../components/ErrorDialog';

export const BootstrapPage: React.FC = () => {
  const navigate = useNavigate();
  const { setUser, themeSpec } = useApp();
  const { t } = useI18n();
  const [loading, setLoading] = useState(false);

  const onFinish = async (values: {
    username: string;
    displayName: string;
    email?: string;
    password: string;
    confirmPassword: string;
  }) => {
    if (values.password !== values.confirmPassword) {
      message.error('两次输入的密码不一致');
      return;
    }
    setLoading(true);
    try {
      const res = await api.bootstrap({
        username: values.username,
        displayName: values.displayName,
        email: values.email,
        password: values.password
      });
      setAccessToken(res.accessToken);
      setUser(res.user);
      message.success('超级管理员创建成功');
      navigate('/');
    } catch (err) {
      showErrorModal({ key: 'bootstrap-failed', title: '平台初始化失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  return (
    <div
      style={{
        minHeight: '100vh',
        display: 'flex',
        alignItems: 'center',
        justifyContent: 'center',
        background: themeSpec.colors.bgCanvas,
        padding: 24
      }}
    >
      <Card style={{ width: 460, boxShadow: '0 8px 28px rgba(0,0,0,0.08)' }}>
        <Space direction="vertical" style={{ width: '100%' }} size={16}>
          <Space align="center" size={12}>
            <SafetyCertificateOutlined style={{ fontSize: 28, color: themeSpec.colors.accent }} />
            <div>
              <Typography.Title level={4} style={{ margin: 0 }}>
                {t('auth.bootstrapTitle')}
              </Typography.Title>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                {t('auth.bootstrapSubtitle')}
              </Typography.Text>
            </div>
          </Space>

          <Alert
            type="info"
            showIcon
            message="密码将使用 Argon2id 哈希落盘，数据源凭据使用 AES-256-GCM 加密。"
          />

          <Form layout="vertical" onFinish={onFinish} initialValues={{ username: 'admin', displayName: 'Super Admin' }}>
            <Form.Item name="username" label={t('auth.username')} rules={[{ required: true }]}>
              <Input />
            </Form.Item>
            <Form.Item name="displayName" label={t('auth.displayName')} rules={[{ required: true }]}>
              <Input />
            </Form.Item>
            <Form.Item
              name="email"
              label={t('auth.email')}
              rules={[
                { required: true, message: '请输入管理员邮箱地址' },
                { type: 'email', message: '请输入有效邮箱地址' }
              ]}
            >
              <Input type="email" placeholder="admin@company.com" />
            </Form.Item>
            <Form.Item
              name="password"
              label={t('auth.password')}
              extra="密码至少 10 位，需包含大写字母、小写字母、数字、特殊符号中的至少三类"
              rules={[
                { required: true, message: '请输入管理员密码' },
                {
                  validator: async (_, value: string | undefined) => {
                    if (!value) return;
                    const err = validateStrongPassword(value);
                    if (err) throw new Error(err);
                  }
                }
              ]}
            >
              <Input.Password />
            </Form.Item>
            <Form.Item
              name="confirmPassword"
              label="确认密码"
              rules={[{ required: true }]}
            >
              <Input.Password />
            </Form.Item>
            <Space style={{ width: '100%', justifyContent: 'space-between' }}>
              <Button onClick={() => navigate('/login')}>返回登录</Button>
              <Button type="primary" htmlType="submit" loading={loading}>
                {t('auth.bootstrapBtn')}
              </Button>
            </Space>
          </Form>
        </Space>
      </Card>
    </div>
  );
};
