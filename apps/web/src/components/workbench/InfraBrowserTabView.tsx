import React, { useCallback, useEffect, useMemo, useState } from 'react';
import { Alert, Button, Card, Empty, Input, Select, Space, Statistic, Table, Tabs } from 'antd';
import { PlayCircleOutlined, ReloadOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, InfraInspectResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { showErrorModal } from '../ErrorDialog';

interface InfraBrowserTabViewProps {
  initialAssetId?: string;
  assets: AssetItem[];
}

export const InfraBrowserTabView: React.FC<InfraBrowserTabViewProps> = ({ initialAssetId, assets }) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const infraAssets = useMemo(
    () =>
      assets.filter((a) => {
        const d = a.driverKey.toLowerCase();
        return (
          d.includes('elastic') ||
          d.includes('opensearch') ||
          d.includes('nacos') ||
          d.includes('consul') ||
          d.includes('influx') ||
          d.includes('mqtt')
        );
      }),
    [assets]
  );
  const candidateAssets = infraAssets.length > 0 ? infraAssets : assets;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(initialAssetId || candidateAssets[0]?.id || '');
  useEffect(() => {
    if (initialAssetId) setSelectedAssetId(initialAssetId);
  }, [initialAssetId]);

  const targetAsset = useMemo(
    () => candidateAssets.find((a) => a.id === selectedAssetId) || candidateAssets[0] || null,
    [candidateAssets, selectedAssetId]
  );

  const [loading, setLoading] = useState(false);
  const [data, setData] = useState<InfraInspectResponse | null>(null);
  const [esIndex, setEsIndex] = useState('_all');
  const [esQuery, setEsQuery] = useState('{\n  "query": { "match_all": {} },\n  "size": 20\n}');
  const [detailText, setDetailText] = useState('');

  const loadOverview = useCallback(async () => {
    if (!targetAsset) return;
    setLoading(true);
    setDetailText('');
    try {
      const res = await api.infraInspect(targetAsset.id, { action: 'overview' });
      setData(res);
    } catch (err) {
      showErrorModal({
        key: `infra-overview:${targetAsset.id}`,
        title: `${targetAsset.assetName} 读取基础设施组件失败`,
        error: err,
        asset: targetAsset
      });
      setData(null);
    } finally {
      setLoading(false);
    }
  }, [targetAsset]);

  useEffect(() => {
    void loadOverview();
  }, [loadOverview]);

  const runEsSearch = async () => {
    if (!targetAsset) return;
    setLoading(true);
    try {
      const res = await api.infraInspect(targetAsset.id, { action: 'search', index: esIndex, query: esQuery });
      setDetailText(res.raw || '');
    } catch (err) {
      showErrorModal({
        key: `infra-es-search:${targetAsset.id}`,
        title: `${targetAsset.assetName} ES 查询执行失败`,
        error: err,
        asset: targetAsset
      });
    } finally {
      setLoading(false);
    }
  };

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无 Elasticsearch / Nacos / Consul 等基础设施连接" />
      </div>
    );
  }

  const drv = (data?.kind || targetAsset.driverKey).toLowerCase();
  const isES = drv.includes('elastic') || drv.includes('opensearch');
  const isNacos = drv.includes('nacos');
  const isConsul = drv.includes('consul');

  const itemsArr = Array.isArray(data?.items) ? (data.items as Array<Record<string, unknown>>) : [];

  return (
    <ProdWatermarkGuard asset={targetAsset}>
      <div className="qs-flat-pane">
        <div
          style={{
            padding: '6px 10px',
            background: c.bgPanelHeader,
            borderBottom: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            justifyContent: 'space-between',
            alignItems: 'center',
            flexWrap: 'wrap',
            gap: 8,
            flexShrink: 0
          }}
        >
          <Space wrap size={8}>
            <Select
              size="small"
              style={{ width: 250 }}
              value={targetAsset.id}
              onChange={setSelectedAssetId}
              options={candidateAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.driverKey})`
              }))}
            />
            <EnvBadge env={targetAsset.envTier} />
            <Button size="small" icon={<ReloadOutlined spin={loading} />} onClick={() => void loadOverview()}>
              刷新概览
            </Button>
          </Space>
        </div>

        <div style={{ flex: 1, minHeight: 0, overflow: 'auto', padding: 10, display: 'flex', flexDirection: 'column', gap: 10 }}>
          {data?.message && <Alert type="info" showIcon message={data.message} />}

          {data?.summary && (
            <Space wrap size={12}>
              {Object.entries(data.summary).map(([k, v]) => (
                <Card key={k} size="small">
                  <Statistic title={k} value={String(v)} valueStyle={{ fontSize: 15 }} />
                </Card>
              ))}
            </Space>
          )}

          {isES && (
            <Tabs
              className="qs-workbench-tabs qs-workbench-tabs--inner qs-workbench-tabs--scroll"
              size="small"
              style={{ flex: 1, minHeight: 0 }}
              items={[
                {
                  key: 'indices',
                  label: `索引目录 (${itemsArr.length})`,
                  children: (
                    <Table
                      size="small"
                      rowKey={(r, i) => String(r.index || i)}
                      pagination={{ pageSize: 20, size: 'small' }}
                      dataSource={itemsArr}
                      columns={
                        itemsArr[0]
                          ? Object.keys(itemsArr[0]).slice(0, 7).map((col) => ({
                              title: col,
                              dataIndex: col,
                              render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                            }))
                          : []
                      }
                    />
                  )
                },
                {
                  key: 'dsl',
                  label: 'DSL 检索 (_search)',
                  children: (
                    <Space direction="vertical" style={{ width: '100%' }} size={8}>
                      <Space>
                        <Input
                          size="small"
                          addonBefore="索引"
                          value={esIndex}
                          onChange={(e) => setEsIndex(e.target.value)}
                          style={{ width: 220 }}
                        />
                        <Button size="small" type="primary" icon={<PlayCircleOutlined />} onClick={() => void runEsSearch()}>
                          执行检索
                        </Button>
                      </Space>
                      <div style={{ height: 150, display: 'flex', flexDirection: 'column' }}>
                        <CodeMirrorEditor value={esQuery} onChange={setEsQuery} language="json" />
                      </div>
                      <div style={{ height: 220, display: 'flex', flexDirection: 'column' }}>
                        <CodeMirrorEditor value={detailText || '// 检索 JSON 响应将在此展示'} language="json" readOnly />
                      </div>
                    </Space>
                  )
                }
              ]}
            />
          )}

          {isNacos && (
            <Space direction="vertical" style={{ width: '100%' }} size={10}>
              <Table
                size="small"
                rowKey={(r, i) => String(r.id || r.dataId || i)}
                dataSource={itemsArr}
                pagination={{ pageSize: 15, size: 'small' }}
                columns={[
                  { title: 'Data ID', dataIndex: 'dataId', render: (v: string) => <span className="qs-mono">{v}</span> },
                  { title: 'Group', dataIndex: 'group' },
                  { title: '类型', dataIndex: 'type' },
                  {
                    title: '查看',
                    width: 90,
                    render: (_, row) => (
                      <Button
                        size="small"
                        onClick={async () => {
                          const res = await api.infraInspect(targetAsset.id, {
                            action: 'get',
                            dataId: String(row.dataId || ''),
                            group: String(row.group || 'DEFAULT_GROUP')
                          });
                          setDetailText(res.raw || '');
                        }}
                      >
                        读取
                      </Button>
                    )
                  }
                ]}
              />
              {detailText && (
                <div style={{ height: 240, display: 'flex', flexDirection: 'column' }}>
                  <CodeMirrorEditor value={detailText} language="yaml" readOnly />
                </div>
              )}
            </Space>
          )}

          {isConsul && (
            <Space direction="vertical" style={{ width: '100%' }} size={10}>
              <Table
                size="small"
                rowKey={(k) => String(k)}
                dataSource={Array.isArray(data?.items) ? (data.items as string[]) : []}
                pagination={{ pageSize: 15, size: 'small' }}
                columns={[
                  { title: 'Consul KV Key', render: (_, val) => <span className="qs-mono">{String(val)}</span> },
                  {
                    title: '操作',
                    width: 90,
                    render: (_, val) => (
                      <Button
                        size="small"
                        onClick={async () => {
                          const res = await api.infraInspect(targetAsset.id, { action: 'get', key: String(val) });
                          setDetailText(res.raw || '');
                        }}
                      >
                        查看
                      </Button>
                    )
                  }
                ]}
              />
              {detailText && (
                <div style={{ height: 240, display: 'flex', flexDirection: 'column' }}>
                  <CodeMirrorEditor value={detailText} language="text" readOnly />
                </div>
              )}
            </Space>
          )}
        </div>
      </div>
    </ProdWatermarkGuard>
  );
};
