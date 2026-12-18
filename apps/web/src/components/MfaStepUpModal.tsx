import React, { useEffect, useState } from 'react';
import { Alert, Form, Input, Modal, Space, Typography, message } from 'antd';
import { SafetyCertificateOutlined } from '@ant-design/icons';
import { api } from '../api/client';
import { showErrorModal } from './ErrorDialog';

interface MfaStepUpModalProps {
  open: boolean;
  opLabel?: string;
  onSuccess: () => void;
  onCancel: () => void;
}

export const MfaStepUpModal: React.FC<MfaStepUpModalProps> = ({
  open,
  opLabel = '敏感操作',
  onSuccess,
  onCancel
}) => {
  const [code, setCode] = useState('');
  const [submitting, setSubmitting] = useState(false);

  useEffect(() => {
    if (open) {
      setCode('');
    }
  }, [open]);

  const handleConfirm = async () => {
    const trimmed = code.trim();
    if (!/^\d{6}$/.test(trimmed)) {
      message.warning('请输入 6 位 TOTP 动态数字验证码');
      return;
    }
    setSubmitting(true);
    try {
      const res = await api.verifyMfaStepUp(trimmed);
      message.success(`MFA 二次验证通过（${res.ttlMinutes} 分钟内免重验）`);
      onSuccess();
    } catch (err) {
      showErrorModal({
        key: 'mfa-step-up-verify',
        title: '敏感操作 MFA 二次验证失败',
        error: err
      });
    } finally {
      setSubmitting(false);
    }
  };

  return (
    <Modal
      title={
        <Space size={8}>
          <SafetyCertificateOutlined />
          <span>敏感操作二次 MFA 验证</span>
        </Space>
      }
      open={open}
      onCancel={onCancel}
      okText="验证并继续执行"
      confirmLoading={submitting}
      onOk={() => void handleConfirm()}
      destroyOnClose
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Alert
          type="warning"
          showIcon
          message={`当前正在执行「${opLabel}」`}
          description="平台已开启敏感操作强 MFA 校验，请输入手机验证器中的 6 位动态数字口令。验证通过后系统将自动继续刚才的操作。"
        />
        <Form layout="vertical">
          <Form.Item label="6 位 TOTP 动态口令" required>
            <Input
              autoFocus
              maxLength={6}
              className="qs-mono"
              placeholder="例如 123456"
              value={code}
              onChange={(e) => setCode(e.target.value.replace(/\D/g, '').slice(0, 6))}
              onPressEnter={() => void handleConfirm()}
              style={{ fontSize: 18, letterSpacing: 6 }}
            />
          </Form.Item>
        </Form>
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          若尚未绑定认证器，请先前往右上角「首选项」页面完成个人 TOTP MFA 绑定。
        </Typography.Text>
      </Space>
    </Modal>
  );
};
