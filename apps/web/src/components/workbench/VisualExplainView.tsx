import React, { useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Descriptions,
  Empty,
  Progress,
  Segmented,
  Space,
  Statistic,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  ApartmentOutlined,
  ExclamationCircleOutlined,
  ThunderboltOutlined,
  WarningOutlined
} from '@ant-design/icons';
import { sqlKernelApi, type ExplainFeedbackResponse } from '../../api/sqlKernelClient';
import { useApp } from '../../contexts/AppContext';
import type { ExplainPlanNode, ExplainResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';

interface VisualExplainViewProps {
  result: ExplainResponse | null;
  sql?: string;
  dialect?: string;
  onApplySql?: (sql: string) => void;
}

interface FlatPlanRow extends ExplainPlanNode {
  depth: number;
}

function flattenPlanNodes(nodes: ExplainPlanNode[] | undefined, depth = 0): FlatPlanRow[] {
  if (!nodes) return [];
  const out: FlatPlanRow[] = [];
  for (const n of nodes) {
    out.push({ ...n, depth });
    if (n.children && n.children.length > 0) {
      out.push(...flattenPlanNodes(n.children, depth + 1));
    }
  }
  return out;
}

export const VisualExplainView: React.FC<VisualExplainViewProps> = ({ result, sql, dialect, onApplySql }) => {
  const { themeSpec } = useApp();
  const [calibrating, setCalibrating] = useState(false);
  const [feedback, setFeedback] = useState<ExplainFeedbackResponse | null>(null);
  const [feedbackError, setFeedbackError] = useState<string>('');

  const runCalibration = async () => {
    if (!result?.rawPlan) return;
    setCalibrating(true);
    setFeedbackError('');
    try {
      const resp = await sqlKernelApi.explainFeedback({
        dialect: dialect || 'postgresql',
        sql: sql || '',
        explainText: result.rawPlan
      });
      setFeedback(resp);
    } catch (err) {
      setFeedbackError(err instanceof Error ? err.message : '原生 SQL 内核暂不可用，无法执行校准分析');
    } finally {
      setCalibrating(false);
    }
  };
  const c = themeSpec.colors;

  const [viewMode, setViewMode] = useState<'tree' | 'table' | 'raw'>('tree');
  const [selectedId, setSelectedId] = useState<string | null>(null);

  const flatRows = useMemo(() => flattenPlanNodes(result?.planTree), [result?.planTree]);
  const activeNode = useMemo(() => {
    if (flatRows.length === 0) return null;
    return flatRows.find((n) => n.id === selectedId) || flatRows[0];
  }, [flatRows, selectedId]);

  const stats = useMemo(() => {
    let maxCost = 0;
    let highCount = 0;
    let warnCount = 0;
    for (const r of flatRows) {
      if ((r.totalCost || 0) > maxCost) maxCost = r.totalCost || 0;
      if (r.riskLevel === 'high') highCount++;
      else if (r.riskLevel === 'medium') warnCount++;
    }
    return { total: flatRows.length, maxCost, highCount, warnCount };
  }, [flatRows]);

  if (!result) {
    return (
      <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="点击工具栏「EXPLAIN」生成可视化执行计划" />
      </div>
    );
  }

  const riskBorderColor = (lv?: string) =>
    lv === 'high' ? c.danger : lv === 'medium' ? c.warning : c.borderSubtle;

  const renderPlanNode = (node: ExplainPlanNode, depth = 0): React.ReactNode => {
    const isSelected = activeNode?.id === node.id;
    const pct = Math.max(0, Math.min(100, Number(node.costPercent || 0)));
    const barStatus =
      node.riskLevel === 'high' ? 'exception' : node.riskLevel === 'medium' ? 'active' : 'normal';
    const barColor =
      node.riskLevel === 'high' ? c.danger : node.riskLevel === 'medium' ? c.warning : c.accent;

    return (
      <div key={node.id} style={{ display: 'flex', flexDirection: 'column', gap: 6, marginLeft: depth * 22 }}>
        <div
          onClick={() => setSelectedId(node.id)}
          style={{
            cursor: 'pointer',
            padding: '8px 10px',
            borderRadius: 6,
            border: `1px solid ${isSelected ? c.accent : riskBorderColor(node.riskLevel)}`,
            background: isSelected ? c.accentSoft : c.bgSurface,
            boxShadow: isSelected ? `0 0 0 1px ${c.accentBorder}` : undefined,
            display: 'flex',
            flexDirection: 'column',
            gap: 4
          }}
        >
          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 6 }}>
            <Space size={6} wrap>
              {depth > 0 && (
                <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 12 }}>
                  └─
                </Typography.Text>
              )}
              <Typography.Text strong className="qs-mono" style={{ fontSize: 12.5, color: c.textPrimary }}>
                {node.operation}
              </Typography.Text>
              {node.object && (
                <Tag color="blue" style={{ margin: 0 }} className="qs-mono">
                  {node.object}
                </Tag>
              )}
              {node.riskLevel === 'high' && (
                <Tag color="error" icon={<ExclamationCircleOutlined />} style={{ margin: 0 }}>
                  高开销
                </Tag>
              )}
              {node.riskLevel === 'medium' && (
                <Tag color="warning" icon={<WarningOutlined />} style={{ margin: 0 }}>
                  需关注
                </Tag>
              )}
              {(node.riskTags || []).map((tg) => (
                <Tag key={tg} style={{ margin: 0, fontSize: 11 }}>
                  {tg}
                </Tag>
              ))}
            </Space>
            <Space size={10}>
              {node.cost && (
                <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 11.5 }}>
                  cost: {node.cost}
                </Typography.Text>
              )}
              {typeof node.rows === 'number' && (
                <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 11.5 }}>
                  rows: {node.rows}
                </Typography.Text>
              )}
              {typeof node.actualTimeMs === 'number' && (
                <Tag color="processing" style={{ margin: 0 }} className="qs-mono">
                  {node.actualTimeMs} ms
                </Tag>
              )}
            </Space>
          </div>
          {pct > 0 && (
            <div style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
              <Progress
                percent={pct}
                size="small"
                status={barStatus}
                strokeColor={barColor}
                showInfo={false}
                style={{ flex: 1, margin: 0 }}
              />
              <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 11, minWidth: 42, textAlign: 'right' }}>
                {pct}%
              </Typography.Text>
            </div>
          )}
          {node.detail && (
            <Typography.Text
              ellipsis={{ tooltip: node.detail }}
              className="qs-mono"
              style={{ fontSize: 11, color: c.textSecondary }}
            >
              {node.detail}
            </Typography.Text>
          )}
        </div>
        {(node.children || []).map((child) => renderPlanNode(child, depth + 1))}
      </div>
    );
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 8, height: '100%', overflow: 'auto', padding: 2 }}>
      <div
        style={{
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          flexWrap: 'wrap',
          gap: 8,
          padding: '6px 10px',
          borderRadius: 6,
          background: c.bgCanvas,
          border: `1px solid ${c.borderSubtle}`
        }}
      >
        <Space size={16} wrap>
          <Space size={6}>
            <ApartmentOutlined style={{ color: c.accent }} />
            <Statistic title="算子节点" value={stats.total} valueStyle={{ fontSize: 15 }} />
          </Space>
          <Statistic title="最高代价" value={stats.maxCost.toFixed(2)} valueStyle={{ fontSize: 15 }} />
          <Statistic
            title="高风险扫描"
            value={stats.highCount}
            valueStyle={{ fontSize: 15, color: stats.highCount > 0 ? c.danger : c.success }}
          />
          {typeof result.elapsedMs === 'number' && (
            <Statistic title="分析耗时" value={`${result.elapsedMs} ms`} valueStyle={{ fontSize: 15 }} />
          )}
        </Space>
        <Segmented
          size="small"
          value={viewMode}
          onChange={(v) => setViewMode(v as 'tree' | 'table' | 'raw')}
          options={[
            { value: 'tree', label: '可视化计划树' },
            { value: 'table', label: '结构化表格' },
            { value: 'raw', label: '原始文本' }
          ]}
        />
      </div>

      {result.summary && <Alert type={stats.highCount > 0 ? 'warning' : 'info'} showIcon message={result.summary} />}
      {(result.warnings || []).map((w, i) => (
        <Alert key={i} type="warning" showIcon message={w} />
      ))}

      <Card
        size="small"
        title={
          <Space size={6}>
            <ThunderboltOutlined style={{ color: c.accent }} />
            <span>C++ 优化器 EXPLAIN ANALYZE 校准诊断</span>
            {feedback?.calibratedNodes ? (
              <Tag color="blue">已校准 {feedback.calibratedNodes} 个算子</Tag>
            ) : null}
          </Space>
        }
        extra={
          <Button
            size="small"
            icon={<ThunderboltOutlined />}
            loading={calibrating}
            onClick={() => void runCalibration()}
          >
            运行校准分析
          </Button>
        }
      >
        {feedbackError ? (
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            {feedbackError}
          </Typography.Text>
        ) : !feedback ? (
          <Typography.Text type="secondary" style={{ fontSize: 12 }}>
            点击「运行校准分析」，由 C++ `libquesail_sql_c` 对比预估与实际行数偏差并生成索引 / ANALYZE 建议。
          </Typography.Text>
        ) : (
          <Space direction="vertical" size={8} style={{ width: '100%' }}>
            <Space wrap size={8}>
              <Tag color={feedback.parsed ? 'green' : 'default'}>
                {feedback.parsed ? '计划已解析' : '未识别标准计划格式'}
              </Tag>
              {feedback.hasActualStats && <Tag color="cyan">含实际运行统计</Tag>}
              {typeof feedback.beforeCost === 'number' && typeof feedback.afterCost === 'number' && (
                <Tag color="blue">
                  代价校准：{feedback.beforeCost.toFixed(1)} → {feedback.afterCost.toFixed(1)}
                </Tag>
              )}
              {feedback.joinFeedbackCount > 0 && <Tag>Join 反馈：{feedback.joinFeedbackCount}</Tag>}
            </Space>
            {feedback.summary && <Alert type="info" showIcon message={feedback.summary} />}
            {(feedback.findings || []).map((f, idx) => (
              <div
                key={idx}
                style={{
                  padding: '6px 10px',
                  borderRadius: 6,
                  background: c.bgCanvas,
                  border: `1px solid ${c.borderSubtle}`,
                  display: 'flex',
                  alignItems: 'center',
                  justifyContent: 'space-between',
                  gap: 8
                }}
              >
                <Space direction="vertical" size={2} style={{ minWidth: 0, flex: 1 }}>
                  <Space size={6} wrap>
                    <Tag color={f.severity === 'error' || f.severity === 'high' ? 'red' : 'orange'}>
                      {f.severity || 'hint'}
                    </Tag>
                    <Typography.Text strong style={{ fontSize: 12 }}>
                      {f.title || f.ruleId || f.node || '偏差提示'}
                    </Typography.Text>
                    {typeof f.estimatedRows === 'number' && typeof f.actualRows === 'number' && (
                      <Tag className="qs-mono">
                        est={f.estimatedRows} / act={f.actualRows}
                      </Tag>
                    )}
                  </Space>
                  <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                    {f.message || f.recommendation || JSON.stringify(f)}
                  </Typography.Text>
                </Space>
                {f.suggestedSql && (
                  <Button
                    size="small"
                    type="link"
                    onClick={() => {
                      if (onApplySql) {
                        onApplySql(String(f.suggestedSql));
                      } else {
                        void navigator.clipboard?.writeText(String(f.suggestedSql));
                        message.success('已复制建议 SQL');
                      }
                    }}
                  >
                    {onApplySql ? '插入 SQL' : '复制 SQL'}
                  </Button>
                )}
              </div>
            ))}
          </Space>
        )}
      </Card>

      {viewMode === 'tree' && (
        <div style={{ display: 'grid', gridTemplateColumns: activeNode ? 'minmax(0, 1.8fr) minmax(260px, 1fr)' : '1fr', gap: 10 }}>
          <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
            {result.planTree && result.planTree.length > 0 ? (
              result.planTree.map((root) => renderPlanNode(root, 0))
            ) : (
              <Alert type="info" showIcon message="当前数据库返回的执行计划未包含可解析层级节点，可切换「原始文本」查看完整内容。" />
            )}
          </div>
          {activeNode && (
            <Card
              size="small"
              title="算子详情"
              style={{ alignSelf: 'start', background: c.bgCanvas }}
            >
              <Descriptions size="small" column={1} bordered>
                <Descriptions.Item label="算子">
                  <span className="qs-mono">{activeNode.operation}</span>
                </Descriptions.Item>
                <Descriptions.Item label="目标对象">
                  <span className="qs-mono">{activeNode.object || '-'}</span>
                </Descriptions.Item>
                <Descriptions.Item label="代价 Cost">
                  <span className="qs-mono">{activeNode.cost || '-'}</span>
                </Descriptions.Item>
                <Descriptions.Item label="代价占比">
                  {activeNode.costPercent !== undefined ? `${activeNode.costPercent}%` : '-'}
                </Descriptions.Item>
                <Descriptions.Item label="预估行数">{activeNode.rows ?? '-'}</Descriptions.Item>
                <Descriptions.Item label="行宽 Width">{activeNode.width ?? '-'}</Descriptions.Item>
                <Descriptions.Item label="实际耗时">
                  {activeNode.actualTimeMs !== undefined ? `${activeNode.actualTimeMs} ms` : '-'}
                </Descriptions.Item>
                <Descriptions.Item label="风险判定">
                  <Space size={4} wrap>
                    <Tag color={activeNode.riskLevel === 'high' ? 'error' : activeNode.riskLevel === 'medium' ? 'warning' : 'success'}>
                      {(activeNode.riskLevel || 'low').toUpperCase()}
                    </Tag>
                    {(activeNode.riskTags || []).map((tg) => (
                      <Tag key={tg}>{tg}</Tag>
                    ))}
                  </Space>
                </Descriptions.Item>
              </Descriptions>
              {activeNode.detail && (
                <pre
                  className="qs-mono"
                  style={{
                    marginTop: 8,
                    padding: 8,
                    borderRadius: 4,
                    background: c.bgSurface,
                    border: `1px solid ${c.borderSubtle}`,
                    fontSize: 11.5,
                    whiteSpace: 'pre-wrap',
                    marginBottom: 0
                  }}
                >
                  {activeNode.detail}
                </pre>
              )}
            </Card>
          )}
        </div>
      )}

      {viewMode === 'table' && (
        flatRows.length > 0 ? (
          <Table
            size="small"
            pagination={false}
            rowKey="id"
            dataSource={flatRows}
            columns={[
              {
                title: '算子 (Operation)',
                dataIndex: 'operation',
                render: (op: string, row) => (
                  <Space size={4} style={{ paddingLeft: row.depth * 16 }}>
                    {row.depth > 0 && <span className="qs-mono">↳</span>}
                    <span className="qs-mono">{op}</span>
                    {row.riskLevel === 'high' && <Tag color="error">高开销</Tag>}
                  </Space>
                )
              },
              { title: '对象', dataIndex: 'object', render: (v?: string) => <span className="qs-mono">{v || '-'}</span> },
              { title: '代价', dataIndex: 'cost' },
              { title: '占比', dataIndex: 'costPercent', render: (v?: number) => (v !== undefined ? `${v}%` : '-') },
              { title: '预估行数', dataIndex: 'rows' },
              { title: '耗时 (ms)', dataIndex: 'actualTimeMs' }
            ]}
          />
        ) : (
          <Empty description="当前执行计划暂无结构化表格数据" />
        )
      )}

      {viewMode === 'raw' && (
        <div style={{ height: 240, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
          <CodeMirrorEditor value={result.rawPlan} language="text" readOnly />
        </div>
      )}
    </div>
  );
};
