import React, { useEffect, useState } from 'react';
import { Alert, Button, Input, Modal, Select, Space, Spin, Tag, Typography, message } from 'antd';
import { CheckOutlined, EditOutlined, ReloadOutlined } from '@ant-design/icons';
import { sqlKernelClient, type SqlKernelRefactorPlan } from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';

interface SqlRefactorPreviewModalProps {
  open: boolean;
  dialect: string;
  sql: string;
  selectedSql?: string;
  schema?: string;
  onClose: () => void;
  onApplySql: (nextSql: string) => void;
}

const REFACTOR_KINDS = [
  { value: 'extract_cte', label: '提取为 CTE (extract_cte)' },
  { value: 'inline_cte', label: '内联 CTE (inline_cte)' },
  { value: 'rename_symbol', label: '重命名符号 (rename_symbol)' },
  { value: 'qualify_columns', label: '补全表前缀 (qualify_columns)' },
  { value: 'expand_star', label: '展开 SELECT * (expand_star)' }
];

export const SqlRefactorPreviewModal: React.FC<SqlRefactorPreviewModalProps> = ({
  open,
  dialect,
  sql,
  selectedSql,
  schema,
  onClose,
  onApplySql
}) => {
  const { themeSpec } = useApp();
  const { t } = useI18n();
  const [loading, setLoading] = useState(false);
  const [error, setError] = useState<string | null>(null);
  const [plans, setPlans] = useState<SqlKernelRefactorPlan[]>([]);
  const [selectedIdx, setSelectedIdx] = useState(0);
  const [manualKind, setManualKind] = useState<string>('extract_cte');
  const [objectName, setObjectName] = useState('');
  const [newName, setNewName] = useState('');

  const computeSelection = () => {
    const trimmedSel = (selectedSql || '').trim();
    if (!trimmedSel) return undefined;
    const idx = sql.indexOf(trimmedSel);
    if (idx < 0) return undefined;
    const enc = new TextEncoder();
    const begin = enc.encode(sql.slice(0, idx)).length;
    const end = begin + enc.encode(trimmedSel).length;
    return { begin, end };
  };

  const runDiscover = async () => {
    if (!sql.trim()) return;
    setLoading(true);
    setError(null);
    try {
      const res = await sqlKernelClient.refactor({
        dialect,
        sql,
        schemaName: schema || undefined,
        selection: computeSelection(),
        action: 'discover'
      });
      if (!res.ok) {
        setError(res.error || '未能发现可用的重构操作');
        setPlans([]);
      } else {
        setPlans(res.plans || []);
        setSelectedIdx(0);
      }
    } catch (err) {
      setError(err instanceof Error ? err.message : '调用重构引擎失败');
      setPlans([]);
    } finally {
      setLoading(false);
    }
  };

  const runManualPlan = async () => {
    if (!sql.trim()) return;
    setLoading(true);
    setError(null);
    try {
      const res = await sqlKernelClient.refactor({
        dialect,
        sql,
        action: 'plan',
        kind: manualKind,
        schemaName: schema || undefined,
        objectName: objectName.trim() || undefined,
        newName: newName.trim() || undefined,
        selection: computeSelection()
      });
      if (!res.ok) {
        setError(res.error || '生成重构预览失败');
      } else {
        setPlans(res.plans || []);
        setSelectedIdx(0);
      }
    } catch (err) {
      setError(err instanceof Error ? err.message : '生成重构预览失败');
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    if (open) void runDiscover();
  }, [open, sql, dialect]);

  const activePlan = plans[selectedIdx] || null;
  const activeEdit = activePlan?.fileEdits?.[0] || null;

  const handleApply = () => {
    if (!activeEdit?.previewAfter) return;
    onApplySql(activeEdit.previewAfter);
    message.success(`已应用重构：${activePlan?.title || activePlan?.kind || ''}`);
    onClose();
  };

  return (
    <Modal
      open={open}
      title={
        <Space>
          <EditOutlined />
          <span>{t('refactor.modalTitle')}</span>
        </Space>
      }
      width={860}
      onCancel={onClose}
      footer={
        <Space>
          <Button onClick={onClose}>关闭</Button>
          <Button
            type="primary"
            icon={<CheckOutlined />}
            disabled={!activePlan || !activeEdit?.previewAfter || !activePlan.applicable}
            onClick={handleApply}
          >
            {t('refactor.applyBtn')}
          </Button>
        </Space>
      }
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Space wrap>
          <Select
            size="small"
            style={{ width: 220 }}
            value={manualKind}
            onChange={setManualKind}
            options={REFACTOR_KINDS}
          />
          {manualKind === 'rename_symbol' && (
            <Input
              size="small"
              style={{ width: 140 }}
              placeholder="原符号名"
              value={objectName}
              onChange={(e) => setObjectName(e.target.value)}
            />
          )}
          <Input
            size="small"
            style={{ width: 150 }}
            placeholder="新名称（可选）"
            value={newName}
            onChange={(e) => setNewName(e.target.value)}
          />
          <Button size="small" type="primary" ghost loading={loading} onClick={() => void runManualPlan()}>
            {t('refactor.previewBtn')}
          </Button>
          <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void runDiscover()}>
            重新检测
          </Button>
        </Space>

        {error && <Alert type="warning" showIcon message={error} />}

        {loading ? (
          <div style={{ textAlign: 'center', padding: 32 }}>
            <Spin />
          </div>
        ) : plans.length === 0 ? (
          <Alert
            type="info"
            showIcon
            message="当前选区未自动检测到重构建议，可在上方手动选择重构类型并点击生成预览。"
          />
        ) : (
          <>
            <Space wrap>
              {plans.map((p, i) => (
                <Tag
                  key={p.id || `${p.kind}-${i}`}
                  color={i === selectedIdx ? 'blue' : undefined}
                  style={{ cursor: 'pointer', padding: '2px 8px' }}
                  onClick={() => setSelectedIdx(i)}
                >
                  {p.title || p.kind} {p.safeToApply ? '' : '· 含冲突'}
                </Tag>
              ))}
            </Space>

            {activePlan && (
              <>
                <Space>
                  <Tag color={activePlan.applicable ? 'green' : 'default'}>
                    {activePlan.applicable ? '可应用' : '不可应用'}
                  </Tag>
                  <Tag color={activePlan.safeToApply ? 'blue' : 'orange'}>
                    {activePlan.safeToApply ? '无阻塞冲突' : '存在风险提示'}
                  </Tag>
                </Space>

                {activePlan.conflicts?.length > 0 && (
                  <Alert
                    type={activePlan.conflicts.some((c) => c.severity === 'blocking') ? 'error' : 'warning'}
                    showIcon
                    message="重构冲突与风险提示"
                    description={activePlan.conflicts.map((c, idx) => (
                      <div key={idx}>{`[${c.severity}] ${c.message}`}</div>
                    ))}
                  />
                )}

                {activeEdit && (
                  <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 10 }}>
                    {(['变更前', '重构后'] as const).map((label, idx) => (
                      <div key={label}>
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                          {label}
                        </Typography.Text>
                        <pre
                          className="qs-mono"
                          style={{
                            margin: '4px 0 0',
                            padding: 10,
                            borderRadius: 6,
                            border: `1px solid ${themeSpec.colors.borderSubtle}`,
                            background: themeSpec.colors.bgSubtle,
                            maxHeight: 280,
                            overflow: 'auto',
                            fontSize: 12,
                            whiteSpace: 'pre-wrap'
                          }}
                        >
                          {idx === 0 ? activeEdit.previewBefore : activeEdit.previewAfter}
                        </pre>
                      </div>
                    ))}
                  </div>
                )}

                {activePlan.ddlStatements && activePlan.ddlStatements.length > 0 && (
                  <div>
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      附加 DDL 变更语句
                    </Typography.Text>
                    <pre
                      className="qs-mono"
                      style={{
                        margin: '4px 0 0',
                        padding: 10,
                        borderRadius: 6,
                        border: `1px solid ${themeSpec.colors.borderSubtle}`,
                        background: themeSpec.colors.bgSubtle,
                        fontSize: 12
                      }}
                    >
                      {activePlan.ddlStatements.join(';\n')}
                    </pre>
                  </div>
                )}
              </>
            )}
          </>
        )}
      </Space>
    </Modal>
  );
};
