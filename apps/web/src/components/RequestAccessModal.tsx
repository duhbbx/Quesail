import React, { useState } from 'react';
import { Alert, Form, Input, Modal, Radio, Select, Space, message } from 'antd';
import { SafetyCertificateOutlined } from '@ant-design/icons';
import { api } from '../api/client';
import { useApp } from '../contexts/AppContext';
import { showErrorModal } from './ErrorDialog';

interface RequestAccessModalProps {
  open?: boolean;
  onClose?: () => void;
  onSubmitted?: () => void;
}

export const RequestAccessModal: React.FC<RequestAccessModalProps> = ({
  open: controlledOpen,
  onClose,
  onSubmitted
}) => {
  const { accessRequestModalOpen, setAccessRequestModalOpen } = useApp();
  const [form] = Form.useForm<{
    requestedScope: string;
    accessMode: 'read' | 'write' | 'ddl';
    expireHours: number;
    reason: string;
  }>();
  const [submitting, setSubmitting] = useState(false);
  const selectedAccessMode = Form.useWatch('accessMode', form);

  const isOpen = controlledOpen !== undefined ? controlledOpen : accessRequestModalOpen;
  const close = () => {
    form.resetFields();
    if (onClose) onClose();
    else setAccessRequestModalOpen(false);
  };

  const handleOk = async () => {
    let vals: {
      requestedScope: string;
      accessMode: 'read' | 'write' | 'ddl';
      expireHours: number;
      reason: string;
    };
    try {
      vals = await form.validateFields();
    } catch {
      return;
    }
    setSubmitting(true);
    try {
      const created = await api.createAccessRequest({
        requestedScope: vals.requestedScope.trim(),
        accessMode: vals.accessMode,
        expireHours: vals.expireHours,
        reason: vals.reason.trim()
      });
      message.success(`库权限申请 ${created.requestNo} 已提交，请等待管理员审批并分配`);
      close();
      onSubmitted?.();
    } catch (err) {
      showErrorModal({ key: 'access-request-submit', title: '提交库权限申请失败', error: err });
    } finally {
      setSubmitting(false);
    }
  };

  return (
    <Modal
      title={
        <Space size={8}>
          <SafetyCertificateOutlined />
          <span>申请数据库 / Schema 访问权限</span>
        </Space>
      }
      open={isOpen}
      confirmLoading={submitting}
      okText="提交申请"
      cancelText="取消"
      width={560}
      onCancel={close}
      onOk={handleOk}
    >
      <Space direction="vertical" style={{ width: '100%' }} size={12}>
        <Alert
          type="info"
          showIcon
          message="数据隔离策略说明"
          description="为保护全平台数据库资产拓扑安全，普通用户无法浏览完整连接与库列表。请直接用文字说明所需访问的数据库 / Schema 名称及业务用途，由管理员审批并为您分配对应权限（已分配权限仅可由管理员回收）。"
        />

        <Form
          form={form}
          layout="vertical"
          initialValues={{ accessMode: 'read', expireHours: 168 }}
        >
          <Form.Item
            name="requestedScope"
            label="申请访问的数据库 / Schema 说明"
            rules={[{ required: true, whitespace: true, message: '请填写需要访问的数据库或 Schema 说明' }]}
          >
            <Input.TextArea
              rows={3}
              placeholder="例如：核心订单库 orders_prod 的 public、billing schema 只读查询权限；以及用户库 users_test 的 users schema"
            />
          </Form.Item>

          <Space style={{ width: '100%' }} size={16} wrap>
            <Form.Item name="accessMode" label="申请权限级别" rules={[{ required: true }]}>
              <Radio.Group>
                <Radio value="read">只读查询 (Read)</Radio>
                <Radio value="write">读写变更 (Write)</Radio>
                <Radio value="ddl">结构变更 DDL（仅开发环境）</Radio>
              </Radio.Group>
            </Form.Item>

            <Form.Item name="expireHours" label="申请有效期" style={{ width: 200 }}>
              <Select
                options={[
                  { value: 0, label: '长期有效（永久）' },
                  { value: 24, label: '24 小时' },
                  { value: 72, label: '72 小时（3 天）' },
                  { value: 168, label: '168 小时（7 天）' },
                  { value: 720, label: '720 小时（30 天）' }
                ]}
              />
            </Form.Item>
          </Space>

          {selectedAccessMode === 'ddl' && (
            <Alert
              type="warning"
              showIcon
              style={{ marginBottom: 12 }}
              message="结构变更 (DDL) 权限仅限开发环境 (dev)"
              description="包含读写数据及建表、改表、索引等结构变更能力；测试与生产环境不可授予直接 DDL，请通过「DDL 结构变更」工单审批执行。"
            />
          )}

          <Form.Item
            name="reason"
            label="业务用途与申请依据"
            rules={[{ required: true, whitespace: true, message: '请填写业务用途或工单依据' }]}
          >
            <Input.TextArea
              rows={3}
              placeholder="请简述所属业务模块、需求单号或排查背景，便于管理员准确匹配最小权限范围"
            />
          </Form.Item>
        </Form>
      </Space>
    </Modal>
  );
};
