import React, { useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Input,
  Modal,
  Segmented,
  Space,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import { CheckCircleOutlined, PlayCircleOutlined, SaveOutlined } from '@ant-design/icons';
import {
  sqlKernelClient,
  type SqlKernelDiagnostic,
  type SqlKernelValidateRulePackResponse,
  type TeamRulePack
} from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';

interface LintRulePackModalProps {
  open: boolean;
  onClose: () => void;
  dialect: string;
  sql: string;
}

const DEFAULT_YAML_PACK = `customRules:
  - id: team.ban_select_star
    kind: banned_keyword
    severity: warning
    keywords: ["SELECT *"]
    message: "请显式列出查询字段"
`;

export const LintRulePackModal: React.FC<LintRulePackModalProps> = ({
  open,
  onClose,
  dialect,
  sql
}) => {
  const { themeSpec, hasCapability } = useApp();
  const c = themeSpec.colors;
  const canSave = hasCapability('policies:manage');

  const [packId, setPackId] = useState('team-default');
  const [name, setName] = useState('团队自定义规则包');
  const [format, setFormat] = useState<'yaml' | 'json'>('yaml');
  const [content, setContent] = useState(DEFAULT_YAML_PACK);
  const [enabled, setEnabled] = useState(true);
  const [loading, setLoading] = useState(false);
  const [validating, setValidating] = useState(false);
  const [saving, setSaving] = useState(false);
  const [linting, setLinting] = useState(false);
  const [validation, setValidation] = useState<SqlKernelValidateRulePackResponse | null>(null);
  const [diagnostics, setDiagnostics] = useState<SqlKernelDiagnostic[] | null>(null);
  const [errorMsg, setErrorMsg] = useState<string | null>(null);

  useEffect(() => {
    if (!open) return;
    setErrorMsg(null);
    setLoading(true);
    sqlKernelClient
      .getRulePacks()
      .then((resp) => {
        const first = resp.packs?.[0];
        if (first) {
          setPackId(first.id);
          setName(first.name);
          setFormat(first.format === 'json' ? 'json' : 'yaml');
          setContent(first.content);
          setEnabled(first.enabled);
        }
      })
      .catch(() => {
        // Keep local starter pack if server rule packs are empty or unreachable.
      })
      .finally(() => setLoading(false));
  }, [open]);

  const handleValidate = async () => {
    setErrorMsg(null);
    setValidating(true);
    try {
      const resp = await sqlKernelClient.validateRulePack(content);
      setValidation(resp);
      if (resp.valid) {
        message.success(`校验通过 (${resp.ruleCount} 条规则)`);
      } else {
        setErrorMsg(resp.error || '规则包格式无效');
      }
    } catch (err) {
      setErrorMsg(err instanceof Error ? err.message : '规则包校验失败');
    } finally {
      setValidating(false);
    }
  };

  const handleSave = async () => {
    setErrorMsg(null);
    setSaving(true);
    try {
      const payload: TeamRulePack = {
        id: packId,
        name: name.trim() || '团队自定义规则包',
        format,
        content,
        enabled
      };
      await sqlKernelClient.saveRulePacks([payload]);
      message.success('已保存团队规则包');
    } catch (err) {
      setErrorMsg(err instanceof Error ? err.message : '保存规则包失败');
    } finally {
      setSaving(false);
    }
  };

  const handleRunLint = async () => {
    setErrorMsg(null);
    if (!sql.trim()) {
      setErrorMsg('当前编辑器中没有 SQL 可供检查');
      return;
    }
    setLinting(true);
    try {
      const resp = await sqlKernelClient.lint({
        dialect,
        sql,
        rulePack: enabled ? content : undefined
      });
      setDiagnostics(resp.diagnostics || []);
      message.success(`检查完成：${(resp.diagnostics || []).length} 项诊断`);
    } catch (err) {
      setErrorMsg(err instanceof Error ? err.message : '规则检查失败');
    } finally {
      setLinting(false);
    }
  };

  return (
    <Modal
      title="团队 Lint 规则包"
      open={open}
      onCancel={onClose}
      width={760}
      confirmLoading={loading}
      footer={[
        <Button key="close" onClick={onClose}>
          关闭
        </Button>,
        <Button
          key="validate"
          icon={<CheckCircleOutlined />}
          loading={validating}
          onClick={() => void handleValidate()}
        >
          校验规则
        </Button>,
        <Button
          key="run"
          icon={<PlayCircleOutlined />}
          loading={linting}
          onClick={() => void handleRunLint()}
        >
          检查当前 SQL
        </Button>,
        <Button
          key="save"
          type="primary"
          icon={<SaveOutlined />}
          disabled={!canSave}
          loading={saving}
          onClick={() => void handleSave()}
        >
          保存规则包
        </Button>
      ]}
    >
      <Space direction="vertical" size={10} style={{ width: '100%' }}>
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            flexWrap: 'wrap',
            gap: 8,
            padding: '8px 10px',
            borderRadius: 6,
            background: c.bgSurface,
            border: `1px solid ${c.borderSubtle}`
          }}
        >
          <Space size={8}>
            <Input
              size="small"
              value={name}
              onChange={(e) => setName(e.target.value)}
              style={{ width: 200 }}
              placeholder="规则包名称"
            />
            <Segmented
              size="small"
              value={format}
              onChange={(v) => setFormat(v as 'yaml' | 'json')}
              options={[
                { value: 'yaml', label: 'YAML' },
                { value: 'json', label: 'JSON' }
              ]}
            />
          </Space>
          <Space size={6}>
            <Typography.Text style={{ color: c.textSecondary, fontSize: 12 }}>启用</Typography.Text>
            <Switch size="small" checked={enabled} onChange={setEnabled} />
          </Space>
        </div>

        <Input.TextArea
          value={content}
          onChange={(e) => setContent(e.target.value)}
          rows={9}
          style={{
            fontFamily: 'monospace',
            fontSize: 12,
            background: c.bgSurface,
            color: c.textPrimary,
            borderColor: c.border
          }}
          placeholder="输入 JSON 或 YAML 自定义规则包"
        />

        {errorMsg && <Alert type="error" showIcon message={errorMsg} />}

        {validation && validation.valid && (
          <Alert
            type="success"
            showIcon
            message={`规则包有效：共 ${validation.ruleCount} 条自定义规则 (${validation.engine || 'kernel'})`}
          />
        )}

        {diagnostics && (
          <Table<SqlKernelDiagnostic>
            size="small"
            pagination={false}
            rowKey={(r, i) => `${r.ruleId || r.code || 'd'}-${r.line}-${i}`}
            dataSource={diagnostics}
            locale={{ emptyText: '当前 SQL 未触发规则告警' }}
            columns={[
              { title: '行', dataIndex: 'line', width: 52 },
              {
                title: '级别',
                dataIndex: 'severity',
                width: 82,
                render: (sev: string) => {
                  const s = (sev || '').toLowerCase();
                  return (
                    <Tag color={s === 'error' ? 'error' : s === 'warning' ? 'warning' : 'default'}>
                      {s}
                    </Tag>
                  );
                }
              },
              { title: '规则', dataIndex: 'ruleId', width: 170 },
              { title: '说明', dataIndex: 'message', ellipsis: true }
            ]}
          />
        )}
      </Space>
    </Modal>
  );
};
