import React, { useEffect, useState } from 'react';
import { Alert, Button, Descriptions, Empty, Input, Select, Space, Spin, Table, Tag, Typography } from 'antd';
import { ApartmentOutlined, ReloadOutlined, SearchOutlined } from '@ant-design/icons';
import { generatedRpcApi } from '../../api/generatedRpcClient';
import type {
  GraphStatsResponse,
  SemanticEdgeDto,
  SemanticImpactResponse,
  SummarizeEntityResponse
} from '../../types/generated';
import { showErrorModal } from '../ErrorDialog';

interface SemanticGraphTabProps {
  assetId: string;
  objectName: string;
  objectKind?: string;
  schema?: string;
  database?: string;
  initialColumn?: string;
}

const RISK_COLORS: Record<string, string> = {
  critical: 'red',
  high: 'volcano',
  medium: 'orange',
  low: 'gold',
  none: 'default'
};

const EDGE_LABELS: Record<string, { label: string; color: string }> = {
  foreign_key: { label: '外键', color: 'geekblue' },
  view_source: { label: '视图来源', color: 'cyan' },
  routine_reference: { label: '例程引用', color: 'purple' },
  script_reference: { label: '脚本引用', color: 'blue' },
  object_reference: { label: '对象依赖', color: 'default' }
};

function formatBytes(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) return '0 B';
  if (bytes >= 1024 ** 3) return `${(bytes / 1024 ** 3).toFixed(2)} GiB`;
  if (bytes >= 1024 ** 2) return `${(bytes / 1024 ** 2).toFixed(2)} MiB`;
  if (bytes >= 1024) return `${(bytes / 1024).toFixed(1)} KiB`;
  return `${bytes} B`;
}

export const SemanticGraphTab: React.FC<SemanticGraphTabProps> = ({
  assetId,
  objectName,
  objectKind,
  schema,
  database,
  initialColumn
}) => {
  const [kind, setKind] = useState<string>(initialColumn ? 'column' : objectKind || 'table');
  const [targetName, setTargetName] = useState<string>(objectName || '');
  const [columnName, setColumnName] = useState<string>(initialColumn || '');
  const [loading, setLoading] = useState<boolean>(false);
  const [stats, setStats] = useState<GraphStatsResponse | null>(null);
  const [impact, setImpact] = useState<SemanticImpactResponse | null>(null);
  const [summary, setSummary] = useState<SummarizeEntityResponse | null>(null);

  const loadStats = async () => {
    if (!assetId) return;
    try {
      const st = await generatedRpcApi.semanticGraphStats(assetId, { profileId: assetId });
      setStats(st);
    } catch {
      // Keep stats optional if worker has not warmed the graph yet.
    }
  };

  const runAnalysis = async () => {
    const cleanName = targetName.trim();
    if (!assetId || !cleanName) return;
    setLoading(true);
    try {
      const effectiveKind = columnName.trim() ? 'column' : kind || 'table';
      const payload = {
        profileId: assetId,
        database: database || undefined,
        schema: schema || undefined,
        kind: effectiveKind,
        name: cleanName,
        column: columnName.trim() || undefined
      };
      const [st, imp, sum] = await Promise.all([
        generatedRpcApi.semanticGraphStats(assetId, { profileId: assetId }).catch(() => null),
        generatedRpcApi.semanticGraphImpact(assetId, { ...payload, maxDepth: 3, maxNodes: 128 }),
        generatedRpcApi.semanticGraphSummarize(assetId, payload)
      ]);
      if (st) setStats(st);
      setImpact(imp);
      setSummary(sum);
    } catch (err) {
      showErrorModal({ key: 'semantic-graph-err', title: '查询统一语义图谱失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    setTargetName(objectName || '');
    setColumnName(initialColumn || '');
    setKind(initialColumn ? 'column' : objectKind || 'table');
    if (assetId && objectName) {
      void runAnalysis();
    } else if (assetId) {
      void loadStats();
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [assetId, objectName, objectKind, schema, database, initialColumn]);

  const hitRate =
    stats && stats.lookupCount > 0 ? `${Math.round((stats.lookupHits * 100) / stats.lookupCount)}%` : '—';

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Space wrap style={{ width: '100%' }}>
        <Select
          value={kind}
          onChange={setKind}
          style={{ width: 112 }}
          options={[
            { value: 'table', label: '表' },
            { value: 'view', label: '视图' },
            { value: 'column', label: '字段' },
            { value: 'routine', label: '存储过程' }
          ]}
        />
        <Input
          style={{ width: 200 }}
          placeholder="对象名称"
          value={targetName}
          onChange={(e) => setTargetName(e.target.value)}
          onPressEnter={() => void runAnalysis()}
        />
        <Input
          style={{ width: 160 }}
          placeholder="可选：字段名"
          value={columnName}
          onChange={(e) => setColumnName(e.target.value)}
          onPressEnter={() => void runAnalysis()}
        />
        <Button type="primary" icon={<SearchOutlined />} loading={loading} onClick={() => void runAnalysis()}>
          分析图谱
        </Button>
        <Button icon={<ReloadOutlined />} onClick={() => void loadStats()}>
          刷新统计
        </Button>
      </Space>

      {stats && (
        <Space wrap size={6}>
          <Tag color="blue">图谱版本 r{stats.revision}</Tag>
          <Tag>表: {stats.tableCount}</Tag>
          <Tag>视图: {stats.viewCount}</Tag>
          <Tag>列: {stats.columnCount}</Tag>
          <Tag>例程: {stats.routineCount}</Tag>
          <Tag color="cyan">脚本: {stats.scriptCount}</Tag>
          <Tag color="geekblue">存储覆盖: {stats.storageCoveredNodes}</Tag>
          <Tag color="volcano">PII 覆盖: {stats.governanceCoveredNodes}</Tag>
          <Tag>命中率: {hitRate}</Tag>
        </Space>
      )}

      <Spin spinning={loading}>
        {!impact && !summary ? (
          <Empty description="输入对象名称并点击「分析图谱」查看统一语义影响面" />
        ) : (
          <Space direction="vertical" size={12} style={{ width: '100%' }}>
            {summary?.found && (
              <Descriptions size="small" bordered column={2}>
                <Descriptions.Item label="实体">
                  <Typography.Text className="qs-mono">
                    {summary.node?.name}
                    {summary.node?.column ? `.${summary.node.column}` : ''}
                  </Typography.Text>
                </Descriptions.Item>
                <Descriptions.Item label="类型">{summary.node?.kind || kind}</Descriptions.Item>
                {summary.storage && (
                  <Descriptions.Item label="存储占用">
                    {formatBytes(summary.storage.totalBytes)}
                    {summary.storage.estimatedRows >= 0 ? ` · 约 ${summary.storage.estimatedRows} 行` : ''}
                  </Descriptions.Item>
                )}
                {summary.governance && (
                  <Descriptions.Item label="PII 风险">
                    <Tag color={RISK_COLORS[summary.governance.highestRisk] || 'default'}>
                      {summary.governance.highestRisk}
                    </Tag>
                    {(summary.governance.findingKinds || []).join(', ')}
                  </Descriptions.Item>
                )}
                {summary.viewColumnOrigins && summary.viewColumnOrigins.length > 0 && (
                  <Descriptions.Item label="基表溯源" span={2}>
                    <Space wrap size={4}>
                      {summary.viewColumnOrigins.map((o) => (
                        <Tag key={o.key} color="cyan">
                          {(o.schema ? `${o.schema}.` : '') + o.name + (o.column ? `.${o.column}` : '')}
                        </Tag>
                      ))}
                    </Space>
                  </Descriptions.Item>
                )}
              </Descriptions>
            )}

            {impact && (
              <Alert
                type={impact.totalAffected > 0 ? 'warning' : 'success'}
                showIcon
                icon={<ApartmentOutlined />}
                message={`传递影响对象：${impact.totalAffected} 项${impact.truncated ? '（已达上限）' : ''}`}
                description={
                  <Space wrap size={6} style={{ marginTop: 4 }}>
                    <Tag color="geekblue">外键: {impact.foreignKeyCount}</Tag>
                    <Tag color="cyan">视图: {impact.viewCount}</Tag>
                    <Tag color="purple">例程: {impact.routineCount}</Tag>
                    <Tag color="blue">脚本: {impact.scriptCount}</Tag>
                    {(impact.affectedNames || []).slice(0, 12).map((n) => (
                      <Tag key={n}>{n}</Tag>
                    ))}
                  </Space>
                }
              />
            )}

            <Table<SemanticEdgeDto>
              size="small"
              rowKey={(row, idx) => `${row.from}-${row.to}-${row.kind}-${idx}`}
              pagination={{ pageSize: 8 }}
              locale={{ emptyText: '暂无直接依赖边' }}
              dataSource={summary?.directDependents || []}
              columns={[
                {
                  title: '关系',
                  dataIndex: 'kind',
                  width: 110,
                  render: (k: string) => {
                    const meta = EDGE_LABELS[k] || { label: k, color: 'default' };
                    return <Tag color={meta.color}>{meta.label}</Tag>;
                  }
                },
                {
                  title: '依赖方',
                  dataIndex: 'from',
                  ellipsis: true,
                  render: (v: string) => <Typography.Text className="qs-mono">{v.replace(/\u001f/g, ' / ')}</Typography.Text>
                },
                {
                  title: '说明',
                  dataIndex: 'label',
                  width: 160,
                  ellipsis: true
                }
              ]}
            />
          </Space>
        )}
      </Spin>
    </Space>
  );
};
