import React, { useCallback, useEffect, useState } from 'react';
import {
  Button,
  Card,
  Empty,
  Input,
  Modal,
  Popconfirm,
  Select,
  Space,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  BookOutlined,
  CodeOutlined,
  DeleteOutlined,
  DownloadOutlined,
  EditOutlined,
  PlusOutlined,
  SearchOutlined,
  WarningOutlined
} from '@ant-design/icons';
import { catalogQualityApi, type CatalogWikiEntry } from '../../api/catalogQualityClient';
import { webSyncApi } from '../../api/webSyncClient';
import { useI18n } from '../../i18n';
import type { AssetItem } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { showErrorModal } from '../ErrorDialog';
import { FindUsagesModal } from './FindUsagesModal';

interface DataCatalogWikiTabViewProps {
  dbAssets: AssetItem[];
  onOpenInQuery: (sql: string, title?: string, assetId?: string) => void;
}

const SENS_COLOR: Record<string, string> = { P4: 'red', P3: 'orange', P2: 'blue', P1: 'default' };

export const DataCatalogWikiTabView: React.FC<DataCatalogWikiTabViewProps> = ({ dbAssets, onOpenInQuery }) => {
  const { t } = useI18n();
  const [items, setItems] = useState<CatalogWikiEntry[]>([]);
  const [loading, setLoading] = useState(false);
  const [q, setQ] = useState('');
  const [assetFilter, setAssetFilter] = useState<string>('');
  const [sensFilter, setSensFilter] = useState<string>('');

  const [editOpen, setEditOpen] = useState(false);
  const [draft, setDraft] = useState<Partial<CatalogWikiEntry>>({ sensitivity: 'P2', tags: [] });
  const [saving, setSaving] = useState(false);
  const [exportingDict, setExportingDict] = useState(false);
  const [lineageTarget, setLineageTarget] = useState<CatalogWikiEntry | null>(null);

  const handleExportHtmlDict = async () => {
    const targetAssetId = assetFilter || dbAssets[0]?.id;
    if (!targetAssetId) {
      message.warning('请先选择数据源');
      return;
    }
    setExportingDict(true);
    try {
      const res = await webSyncApi.exportDictionary(targetAssetId, {});
      const blob = new Blob([res.html], { type: 'text/html;charset=utf-8' });
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = `${res.scope || 'database'}-dictionary.html`;
      a.click();
      URL.revokeObjectURL(url);
      message.success(`已导出离线数据字典（${res.tableCount} 张表）`);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '导出数据字典失败');
    } finally {
      setExportingDict(false);
    }
  };

  const load = useCallback(async () => {
    setLoading(true);
    try {
      const res = await catalogQualityApi.listWiki({
        q: q.trim() || undefined,
        assetId: assetFilter || undefined,
        sensitivity: sensFilter || undefined
      });
      setItems(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'wiki-load', title: '加载数据资产目录失败', error: err });
    } finally {
      setLoading(false);
    }
  }, [q, assetFilter, sensFilter]);

  useEffect(() => {
    void load();
  }, [load]);

  const handleSave = async () => {
    if (!draft.tableName?.trim() || !draft.businessName?.trim()) {
      message.warning('请填写物理表名与业务中文名');
      return;
    }
    setSaving(true);
    try {
      const matched = dbAssets.find((a) => a.id === draft.assetId);
      await catalogQualityApi.saveWiki({
        ...draft,
        assetName: matched?.assetName || draft.assetName
      });
      message.success('资产词条已保存');
      setEditOpen(false);
      void load();
    } catch (err) {
      showErrorModal({ key: 'wiki-save', title: '保存资产词条失败', error: err });
    } finally {
      setSaving(false);
    }
  };

  return (
    <div style={{ height: '100%', display: 'flex', flexDirection: 'column', gap: 12, padding: 12, overflow: 'auto' }}>
      <Card
        size="small"
        title={
          <Space size={8}>
            <BookOutlined />
            <span>{t('tool.data_catalog')}</span>
            <Tag color="blue">{items.length}</Tag>
          </Space>
        }
        extra={
          <Space wrap size={8}>
            <Input
              size="small"
              allowClear
              style={{ width: 240 }}
              prefix={<SearchOutlined />}
              placeholder="语义搜索：如 实付金额 / 负责人 / 表名"
              value={q}
              onChange={(e) => setQ(e.target.value)}
              onPressEnter={() => void load()}
            />
            <AssetSelect
              assets={dbAssets}
              size="small"
              allowClear
              style={{ width: 170 }}
              placeholder="筛选数据源"
              value={assetFilter || undefined}
              onChange={(v) => setAssetFilter(v || '')}
            />
            <Select
              size="small"
              allowClear
              style={{ width: 100 }}
              placeholder="密级"
              value={sensFilter || undefined}
              onChange={(v) => setSensFilter(v || '')}
              options={['P4', 'P3', 'P2', 'P1'].map((s) => ({ value: s, label: s }))}
            />
            <Button
              size="small"
              icon={<DownloadOutlined />}
              loading={exportingDict}
              onClick={() => void handleExportHtmlDict()}
            >
              导出离线 HTML 字典
            </Button>
            <Button
              size="small"
              type="primary"
              icon={<PlusOutlined />}
              onClick={() => {
                setDraft({ assetId: dbAssets[0]?.id || '', sensitivity: 'P2', tags: [] });
                setEditOpen(true);
              }}
            >
              新建词条
            </Button>
          </Space>
        }
      >
        {items.length === 0 && !loading ? (
          <Empty description="暂无匹配的数据资产词条，点击「新建词条」补充业务口径与负责人" />
        ) : (
          <Table<CatalogWikiEntry>
            size="small"
            loading={loading}
            rowKey="id"
            pagination={{ pageSize: 10, hideOnSinglePage: true }}
            dataSource={items}
            columns={[
              {
                title: '业务中文名',
                width: 190,
                render: (_, r) => (
                  <Space direction="vertical" size={2}>
                    <Space size={4} wrap>
                      <Typography.Text strong>{r.businessName}</Typography.Text>
                      {r.dqcStatus === 'failing' && (
                        <Tag color="red" icon={<WarningOutlined />} style={{ margin: 0 }}>
                          DQC 告警 ({r.failingRuleCount})
                        </Tag>
                      )}
                    </Space>
                    <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 11.5 }}>
                      {[r.assetName, r.schema, r.tableName, r.columnName].filter(Boolean).join('.')}
                    </Typography.Text>
                  </Space>
                )
              },
              {
                title: '密级',
                dataIndex: 'sensitivity',
                width: 72,
                render: (s: string) => <Tag color={SENS_COLOR[s] || 'default'}>{s}</Tag>
              },
              { title: '负责人', dataIndex: 'owner', width: 100 },
              {
                title: '业务口径说明 & 标签',
                render: (_, r) => (
                  <Space direction="vertical" size={2}>
                    <Typography.Text style={{ fontSize: 12 }}>{r.description || '-'}</Typography.Text>
                    <Space size={4} wrap>
                      {(r.tags || []).map((tg) => (
                        <Tag key={tg} style={{ margin: 0 }}>{tg}</Tag>
                      ))}
                    </Space>
                  </Space>
                )
              },
              {
                title: '操作',
                width: 220,
                render: (_, r) => (
                  <Space size={4}>
                    <Button
                      size="small"
                      type="link"
                      icon={<CodeOutlined />}
                      onClick={() => onOpenInQuery(r.suggestedSql || `SELECT * FROM ${r.tableName} LIMIT 100;`, r.businessName, r.assetId)}
                    >
                      一键查询
                    </Button>
                    <Button size="small" type="link" onClick={() => setLineageTarget(r)}>血缘</Button>
                    <Button
                      size="small"
                      type="link"
                      icon={<EditOutlined />}
                      onClick={() => {
                        setDraft(r);
                        setEditOpen(true);
                      }}
                    />
                    <Popconfirm
                      title="确认删除该词条？"
                      onConfirm={async () => {
                        await catalogQualityApi.deleteWiki(r.id);
                        void load();
                      }}
                    >
                      <Button size="small" type="link" danger icon={<DeleteOutlined />} />
                    </Popconfirm>
                  </Space>
                )
              }
            ]}
          />
        )}
      </Card>

      <Modal
        open={editOpen}
        onCancel={() => setEditOpen(false)}
        title={draft.id ? '编辑数据资产词条' : '新建数据资产词条'}
        confirmLoading={saving}
        onOk={() => void handleSave()}
        width={620}
      >
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          <AssetSelect assets={dbAssets} value={draft.assetId} onChange={(v) => setDraft((p) => ({ ...p, assetId: v }))} placeholder="选择数据源资产" />
          <Space style={{ width: '100%' }} wrap>
            <Input addonBefore="Schema" style={{ width: 170 }} value={draft.schema} onChange={(e) => setDraft((p) => ({ ...p, schema: e.target.value }))} />
            <Input addonBefore="物理表" style={{ width: 190 }} value={draft.tableName} onChange={(e) => setDraft((p) => ({ ...p, tableName: e.target.value }))} />
            <Input addonBefore="字段(可选)" style={{ width: 190 }} value={draft.columnName} onChange={(e) => setDraft((p) => ({ ...p, columnName: e.target.value }))} />
          </Space>
          <Space style={{ width: '100%' }} wrap>
            <Input addonBefore="业务中文名" style={{ width: 250 }} value={draft.businessName} onChange={(e) => setDraft((p) => ({ ...p, businessName: e.target.value }))} />
            <Input addonBefore="负责人" style={{ width: 160 }} value={draft.owner} onChange={(e) => setDraft((p) => ({ ...p, owner: e.target.value }))} />
            <Select
              style={{ width: 120 }}
              value={draft.sensitivity || 'P2'}
              onChange={(v: 'P1' | 'P2' | 'P3' | 'P4') => setDraft((p) => ({ ...p, sensitivity: v }))}
              options={['P4', 'P3', 'P2', 'P1'].map((s) => ({ value: s, label: `${s} 密级` }))}
            />
          </Space>
          <Input.TextArea rows={2} placeholder="业务口径与计算公式说明" value={draft.description} onChange={(e) => setDraft((p) => ({ ...p, description: e.target.value }))} />
          <Select mode="tags" style={{ width: '100%' }} placeholder="添加标签（回车确认）" value={draft.tags || []} onChange={(tags) => setDraft((p) => ({ ...p, tags }))} />
          <Input.TextArea rows={2} className="qs-mono" placeholder="可选：示例 SQL" value={draft.sampleSql} onChange={(e) => setDraft((p) => ({ ...p, sampleSql: e.target.value }))} />
        </Space>
      </Modal>

      {lineageTarget && (
        <FindUsagesModal
          open
          onClose={() => setLineageTarget(null)}
          assetId={lineageTarget.assetId}
          objectName={lineageTarget.tableName}
          schema={lineageTarget.schema}
          database={lineageTarget.database}
          columnName={lineageTarget.columnName}
        />
      )}
    </div>
  );
};
