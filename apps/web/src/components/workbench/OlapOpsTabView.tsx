import React, { useMemo, useState } from 'react';
import { Alert, Button, Card, Empty, Space, Table, Tabs, Tag } from 'antd';
import { ReloadOutlined } from '@ant-design/icons';
import { aiBiLakeApi, type OlapOverviewResponse } from '../../api/aiBiLakeClient';
import type { AssetItem } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';

interface OlapOpsTabViewProps {
  dbAssets: AssetItem[];
  defaultAssetId?: string;
}

export const OlapOpsTabView: React.FC<OlapOpsTabViewProps> = ({ dbAssets, defaultAssetId }) => {
  const olapAssets = useMemo(
    () => dbAssets.filter((a) => /clickhouse|doris|starrocks/i.test(a.driverKey || '')),
    [dbAssets]
  );
  const candidates = olapAssets.length > 0 ? olapAssets : dbAssets;
  const [assetId, setAssetId] = useState(defaultAssetId || candidates[0]?.id || '');
  const [loading, setLoading] = useState(false);
  const [data, setData] = useState<OlapOverviewResponse | null>(null);

  const load = async () => {
    if (!assetId) return;
    setLoading(true);
    try {
      const res = await aiBiLakeApi.olapOverview(assetId);
      setData(res);
    } catch (err) {
      showErrorModal({ key: 'olap-ops-err', title: '加载 OLAP 运维指标失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  const renderSection = (key: string) => {
    const sec = data?.sections?.[key];
    const note = data?.notes?.[key];
    if (!sec) return <Empty description="点击「刷新 OLAP 指标」加载实时状态" />;
    const rows = (sec.rows || []).map((r, i) => {
      const obj: Record<string, unknown> = { __k: i };
      sec.columns.forEach((c, idx) => {
        obj[c] = r[idx];
      });
      return obj;
    });
    return (
      <Space direction="vertical" size={8} style={{ width: '100%' }}>
        {note && <Alert type="warning" showIcon message={note} />}
        <Table
          size="small"
          rowKey="__k"
          scroll={{ x: 'max-content' }}
          pagination={{ pageSize: 10, hideOnSinglePage: true }}
          dataSource={rows}
          columns={sec.columns.map((c) => ({ title: c, dataIndex: c, ellipsis: true }))}
        />
      </Space>
    );
  };

  return (
    <div style={{ height: '100%', display: 'flex', flexDirection: 'column', gap: 10, padding: 12, overflow: 'auto' }}>
      <Card
        size="small"
        title={
          <Space size={8}>
            <span>OLAP 专属运维面板（ClickHouse / Doris / StarRocks）</span>
            {data && <Tag color="blue">{data.engine}</Tag>}
          </Space>
        }
        extra={
          <Space size={8}>
            <AssetSelect assets={candidates} size="small" style={{ width: 240 }} value={assetId} onChange={setAssetId} />
            <Button size="small" type="primary" icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>
              刷新 OLAP 指标
            </Button>
          </Space>
        }
      >
        <Tabs
          size="small"
          items={[
            { key: 'partitions', label: '分区与副本', children: renderSection('partitions') },
            { key: 'merges', label: 'Merge / 节点队列', children: renderSection('merges') },
            { key: 'materializedViews', label: '物化视图', children: renderSection('materializedViews') },
            { key: 'loadJobs', label: '导入作业', children: renderSection('loadJobs') }
          ]}
        />
      </Card>
    </div>
  );
};
