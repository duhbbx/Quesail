import React, { useEffect, useState } from 'react';
import { Alert, Button, Empty, Input, Space, Spin, Table, Tag, Typography } from 'antd';
import { ApartmentOutlined, SearchOutlined } from '@ant-design/icons';
import { enterpriseApi, type ColumnLineageResponse } from '../../api/enterpriseSuiteClient';
import { webSyncApi } from '../../api/webSyncClient';
import type { ColumnImpactResponse } from '../../types/webSyncTypes';
import { showErrorModal } from '../ErrorDialog';

interface ColumnLineageTabProps {
  assetId: string;
  tableName: string;
  schema?: string;
  database?: string;
  initialColumn?: string;
}

const KIND_LABELS: Record<string, { label: string; color: string }> = {
  table_col: { label: '源表/字段', color: 'cyan' },
  saved_query: { label: '查询库 SQL', color: 'blue' },
  bi_report: { label: 'BI 报表', color: 'purple' },
  schedule: { label: '定时任务', color: 'orange' },
  notebook: { label: 'SQL 笔记本', color: 'geekblue' },
  pipeline: { label: '发布流水线', color: 'magenta' }
};

export const ColumnLineageTab: React.FC<ColumnLineageTabProps> = ({
  assetId,
  tableName,
  schema,
  database,
  initialColumn
}) => {
  const [columnName, setColumnName] = useState(initialColumn || '');
  const [loading, setLoading] = useState(false);
  const [resp, setResp] = useState<ColumnLineageResponse | null>(null);
  const [repoPath, setRepoPath] = useState('');
  const [impactLoading, setImpactLoading] = useState(false);
  const [impact, setImpact] = useState<ColumnImpactResponse | null>(null);

  const runImpact = async () => {
    const col = (columnName || initialColumn || '').trim();
    if (!assetId || !tableName || !col) return;
    setImpactLoading(true);
    try {
      const res = await webSyncApi.columnImpact(assetId, {
        database,
        schema: schema || '',
        table: tableName,
        column: col,
        repoPath: repoPath.trim() || undefined
      });
      setImpact(res);
    } catch (err) {
      showErrorModal({ key: 'col-impact-err', title: '跨仓列影响分析失败', error: err });
    } finally {
      setImpactLoading(false);
    }
  };

  const run = async (col?: string) => {
    if (!assetId || !tableName) return;
    setLoading(true);
    try {
      const data = await enterpriseApi.columnLineage(assetId, {
        tableName,
        columnName: (col ?? columnName).trim() || undefined,
        schema,
        database
      });
      setResp(data);
    } catch (err) {
      showErrorModal({ key: 'col-lineage-err', title: '分析列级血缘失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    void run(initialColumn || '');
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [assetId, tableName, schema, database, initialColumn]);

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Space.Compact style={{ width: '100%' }}>
        <Input
          placeholder="可选：输入列名以追踪精确列级爆炸半径"
          value={columnName}
          onChange={(e) => setColumnName(e.target.value)}
          onPressEnter={() => void run()}
        />
        <Button type="primary" icon={<SearchOutlined />} loading={loading} onClick={() => void run()}>
          分析血缘
        </Button>
      </Space.Compact>

      <Spin spinning={loading}>
        {!resp ? (
          <Empty description="点击「分析血缘」计算变更爆炸半径" />
        ) : (
          <Space direction="vertical" size={10} style={{ width: '100%' }}>
            <Alert
              type={resp.blastRadius.totalImpacted > 0 ? 'warning' : 'success'}
              showIcon
              icon={<ApartmentOutlined />}
              message={`变更爆炸半径：共影响 ${resp.blastRadius.totalImpacted} 个下游对象`}
              description={
                <Space wrap size={6} style={{ marginTop: 4 }}>
                  {Object.entries(resp.blastRadius.byKind || {}).map(([k, cnt]) => {
                    const meta = KIND_LABELS[k] || { label: k, color: 'default' };
                    return (
                      <Tag key={k} color={meta.color}>
                        {meta.label}: {cnt}
                      </Tag>
                    );
                  })}
                </Space>
              }
            />
            <Table
              size="small"
              rowKey={(r, i) => `${r.source}-${r.target}-${r.relation}-${i}`}
              pagination={{ pageSize: 8, hideOnSinglePage: true }}
              dataSource={resp.edges}
              columns={[
                {
                  title: '上游源',
                  render: () => <Tag color="cyan" className="qs-mono">{tableName}{columnName ? `.${columnName}` : ''}</Tag>
                },
                {
                  title: '依赖关系',
                  dataIndex: 'relation',
                  width: 110,
                  render: (rel: string) => <Tag color="blue">{rel}</Tag>
                },
                {
                  title: '受影响下游',
                  dataIndex: 'target',
                  render: (tid: string) => {
                    const node = resp.nodes.find((n) => n.id === tid);
                    const meta = KIND_LABELS[node?.kind || ''] || { label: node?.kind || '-', color: 'default' };
                    return (
                      <Space direction="vertical" size={0}>
                        <Space size={6}>
                          <Tag color={meta.color} style={{ margin: 0 }}>{meta.label}</Tag>
                          <Typography.Text strong style={{ fontSize: 12 }}>{node?.label || tid}</Typography.Text>
                        </Space>
                        {node?.detail && <Typography.Text type="secondary" style={{ fontSize: 11 }}>{node.detail}</Typography.Text>}
                      </Space>
                    );
                  }
                }
              ]}
            />
          </Space>
        )}
      </Spin>

      <div style={{ borderTop: '1px solid var(--qs-borderSubtle)', paddingTop: 12 }}>
        <Space direction="vertical" size={8} style={{ width: '100%' }}>
          <Typography.Text strong style={{ fontSize: 12.5 }}>DB + Git 跨仓列影响分析</Typography.Text>
          <Space.Compact style={{ width: '100%' }}>
            <Input
              placeholder="可选：服务端 Git 仓库路径（留空仅分析数据库元数据）"
              value={repoPath}
              onChange={(e) => setRepoPath(e.target.value)}
            />
            <Button loading={impactLoading} disabled={!(columnName || initialColumn || '').trim()} onClick={() => void runImpact()}>
              影响分析
            </Button>
          </Space.Compact>
          {impact && (
            <>
              <Alert
                type={impact.directCount > 0 ? 'warning' : 'success'}
                showIcon
                message={`直接引用 ${impact.directCount} 处${impact.indirectCount ? ` · 间接 ${impact.indirectCount} 处` : ''}`}
                description={impact.summary}
              />
              {(impact.items?.length || 0) > 0 && (
                <Table
                  size="small"
                  rowKey={(r, i) => `${r.source}-${r.location}-${i}`}
                  pagination={{ pageSize: 6, hideOnSinglePage: true }}
                  dataSource={impact.items}
                  columns={[
                    { title: '来源', dataIndex: 'source', width: 90, render: (v: string) => <Tag>{v}</Tag> },
                    { title: '类型', dataIndex: 'kind', width: 100 },
                    { title: '位置', dataIndex: 'location', ellipsis: true, render: (v: string) => <span className="qs-mono">{v}</span> },
                    { title: '摘录', dataIndex: 'excerpt', ellipsis: true }
                  ]}
                />
              )}
            </>
          )}
        </Space>
      </div>
    </Space>
  );
};
