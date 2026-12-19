import React, { useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Segmented,
  Select,
  Space,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CheckCircleOutlined,
  CodeOutlined,
  PlayCircleOutlined,
  ThunderboltOutlined
} from '@ant-design/icons';
import {
  sqlKernelClient,
  SUPPORTED_SQL_DIALECTS,
  type SqlKernelDiagnostic,
  type SqlKernelLintResponse,
  type SqlKernelQuickFix
} from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

type PackFormat = 'json' | 'yaml';
type TemplateKey = 'banned_function' | 'naming_convention' | 'table_comment';

interface TemplateBundle {
  label: string;
  json: string;
  yaml: string;
  sampleSql: string;
}

const TEMPLATES: Record<TemplateKey, TemplateBundle> = {
  banned_function: {
    label: '禁用函数模板',
    json: JSON.stringify(
      {
        customRules: [
          {
            id: 'corp.banned_md5',
            title: '禁止使用弱哈希函数 MD5',
            severity: 'error',
            matchKind: 'banned_function',
            functions: ['MD5', 'SHA1', 'SLEEP'],
            message: '安全规范禁止调用 {{match}}，请改用 SHA256 或应用层哈希',
            quickFix: {
              id: 'fix.replace_sha256',
              title: '替换为 SHA256',
              position: 'replace',
              replacement: 'SHA256',
              isPreferred: true
            }
          }
        ]
      },
      null,
      2
    ),
    yaml: `customRules:
  - id: corp.banned_md5
    title: 禁止使用弱哈希函数 MD5
    severity: error
    matchKind: banned_function
    functions:
      - MD5
      - SHA1
      - SLEEP
    message: "安全规范禁止调用 {{match}}，请改用 SHA256 或应用层哈希"
    quickFix:
      id: fix.replace_sha256
      title: 替换为 SHA256
      position: replace
      replacement: SHA256
      isPreferred: true`,
    sampleSql: `SELECT id, MD5(email) AS email_hash
FROM users
WHERE SLEEP(1) = 0;`
  },
  naming_convention: {
    label: '命名规范模板',
    json: JSON.stringify(
      {
        customRules: [
          {
            id: 'corp.table_naming',
            title: '业务表必须使用 t_ 前缀与 snake_case 命名',
            severity: 'warning',
            matchKind: 'naming_convention',
            target: 'table',
            requiredPrefix: 't_',
            caseStyle: 'snake_case',
            maxLength: 48,
            message: '表名 {{name}} 不符合命名规范（需以 {{prefix}} 开头且使用 snake_case）',
            quickFix: {
              id: 'fix.add_prefix',
              title: '补齐 t_ 前缀',
              position: 'replace',
              replacement: 't_{{snake}}',
              isPreferred: true
            }
          }
        ]
      },
      null,
      2
    ),
    yaml: `customRules:
  - id: corp.table_naming
    title: 业务表必须使用 t_ 前缀与 snake_case 命名
    severity: warning
    matchKind: naming_convention
    target: table
    requiredPrefix: t_
    caseStyle: snake_case
    maxLength: 48
    message: "表名 {{name}} 不符合命名规范（需以 {{prefix}} 开头且使用 snake_case）"
    quickFix:
      id: fix.add_prefix
      title: 补齐 t_ 前缀
      position: replace
      replacement: "t_{{snake}}"
      isPreferred: true`,
    sampleSql: `CREATE TABLE OrderHeader (
  id BIGINT PRIMARY KEY,
  customer_id BIGINT NOT NULL
);`
  },
  table_comment: {
    label: '表注释模板',
    json: JSON.stringify(
      {
        customRules: [
          {
            id: 'corp.require_comment',
            title: '新建表与字段必须包含注释',
            severity: 'warning',
            matchKind: 'require_table_comment',
            requireColumnComments: true,
            message: '对象 {{name}} 缺少 COMMENT 注释定义'
          }
        ]
      },
      null,
      2
    ),
    yaml: `customRules:
  - id: corp.require_comment
    title: 新建表与字段必须包含注释
    severity: warning
    matchKind: require_table_comment
    requireColumnComments: true
    message: "对象 {{name}} 缺少 COMMENT 注释定义"`,
    sampleSql: `CREATE TABLE t_invoice (
  id BIGINT PRIMARY KEY,
  amount NUMERIC(12, 2) NOT NULL
);`
  }
};

function applyQuickFixToSql(sql: string, fix: SqlKernelQuickFix): string {
  const encoder = new TextEncoder();
  const decoder = new TextDecoder();
  let bytes = encoder.encode(sql);
  const sorted = [...(fix.edits || [])].sort((a, b) => b.begin - a.begin);
  for (const edit of sorted) {
    const start = Math.max(0, Math.min(edit.begin, bytes.length));
    const end = Math.max(start, Math.min(edit.end, bytes.length));
    const repl = encoder.encode(edit.replacement);
    const merged = new Uint8Array(start + repl.length + (bytes.length - end));
    merged.set(bytes.subarray(0, start), 0);
    merged.set(repl, start);
    merged.set(bytes.subarray(end), start + repl.length);
    bytes = merged;
  }
  return decoder.decode(bytes);
}

function severityTagColor(severity: string): string {
  const sev = (severity || '').toLowerCase();
  if (sev === 'error') return 'error';
  if (sev === 'warning' || sev === 'warn') return 'warning';
  if (sev === 'info') return 'processing';
  return 'default';
}

export const CustomLintRulePackEditor: React.FC = () => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [format, setFormat] = useState<PackFormat>('json');
  const [templateKey, setTemplateKey] = useState<TemplateKey>('banned_function');
  const [packText, setPackText] = useState<string>(TEMPLATES.banned_function.json);
  const [dialect, setDialect] = useState<string>('postgresql');
  const [testSql, setTestSql] = useState<string>(TEMPLATES.banned_function.sampleSql);
  const [parseError, setParseError] = useState<string | null>(null);
  const [running, setRunning] = useState(false);
  const [result, setResult] = useState<SqlKernelLintResponse | null>(null);

  const dialectOptions = useMemo(
    () => SUPPORTED_SQL_DIALECTS.map((d) => ({ value: d, label: d })),
    []
  );

  const handleTemplateSelect = (key: TemplateKey) => {
    setTemplateKey(key);
    setPackText(TEMPLATES[key][format]);
    setTestSql(TEMPLATES[key].sampleSql);
    setParseError(null);
    setResult(null);
  };

  const handleFormatSwitch = (nextFormat: PackFormat) => {
    setFormat(nextFormat);
    setPackText(TEMPLATES[templateKey][nextFormat]);
    setParseError(null);
  };

  const handleRunLint = async () => {
    setParseError(null);
    let parsedJson: Record<string, unknown> | undefined;
    if (format === 'json') {
      try {
        parsedJson = JSON.parse(packText) as Record<string, unknown>;
      } catch (err) {
        setParseError(`JSON 解析失败: ${(err as Error).message}`);
        return;
      }
    } else if (!packText.trim()) {
      setParseError('YAML 规则包不能为空');
      return;
    }

    setRunning(true);
    try {
      const resp = await sqlKernelClient.lint({
        dialect,
        sql: testSql,
        lintConfig: format === 'json' ? parsedJson : undefined,
        lintConfigYaml: format === 'yaml' ? packText : undefined,
        includeCompilerDiagnostics: true
      });
      setResult(resp);
      if (!resp.ok && resp.error) {
        setParseError(resp.error);
      }
    } catch (err) {
      showErrorModal({
        key: 'custom-lint-pack-run',
        title: '自定义规则包实时检测失败',
        error: err
      });
    } finally {
      setRunning(false);
    }
  };

  const handleApplyFix = (diag: SqlKernelDiagnostic, fix: SqlKernelQuickFix) => {
    try {
      const updated = applyQuickFixToSql(testSql, fix);
      setTestSql(updated);
      message.success(`已应用快速修复: ${fix.title || diag.ruleId || 'QuickFix'}`);
    } catch (err) {
      showErrorModal({
        key: 'custom-lint-pack-fix',
        title: '应用快速修复失败',
        error: err
      });
    }
  };

  return (
    <Card
      size="small"
      title={
        <Space size={8}>
          <CodeOutlined style={{ color: c.accent }} />
          <span>自定义声明式 Lint 规则包编辑器 (JSON / YAML)</span>
        </Space>
      }
      extra={
        <Space size={8} wrap>
          <Segmented
            size="small"
            value={format}
            onChange={(v) => handleFormatSwitch(v as PackFormat)}
            options={[
              { value: 'json', label: 'JSON' },
              { value: 'yaml', label: 'YAML' }
            ]}
          />
          <Select<TemplateKey>
            size="small"
            value={templateKey}
            style={{ width: 148 }}
            onChange={handleTemplateSelect}
            options={(Object.keys(TEMPLATES) as TemplateKey[]).map((k) => ({
              value: k,
              label: TEMPLATES[k].label
            }))}
          />
          <Select<string>
            size="small"
            showSearch
            value={dialect}
            style={{ width: 148 }}
            onChange={setDialect}
            options={dialectOptions}
          />
          <Button
            size="small"
            type="primary"
            icon={<PlayCircleOutlined />}
            loading={running}
            onClick={() => void handleRunLint()}
          >
            实时检测
          </Button>
        </Space>
      }
    >
      <Alert
        type="info"
        showIcon
        style={{ marginBottom: 12 }}
        message="直连 /api/v1/sql/lint 共享内核（支持 52 种方言与 QuickFix 预览；原生内核不可用时自动降级至 Go 规则引擎）"
      />

      {parseError && (
        <Alert
          type="error"
          showIcon
          style={{ marginBottom: 12 }}
          message={parseError}
        />
      )}

      <div style={{ display: 'flex', flexWrap: 'wrap', gap: 12 }}>
        <div style={{ flex: '1 1 380px', display: 'flex', flexDirection: 'column', gap: 6 }}>
          <Typography.Text strong style={{ fontSize: 12, color: c.textSecondary }}>
            规则包定义 ({format.toUpperCase()})
          </Typography.Text>
          <div style={{ height: 240, display: 'flex', flexDirection: 'column' }}>
            <CodeMirrorEditor
              value={packText}
              onChange={setPackText}
              language={format}
            />
          </div>
        </div>

        <div style={{ flex: '1 1 380px', display: 'flex', flexDirection: 'column', gap: 6 }}>
          <Typography.Text strong style={{ fontSize: 12, color: c.textSecondary }}>
            测试 SQL ({dialect})
          </Typography.Text>
          <div style={{ height: 240, display: 'flex', flexDirection: 'column' }}>
            <CodeMirrorEditor
              value={testSql}
              onChange={setTestSql}
              language="sql"
              dialect={dialect}
            />
          </div>
        </div>
      </div>

      <div
        style={{
          marginTop: 12,
          padding: 10,
          borderRadius: 6,
          background: c.bgSubtle,
          border: `1px solid ${c.borderSubtle}`
        }}
      >
        {!result ? (
          <Empty
            image={Empty.PRESENTED_IMAGE_SIMPLE}
            description="选择模板或编辑规则包后点击「实时检测」查看诊断与快速修复预览"
          />
        ) : (result.diagnostics || []).length === 0 ? (
          <Alert
            type="success"
            showIcon
            icon={<CheckCircleOutlined />}
            message={`检测通过（引擎: ${result.engine || 'quesail_sql_c'}）`}
          />
        ) : (
          <Space direction="vertical" size={8} style={{ width: '100%' }}>
            <Space size={8} wrap>
              <Tag color={result.blocked ? 'error' : 'warning'} style={{ margin: 0 }}>
                {result.blocked ? '阻断' : '放行'}
              </Tag>
              <Tag style={{ margin: 0 }}>{result.engine || 'quesail_sql_c'}</Tag>
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>
                错误 {result.errorCount} · 告警 {result.warningCount} · 信息 {result.infoCount}
              </Typography.Text>
            </Space>
            {(result.diagnostics || []).map((d, idx) => (
              <div
                key={`${d.ruleId || d.code || 'diag'}-${idx}`}
                style={{
                  padding: '8px 10px',
                  borderRadius: 4,
                  background: c.bgSurface,
                  border: `1px solid ${c.borderSubtle}`
                }}
              >
                <Space size={6} wrap>
                  <Tag color={severityTagColor(d.severity)} style={{ margin: 0 }}>
                    {d.severity}
                  </Tag>
                  <Tag style={{ margin: 0 }}>
                    {d.line}:{d.column}
                  </Tag>
                  {d.ruleId && (
                    <Typography.Text className="qs-mono" style={{ fontSize: 11, color: c.textSecondary }}>
                      {d.ruleId}
                    </Typography.Text>
                  )}
                </Space>
                <div style={{ fontSize: 12, color: c.textPrimary, marginTop: 4 }}>{d.message}</div>
                {d.quickFixes && d.quickFixes.length > 0 && (
                  <Space size={8} wrap style={{ marginTop: 6 }}>
                    {d.quickFixes.map((fix, fIdx) => (
                      <Button
                        key={`${fix.id}-${fIdx}`}
                        size="small"
                        icon={<ThunderboltOutlined style={{ color: c.accent }} />}
                        onClick={() => handleApplyFix(d, fix)}
                      >
                        {fix.title || fix.id}
                      </Button>
                    ))}
                  </Space>
                )}
              </div>
            ))}
          </Space>
        )}
      </div>
    </Card>
  );
};
