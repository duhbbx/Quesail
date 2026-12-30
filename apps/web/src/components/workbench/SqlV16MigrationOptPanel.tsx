import React, { useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Checkbox,
  Input,
  List,
  Select,
  Space,
  Tag,
  Typography,
  message
} from 'antd';
import {
  sqlKernelApi,
  type DiffTestSynthResponse,
  type MigrationSafetyResponse,
  type MultiDialectExtractResponse,
  type ProceduralDeepLowerResponse,
  type SemanticOptimizeResponse,
  type WorkloadIndexPlanResponse
} from '../../api/sqlKernelApi';

const TARGET_DIALECT_OPTIONS = [
  { label: 'PostgreSQL', value: 'postgresql' },
  { label: 'MySQL', value: 'mysql' },
  { label: 'Oracle', value: 'oracle' },
  { label: 'SQL Server', value: 'sqlserver' },
  { label: 'SQLite', value: 'sqlite' },
  { label: 'Doris', value: 'doris' }
];

interface WorkloadSqoPanelProps {
  dialect: string;
  sql: string;
  onApplySql: (sql: string) => void;
}

export const SqlV16WorkloadSqoPanel: React.FC<WorkloadSqoPanelProps> = ({
  dialect,
  sql,
  onApplySql
}) => {
  const [workloadText, setWorkloadText] = useState(sql);
  const [loading, setLoading] = useState(false);
  const [indexRes, setIndexRes] = useState<WorkloadIndexPlanResponse | null>(null);
  const [sqoRes, setSqoRes] = useState<SemanticOptimizeResponse | null>(null);

  const runAnalysis = async () => {
    const raw = (workloadText || sql).trim();
    const statements = raw
      .split(';')
      .map((s) => s.trim())
      .filter(Boolean);
    if (statements.length === 0) {
      message.warning('请输入至少一条 SQL 语句');
      return;
    }
    setLoading(true);
    try {
      const [idx, sqo] = await Promise.all([
        sqlKernelApi.workloadIndexPlan({
          dialect,
          queries: statements.map((q) => ({ sql: q, weight: 1 }))
        }),
        sqlKernelApi.semanticOptimize({
          dialect,
          sql: statements[0]
        })
      ]);
      setIndexRes(idx);
      setSqoRes(sqo);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '索引与语义优化调用失败');
    } finally {
      setLoading(false);
    }
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Typography.Text type="secondary">
        输入多条慢查询（以分号分隔），联合求解最优覆盖索引并执行约束驱动 SQO 语义优化。
      </Typography.Text>
      <Input.TextArea
        rows={5}
        value={workloadText}
        onChange={(e) => setWorkloadText(e.target.value)}
        placeholder="SELECT * FROM orders WHERE user_id = 1; SELECT id FROM orders WHERE status = 'paid';"
        style={{ fontFamily: 'monospace' }}
      />
      <Button type="primary" loading={loading} onClick={runAnalysis}>
        执行联合索引求解与 SQO 优化
      </Button>
      {indexRes && (
        <Card size="small" title={`索引求解结果（净收益 ${indexRes.netWorkloadGain.toFixed(1)}）`}>
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <Typography.Text type="secondary">
              优化查询：{indexRes.queriesImproved} / {indexRes.totalQueries} ｜ 写入惩罚：
              {indexRes.estimatedWritePenalty.toFixed(2)}
            </Typography.Text>
            {(indexRes.redundantExistingIndexes || []).length > 0 && (
              <List
                size="small"
                header="可清理冗余索引"
                dataSource={indexRes.redundantExistingIndexes}
                renderItem={(item) => (
                  <List.Item>
                    <Space wrap>
                      <Tag color="warning">{item.indexName}</Tag>
                      <Typography.Text>{item.reason}</Typography.Text>
                    </Space>
                  </List.Item>
                )}
              />
            )}
            <List
              size="small"
              bordered
              locale={{ emptyText: '当前工作负载暂无新增索引建议' }}
              dataSource={indexRes.consolidatedRecommendations || []}
              renderItem={(rec) => (
                <List.Item
                  actions={[
                    <Button
                      key="cp"
                      size="small"
                      type="link"
                      onClick={() => {
                        navigator.clipboard?.writeText(rec.createIndexSql);
                        message.success('已复制索引 DDL');
                      }}
                    >
                      复制 DDL
                    </Button>
                  ]}
                >
                  <List.Item.Meta
                    title={
                      <Space wrap>
                        <Tag color="blue">{rec.tableName}</Tag>
                        {rec.covering && <Tag color="green">覆盖索引</Tag>}
                        <Typography.Text type="secondary">
                          收益 {rec.estimatedBenefit.toFixed(1)}
                        </Typography.Text>
                      </Space>
                    }
                    description={<code style={{ whiteSpace: 'pre-wrap' }}>{rec.createIndexSql}</code>}
                  />
                </List.Item>
              )}
            />
          </Space>
        </Card>
      )}
      {sqoRes && (
        <Card size="small" title="语义查询优化（SQO）">
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <Alert
              type={sqoRes.planChanged ? 'success' : 'info'}
              showIcon
              message={
                sqoRes.planChanged
                  ? `已命中 ${sqoRes.transformations.length} 条语义等价优化规则`
                  : '未发现可消去的冗余连接或矛盾条件'
              }
            />
            {(sqoRes.transformations || []).map((tr, i) => (
              <div key={`${tr.ruleName}-${i}`}>
                <Tag color="purple">{tr.ruleName}</Tag>
                <Typography.Text>{tr.explanation}</Typography.Text>
              </div>
            ))}
            {sqoRes.optimizedSql && (
              <>
                <Input.TextArea
                  rows={4}
                  readOnly
                  value={sqoRes.optimizedSql}
                  style={{ fontFamily: 'monospace' }}
                />
                <Button
                  size="small"
                  onClick={() => {
                    onApplySql(sqoRes.optimizedSql);
                    message.success('已将优化后 SQL 应用到编辑器');
                  }}
                >
                  应用到编辑器
                </Button>
              </>
            )}
          </Space>
        </Card>
      )}
    </Space>
  );
};

interface MigrationDiffPanelProps {
  dialect: string;
  sql: string;
}

export const SqlV16MigrationDiffPanel: React.FC<MigrationDiffPanelProps> = ({ dialect, sql }) => {
  const [targets, setTargets] = useState<string[]>(['postgresql', 'mysql', 'oracle', 'sqlserver']);
  const [targetDialect, setTargetDialect] = useState('postgresql');
  const [loadingExtract, setLoadingExtract] = useState(false);
  const [loadingProc, setLoadingProc] = useState(false);
  const [loadingDiff, setLoadingDiff] = useState(false);
  const [extractRes, setExtractRes] = useState<MultiDialectExtractResponse | null>(null);
  const [procRes, setProcRes] = useState<ProceduralDeepLowerResponse | null>(null);
  const [diffRes, setDiffRes] = useState<DiffTestSynthResponse | null>(null);

  const runExtract = async () => {
    setLoadingExtract(true);
    try {
      const res = await sqlKernelApi.multiDialectExtract({ dialect, sql, targets });
      setExtractRes(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '多方言提取失败');
    } finally {
      setLoadingExtract(false);
    }
  };

  const runProcedural = async () => {
    setLoadingProc(true);
    try {
      const res = await sqlKernelApi.proceduralDeepLower({
        sourceDialect: dialect,
        targetDialect,
        sql
      });
      setProcRes(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '过程脚本降级失败');
    } finally {
      setLoadingProc(false);
    }
  };

  const runDiffSynth = async () => {
    setLoadingDiff(true);
    try {
      const res = await sqlKernelApi.diffTestSynth({
        sourceDialect: dialect,
        targetDialect,
        sourceSql: sql,
        targetSql: sql
      });
      setDiffRes(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '差分测试生成失败');
    } finally {
      setLoadingDiff(false);
    }
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Checkbox.Group
        options={TARGET_DIALECT_OPTIONS}
        value={targets}
        onChange={(vals) => setTargets(vals as string[])}
      />
      <Space wrap>
        <Select
          style={{ width: 140 }}
          value={targetDialect}
          onChange={setTargetDialect}
          options={TARGET_DIALECT_OPTIONS}
        />
        <Button type="primary" loading={loadingExtract} onClick={runExtract}>
          多方言最优改写
        </Button>
        <Button loading={loadingProc} onClick={runProcedural}>
          过程脚本深度降级
        </Button>
        <Button loading={loadingDiff} onClick={runDiffSynth}>
          生成差分回归脚本
        </Button>
      </Space>

      {extractRes && (
        <Card
          size="small"
          title={`Colored E-Graph 提取（共享等价类 ${extractRes.sharedBaseClasses}）`}
        >
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            {(extractRes.targets || []).map((t) => (
              <Card
                key={t.dialect}
                type="inner"
                size="small"
                title={
                  <Space>
                    <Tag color="geekblue">{t.dialect}</Tag>
                    <Typography.Text type="secondary">代价 {t.bestCost.toFixed(1)}</Typography.Text>
                  </Space>
                }
              >
                <pre style={{ margin: 0, whiteSpace: 'pre-wrap', fontFamily: 'monospace' }}>
                  {t.sql}
                </pre>
              </Card>
            ))}
          </Space>
        </Card>
      )}

      {procRes && (
        <Card size="small" title="RVSDG 过程脚本深度降级">
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            <Space wrap>
              {procRes.handledAutonomousTx && <Tag color="orange">自治事务</Tag>}
              {procRes.handledRowtypeOrBulk && <Tag color="blue">%ROWTYPE / BULK</Tag>}
              {procRes.handledPackageState && <Tag color="purple">包状态</Tag>}
              {procRes.mappedErrorCodes && <Tag color="green">错误码映射</Tag>}
            </Space>
            <Input.TextArea
              rows={6}
              readOnly
              value={procRes.loweredSql}
              style={{ fontFamily: 'monospace' }}
            />
            {(procRes.notes || []).map((n, i) => (
              <Alert
                key={`${n.code}-${i}`}
                type={n.requiresRuntimeExtension ? 'warning' : 'info'}
                showIcon
                message={`${n.feature}：${n.summary}`}
              />
            ))}
          </Space>
        </Card>
      )}

      {diffRes && (
        <Card size="small" title="双库差分回归测试套件">
          <Space direction="vertical" style={{ width: '100%' }} size={8}>
            {(diffRes.hazards || []).map((h) => (
              <Alert
                key={h.code}
                type="warning"
                showIcon
                message={`${h.code} · ${h.category}`}
                description={h.description}
              />
            ))}
            <Input.TextArea
              rows={7}
              readOnly
              value={[
                '-- Source DDL',
                ...(diffRes.seedDdlSource || []),
                '-- Target DDL',
                ...(diffRes.seedDdlTarget || []),
                '-- Adversarial Seed INSERTs',
                ...(diffRes.seedInserts || [])
              ].join('\n')}
              style={{ fontFamily: 'monospace' }}
            />
            <Button
              size="small"
              onClick={() => {
                const full = [
                  ...(diffRes.seedDdlSource || []),
                  ...(diffRes.seedDdlTarget || []),
                  ...(diffRes.seedInserts || [])
                ].join('\n');
                navigator.clipboard?.writeText(full);
                message.success('已复制差分验证脚本');
              }}
            >
              复制完整脚本
            </Button>
          </Space>
        </Card>
      )}
    </Space>
  );
};

interface MigrationSafetyPanelProps {
  dialect: string;
  sql: string;
}

export const SqlV16MigrationSafetyPanel: React.FC<MigrationSafetyPanelProps> = ({
  dialect,
  sql
}) => {
  const [migrationSql, setMigrationSql] = useState(sql);
  const [loading, setLoading] = useState(false);
  const [result, setResult] = useState<MigrationSafetyResponse | null>(null);

  const runProve = async () => {
    const ddl = (migrationSql || sql).trim();
    if (!ddl) {
      message.warning('请输入待验证的 DDL 迁移脚本');
      return;
    }
    setLoading(true);
    try {
      const res = await sqlKernelApi.proveMigrationSafety({
        dialect,
        sql: ddl,
        requireOnlineDdl: true
      });
      setResult(res);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '迁移安全证明失败');
    } finally {
      setLoading(false);
    }
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={12}>
      <Typography.Text type="secondary">
        基于 OverlayCatalog 校验零停机锁表/重写风险、破坏性变更与下游外键/视图依赖，自动合成回滚 SQL 并验证 Up+Down 结构往返等价性。
      </Typography.Text>
      <Input.TextArea
        rows={6}
        value={migrationSql}
        onChange={(e) => setMigrationSql(e.target.value)}
        placeholder="ALTER TABLE orders ADD COLUMN tenant_id INT NOT NULL;"
        style={{ fontFamily: 'monospace' }}
      />
      <Button type="primary" loading={loading} onClick={() => void runProve()}>
        执行迁移安全证明
      </Button>
      {result && (
        <Space direction="vertical" style={{ width: '100%' }} size={10}>
          <Space wrap>
            <Tag color={result.zeroDowntimeSafe ? 'green' : 'red'}>
              {result.zeroDowntimeSafe ? '零停机安全' : '存在锁表/破坏性风险'}
            </Tag>
            <Tag color={result.reversible ? 'blue' : 'orange'}>
              {result.reversible ? '可自动回滚' : '不可完全回滚'}
            </Tag>
            <Tag color={result.roundTripEquivalent ? 'green' : 'red'}>
              {result.roundTripEquivalent ? 'Up+Down 往返等价' : '往返存在差异'}
            </Tag>
            <Typography.Text type="secondary">
              已分析 {result.statementsAnalyzed} 条语句
            </Typography.Text>
          </Space>

          {(result.hazards || []).length > 0 && (
            <List
              size="small"
              bordered
              header="检测到的迁移风险"
              dataSource={result.hazards}
              renderItem={(h) => (
                <List.Item>
                  <List.Item.Meta
                    title={
                      <Space wrap size={6}>
                        <Tag
                          color={
                            h.severity === 'blocking'
                              ? 'red'
                              : h.severity === 'warning'
                                ? 'orange'
                                : 'blue'
                          }
                        >
                          {h.code}
                        </Tag>
                        {h.objectName && <Tag>{h.objectName}</Tag>}
                        <span>{h.message}</span>
                      </Space>
                    }
                    description={h.remediationHint}
                  />
                </List.Item>
              )}
            />
          )}

          {(result.irreversibleReasons || []).map((r, i) => (
            <Alert key={`irrev-${i}`} type="warning" showIcon message={`不可逆原因：${r}`} />
          ))}

          {(result.roundTripDiffs || []).map((d, i) => (
            <Alert key={`diff-${i}`} type="error" showIcon message={`往返结构差异：${d}`} />
          ))}

          <Card size="small" title="自动合成回滚 SQL（Down Migration）">
            <Space direction="vertical" style={{ width: '100%' }} size={8}>
              <Input.TextArea
                rows={5}
                readOnly
                value={(result.downMigrationStatements || []).join('\n')}
                placeholder="无可自动生成的回滚语句"
                style={{ fontFamily: 'monospace' }}
              />
              <Button
                size="small"
                disabled={(result.downMigrationStatements || []).length === 0}
                onClick={() => {
                  navigator.clipboard?.writeText((result.downMigrationStatements || []).join('\n'));
                  message.success('已复制回滚 SQL');
                }}
              >
                复制回滚 SQL
              </Button>
            </Space>
          </Card>
        </Space>
      )}
    </Space>
  );
};
