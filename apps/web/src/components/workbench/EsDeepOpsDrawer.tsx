import React, { useMemo, useState } from 'react';
import { Alert, Button, Card, Drawer, Empty, Progress, Space, Table, Tag, Typography, message } from 'antd';
import { ThunderboltOutlined } from '@ant-design/icons';
import { api } from '../../api/client';
import type { AssetItem } from '../../types/api';
import { showErrorModal } from '../ErrorDialog';
import { EsMappingSettingsModal } from './EsMappingSettingsModal';

export interface EsDeepField {
  path: string;
  type: string;
  analyzer?: string;
}

interface EsDeepOpsDrawerProps {
  open: boolean;
  onClose: () => void;
  asset: AssetItem | null;
  indexName: string;
  fields: EsDeepField[];
  currentDsl: string;
  onInsertDsl: (snippet: string) => void;
}

interface ShardRow {
  index: string;
  shard: string;
  prirep: string;
  state: string;
  docs: string;
  store: string;
  node: string;
}

interface ProfileTiming {
  key: string;
  shardId: string;
  queryType: string;
  description: string;
  timeMs: number;
  percent: number;
}

function buildFieldSnippet(field: EsDeepField, kind: 'term' | 'match' | 'range' | 'aggs'): string {
  if (kind === 'range') {
    return JSON.stringify(
      { query: { range: { [field.path]: { gte: 'now-1d', lte: 'now' } } }, size: 20 },
      null,
      2
    );
  }
  if (kind === 'aggs') {
    return JSON.stringify(
      {
        size: 0,
        aggs: {
          [`by_${field.path.replace(/\./g, '_')}`]: {
            terms: { field: field.path, size: 10 }
          }
        }
      },
      null,
      2
    );
  }
  if (kind === 'match') {
    return JSON.stringify({ query: { match: { [field.path]: 'keyword' } }, size: 20 }, null, 2);
  }
  return JSON.stringify({ query: { term: { [field.path]: 'value' } }, size: 20 }, null, 2);
}

function extractProfileTimings(rawText: string): ProfileTiming[] {
  try {
    const parsed = JSON.parse(rawText) as {
      profile?: { shards?: Array<{ id?: string; searches?: Array<{ query?: Array<{ type?: string; description?: string; time_in_nanos?: number }> }> }> };
    };
    const shards = parsed.profile?.shards || [];
    const list: Array<{ shardId: string; queryType: string; description: string; timeMs: number }> = [];
    for (const sh of shards) {
      for (const s of sh.searches || []) {
        for (const q of s.query || []) {
          list.push({
            shardId: sh.id || '-',
            queryType: q.type || 'Query',
            description: q.description || '',
            timeMs: Number(((q.time_in_nanos || 0) / 1e6).toFixed(3))
          });
        }
      }
    }
    const maxMs = Math.max(...list.map((x) => x.timeMs), 0.001);
    return list.slice(0, 40).map((x, idx) => ({
      ...x,
      key: `${idx}-${x.shardId}`,
      percent: Math.min(100, Math.round((x.timeMs / maxMs) * 100))
    }));
  } catch {
    return [];
  }
}

export const EsDeepOpsDrawer: React.FC<EsDeepOpsDrawerProps> = ({
  open,
  onClose,
  asset,
  indexName,
  fields,
  currentDsl,
  onInsertDsl
}) => {
  const [loadingShards, setLoadingShards] = useState(false);
  const [shards, setShards] = useState<ShardRow[]>([]);
  const [loadingProfile, setLoadingProfile] = useState(false);
  const [timings, setTimings] = useState<ProfileTiming[]>([]);
  const [mappingModalOpen, setMappingModalOpen] = useState(false);
  const [mappingJson, setMappingJson] = useState('');
  const [settingsJson, setSettingsJson] = useState('');
  const [loadingMeta, setLoadingMeta] = useState(false);

  const openMappingModal = async () => {
    if (!asset || !indexName) {
      message.info('请先选择目标索引');
      return;
    }
    setLoadingMeta(true);
    setMappingModalOpen(true);
    try {
      const [mRes, sRes] = await Promise.all([
        api.infraInspect(asset.id, { action: 'rest', method: 'GET', path: `/${encodeURIComponent(indexName)}/_mapping` }),
        api.infraInspect(asset.id, { action: 'rest', method: 'GET', path: `/${encodeURIComponent(indexName)}/_settings` })
      ]);
      setMappingJson(mRes.raw || JSON.stringify(mRes.items || mRes, null, 2));
      setSettingsJson(sRes.raw || JSON.stringify(sRes.items || sRes, null, 2));
    } catch (err) {
      showErrorModal({ key: 'es-map-err', title: '拉取索引 Mapping/Settings 失败', error: err });
    } finally {
      setLoadingMeta(false);
    }
  };

  const loadShards = async () => {
    if (!asset) return;
    setLoadingShards(true);
    try {
      const target = indexName ? `_cat/shards/${encodeURIComponent(indexName)}?format=json` : '_cat/shards?format=json';
      const res = await api.infraInspect(asset.id, { action: 'rest', method: 'GET', path: `/${target}` });
      const raw = res.raw || JSON.stringify(res.items || []);
      const parsed = JSON.parse(raw) as ShardRow[];
      setShards(Array.isArray(parsed) ? parsed.slice(0, 100) : []);
    } catch (err) {
      showErrorModal({ key: 'es-shards-err', title: '加载分片分布失败', error: err, asset });
    } finally {
      setLoadingShards(false);
    }
  };

  const runProfile = async () => {
    if (!asset || !indexName) {
      message.warning('请先选择目标索引');
      return;
    }
    setLoadingProfile(true);
    try {
      let bodyObj: Record<string, unknown> = { query: { match_all: {} }, size: 10 };
      if (currentDsl.trim()) {
        bodyObj = JSON.parse(currentDsl) as Record<string, unknown>;
      }
      bodyObj.profile = true;
      const res = await api.infraInspect(asset.id, {
        action: 'rest',
        method: 'POST',
        path: `/${encodeURIComponent(indexName)}/_search`,
        body: JSON.stringify(bodyObj)
      });
      const raw = res.raw || JSON.stringify(res.items || {});
      const list = extractProfileTimings(raw);
      setTimings(list);
      if (list.length === 0) message.info('查询未返回 profile 分片明细');
    } catch (err) {
      showErrorModal({ key: 'es-profile-err', title: '执行 Query Profile 失败', error: err, asset });
    } finally {
      setLoadingProfile(false);
    }
  };

  const shardSummary = useMemo(() => {
    const started = shards.filter((s) => s.state === 'STARTED').length;
    const unassigned = shards.filter((s) => s.state !== 'STARTED').length;
    return { started, unassigned };
  }, [shards]);

  return (
    <Drawer
      open={open}
      onClose={onClose}
      width={680}
      title={
        <Space size={8}>
          <ThunderboltOutlined />
          <span>ES 深度分析：字段 DSL 补全 / 分片 / Query Profile</span>
          {indexName && <Tag color="blue">{indexName}</Tag>}
        </Space>
      }
    >
      <Space direction="vertical" size={14} style={{ width: '100%' }}>
        <Card size="small" title={`Mapping 字段速插（${fields.length} 个字段）`}>
          {fields.length === 0 ? (
            <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="当前索引暂未加载 Mapping 字段" />
          ) : (
            <div style={{ display: 'flex', flexDirection: 'column', gap: 6, maxHeight: 200, overflowY: 'auto' }}>
              {fields.slice(0, 60).map((f) => (
                <div key={f.path} style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 8 }}>
                  <Space size={6} style={{ minWidth: 0 }}>
                    <Typography.Text className="qs-mono" style={{ fontSize: 12 }} ellipsis>{f.path}</Typography.Text>
                    <Tag style={{ margin: 0 }}>{f.type}</Tag>
                  </Space>
                  <Space size={4}>
                    {(['term', 'match', 'range', 'aggs'] as const).map((k) => (
                      <Button
                        key={k}
                        size="small"
                        type="link"
                        style={{ padding: '0 4px' }}
                        onClick={() => {
                          onInsertDsl(buildFieldSnippet(f, k));
                          message.success(`已插入 ${f.path} 的 ${k} DSL 模板`);
                        }}
                      >
                        {k}
                      </Button>
                    ))}
                  </Space>
                </div>
              ))}
            </div>
          )}
        </Card>

        <Card
          size="small"
          title={
            <Space size={6}>
              <span>索引分片概览</span>
              {shards.length > 0 && (
                <>
                  <Tag color="green">STARTED: {shardSummary.started}</Tag>
                  {shardSummary.unassigned > 0 && <Tag color="red">异常: {shardSummary.unassigned}</Tag>}
                </>
              )}
            </Space>
          }
          extra={
            <Space size={6}>
              <Button size="small" loading={loadingMeta} disabled={!indexName} onClick={() => void openMappingModal()}>
                Mapping / Settings 与清空索引
              </Button>
              <Button size="small" loading={loadingShards} onClick={() => void loadShards()}>
                刷新分片状态
              </Button>
            </Space>
          }
        >
          {shards.length === 0 ? (
            <Alert type="info" showIcon message="点击「刷新分片状态」拉取 _cat/shards 分布明细。" />
          ) : (
            <Table<ShardRow>
              size="small"
              rowKey={(r, i) => `${r.index}-${r.shard}-${r.prirep}-${i}`}
              pagination={{ pageSize: 6, hideOnSinglePage: true }}
              dataSource={shards}
              columns={[
                { title: '索引', dataIndex: 'index', ellipsis: true },
                { title: '分片', dataIndex: 'shard', width: 60 },
                { title: '类型', dataIndex: 'prirep', width: 58 },
                {
                  title: '状态',
                  dataIndex: 'state',
                  width: 96,
                  render: (v: string) => <Tag color={v === 'STARTED' ? 'green' : 'red'}>{v}</Tag>
                },
                { title: '文档数', dataIndex: 'docs', width: 90 },
                { title: '大小', dataIndex: 'store', width: 82 },
                { title: '节点', dataIndex: 'node', ellipsis: true }
              ]}
            />
          )}
        </Card>

        <Card
          size="small"
          title="Query Profile 耗时分解"
          extra={
            <Button size="small" type="primary" loading={loadingProfile} onClick={() => void runProfile()}>
              运行 Profile 分析
            </Button>
          }
        >
          {timings.length === 0 ? (
            <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="点击「运行 Profile 分析」拆解当前 DSL 在各分片的耗时" />
          ) : (
            <Table<ProfileTiming>
              size="small"
              rowKey="key"
              pagination={{ pageSize: 8, hideOnSinglePage: true }}
              dataSource={timings}
              columns={[
                { title: '算子类型', dataIndex: 'queryType', width: 150, ellipsis: true },
                { title: '说明', dataIndex: 'description', ellipsis: true },
                {
                  title: '耗时 (ms)',
                  width: 170,
                  render: (_, r) => (
                    <Space size={6} style={{ width: '100%' }}>
                      <Progress percent={r.percent} showInfo={false} size="small" style={{ width: 80, margin: 0 }} />
                      <Typography.Text className="qs-mono" style={{ fontSize: 12 }}>{r.timeMs}</Typography.Text>
                    </Space>
                  )
                }
              ]}
            />
          )}
        </Card>
      </Space>
      {asset && indexName && (
        <EsMappingSettingsModal
          open={mappingModalOpen}
          assetId={asset.id}
          indexName={indexName}
          envTier={asset.envTier}
          mappingJson={mappingJson}
          settingsJson={settingsJson}
          onClose={() => setMappingModalOpen(false)}
          onCleared={() => void loadShards()}
        />
      )}
    </Drawer>
  );
};
