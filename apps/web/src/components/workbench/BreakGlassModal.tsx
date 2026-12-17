import React, { useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Checkbox,
  Form,
  Input,
  Modal,
  Select,
  Space,
  Tag
} from 'antd';
import { FireOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { showErrorModal } from '../ErrorDialog';
import type { AssetItem, BreakGlassSession } from '../../types/api';

interface Props {
  open: boolean;
  assets: AssetItem[];
  defaultAssetId?: string;
  mfaRequired?: boolean;
  onClose: () => void;
  onActivated: (session: BreakGlassSession) => void;
}

export const BreakGlassModal: React.FC<Props> = ({
  open,
  assets,
  defaultAssetId,
  mfaRequired,
  onClose,
  onActivated
}) => {
  const [form] = Form.useForm();
  const [submitting, setSubmitting] = useState(false);

  const dbAssets = useMemo(() => assets.filter((a) => a.assetKind === 'database'), [assets]);

  useEffect(() => {
    if (open) {
      form.setFieldsValue({
        assetId: defaultAssetId || dbAssets[0]?.id || '',
        databaseName: '',
        scopes: ['write'],
        durationMinutes: 30,
        incidentRef: '',
        reason: '',
        mfaCode: ''
      });
    }
  }, [open, defaultAssetId, dbAssets, form]);

  const handleSubmit = async () => {
    try {
      const vals = await form.validateFields();
      setSubmitting(true);
      const sess = await api.activateBreakGlass({
        assetId: vals.assetId,
        databaseName: vals.databaseName?.trim() || undefined,
        scopes: vals.scopes,
        durationMinutes: vals.durationMinutes,
        incidentRef: vals.incidentRef?.trim() || 'INC-EMERGENCY',
        reason: vals.reason.trim(),
        mfaCode: vals.mfaCode?.trim() || undefined
      });
      onActivated(sess);
      onClose();
    } catch (err) {
      if (err && typeof err === 'object' && 'errorFields' in err) return;
      showErrorModal({ key: 'bg-activate', title: '开启紧急通道失败', error: err });
    } finally {
      setSubmitting(false);
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      onOk={handleSubmit}
      confirmLoading={submitting}
      okText="立即激活紧急通道"
      okButtonProps={{ danger: true }}
      title={
        <Space>
          <FireOutlined />
          <span>开启 JIT 紧急通道 (Break-Glass)</span>
          <Tag color="red">高危审计留痕</Tag>
        </Space>
      }
      width={560}
    >
      <Space orientation="vertical" size={12} style={{ width: '100%' }}>
        <Alert
          type="warning"
          showIcon
          title="应急通道仅用于线上故障抢修或紧急排障"
          description="激活后将在选定时间内放开受限权限并推送实时 IM 告警，过期由后台自动回收，期间所有操作需经独立审计复核。"
        />

        <Form form={form} layout="vertical">
          <Form.Item name="assetId" label="目标数据源" rules={[{ required: true, message: '请选择目标数据源' }]}>
            <Select
              showSearch
              popupMatchSelectWidth={false}
              optionFilterProp="label"
              options={dbAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey} / ${a.envTier})`
              }))}
            />
          </Form.Item>

          <Form.Item name="databaseName" label="限定数据库名 (留空表示按当前默认授权范围)">
            <Input placeholder="可选，例如 app_prod" />
          </Form.Item>

          <Form.Item name="scopes" label="申请临时权限范围" rules={[{ required: true, message: '至少勾选一项权限' }]}>
            <Checkbox.Group
              options={[
                { label: '应急数据订正写入 (write)', value: 'write' },
                { label: '应急无锁/结构变更 (ddl)', value: 'ddl' },
                { label: '临时查看敏感明文 (unmask)', value: 'unmask' }
              ]}
            />
          </Form.Item>

          <Form.Item name="durationMinutes" label="有效时长 (到期自动回收)" rules={[{ required: true }]}>
            <Select
              options={[
                { value: 15, label: '15 分钟 (推荐)' },
                { value: 30, label: '30 分钟' },
                { value: 60, label: '60 分钟' },
                { value: 120, label: '120 分钟' }
              ]}
            />
          </Form.Item>

          <Form.Item name="incidentRef" label="关联故障单/值班事件号">
            <Input placeholder="例如 INC-20261217-01" />
          </Form.Item>

          <Form.Item
            name="reason"
            label="应急原因与变更范围说明"
            rules={[
              { required: true, message: '请填写应急操作说明' },
              { min: 8, message: '请至少填写 8 个字以便事后审计复核' }
            ]}
          >
            <Input.TextArea rows={3} placeholder="说明故障现象、涉及表名与预计影响的记录范围" />
          </Form.Item>

          {mfaRequired && (
            <Form.Item
              name="mfaCode"
              label="TOTP 动态验证码 (MFA 已开启)"
              rules={[{ required: true, message: '请输入 6 位 MFA 验证码' }]}
            >
              <Input maxLength={6} placeholder="输入验证器 6 位数字验证码" className="qs-mono" />
            </Form.Item>
          )}
        </Form>
      </Space>
    </Modal>
  );
};
