import React, { useCallback, useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Empty,
  Input,
  InputNumber,
  Select,
  Space,
  Statistic,
  Table,
  Tag,
  Typography
} from 'antd';
import {
  ClusterOutlined,
  EyeOutlined,
  ReloadOutlined,
  SearchOutlined
} from '@ant-design/icons';
import { api } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, NoSqlInspectResponse } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { EnvBadge } from '../EnvBadge';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { showErrorModal } from '../ErrorDialog';

interface NoSqlMqBrowserTabViewProps {
  initialAssetId?: string;
  assets: AssetItem[];
}

function isNoSqlMqDriver(driverKey?: string): boolean {
  const d = (driverKey || '').toLowerCase();
  return (
    d.includes('mongo') ||
    d.includes('kafka') ||
    d.includes('zookeeper') ||
    d === 'zk' ||
    d.includes('clickhouse') ||
    d === 'ch'
  );
}

function getKindMeta(kindOrDriver: string): {
  label: string;
  targetLabel: string;
  filterPlaceholder: string;
} {
  const k = kindOrDriver.toLowerCase();
  if (k.includes('kafka')) {
    return {
      label: 'Kafka Topic / 消费组浏览',
      targetLabel: 'Topic',
      filterPlaceholder: 'Key / Payload 关键字过滤'
    };
  }
  if (k.includes('zookeeper') || k === 'zk') {
    return {
      label: 'ZooKeeper ZNode 节点浏览',
      targetLabel: 'ZNode 路径',
      filterPlaceholder: '节点路径前缀或关键字'
    };
  }
  if (k.includes('clickhouse') || k === 'ch') {
    return {
      label: 'ClickHouse 列存表检视',
      targetLabel: '数据表',
      filterPlaceholder: 'WHERE 过滤表达式'
    };
  }
  return {
    label: 'MongoDB 集合与文档检视',
    targetLabel: 'Collection',
    filterPlaceholder: 'JSON 查询过滤 (如 {"status": "PAID"})'
  };
}

export const NoSqlMqBrowserTabView: React.FC<NoSqlMqBrowserTabViewProps> = ({
  initialAssetId,
  assets
}) => {
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const matchingAssets = useMemo(
    () => assets.filter((a) => isNoSqlMqDriver(a.driverKey)),
    [assets]
  );
  const candidateAssets = matchingAssets.length > 0 ? matchingAssets : assets;

  const [selectedAssetId, setSelectedAssetId] = useState<string>(
    initialAssetId || candidateAssets[0]?.id || ''
  );

  useEffect(() => {
    if (initialAssetId) {
      setSelectedAssetId(initialAssetId);
    }
  }, [initialAssetId]);

  const targetAsset = useMemo(
    () => candidateAssets.find((a) => a.id === selectedAssetId) || candidateAssets[0] || null,
    [candidateAssets, selectedAssetId]
  );

  const [loadingOverview, setLoadingOverview] = useState(false);
  const [loadingInspect, setLoadingInspect] = useState(false);
  const [overview, setOverview] = useState<NoSqlInspectResponse | null>(null);
  const [selectedTarget, setSelectedTarget] = useState<string>('');
  const [filterText, setFilterText] = useState<string>('');
  const [limit, setLimit] = useState<number>(20);
  const [inspectResult, setInspectResult] = useState<NoSqlInspectResponse | null>(null);

  const inspectTarget = useCallback(
    async (assetId: string, target: string, filter: string, rowLimit: number) => {
      if (!assetId || !target) return;
      setLoadingInspect(true);
      try {
        const res = await api.nosqlInspect(assetId, {
          action: 'inspect',
          target,
          filter: filter.trim() || undefined,
          limit: rowLimit
        });
        setInspectResult(res);
      } catch (err) {
        showErrorModal({ key: `nosql-inspect:${assetId}`, title: '检视 NoSQL / MQ 目标对象失败', error: err });
      } finally {
        setLoadingInspect(false);
      }
    },
    []
  );

  const loadOverview = useCallback(async () => {
    if (!targetAsset) return;
    setLoadingOverview(true);
    setInspectResult(null);
    try {
      const res = await api.nosqlInspect(targetAsset.id, { action: 'overview' });
      setOverview(res);
      const firstRow = res.items?.[0];
      const firstTarget = String(firstRow?.name || firstRow?.path || firstRow?.topic || '');
      setSelectedTarget(firstTarget);
      if (firstTarget) {
        await inspectTarget(targetAsset.id, firstTarget, '', limit);
      }
    } catch (err) {
      showErrorModal({
        key: `nosql-overview:${targetAsset.id}`,
        title: `${targetAsset.assetName} 连接 NoSQL / MQ 资产失败`,
        error: err,
        asset: targetAsset
      });
      setOverview(null);
    } finally {
      setLoadingOverview(false);
    }
  }, [targetAsset, inspectTarget, limit]);

  useEffect(() => {
    void loadOverview();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [targetAsset?.id]);

  const payloadText = useMemo(() => {
    if (!inspectResult) return '';
    if (inspectResult.raw) return inspectResult.raw;
    if (inspectResult.documents) return JSON.stringify(inspectResult.documents, null, 2);
    if (inspectResult.items) return JSON.stringify(inspectResult.items, null, 2);
    return JSON.stringify(inspectResult, null, 2);
  }, [inspectResult]);

  if (!targetAsset) {
    return (
      <div className="qs-flat-pane" style={{ alignItems: 'center', justifyContent: 'center' }}>
        <Empty description="暂无 MongoDB / Kafka / ZooKeeper / ClickHouse 连接资产" />
      </div>
    );
  }

  const modeMeta = getKindMeta(overview?.kind || targetAsset.driverKey);
  const itemsList = Array.isArray(overview?.items) ? overview.items : [];
  const itemColumns = itemsList[0] ? Object.keys(itemsList[0]).slice(0, 4) : [];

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
            <ClusterOutlined style={{ color: c.accent }} />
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
            <Tag color="blue" style={{ margin: 0 }}>
              {(overview?.kind || targetAsset.driverKey).toUpperCase()}
            </Tag>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              {modeMeta.label}
            </Typography.Text>
          </Space>

          <Button
            size="small"
            icon={<ReloadOutlined spin={loadingOverview} />}
            onClick={() => void loadOverview()}
          >
            刷新概览
          </Button>
        </div>

        <div
          style={{
            flex: 1,
            minHeight: 0,
            overflow: 'auto',
            padding: 10,
            display: 'flex',
            flexDirection: 'column',
            gap: 10
          }}
        >
          {overview?.message && <Alert type="info" showIcon message={overview.message} />}

          {overview?.summary && (
            <Space wrap size={12}>
              {Object.entries(overview.summary).map(([k, v]) => (
                <Card key={k} size="small">
                  <Statistic title={k} value={String(v)} valueStyle={{ fontSize: 15 }} />
                </Card>
              ))}
            </Space>
          )}

          <div
            style={{
              display: 'grid',
              gridTemplateColumns: 'minmax(280px, 1fr) minmax(380px, 1.4fr)',
              gap: 10,
              flex: 1,
              minHeight: 340
            }}
          >
            <Card
              size="small"
              title={`${modeMeta.targetLabel} 列表 (${itemsList.length})`}
              style={{ display: 'flex', flexDirection: 'column', overflow: 'hidden' }}
              styles={{ body: { padding: 8, overflow: 'auto', flex: 1 } }}
            >
              <Table
                size="small"
                loading={loadingOverview}
                rowKey={(r, i) => String(r.name || r.path || r.topic || i)}
                pagination={{ pageSize: 15, size: 'small' }}
                dataSource={itemsList}
                onRow={(rec) => {
                  const targetName = String(rec.name || rec.path || rec.topic || '');
                  return {
                    style: {
                      cursor: 'pointer',
                      background: targetName === selectedTarget ? c.bgSelected : undefined
                    },
                    onClick: () => {
                      setSelectedTarget(targetName);
                      void inspectTarget(targetAsset.id, targetName, filterText, limit);
                    }
                  };
                }}
                columns={[
                  ...itemColumns.map((col) => ({
                    title: col,
                    dataIndex: col,
                    ellipsis: true,
                    render: (v: unknown) => <span className="qs-mono">{String(v ?? '')}</span>
                  })),
                  {
                    title: '操作',
                    width: 72,
                    render: (_: unknown, rec: Record<string, unknown>) => {
                      const targetName = String(rec.name || rec.path || rec.topic || '');
                      return (
                        <Button
                          size="small"
                          type="link"
                          icon={<EyeOutlined />}
                          style={{ padding: 0 }}
                          onClick={(e) => {
                            e.stopPropagation();
                            setSelectedTarget(targetName);
                            void inspectTarget(targetAsset.id, targetName, filterText, limit);
                          }}
                        >
                          查看
                        </Button>
                      );
                    }
                  }
                ]}
              />
            </Card>

            <Card
              size="small"
              title={selectedTarget ? `Payload 检视 · ${selectedTarget}` : 'Payload 检视'}
              style={{ display: 'flex', flexDirection: 'column', overflow: 'hidden' }}
              styles={{ body: { padding: 8, display: 'flex', flexDirection: 'column', gap: 8, flex: 1, minHeight: 0 } }}
            >
              <Space wrap size={6}>
                <Input
                  size="small"
                  addonBefore={modeMeta.targetLabel}
                  value={selectedTarget}
                  onChange={(e) => setSelectedTarget(e.target.value)}
                  style={{ width: 210 }}
                />
                <Input
                  size="small"
                  prefix={<SearchOutlined />}
                  placeholder={modeMeta.filterPlaceholder}
                  value={filterText}
                  onChange={(e) => setFilterText(e.target.value)}
                  onPressEnter={() => void inspectTarget(targetAsset.id, selectedTarget, filterText, limit)}
                  style={{ width: 220 }}
                />
                <InputNumber
                  size="small"
                  min={1}
                  max={200}
                  value={limit}
                  onChange={(v) => setLimit(Number(v) || 20)}
                  style={{ width: 78 }}
                />
                <Button
                  size="small"
                  type="primary"
                  loading={loadingInspect}
                  disabled={!selectedTarget}
                  onClick={() => void inspectTarget(targetAsset.id, selectedTarget, filterText, limit)}
                >
                  检视采样
                </Button>
              </Space>

              <div style={{ flex: 1, minHeight: 260, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                <CodeMirrorEditor
                  value={payloadText || '// 从左侧选择集合、Topic 或 ZNode 检视采样数据'}
                  language="json"
                  readOnly
                />
              </div>
            </Card>
          </div>
        </div>
      </div>
    </ProdWatermarkGuard>
  );
};
