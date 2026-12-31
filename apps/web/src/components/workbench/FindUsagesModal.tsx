import React, { useEffect, useMemo, useState } from 'react';
import { Alert, Button, Empty, Input, Modal, Space, Spin, Table, Tabs, Tag, Typography } from 'antd';
import { CodeOutlined, SearchOutlined } from '@ant-design/icons';
import { sqlKernelApi, type FindUsagesResponse, type ObjectUsageItem } from '../../api/sqlKernelClient';
import { showErrorModal } from '../ErrorDialog';
import { ColumnLineageTab } from './ColumnLineageTab';
import { SemanticGraphTab } from './SemanticGraphTab';

interface FindUsagesModalProps {
  open: boolean;
  onClose: () => void;
  assetId: string;
  objectName: string;
  schema?: string;
  database?: string;
  columnName?: string;
  onOpenSqlSnippet?: (sql: string, title: string) => void;
}

const SOURCE_META: Record<ObjectUsageItem['source'], { label: string; color: string }> = {
  saved_query: { label: '团队查询库', color: 'blue' },
  bi_report: { label: 'BI 看板', color: 'purple' },
  schedule: { label: '定时任务', color: 'orange' },
  pipeline: { label: '发布流水线', color: 'cyan' },
  catalog_object: { label: '数据库对象', color: 'green' }
};

export const FindUsagesModal: React.FC<FindUsagesModalProps> = ({
  open,
  onClose,
  assetId,
  objectName,
  schema,
  database,
  columnName,
  onOpenSqlSnippet
}) => {
  const [loading, setLoading] = useState(false);
  const [colFilter, setColFilter] = useState(columnName || '');
  const [resp, setResp] = useState<FindUsagesResponse | null>(null);

  const runSearch = async (col?: string) => {
    if (!assetId || !objectName) return;
    setLoading(true);
    try {
      const data = await sqlKernelApi.findUsages(assetId, {
        objectName,
        schema,
        database,
        columnName: (col ?? colFilter).trim() || undefined
      });
      setResp(data);
    } catch (err) {
      showErrorModal({ key: 'find-usages-err', title: '查找全部引用失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  useEffect(() => {
    if (open) {
      setColFilter(columnName || '');
      void runSearch(columnName || '');
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [open, assetId, objectName, schema, database, columnName]);

  const countsBySource = useMemo(() => {
    const out: Record<string, number> = {};
    for (const u of resp?.usages || []) {
      out[u.source] = (out[u.source] || 0) + 1;
    }
    return out;
  }, [resp]);

  return (
    <Modal
      open={open}
      onCancel={onClose}
      width={780}
      title={
        <Space size={8}>
          <SearchOutlined />
          <span>查找全部引用与影响面</span>
          <Tag color="blue" className="qs-mono">
            {schema ? `${schema}.${objectName}` : objectName}
          </Tag>
        </Space>
      }
      footer={
        <Button onClick={onClose}>关闭</Button>
      }
    >
      <Tabs
        size="small"
        items={[
          {
            key: 'usages',
            label: '全部引用',
            children: (
              <Space direction="vertical" size={12} style={{ width: '100%' }}>
                <Space.Compact style={{ width: '100%' }}>
                  <Input
                    placeholder="可选：进一步限定列名 (columnName)"
                    value={colFilter}
                    onChange={(e) => setColFilter(e.target.value)}
                    onPressEnter={() => void runSearch()}
                  />
                  <Button type="primary" icon={<SearchOutlined />} loading={loading} onClick={() => void runSearch()}>
                    重新扫描
                  </Button>
                </Space.Compact>

                {resp?.catalogNote && (
                  <Alert type="info" showIcon message={resp.catalogNote} />
                )}

                {resp && (
                  <Space wrap size={6}>
                    <Tag>共命中 {resp.totalCount} 处</Tag>
                    {Object.entries(SOURCE_META).map(([k, meta]) =>
                      countsBySource[k] ? (
                        <Tag key={k} color={meta.color}>
                          {meta.label}: {countsBySource[k]}
                        </Tag>
                      ) : null
                    )}
                  </Space>
                )}

                <Spin spinning={loading}>
                  {!resp || resp.usages.length === 0 ? (
                    <Empty description="暂未在查询库、BI 看板、定时任务、发布单或数据库视图中发现引用" />
                  ) : (
                    <Table<ObjectUsageItem>
                      size="small"
                      rowKey={(r) => `${r.source}-${r.id}-${r.line}`}
                      pagination={{ pageSize: 8, hideOnSinglePage: true }}
                      dataSource={resp.usages}
                      columns={[
                        {
                          title: '来源',
                          dataIndex: 'source',
                          width: 112,
                          render: (src: ObjectUsageItem['source']) => {
                            const meta = SOURCE_META[src] || { label: src, color: 'default' };
                            return <Tag color={meta.color}>{meta.label}</Tag>;
                          }
                        },
                        {
                          title: '名称',
                          dataIndex: 'title',
                          width: 180,
                          ellipsis: true
                        },
                        {
                          title: '匹配片段',
                          dataIndex: 'snippet',
                          render: (snippet: string, row) => (
                            <Typography.Text className="qs-mono" style={{ fontSize: 12 }} ellipsis={{ tooltip: snippet }}>
                              L{row.line}: {snippet}
                            </Typography.Text>
                          )
                        },
                        {
                          title: '操作',
                          width: 96,
                          render: (_, row) =>
                            onOpenSqlSnippet ? (
                              <Button
                                size="small"
                                type="link"
                                icon={<CodeOutlined />}
                                onClick={() => {
                                  onOpenSqlSnippet(row.snippet, `引用 · ${row.title}`);
                                  onClose();
                                }}
                              >
                                查看
                              </Button>
                            ) : null
                        }
                      ]}
                    />
                  )}
                </Spin>
              </Space>
            )
          },
          {
            key: 'lineage',
            label: '列级血缘与爆炸半径',
            children: (
              <ColumnLineageTab
                assetId={assetId}
                tableName={objectName}
                schema={schema}
                database={database}
                initialColumn={columnName}
              />
            )
          },
          {
            key: 'semantic-graph',
            label: '语义图谱与影响面',
            children: (
              <SemanticGraphTab
                assetId={assetId}
                objectName={objectName}
                schema={schema}
                database={database}
                initialColumn={columnName}
              />
            )
          }
        ]}
      />
    </Modal>
  );
};
