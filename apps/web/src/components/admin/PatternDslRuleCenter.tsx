import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Select,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CheckCircleOutlined,
  PlayCircleOutlined,
  ReloadOutlined,
  SaveOutlined,
  ThunderboltOutlined
} from '@ant-design/icons';
import {
  applyUtf8TextEdits,
  sqlKernelApi,
  type DeepLintResponse,
  type SqlKernelDiagnostic
} from '../../api/sqlKernelApi';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

const PRESET_PATTERNS: Record<string, { label: string; dsl: string }> = {
  coalesce: {
    label: '强制 COALESCE 替代 NVL',
    dsl: `rule no-nvl
title: 优先使用标准 COALESCE 替代 NVL
severity: warning
pattern: NVL($A, $B)
rewrite: COALESCE($A, $B)
`
  },
  tautology: {
    label: '拦截恒真条件 WHERE 1 = 1',
    dsl: `rule no-tautology
title: 禁止保留恒真谓词 $X = $X
severity: error
pattern: $X = $X
`
  }
};

export const PatternDslRuleCenter: React.FC = () => {
  const [dslText, setDslText] = useState(PRESET_PATTERNS.coalesce.dsl);
  const [enabled, setEnabled] = useState(false);
  const [blockOnError, setBlockOnError] = useState(true);
  const [canEdit, setCanEdit] = useState(false);
  const [updatedBy, setUpdatedBy] = useState('');
  const [loading, setLoading] = useState(false);
  const [saving, setSaving] = useState(false);

  const [dialect, setDialect] = useState('mysql');
  const [testSql, setTestSql] = useState(
    'SELECT NVL(amount, 0) FROM orders WHERE YEAR(created_at) = 2025;'
  );
  const [testing, setTesting] = useState(false);
  const [result, setResult] = useState<DeepLintResponse | null>(null);

  const loadConfig = useCallback(async () => {
    setLoading(true);
    try {
      const cfg = await sqlKernelApi.getPatternDslConfig();
      if (cfg.dslText) setDslText(cfg.dslText);
      setEnabled(Boolean(cfg.enabled));
      setBlockOnError(Boolean(cfg.blockOnError));
      setCanEdit(Boolean(cfg.canEdit));
      setUpdatedBy(cfg.updatedBy || '');
    } catch (err) {
      showErrorModal({ key: 'pattern-dsl-load', title: '加载 Pattern DSL 配置失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadConfig();
  }, [loadConfig]);

  const handleSave = async () => {
    setSaving(true);
    try {
      const res = await sqlKernelApi.savePatternDslConfig({ dslText, enabled, blockOnError });
      setEnabled(res.enabled);
      setBlockOnError(res.blockOnError);
      setUpdatedBy(res.updatedBy || '');
      message.success('Pattern DSL 规则已保存，将在变更工单与移动端审批预检中生效');
    } catch (err) {
      showErrorModal({ key: 'pattern-dsl-save', title: '保存 Pattern DSL 配置失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handleTest = async () => {
    setTesting(true);
    try {
      const res = await sqlKernelApi.testPatternDsl({ dialect, sql: testSql, dslText });
      setResult(res);
    } catch (err) {
      showErrorModal({ key: 'pattern-dsl-test', title: 'Pattern DSL 沙箱检测失败', error: err });
    } finally {
      setTesting(false);
    }
  };

  const handleApplyFix = (diag: SqlKernelDiagnostic, idx: number) => {
    const fix = diag.quickFixes?.[idx];
    if (!fix || !fix.edits || fix.edits.length === 0) return;
    setTestSql((prev) => applyUtf8TextEdits(prev, fix.edits));
    message.success(`已应用快速修复：${fix.title}`);
  };

  return (
    <Card
      size="small"
      title={
        <Space wrap>
          <span>Pattern DSL 规则中心（v16 · 工单预检联动）</span>
          <Tag color={enabled ? 'green' : 'default'}>{enabled ? '已接入工单' : '未启用'}</Tag>
          {updatedBy && (
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              更新者：{updatedBy}
            </Typography.Text>
          )}
        </Space>
      }
      extra={
        <Space wrap>
          <Select
            size="small"
            placeholder="载入模板"
            style={{ width: 170 }}
            onChange={(k: string) => {
              const p = PRESET_PATTERNS[k];
              if (p) setDslText(p.dsl);
            }}
            options={Object.entries(PRESET_PATTERNS).map(([value, item]) => ({
              value,
              label: item.label
            }))}
          />
          <Switch
            size="small"
            checked={enabled}
            disabled={!canEdit}
            checkedChildren="工单联动"
            unCheckedChildren="停用"
            onChange={setEnabled}
          />
          <Switch
            size="small"
            checked={blockOnError}
            disabled={!canEdit}
            checkedChildren="Error阻断"
            unCheckedChildren="仅告警"
            onChange={setBlockOnError}
          />
          <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void loadConfig()}>
            刷新
          </Button>
          {canEdit && (
            <Button size="small" type="primary" icon={<SaveOutlined />} loading={saving} onClick={() => void handleSave()}>
              保存 DSL 规则
            </Button>
          )}
        </Space>
      }
    >
      <Space direction="vertical" style={{ width: '100%' }} size={10}>
        <div style={{ height: 150, borderRadius: 6, overflow: 'hidden', border: '1px solid var(--qs-border)' }}>
          <CodeMirrorEditor value={dslText} onChange={setDslText} language="text" readOnly={!canEdit} height="150px" />
        </div>
        <Space wrap>
          <Select
            size="small"
            style={{ width: 130 }}
            value={dialect}
            onChange={setDialect}
            options={[
              { value: 'postgresql', label: 'PostgreSQL' },
              { value: 'mysql', label: 'MySQL' },
              { value: 'oracle', label: 'Oracle' },
              { value: 'sqlserver', label: 'SQL Server' }
            ]}
          />
          <Button size="small" type="primary" icon={<PlayCircleOutlined />} loading={testing} onClick={() => void handleTest()}>
            运行 Deep Lint & Pattern DSL 沙箱
          </Button>
        </Space>
        <div style={{ height: 120, borderRadius: 6, overflow: 'hidden', border: '1px solid var(--qs-border)' }}>
          <CodeMirrorEditor value={testSql} onChange={setTestSql} language="sql" height="120px" />
        </div>
        {result &&
          (result.diagnostics.length === 0 ? (
            <Alert type="success" showIcon icon={<CheckCircleOutlined />} message="未命中 Deep Lint 或 Pattern DSL 规则" />
          ) : (
            <Table<SqlKernelDiagnostic>
              size="small"
              rowKey={(r, i) => `${r.ruleId}-${i}`}
              pagination={false}
              dataSource={result.diagnostics}
              columns={[
                {
                  title: '级别',
                  dataIndex: 'severity',
                  width: 84,
                  render: (v: string) => <Tag color={v === 'error' ? 'red' : 'orange'}>{v}</Tag>
                },
                { title: '规则 ID', dataIndex: 'ruleId', width: 180 },
                { title: '说明', dataIndex: 'message' },
                {
                  title: 'Quick-Fix',
                  width: 180,
                  render: (_, r) =>
                    r.quickFixes && r.quickFixes.length > 0 ? (
                      <Space wrap size={4}>
                        {r.quickFixes.map((qf, idx) => (
                          <Button
                            key={qf.id || idx}
                            size="small"
                            type="link"
                            icon={<ThunderboltOutlined />}
                            onClick={() => handleApplyFix(r, idx)}
                          >
                            {qf.title}
                          </Button>
                        ))}
                      </Space>
                    ) : (
                      <Typography.Text type="secondary">-</Typography.Text>
                    )
                }
              ]}
            />
          ))}
      </Space>
    </Card>
  );
};
