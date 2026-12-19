import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  InputNumber,
  Popconfirm,
  Segmented,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  BugOutlined,
  CheckCircleOutlined,
  PlayCircleOutlined,
  ReloadOutlined,
  SaveOutlined,
  UndoOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { SqlLintAction, SqlLintRuleConfig, SqlLintTestResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { CustomLintRulePackEditor } from './CustomLintRulePackEditor';
import { CustomLintDslStudio } from './CustomLintDslStudio';

const ACTION_OPTIONS: Array<{ value: SqlLintAction; label: string }> = [
  { value: 'block', label: '拦截 (Block)' },
  { value: 'warn', label: '告警 (Warn)' },
  { value: 'off', label: '关闭 (Off)' }
];

const SAMPLE_LINT_SQL = `-- 在此输入 SQL 测试当前规则配置效果
SELECT * FROM public.orders WHERE customer_name LIKE '%alice';
UPDATE public.orders SET status = 'PAID';
CREATE TABLE demo_no_pk (
  id BIGINT,
  remark VARCHAR(1024)
);`;

export const SqlLintRulesPanel: React.FC = () => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [loading, setLoading] = useState(false);
  const [saving, setSaving] = useState(false);
  const [rules, setRules] = useState<SqlLintRuleConfig[]>([]);
  const [canEdit, setCanEdit] = useState(false);

  const [testEnvTier, setTestEnvTier] = useState<'prod' | 'test' | 'dev'>('prod');
  const [testSql, setTestSql] = useState(SAMPLE_LINT_SQL);
  const [testing, setTesting] = useState(false);
  const [testResult, setTestResult] = useState<SqlLintTestResponse | null>(null);

  const loadRules = useCallback(async () => {
    setLoading(true);
    try {
      const res = await api.getSqlLintRules();
      setRules(res.rules || []);
      setCanEdit(Boolean(res.canEdit));
    } catch (err) {
      showErrorModal({ key: 'admin-sql-lint-load', title: '加载 SQL 规范规则失败', error: err });
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => {
    void loadRules();
  }, [loadRules]);

  const updateRule = (id: string, patch: Partial<SqlLintRuleConfig>) => {
    setRules((prev) => prev.map((r) => (r.id === id ? { ...r, ...patch } : r)));
  };

  const handleSave = async () => {
    setSaving(true);
    try {
      const res = await api.saveSqlLintRules(rules);
      setRules(res.rules || []);
      message.success('SQL 规范规则已保存并即时同步至工作台编辑器与预检策略');
    } catch (err) {
      showErrorModal({ key: 'admin-sql-lint-save', title: '保存 SQL 规范规则失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handleReset = async () => {
    setSaving(true);
    try {
      const res = await api.resetSqlLintRules();
      setRules(res.rules || []);
      message.success('已恢复默认 SQL 规范规则');
    } catch (err) {
      showErrorModal({ key: 'admin-sql-lint-reset', title: '恢复默认 SQL 规范规则失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  const handleRunTest = async () => {
    setTesting(true);
    try {
      const res = await api.testSqlLintRules({
        sql: testSql,
        envTier: testEnvTier,
        rules
      });
      setTestResult(res);
    } catch (err) {
      showErrorModal({ key: 'admin-sql-lint-test', title: '规则试跑失败', error: err });
    } finally {
      setTesting(false);
    }
  };

  const renderActionSelect = (rule: SqlLintRuleConfig, field: 'prodAction' | 'testAction' | 'devAction') => (
    <Select<SqlLintAction>
      size="small"
      disabled={!canEdit}
      value={rule[field]}
      style={{ width: 120 }}
      onChange={(val) => updateRule(rule.id, { [field]: val })}
      options={ACTION_OPTIONS}
    />
  );

  const matrixContent = (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Card
        size="small"
        title={
          <Space size={8}>
            <BugOutlined style={{ color: c.accent }} />
            <span>SQL 规范与审核规则引擎</span>
          </Space>
        }
        extra={
          <Space size={8}>
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadRules()}>
              刷新
            </Button>
            {canEdit && (
              <Popconfirm
                title="确认恢复全部 SQL 规范为系统默认动作与阈值？"
                okText="恢复"
                cancelText="取消"
                onConfirm={() => void handleReset()}
              >
                <Button size="small" icon={<UndoOutlined />} disabled={saving}>
                  恢复默认规则
                </Button>
              </Popconfirm>
            )}
            {canEdit && (
              <Button
                size="small"
                type="primary"
                icon={<SaveOutlined />}
                loading={saving}
                onClick={() => void handleSave()}
              >
                保存规范配置
              </Button>
            )}
          </Space>
        }
      >
        <Alert
          type="info"
          showIcon
          style={{ marginBottom: 12 }}
          message="按环境分级生效：工作台编辑器输入时实时高亮波浪线提示，提交策略预检与工单发起时同步强制拦截"
        />

        {!canEdit && (
          <Alert
            type="warning"
            showIcon
            style={{ marginBottom: 12 }}
            message="当前账号缺少 policies:manage 权限，仅可只读查看规范与在线试跑"
          />
        )}

        <Table<SqlLintRuleConfig>
          rowKey="id"
          size="small"
          loading={loading}
          pagination={false}
          scroll={{ x: 'max-content' }}
          dataSource={rules}
          columns={[
            {
              title: '类别',
              dataIndex: 'category',
              width: 105,
              render: (cat: string) => <Tag style={{ margin: 0 }}>{cat}</Tag>
            },
            {
              title: '规则说明',
              render: (_, r) => (
                <div>
                  <Space size={6}>
                    <Typography.Text strong style={{ fontSize: 13 }}>
                      {r.name}
                    </Typography.Text>
                    <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 11 }}>
                      {r.id}
                    </Typography.Text>
                  </Space>
                  <div style={{ fontSize: 12, color: c.textSecondary, marginTop: 2 }}>{r.description}</div>
                </div>
              )
            },
            {
              title: '生产 (prod)',
              width: 138,
              render: (_, r) => renderActionSelect(r, 'prodAction')
            },
            {
              title: '测试 (test)',
              width: 138,
              render: (_, r) => renderActionSelect(r, 'testAction')
            },
            {
              title: '开发 (dev)',
              width: 138,
              render: (_, r) => renderActionSelect(r, 'devAction')
            },
            {
              title: '阈值参数',
              width: 145,
              render: (_, r) =>
                r.threshold ? (
                  <InputNumber
                    size="small"
                    min={1}
                    max={65535}
                    disabled={!canEdit}
                    addonAfter={r.unit || ''}
                    style={{ width: 128 }}
                    value={r.threshold}
                    onChange={(val) => {
                      if (typeof val === 'number') {
                        updateRule(r.id, { threshold: val });
                      }
                    }}
                  />
                ) : (
                  <Typography.Text type="secondary">-</Typography.Text>
                )
            }
          ]}
        />
      </Card>

      <Card
        size="small"
        title="规则在线试跑沙箱"
        extra={
          <Space size={8}>
            <Segmented
              size="small"
              value={testEnvTier}
              onChange={(val) => setTestEnvTier(val as 'prod' | 'test' | 'dev')}
              options={[
                { value: 'prod', label: '生产 (prod)' },
                { value: 'test', label: '测试 (test)' },
                { value: 'dev', label: '开发 (dev)' }
              ]}
            />
            <Button
              size="small"
              type="primary"
              icon={<PlayCircleOutlined />}
              loading={testing}
              onClick={() => void handleRunTest()}
            >
              立即检测
            </Button>
          </Space>
        }
      >
        <div style={{ display: 'flex', flexWrap: 'wrap', gap: 12 }}>
          <div style={{ flex: '1 1 380px', height: 220, display: 'flex', flexDirection: 'column' }}>
            <CodeMirrorEditor value={testSql} onChange={setTestSql} language="sql" />
          </div>
          <div
            style={{
              flex: '1 1 340px',
              minHeight: 220,
              maxHeight: 220,
              overflow: 'auto',
              padding: 10,
              borderRadius: 6,
              background: c.bgSubtle,
              border: `1px solid ${c.borderSubtle}`
            }}
          >
            {!testResult ? (
              <Empty description="修改上方规则并点击「立即检测」预览命中结果" image={Empty.PRESENTED_IMAGE_SIMPLE} />
            ) : testResult.violations.length === 0 ? (
              <Alert
                type="success"
                showIcon
                icon={<CheckCircleOutlined />}
                message="全部 SQL 规范校验通过，未命中拦截或告警条目"
              />
            ) : (
              <Space direction="vertical" size={8} style={{ width: '100%' }}>
                <Space size={6}>
                  <Tag color={testResult.blocked ? 'error' : 'warning'} style={{ margin: 0 }}>
                    {testResult.blocked ? '策略拦截' : '仅告警放行'}
                  </Tag>
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    拦截 {testResult.errorCount} 条 · 告警 {testResult.warningCount} 条
                  </Typography.Text>
                </Space>
                {testResult.violations.map((v, idx) => (
                  <div
                    key={`${v.ruleId}-${idx}`}
                    style={{
                      padding: '6px 8px',
                      borderRadius: 4,
                      background: c.bgSurface,
                      border: `1px solid ${c.borderSubtle}`
                    }}
                  >
                    <Space size={6}>
                      <Tag color={v.action === 'block' ? 'error' : 'warning'} style={{ margin: 0 }}>
                        {v.action === 'block' ? '拦截' : '告警'}
                      </Tag>
                      <Tag style={{ margin: 0 }}>第 {v.line} 行</Tag>
                      <Typography.Text strong style={{ fontSize: 12 }}>
                        {v.ruleName}
                      </Typography.Text>
                    </Space>
                    <div style={{ fontSize: 12, color: c.textSecondary, marginTop: 3 }}>{v.message}</div>
                  </div>
                ))}
              </Space>
            )}
          </div>
        </div>
      </Card>

      <CustomLintRulePackEditor />
    </Space>
  );

  return (
    <Tabs
      defaultActiveKey="matrix"
      items={[
        { key: 'matrix', label: '内置规则矩阵', children: matrixContent },
        { key: 'dsl', label: '自定义 Lint DSL（C++ 内核）', children: <CustomLintDslStudio /> }
      ]}
    />
  );
};
