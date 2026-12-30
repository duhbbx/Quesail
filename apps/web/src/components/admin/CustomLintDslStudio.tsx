import React, { useCallback, useEffect, useState } from 'react';
import { Alert, Button, Card, Empty, Select, Space, Switch, Table, Tag, Typography, message } from 'antd';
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
  type SqlKernelDiagnostic,
  type SqlKernelLintResponse,
  type SqlKernelStatus
} from '../../api/sqlKernelClient';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { PatternDslRuleCenter } from './PatternDslRuleCenter';

const PRESET_DSL_TEMPLATES: Record<string, { label: string; yaml: string }> = {
  baseline: {
    label: '通用研发规范基线',
    yaml: `# Quesail C++ SQL 内核自定义 Lint 规则包 (YAML)
rules:
  - id: team-no-select-star
    severity: warning
    message: 避免使用 SELECT *，请显式列出所需字段
    pattern: "SELECT\\\\s+\\\\*"
  - id: team-require-where-dml
    severity: error
    message: UPDATE/DELETE 必须携带 WHERE 条件
    statementTypes: [update, delete]
    requireWhere: true
`
  },
  naming: {
    label: '命名规范与高危阻断',
    yaml: `# 表命名规范与危险 DDL 拦截
rules:
  - id: table-prefix-check
    severity: warning
    message: 建议业务表名使用 t_ 或 dim_/fact_ 前缀
    pattern: "CREATE\\\\s+TABLE\\\\s+(?!t_|dim_|fact_)"
  - id: forbid-truncate
    severity: error
    message: 禁止在变更脚本中使用 TRUNCATE
    pattern: "\\\\bTRUNCATE\\\\s+TABLE\\\\b"
`
  }
};

const DEFAULT_TEST_SQL = `-- 在此测试自定义 Lint DSL 与 C++ 快速修复建议
SELECT * FROM public.orders WHERE status = 'PENDING';
DELETE FROM public.temp_logs;`;

export const CustomLintDslStudio: React.FC = () => {
  const [status, setStatus] = useState<SqlKernelStatus | null>(null);
  const [yamlText, setYamlText] = useState(PRESET_DSL_TEMPLATES.baseline.yaml);
  const [enabled, setEnabled] = useState(false);
  const [canEdit, setCanEdit] = useState(false);
  const [updatedBy, setUpdatedBy] = useState<string>('');
  const [loading, setLoading] = useState(false);
  const [saving, setSaving] = useState(false);

  const [dialect, setDialect] = useState('postgresql');
  const [testSql, setTestSql] = useState(DEFAULT_TEST_SQL);
  const [testing, setTesting] = useState(false);
  const [result, setResult] = useState<SqlKernelLintResponse | null>(null);

  const loadAll = useCallback(async () => {
    setLoading(true);
    try {
      const [st, pack] = await Promise.all([
        sqlKernelApi.status().catch(() => null),
        sqlKernelApi.getCustomLintPack()
      ]);
      if (st) setStatus(st);
      setYamlText(pack.yamlText || PRESET_DSL_TEMPLATES.baseline.yaml);
      setEnabled(Boolean(pack.enabled));
      setCanEdit(Boolean(pack.canEdit));
      setUpdatedBy(pack.updatedBy || '');
    } catch (err) {
      showErrorModal({ key: 'custom-lint-load', title: '加载自定义 Lint DSL 失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadAll();
  }, [loadAll]);

  const handleSave = async () => {
    setSaving(true);
    try {
      const res = await sqlKernelApi.saveCustomLintPack({ yamlText, enabled });
      setYamlText(res.yamlText);
      setEnabled(res.enabled);
      setUpdatedBy(res.updatedBy || '');
      message.success('自定义 Lint 规则包已保存并接入 C++ SQL 内核校验链路');
    } catch (err) {
      showErrorModal({ key: 'custom-lint-save', title: '保存自定义 Lint 规则包失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handleRunSandbox = async () => {
    setTesting(true);
    try {
      const res = await sqlKernelApi.lint({
        dialect,
        sql: testSql,
        envTier: 'prod',
        lintConfigYaml: yamlText
      });
      setResult(res);
    } catch (err) {
      showErrorModal({ key: 'custom-lint-test', title: '沙箱校验运行失败', error: err });
    } finally {
      setTesting(false);
    }
  };

  const handleApplyFix = (diag: SqlKernelDiagnostic, fixIdx: number) => {
    const fix = diag.quickFixes?.[fixIdx];
    if (!fix || !fix.edits?.length) return;
    setTestSql((prev) => applyUtf8TextEdits(prev, fix.edits));
    message.success(`已应用快速修复：${fix.title}`);
  };

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Alert
        type={status?.available ? 'success' : 'warning'}
        showIcon
        message={
          <Space wrap>
            <span>
              {status?.available
                ? `C++ SQL 内核已激活（libquesail_sql_c · ABI v${status.abiVersion}）`
                : '当前运行环境未加载 libquesail_sql_c 原生库，已自动降级为 Go 规则引擎'}
            </span>
            {status?.available ? <Tag color="green">Native Kernel</Tag> : <Tag color="gold">Go Fallback</Tag>}
            {updatedBy && <Tag>最近更新：{updatedBy}</Tag>}
          </Space>
        }
        description={
          status?.libPath
            ? `动态库路径：${status.libPath}。启用后，所有 /api/v1/sql/lint 校验请求将自动加载此处保存的自定义 YAML/JSON 规则包。`
            : '在 Docker Full/Slim 镜像中已内置 libquesail_sql_c.so，部署启动后会自动激活 52 方言无损 CST 校验与 Quick-Fix 能力。'
        }
      />

      <Card
        size="small"
        title="自定义规则包 DSL 编辑器（YAML / JSON）"
        extra={
          <Space wrap>
            <Select
              size="small"
              style={{ width: 170 }}
              placeholder="套用模板"
              onChange={(k: string) => {
                const tpl = PRESET_DSL_TEMPLATES[k];
                if (tpl) setYamlText(tpl.yaml);
              }}
              options={Object.entries(PRESET_DSL_TEMPLATES).map(([k, v]) => ({ value: k, label: v.label }))}
            />
            <Space size={6}>
              <Typography.Text style={{ fontSize: 12 }}>全局启用</Typography.Text>
              <Switch size="small" checked={enabled} disabled={!canEdit} onChange={setEnabled} />
            </Space>
            <Button size="small" icon={<ReloadOutlined />} loading={loading} onClick={() => void loadAll()}>
              刷新
            </Button>
            {canEdit && (
              <Button size="small" type="primary" icon={<SaveOutlined />} loading={saving} onClick={() => void handleSave()}>
                保存规则包
              </Button>
            )}
          </Space>
        }
      >
        <div style={{ height: 220, borderRadius: 6, overflow: 'hidden', border: '1px solid var(--qs-border)' }}>
          <CodeMirrorEditor
            value={yamlText}
            onChange={setYamlText}
            language="yaml"
            readOnly={!canEdit}
            height="220px"
          />
        </div>
      </Card>

      <Card
        size="small"
        title="实时沙箱校验与 Quick-Fix 预览"
        extra={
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
                { value: 'dameng', label: '达梦 DM8' },
                { value: 'sqlserver', label: 'SQL Server' }
              ]}
            />
            <Button
              size="small"
              type="primary"
              icon={<PlayCircleOutlined />}
              loading={testing}
              onClick={() => void handleRunSandbox()}
            >
              运行沙箱校验
            </Button>
          </Space>
        }
      >
        <div style={{ height: 150, marginBottom: 10, borderRadius: 6, overflow: 'hidden', border: '1px solid var(--qs-border)' }}>
          <CodeMirrorEditor
            value={testSql}
            onChange={setTestSql}
            language="sql"
            height="150px"
          />
        </div>

        {result && (
          <Space direction="vertical" size={8} style={{ width: '100%' }}>
            <Space wrap>
              <Tag color={result.engine === 'quesail_sql_c' ? 'green' : 'blue'}>
                执行引擎：{result.engine === 'quesail_sql_c' ? 'C++ quesail_sql_c' : 'Go Fallback'}
              </Tag>
              <Tag color={result.errorCount > 0 ? 'red' : 'default'}>Error: {result.errorCount}</Tag>
              <Tag color={result.warningCount > 0 ? 'orange' : 'default'}>Warning: {result.warningCount}</Tag>
              {result.blocked && <Tag color="red">阻断发布</Tag>}
            </Space>

            {result.diagnostics.length === 0 ? (
              <Alert type="success" showIcon icon={<CheckCircleOutlined />} message="沙箱 SQL 未命中任何违规规则" />
            ) : (
              <Table<SqlKernelDiagnostic>
                size="small"
                rowKey={(r, i) => `${r.ruleId}-${r.line}-${r.column}-${i}`}
                pagination={false}
                dataSource={result.diagnostics}
                columns={[
                  {
                    title: '级别',
                    dataIndex: 'severity',
                    width: 84,
                    render: (v: string) => (
                      <Tag color={v === 'error' ? 'red' : v === 'warning' ? 'orange' : 'blue'}>{v}</Tag>
                    )
                  },
                  {
                    title: '位置',
                    width: 88,
                    render: (_, r) => <Typography.Text className="qs-mono">L{r.line}:{r.column}</Typography.Text>
                  },
                  {
                    title: '规则 ID',
                    dataIndex: 'ruleId',
                    width: 170,
                    render: (v: string) => <Typography.Text className="qs-mono" style={{ fontSize: 12 }}>{v || '-'}</Typography.Text>
                  },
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
                        <Typography.Text type="secondary" style={{ fontSize: 12 }}>无自动修复</Typography.Text>
                      )
                  }
                ]}
              />
            )}
          </Space>
        )}
        {!result && <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="点击「运行沙箱校验」查看规则命中与快速修复" />}
      </Card>
      <PatternDslRuleCenter />
    </Space>
  );
};
