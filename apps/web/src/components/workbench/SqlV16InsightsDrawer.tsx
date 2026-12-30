import React, { useState } from 'react';
import {
  Alert,
  Button,
  Drawer,
  Input,
  InputNumber,
  List,
  Space,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  applyUtf8TextEdits,
  sqlKernelApi,
  type CheckEquivalenceResponse,
  type DeepLintResponse,
  type FkJoinSuggestionsResponse,
  type InferFormatStyleResponse,
  type ValidateAiResponse
} from '../../api/sqlKernelApi';
import {
  SqlV16MigrationDiffPanel,
  SqlV16MigrationSafetyPanel,
  SqlV16WorkloadSqoPanel
} from './SqlV16MigrationOptPanel';

interface SqlV16InsightsDrawerProps {
  open: boolean;
  onClose: () => void;
  dialect: string;
  sql: string;
  onApplySql: (sql: string) => void;
}

const DEFAULT_PATTERN_DSL = `rule no-nvl
title: 优先使用标准 COALESCE 替代 NVL
severity: warning
pattern: NVL($A, $B)
rewrite: COALESCE($A, $B)
`;

export const SqlV16InsightsDrawer: React.FC<SqlV16InsightsDrawerProps> = ({
  open,
  onClose,
  dialect,
  sql,
  onApplySql
}) => {
  const [patternDsl, setPatternDsl] = useState(DEFAULT_PATTERN_DSL);
  const [engineMajor, setEngineMajor] = useState(8);
  const [engineMinor, setEngineMinor] = useState(0);
  const [enginePatch, setEnginePatch] = useState(36);
  const [lintLoading, setLintLoading] = useState(false);
  const [lintResult, setLintResult] = useState<DeepLintResponse | null>(null);

  const [lhsSql, setLhsSql] = useState('');
  const [rhsSql, setRhsSql] = useState('');
  const [eqLoading, setEqLoading] = useState(false);
  const [eqResult, setEqResult] = useState<CheckEquivalenceResponse | null>(null);

  const [overlayScript, setOverlayScript] = useState('');
  const [aiCandidateSql, setAiCandidateSql] = useState('');
  const [aiLoading, setAiLoading] = useState(false);
  const [aiResult, setAiResult] = useState<ValidateAiResponse | null>(null);

  const [fkLoading, setFkLoading] = useState(false);
  const [fkResult, setFkResult] = useState<FkJoinSuggestionsResponse | null>(null);
  const [styleLoading, setStyleLoading] = useState(false);
  const [styleResult, setStyleResult] = useState<InferFormatStyleResponse | null>(null);

  const runDeepLint = async () => {
    setLintLoading(true);
    try {
      const res = await sqlKernelApi.deepLint({
        dialect,
        sql,
        patternDsl,
        engineVersion: { major: engineMajor, minor: engineMinor, patch: enginePatch }
      });
      setLintResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '深度诊断调用失败');
    } finally {
      setLintLoading(false);
    }
  };

  const runEquivalence = async () => {
    const left = (lhsSql || sql).trim();
    const right = rhsSql.trim();
    if (!left || !right) {
      message.warning('请输入待比较的左右两条 SQL');
      return;
    }
    setEqLoading(true);
    try {
      const res = await sqlKernelApi.checkEquivalence({ dialect, lhsSql: left, rhsSql: right });
      setEqResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '等价性验证失败');
    } finally {
      setEqLoading(false);
    }
  };

  const runValidateAi = async () => {
    const candidate = (aiCandidateSql || sql).trim();
    if (!candidate) return;
    setAiLoading(true);
    try {
      const res = await sqlKernelApi.validateAiSql({
        dialect,
        sql: candidate,
        overlayScript: overlayScript.trim() || undefined
      });
      setAiResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : 'AI SQL 校验失败');
    } finally {
      setAiLoading(false);
    }
  };

  const runFkJoins = async () => {
    setFkLoading(true);
    try {
      const res = await sqlKernelApi.fkJoinSuggestions({ dialect, sql, maxHops: 3 });
      setFkResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : 'FK JOIN 推荐失败');
    } finally {
      setFkLoading(false);
    }
  };

  const runStyleInfer = async () => {
    setStyleLoading(true);
    try {
      const res = await sqlKernelApi.inferFormatStyle({ dialect, samples: [sql] });
      setStyleResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '风格学习失败');
    } finally {
      setStyleLoading(false);
    }
  };

  return (
    <Drawer
      title={`SQL v16 深度诊断与证明 (${dialect})`}
      open={open}
      onClose={onClose}
      width={720}
      destroyOnClose={false}
    >
      <Tabs
        items={[
          {
            key: 'deep-lint',
            label: '深度 Lint 与 DSL',
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                <Space wrap>
                  <Typography.Text>目标版本：</Typography.Text>
                  <InputNumber size="small" min={1} max={30} value={engineMajor} onChange={(v) => setEngineMajor(v || 8)} />
                  <InputNumber size="small" min={0} max={20} value={engineMinor} onChange={(v) => setEngineMinor(v || 0)} />
                  <InputNumber size="small" min={0} max={99} value={enginePatch} onChange={(v) => setEnginePatch(v || 0)} />
                  <Button type="primary" size="small" loading={lintLoading} onClick={() => void runDeepLint()}>
                    运行深度诊断
                  </Button>
                </Space>
                <Input.TextArea
                  rows={5}
                  value={patternDsl}
                  onChange={(e) => setPatternDsl(e.target.value)}
                  placeholder="可选 Ast-Grep Pattern DSL 规则包"
                  style={{ fontFamily: 'monospace' }}
                />
                {lintResult && (
                  <List
                    size="small"
                    bordered
                    locale={{ emptyText: '未发现问题' }}
                    dataSource={lintResult.diagnostics || []}
                    renderItem={(item) => (
                      <List.Item
                        actions={
                          item.quickFixes && item.quickFixes.length > 0
                            ? [
                                <Button
                                  key="fix"
                                  size="small"
                                  type="link"
                                  onClick={() => {
                                    const next = applyUtf8TextEdits(sql, item.quickFixes![0].edits);
                                    onApplySql(next);
                                    message.success(`已应用修复：${item.quickFixes![0].title}`);
                                  }}
                                >
                                  应用修复
                                </Button>
                              ]
                            : undefined
                        }
                      >
                        <List.Item.Meta
                          title={
                            <Space size={6}>
                              <Tag color={item.severity === 'error' ? 'red' : 'orange'}>{item.ruleId}</Tag>
                              <span>{item.message}</span>
                            </Space>
                          }
                        />
                      </List.Item>
                    )}
                  />
                )}
              </Space>
            )
          },
          {
            key: 'equivalence',
            label: '等价性与反例表',
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                <Input.TextArea
                  rows={3}
                  value={lhsSql}
                  onChange={(e) => setLhsSql(e.target.value)}
                  placeholder="左侧 SQL（留空则使用当前编辑器 SQL）"
                  style={{ fontFamily: 'monospace' }}
                />
                <Input.TextArea
                  rows={3}
                  value={rhsSql}
                  onChange={(e) => setRhsSql(e.target.value)}
                  placeholder="右侧待对比 SQL（例如将 LEFT JOIN 改为 INNER JOIN）"
                  style={{ fontFamily: 'monospace' }}
                />
                <Button type="primary" loading={eqLoading} onClick={() => void runEquivalence()}>
                  校验等价性并生成反例
                </Button>
                {eqResult && (
                  <Space direction="vertical" style={{ width: '100%' }} size={10}>
                    <Alert
                      showIcon
                      type={eqResult.status === 'proven_equivalent' ? 'success' : eqResult.counterexample?.found ? 'warning' : 'info'}
                      message={`结论：${eqResult.status}`}
                      description={eqResult.divergenceReason || eqResult.proofSummary}
                    />
                    {eqResult.counterexample?.found &&
                      eqResult.counterexample.inputTables?.map((tbl) => (
                        <Table
                          key={tbl.tableName}
                          size="small"
                          bordered
                          pagination={false}
                          title={() => `最小反例表：${tbl.tableName}`}
                          columns={tbl.columns.map((c, idx) => ({
                            title: c,
                            dataIndex: `c${idx}`,
                            key: `c${idx}`
                          }))}
                          dataSource={(tbl.rows || []).map((r, ri) => {
                            const row: Record<string, string> = { key: String(ri) };
                            r.forEach((cell, ci) => {
                              row[`c${ci}`] = cell === null ? 'NULL' : String(cell);
                            });
                            return row;
                          })}
                        />
                      ))}
                    {eqResult.counterexample?.found && (
                      <Space direction="vertical" style={{ width: '100%' }}>
                        <Typography.Text strong>LHS 输出：{(eqResult.counterexample.lhsOutputRows || []).join(', ') || '(empty)'}</Typography.Text>
                        <Typography.Text strong>RHS 输出：{(eqResult.counterexample.rhsOutputRows || []).join(', ') || '(empty)'}</Typography.Text>
                      </Space>
                    )}
                  </Space>
                )}
              </Space>
            )
          },
          {
            key: 'ai-guard',
            label: 'AI 防幻觉校验',
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                <Input.TextArea
                  rows={3}
                  value={overlayScript}
                  onChange={(e) => setOverlayScript(e.target.value)}
                  placeholder="可选 Overlay DDL（未执行的 CREATE/ALTER 语句）"
                  style={{ fontFamily: 'monospace' }}
                />
                <Input.TextArea
                  rows={4}
                  value={aiCandidateSql}
                  onChange={(e) => setAiCandidateSql(e.target.value)}
                  placeholder="待校验 AI SQL（留空则校验当前编辑器 SQL）"
                  style={{ fontFamily: 'monospace' }}
                />
                <Button type="primary" loading={aiLoading} onClick={() => void runValidateAi()}>
                  校验并尝试自动修复
                </Button>
                {aiResult && (
                  <Space direction="vertical" style={{ width: '100%' }} size={8}>
                    <Alert
                      showIcon
                      type={aiResult.valid ? 'success' : aiResult.autoRepaired ? 'info' : 'warning'}
                      message={aiResult.valid ? '编译校验通过，无幻觉表/列' : aiResult.autoRepaired ? '检测到幻觉并已生成可编译修复 SQL' : `发现 ${aiResult.issues?.length || 0} 处问题`}
                      description={aiResult.repairedSql !== aiResult.originalSql ? aiResult.repairedSql : undefined}
                    />
                    {aiResult.repairedSql && aiResult.repairedSql !== aiResult.originalSql && (
                      <Button
                        size="small"
                        type="primary"
                        onClick={() => {
                          onApplySql(aiResult.repairedSql);
                          message.success('已应用自动修复 SQL');
                        }}
                      >
                        应用修复 SQL
                      </Button>
                    )}
                  </Space>
                )}
              </Space>
            )
          },
          {
            key: 'fk-style',
            label: 'FK JOIN 与风格学习',
            children: (
              <Space direction="vertical" style={{ width: '100%' }} size={12}>
                <Space>
                  <Button loading={fkLoading} onClick={() => void runFkJoins()}>
                    推荐多跳 FK JOIN
                  </Button>
                  <Button loading={styleLoading} onClick={() => void runStyleInfer()}>
                    学习当前 SQL 格式化风格
                  </Button>
                </Space>
                {fkResult && (
                  <List
                    size="small"
                    bordered
                    locale={{ emptyText: '暂无外键路径建议' }}
                    dataSource={fkResult.suggestions || []}
                    renderItem={(sug) => (
                      <List.Item
                        actions={[
                          <Button
                            key="ins"
                            size="small"
                            type="link"
                            onClick={() => {
                              onApplySql(`${sql.trimEnd()}\n${sug.joinClauseSql}`);
                              message.success(`已插入 ${sug.targetTable} JOIN`);
                            }}
                          >
                            插入
                          </Button>
                        ]}
                      >
                        <List.Item.Meta
                          title={`${sug.targetTable} (${sug.hopCount} 跳)`}
                          description={<code style={{ whiteSpace: 'pre-wrap' }}>{sug.joinClauseSql}</code>}
                        />
                      </List.Item>
                    )}
                  />
                )}
                {styleResult && (
                  <Space direction="vertical" style={{ width: '100%' }} size={8}>
                    <Alert
                      type="success"
                      showIcon
                      message={`风格置信度：${Math.round(styleResult.confidence * 100)}%`}
                    />
                    <Input.TextArea
                      rows={8}
                      readOnly
                      value={styleResult.styleJson}
                      style={{ fontFamily: 'monospace' }}
                    />
                  </Space>
                )}
              </Space>
            )
          },
          {
            key: 'workload-sqo',
            label: '索引与 SQO 优化',
            children: (
              <SqlV16WorkloadSqoPanel dialect={dialect} sql={sql} onApplySql={onApplySql} />
            )
          },
          {
            key: 'migration-diff',
            label: '跨库迁移与差分',
            children: <SqlV16MigrationDiffPanel dialect={dialect} sql={sql} />
          },
          {
            key: 'migration-safety',
            label: '迁移安全证明',
            children: <SqlV16MigrationSafetyPanel dialect={dialect} sql={sql} />
          }
        ]}
      />
    </Drawer>
  );
};
