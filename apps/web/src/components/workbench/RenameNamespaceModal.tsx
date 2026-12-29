import React, { useState } from 'react';
import { Alert, Button, Checkbox, Input, Modal, Space, Tag, Typography, message } from 'antd';
import { webSyncApi } from '../../api/webSyncClient';
import type { RenameNamespacePlanResponse } from '../../types/webSyncTypes';

interface RenameNamespaceModalProps {
  open: boolean;
  assetId: string;
  envTier?: string;
  kind: 'database' | 'schema';
  oldName: string;
  onClose: () => void;
  onRenamed?: () => void;
}

export const RenameNamespaceModal: React.FC<RenameNamespaceModalProps> = ({
  open,
  assetId,
  envTier,
  kind,
  oldName,
  onClose,
  onRenamed
}) => {
  const [newName, setNewName] = useState(`${oldName}_new`);
  const [rewriteRefs, setRewriteRefs] = useState(true);
  const [stripDefiner, setStripDefiner] = useState(false);
  const [migrateGrants, setMigrateGrants] = useState(true);
  const [loading, setLoading] = useState(false);
  const [plan, setPlan] = useState<RenameNamespacePlanResponse | null>(null);
  const [confirmed, setConfirmed] = useState(false);

  const isProd = (envTier || '').toLowerCase() === 'prod';

  const handlePlan = async () => {
    if (!newName.trim() || newName.trim() === oldName) {
      message.warning('请输入不同于原名称的新名称');
      return;
    }
    setLoading(true);
    try {
      const res = await webSyncApi.renameNamespacePlan(assetId, {
        kind,
        oldName,
        newName: newName.trim(),
        rewriteReferences: rewriteRefs,
        stripDefiner,
        migrateGrants
      });
      setPlan(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '预检失败');
    } finally {
      setLoading(false);
    }
  };

  const handleExecute = async () => {
    if (!confirmed) {
      message.warning('请先勾选二次确认');
      return;
    }
    setLoading(true);
    try {
      const res = await webSyncApi.renameNamespaceExecute(assetId, {
        kind,
        oldName,
        newName: newName.trim(),
        rewriteReferences: rewriteRefs,
        stripDefiner,
        migrateGrants,
        confirmed: true
      });
      if (res.succeeded) {
        message.success(res.summary || '重命名完成');
        onRenamed?.();
        onClose();
      } else {
        message.error(res.error || '重命名执行失败');
      }
    } catch (err) {
      message.error(err instanceof Error ? err.message : '执行失败');
    } finally {
      setLoading(false);
    }
  };

  return (
    <Modal
      open={open}
      onCancel={onClose}
      width={720}
      title={`重命名${kind === 'database' ? '数据库' : '模式'} (${oldName})`}
      footer={
        <Space>
          <Button onClick={onClose}>取消</Button>
          <Button loading={loading} onClick={() => void handlePlan()}>1. 预检并生成 SQL Diff</Button>
          <Button
            type="primary"
            danger
            disabled={!plan?.canProceed || !confirmed || isProd}
            loading={loading}
            onClick={() => void handleExecute()}
          >
            {isProd ? '生产环境请提交变更工单' : '2. 执行重命名'}
          </Button>
        </Space>
      }
    >
      <Space direction="vertical" style={{ width: '100%' }} size={12}>
        {isProd && (
          <Alert
            type="warning"
            showIcon
            message="生产环境受变更工单保护"
            description="可先执行预检生成 SQL Diff 与影响清单，再提交审批工单执行。"
          />
        )}
        <Space style={{ width: '100%' }}>
          <span>新名称:</span>
          <Input value={newName} onChange={(e) => { setNewName(e.target.value); setPlan(null); }} style={{ width: 280 }} />
        </Space>
        <Space wrap>
          <Checkbox checked={rewriteRefs} onChange={(e) => setRewriteRefs(e.target.checked)}>自动改写视图/函数引用</Checkbox>
          <Checkbox checked={migrateGrants} onChange={(e) => setMigrateGrants(e.target.checked)}>迁移对象权限</Checkbox>
          <Checkbox checked={stripDefiner} onChange={(e) => setStripDefiner(e.target.checked)}>移除 Definer</Checkbox>
        </Space>

        {plan && (
          <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
            <Space>
              <Tag color={plan.canProceed ? 'success' : 'error'}>{plan.canProceed ? '可安全执行' : '存在阻塞项'}</Tag>
              <Tag>策略: {plan.strategy}</Tag>
            </Space>
            {plan.blockers?.map((b, i) => <Alert key={i} type="error" showIcon message={b} />)}
            {plan.warnings?.map((w, i) => <Alert key={i} type="warning" showIcon message={w} />)}
            {(plan.previewSqls?.length || 0) > 0 && (
              <pre className="qs-mono" style={{ maxHeight: 220, overflow: 'auto', padding: 10, borderRadius: 6, background: 'var(--qs-bgSubtle)', fontSize: 12 }}>
                {plan.previewSqls!.join('\n')}
              </pre>
            )}
            {plan.diffText && (
              <pre className="qs-mono" style={{ maxHeight: 160, overflow: 'auto', padding: 10, borderRadius: 6, background: 'var(--qs-bgSubtle)', fontSize: 11.5 }}>
                {plan.diffText}
              </pre>
            )}
            {!isProd && plan.canProceed && (
              <Checkbox checked={confirmed} onChange={(e) => setConfirmed(e.target.checked)}>
                <Typography.Text type="danger">我已审阅上述 SQL Diff 与影响对象，确认执行重命名</Typography.Text>
              </Checkbox>
            )}
          </div>
        )}
      </Space>
    </Modal>
  );
};
