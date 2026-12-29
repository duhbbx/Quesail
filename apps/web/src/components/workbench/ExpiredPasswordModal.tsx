import React, { useState } from 'react';
import { Alert, Form, Input, Modal, message } from 'antd';
import { webSyncApi } from '../../api/webSyncClient';

interface ExpiredPasswordModalProps {
  open: boolean;
  assetId: string;
  assetName?: string;
  onClose: () => void;
  onSuccess?: () => void;
}

export const ExpiredPasswordModal: React.FC<ExpiredPasswordModalProps> = ({
  open,
  assetId,
  assetName,
  onClose,
  onSuccess
}) => {
  const [form] = Form.useForm();
  const [loading, setLoading] = useState(false);

  const handleOk = async () => {
    const vals = await form.validateFields();
    if (vals.newPassword !== vals.confirmPassword) {
      message.warning('两次输入的新密码不一致');
      return;
    }
    setLoading(true);
    try {
      const res = await webSyncApi.changeExpiredPassword(assetId, vals);
      if (res.succeeded) {
        message.success('密码已在线更新，并已同步刷新服务端加密凭证');
        form.resetFields();
        onSuccess?.();
        onClose();
      } else {
        message.error(res.error || res.hint || '当前数据库驱动暂不支持在线修改过期密码');
      }
    } catch (err) {
      message.error(err instanceof Error ? err.message : '修改密码失败');
    } finally {
      setLoading(false);
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      onOk={() => void handleOk()}
      confirmLoading={loading}
      title={`在线修改过期密码${assetName ? ` · ${assetName}` : ''}`}
      okText="确认修改"
      cancelText="取消"
    >
      <Alert
        type="info"
        showIcon
        style={{ marginBottom: 12 }}
        message="安全提示"
        description="新密码仅通过加密通道提交给目标数据库并由服务端 Vault 加密保存，不会明文回显或写入日志。"
      />
      <Form form={form} layout="vertical">
        <Form.Item name="oldPassword" label="当前（已过期）密码" rules={[{ required: true, message: '请输入原密码' }]}>
          <Input.Password autoComplete="current-password" />
        </Form.Item>
        <Form.Item name="newPassword" label="新密码" rules={[{ required: true, min: 6, message: '请输入至少 6 位新密码' }]}>
          <Input.Password autoComplete="new-password" />
        </Form.Item>
        <Form.Item name="confirmPassword" label="确认新密码" rules={[{ required: true, message: '请再次输入新密码' }]}>
          <Input.Password autoComplete="new-password" />
        </Form.Item>
      </Form>
    </Modal>
  );
};
