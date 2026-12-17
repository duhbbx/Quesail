import React, { useMemo, useState } from 'react';
import { Alert, Button, Card, Form, Input, Modal, Space, Typography, message } from 'antd';
import { CheckCircleOutlined, CloseCircleOutlined, LockOutlined, LogoutOutlined, SafetyOutlined } from '@ant-design/icons';
import { api, setAccessToken } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { showErrorModal } from './ErrorDialog';

export function validateStrongPassword(pw: string): string | null {
  if (pw.length < 10) {
    return '密码长度不能少于 10 个字符';
  }
  const classes = [/[A-Z]/.test(pw), /[a-z]/.test(pw), /\d/.test(pw), /[^A-Za-z0-9]/.test(pw)].filter(Boolean).length;
  if (classes < 3) {
    return '密码需至少包含大写字母、小写字母、数字、特殊符号中的三类';
  }
  return null;
}

interface ChangePasswordModalProps {
  forced?: boolean;
  open?: boolean;
  onClose?: () => void;
}

export const ChangePasswordModal: React.FC<ChangePasswordModalProps> = ({
  forced = false,
  open = false,
  onClose
}) => {
  const { user, setUser, themeSpec, logout } = useApp();
  const [form] = Form.useForm<{ oldPassword: string; newPassword: string; confirmPassword: string }>();
  const [saving, setSaving] = useState(false);
  const newPasswordVal = Form.useWatch('newPassword', form) || '';
  const oldPasswordVal = Form.useWatch('oldPassword', form) || '';

  const checks = useMemo(() => {
    const lenOk = newPasswordVal.length >= 10;
    const clsCount = [
      /[A-Z]/.test(newPasswordVal),
      /[a-z]/.test(newPasswordVal),
      /\d/.test(newPasswordVal),
      /[^A-Za-z0-9]/.test(newPasswordVal)
    ].filter(Boolean).length;
    const diffOk = Boolean(newPasswordVal) && newPasswordVal !== oldPasswordVal;
    return {
      lenOk,
      clsOk: clsCount >= 3,
      clsCount,
      diffOk
    };
  }, [newPasswordVal, oldPasswordVal]);

  const handleSubmit = async (vals: { oldPassword: string; newPassword: string; confirmPassword: string }) => {
    if (vals.newPassword !== vals.confirmPassword) {
      message.error('两次输入的新密码不一致');
      return;
    }
    setSaving(true);
    try {
      const res = await api.changePassword({
        oldPassword: vals.oldPassword,
        newPassword: vals.newPassword
      });
      if (res.accessToken) {
        setAccessToken(res.accessToken);
      }
      setUser({ ...res.user, mustResetPw: false });
      form.resetFields();
      message.success('密码修改成功');
      onClose?.();
    } catch (err) {
      showErrorModal({ key: 'change-password', title: '修改登录密码失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const formNode = (
    <Space direction="vertical" style={{ width: '100%' }} size={14}>
      <Alert
        type={forced ? 'warning' : 'info'}
        showIcon
        message={forced ? '首次登录必须修改初始密码' : '更新登录密码'}
        description={
          forced
            ? `账号 ${user?.username || ''} 当前使用的是初始或管理员重置密码，出于安全规范，请先设置个人新密码后方可进入工作台。`
            : '新密码需至少 10 个字符，且包含大写字母、小写字母、数字、特殊符号中的至少三类。'
        }
      />

      <Form form={form} layout="vertical" onFinish={handleSubmit}>
        <Form.Item
          name="oldPassword"
          label={forced ? '当前初始密码' : '当前密码'}
          rules={[{ required: true, message: '请输入当前密码' }]}
        >
          <Input.Password prefix={<LockOutlined />} placeholder="请输入当前登录密码" />
        </Form.Item>

        <Form.Item
          name="newPassword"
          label="新密码"
          rules={[
            { required: true, message: '请输入新密码' },
            {
              validator: async (_, val: string | undefined) => {
                if (!val) return;
                if (val === form.getFieldValue('oldPassword')) {
                  throw new Error('新密码不能与当前密码相同');
                }
                const err = validateStrongPassword(val);
                if (err) throw new Error(err);
              }
            }
          ]}
        >
          <Input.Password prefix={<SafetyOutlined />} placeholder="至少 10 位，包含三类以上字符" />
        </Form.Item>

        <Form.Item
          name="confirmPassword"
          label="确认新密码"
          dependencies={['newPassword']}
          rules={[
            { required: true, message: '请再次输入新密码' },
            {
              validator: async (_, val: string | undefined) => {
                if (val && val !== form.getFieldValue('newPassword')) {
                  throw new Error('两次输入的新密码不一致');
                }
              }
            }
          ]}
        >
          <Input.Password prefix={<SafetyOutlined />} placeholder="请再次输入新密码" />
        </Form.Item>

        <div
          style={{
            padding: '8px 12px',
            borderRadius: 6,
            marginBottom: 14,
            backgroundColor: themeSpec.colors.bgSubtle,
            border: `1px solid ${themeSpec.colors.borderSubtle}`
          }}
        >
          <Space direction="vertical" size={4} style={{ width: '100%', fontSize: 12 }}>
            <Space size={6} style={{ color: checks.lenOk ? themeSpec.colors.success : themeSpec.colors.textSecondary }}>
              {checks.lenOk ? <CheckCircleOutlined /> : <CloseCircleOutlined />}
              <span>长度不少于 10 个字符</span>
            </Space>
            <Space size={6} style={{ color: checks.clsOk ? themeSpec.colors.success : themeSpec.colors.textSecondary }}>
              {checks.clsOk ? <CheckCircleOutlined /> : <CloseCircleOutlined />}
              <span>包含大写字母、小写字母、数字、特殊符号中的至少 3 类（当前 {checks.clsCount}/4）</span>
            </Space>
            <Space size={6} style={{ color: checks.diffOk ? themeSpec.colors.success : themeSpec.colors.textSecondary }}>
              {checks.diffOk ? <CheckCircleOutlined /> : <CloseCircleOutlined />}
              <span>与当前密码不同</span>
            </Space>
          </Space>
        </div>

        <Space style={{ width: '100%', justifyContent: forced ? 'space-between' : 'flex-end' }}>
          {forced ? (
            <Button icon={<LogoutOutlined />} onClick={logout}>
              退出登录
            </Button>
          ) : (
            <Button
              onClick={() => {
                form.resetFields();
                onClose?.();
              }}
            >
              取消
            </Button>
          )}
          <Button type="primary" htmlType="submit" loading={saving}>
            {forced ? '确认修改并进入工作台' : '保存新密码'}
          </Button>
        </Space>
      </Form>
    </Space>
  );

  if (forced) {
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
        <Card
          style={{
            width: 460,
            maxWidth: '100%',
            borderColor: themeSpec.colors.border
          }}
          title={
            <Space size={8}>
              <SafetyOutlined style={{ color: themeSpec.colors.warning }} />
              <Typography.Text strong>安全合规校验 · 强制修改初始密码</Typography.Text>
            </Space>
          }
        >
          {formNode}
        </Card>
      </div>
    );
  }

  return (
    <Modal
      title="修改登录密码"
      open={open}
      footer={null}
      destroyOnClose
      onCancel={() => {
        form.resetFields();
        onClose?.();
      }}
    >
      {formNode}
    </Modal>
  );
};
