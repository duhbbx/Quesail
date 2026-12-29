import React from 'react';
import { Alert, Button, Drawer, Space, Statistic, Tag, Typography } from 'antd';
import { useApp } from '../../contexts/AppContext';
import type { OptimizeSqlResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';

interface QueryOptimizerDrawerProps {
  open: boolean;
  onClose: () => void;
  optimizing: boolean;
  optimizeResult: OptimizeSqlResponse | null;
  onJumpToLine: (line: number) => void;
  onApplySql?: (sql: string) => void;
}

export const QueryOptimizerDrawer: React.FC<QueryOptimizerDrawerProps> = ({
  open,
  onClose,
  optimizing,
  optimizeResult,
  onJumpToLine,
  onApplySql
}) => {
  const { themeSpec } = useApp();

  return (
    <Drawer
      title="C++ 代价优化器与执行计划建议"
      width={680}
      open={open}
      onClose={onClose}
    >
      {optimizing ? (
        <Typography.Text type="secondary">正在调用 C++ 查询优化器分析逻辑与物理代价</Typography.Text>
      ) : optimizeResult ? (
        <Space direction="vertical" style={{ width: '100%' }} size={14}>
          <Space wrap size={16}>
            <Statistic title="基线代价 (Baseline)" value={optimizeResult.baselineCost} precision={2} />
            <Statistic
              title="优化后代价 (Best)"
              value={optimizeResult.bestCost}
              precision={2}
              valueStyle={{ color: themeSpec.colors.success }}
            />
            <Statistic
              title="优化耗时"
              value={optimizeResult.elapsedMs}
              suffix="ms"
            />
            {optimizeResult.baselineCost > 0 && (
              <Statistic
                title="代价降幅"
                value={Math.max(
                  0,
                  ((optimizeResult.baselineCost - optimizeResult.bestCost) / optimizeResult.baselineCost) * 100
                )}
                precision={1}
                suffix="%"
                valueStyle={{ color: themeSpec.colors.accent }}
              />
            )}
          </Space>

          {optimizeResult.rulesApplied.length > 0 && (
            <div>
              <Typography.Text strong>命中优化规则：</Typography.Text>
              <div style={{ marginTop: 6, display: 'flex', flexWrap: 'wrap', gap: 6 }}>
                {optimizeResult.rulesApplied.map((r) => (
                  <Tag key={r} color="blue" style={{ margin: 0 }}>
                    {r}
                  </Tag>
                ))}
              </div>
            </div>
          )}

          <div>
            <Typography.Text strong>优化建议明细 ({optimizeResult.advice.length})</Typography.Text>
            <Space direction="vertical" style={{ width: '100%', marginTop: 6 }} size={8}>
              {optimizeResult.advice.length === 0 ? (
                <Alert type="success" showIcon message="当前 SQL 逻辑计划已较优，暂无额外改写建议" />
              ) : (
                optimizeResult.advice.map((adv, idx) => (
                  <div
                    key={idx}
                    style={{
                      padding: 10,
                      borderRadius: 6,
                      border: `1px solid ${themeSpec.colors.borderSubtle}`,
                      background: themeSpec.colors.bgSubtle
                    }}
                  >
                    <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8 }}>
                      <Typography.Text strong>{adv.title}</Typography.Text>
                      {typeof adv.line === 'number' && adv.line > 0 && (
                        <Button
                          size="small"
                          type="link"
                          style={{ padding: 0, height: 'auto' }}
                          onClick={() => {
                            onJumpToLine(adv.line!);
                            onClose();
                          }}
                        >
                          定位 L{adv.line}
                        </Button>
                      )}
                    </div>
                    <Typography.Text type="secondary" style={{ fontSize: 12.5, display: 'block', marginTop: 4 }}>
                      {adv.detail}
                    </Typography.Text>
                  </div>
                ))
              )}
            </Space>
          </div>

          {optimizeResult.planReport && (
            <div>
              <Typography.Text strong>物理执行计划报告：</Typography.Text>
              <div style={{ height: 210, marginTop: 6, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                <CodeMirrorEditor value={optimizeResult.planReport} language="text" readOnly />
              </div>
            </div>
          )}

          {(() => {
            const rewritten = (optimizeResult as OptimizeSqlResponse & { rewrittenSql?: string }).rewrittenSql;
            if (!rewritten) return null;
            return (
              <div>
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', marginBottom: 6 }}>
                  <Typography.Text strong>E-Graph 候选改写 SQL：</Typography.Text>
                  {onApplySql && (
                    <Button size="small" type="primary" onClick={() => { onApplySql(rewritten); onClose(); }}>
                      应用改写 SQL
                    </Button>
                  )}
                </div>
                <div style={{ height: 180, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                  <CodeMirrorEditor value={rewritten} language="sql" readOnly />
                </div>
              </div>
            );
          })()}

          {optimizeResult.diagnostics && optimizeResult.diagnostics.length > 0 && (
            <div>
              <Typography.Text strong>伴随诊断：</Typography.Text>
              <Space direction="vertical" style={{ width: '100%', marginTop: 6 }} size={4}>
                {optimizeResult.diagnostics.map((d, i) => (
                  <Alert
                    key={i}
                    type={d.severity === 'error' ? 'error' : d.severity === 'warning' ? 'warning' : 'info'}
                    showIcon
                    message={`L${d.line}: ${d.message}`}
                  />
                ))}
              </Space>
            </div>
          )}
        </Space>
      ) : null}
    </Drawer>
  );
};
