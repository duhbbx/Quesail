import React, { useCallback, useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Card,
  Checkbox,
  Empty,
  Input,
  Modal,
  Space,
  Tag,
  Timeline,
  Typography,
  message
} from 'antd';
import {
  CameraOutlined,
  CopyOutlined,
  DiffOutlined,
  HistoryOutlined,
  SendOutlined
} from '@ant-design/icons';
import { catalogQualityApi, type SchemaDiffResponse, type SchemaSnapshot } from '../../api/catalogQualityClient';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type { AssetItem } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

export const SchemaTimeMachineTabView: React.FC<{ dbAssets: AssetItem[]; defaultAssetId?: string }> = ({
  dbAssets,
  defaultAssetId
}) => {
  const { t } = useI18n();
  const { themeSpec, openTicketModal } = useApp();
  const [assetId, setAssetId] = useState(defaultAssetId || dbAssets[0]?.id || '');
  const [tableFilter, setTableFilter] = useState('');
  const [snapshots, setSnapshots] = useState<SchemaSnapshot[]>([]);
  const [selectedIds, setSelectedIds] = useState<string[]>([]);
  const [diff, setDiff] = useState<SchemaDiffResponse | null>(null);

  const [capOpen, setCapOpen] = useState(false);
  const [capTable, setCapTable] = useState('');
  const [capSchema, setCapSchema] = useState('');
  const [capDdl, setCapDdl] = useState('');
  const [capNote, setCapNote] = useState('');

  const load = useCallback(async () => {
    try {
      const res = await catalogQualityApi.listSchemaSnapshots(assetId || undefined, tableFilter.trim() || undefined);
      setSnapshots(res.items || []);
    } catch (err) {
      showErrorModal({ key: 'tm-load', title: '加载 Schema 历史快照失败', error: err });
    }
  }, [assetId, tableFilter]);

  useEffect(() => {
    void load();
  }, [load]);

  const handleCapture = async () => {
    if (!capTable.trim()) {
      message.warning('请输入目标表名');
      return;
    }
    try {
      await catalogQualityApi.captureSchemaSnapshot({
        assetId,
        schema: capSchema.trim() || undefined,
        tableName: capTable.trim(),
        ddlSql: capDdl.trim() || undefined,
        source: 'manual',
        note: capNote.trim() || undefined
      });
      message.success('已采集 DDL 快照');
      setCapOpen(false);
      setCapDdl('');
      setCapNote('');
      void load();
    } catch (err) {
      showErrorModal({ key: 'tm-cap', title: '采集 DDL 快照失败', error: err });
    }
  };

  const handleCompare = async () => {
    if (selectedIds.length !== 2) {
      message.warning('请勾选恰好 2 个历史快照进行版本对比');
      return;
    }
    try {
      const res = await catalogQualityApi.diffSchemaSnapshots(selectedIds[0], selectedIds[1]);
      setDiff(res);
    } catch (err) {
      showErrorModal({ key: 'tm-diff', title: '对比快照差异失败', error: err });
    }
  };

  const toggleSelect = (id: string) => {
    setSelectedIds((prev) => {
      if (prev.includes(id)) return prev.filter((x) => x !== id);
      return prev.length >= 2 ? [prev[1], id] : [...prev, id];
    });
  };

  return (
    <div style={{ height: '100%', display: 'flex', flexDirection: 'column', gap: 12, padding: 12, overflow: 'auto' }}>
      <Card
        size="small"
        title={
          <Space size={8}>
            <HistoryOutlined />
            <span>{t('tool.schema_time_machine')}</span>
          </Space>
        }
        extra={
          <Space wrap size={8}>
            <AssetSelect assets={dbAssets} size="small" style={{ width: 200 }} value={assetId} onChange={setAssetId} allowClear placeholder="全部数据源" />
            <Input size="small" style={{ width: 150 }} placeholder="筛选表名" value={tableFilter} onChange={(e) => setTableFilter(e.target.value)} onPressEnter={() => void load()} />
            <Button size="small" icon={<DiffOutlined />} disabled={selectedIds.length !== 2} onClick={() => void handleCompare()}>
              对比所选 ({selectedIds.length}/2)
            </Button>
            <Button size="small" type="primary" icon={<CameraOutlined />} onClick={() => setCapOpen(true)}>
              采集快照
            </Button>
          </Space>
        }
      >
        <div style={{ display: 'grid', gridTemplateColumns: 'minmax(280px, 1fr) minmax(360px, 1.5fr)', gap: 16 }}>
          <div style={{ maxHeight: 520, overflowY: 'auto', paddingRight: 8 }}>
            {snapshots.length === 0 ? (
              <Empty description="暂无表结构快照，点击「采集快照」创建第一个版本" />
            ) : (
              <Timeline
                items={snapshots.map((s) => ({
                  color: s.source === 'ticket' ? 'blue' : 'green',
                  children: (
                    <Space direction="vertical" size={2} style={{ width: '100%' }}>
                      <Space size={6} wrap>
                        <Checkbox checked={selectedIds.includes(s.id)} onChange={() => toggleSelect(s.id)} />
                        <Typography.Text strong className="qs-mono">{s.tableName}</Typography.Text>
                        <Tag color={s.source === 'ticket' ? 'blue' : 'default'}>{s.source}</Tag>
                        {s.ticketNo && <Tag color="purple">{s.ticketNo}</Tag>}
                      </Space>
                      <Typography.Text type="secondary" style={{ fontSize: 11.5 }}>
                        {new Date(s.createdMs).toLocaleString()} · {s.createdBy || 'system'} {s.note ? `· ${s.note}` : ''}
                      </Typography.Text>
                    </Space>
                  )
                }))}
              />
            )}
          </div>

          <div>
            {!diff ? (
              <Alert type="info" showIcon message="在左侧勾选任意 2 个历史快照后点击「对比所选」，即可查看结构演进 Diff 并生成回滚 DDL。" />
            ) : (
              <Space direction="vertical" size={10} style={{ width: '100%' }}>
                <Space wrap>
                  <Tag color="green">新增行 +{diff.addedLines}</Tag>
                  <Tag color="red">移除行 -{diff.removedLines}</Tag>
                  <Button
                    size="small"
                    icon={<CopyOutlined />}
                    onClick={() => {
                      void navigator.clipboard?.writeText(diff.rollbackSql);
                      message.success('已复制回滚 DDL 草案');
                    }}
                  >
                    复制回滚 SQL
                  </Button>
                  <Button
                    size="small"
                    type="primary"
                    icon={<SendOutlined />}
                    onClick={() => openTicketModal({ sql: diff.rollbackSql, assetId: diff.from.assetId, kind: 'ddl_change' })}
                  >
                    转工单审批
                  </Button>
                </Space>
                <div style={{ maxHeight: 220, overflow: 'auto', border: `1px solid ${themeSpec.colors.borderSubtle}`, borderRadius: 6, padding: 8, background: themeSpec.colors.bgSubtle }}>
                  {diff.lines.map((l, idx) => (
                    <div
                      key={idx}
                      className="qs-mono"
                      style={{
                        fontSize: 12,
                        whiteSpace: 'pre-wrap',
                        color: l.type === 'added' ? themeSpec.colors.success : l.type === 'removed' ? themeSpec.colors.danger : themeSpec.colors.textPrimary
                      }}
                    >
                      {l.type === 'added' ? '+ ' : l.type === 'removed' ? '- ' : '  '}{l.text}
                    </div>
                  ))}
                </div>
                <Typography.Text strong style={{ fontSize: 12 }}>自动生成的回滚 DDL 草案</Typography.Text>
                <div style={{ height: 180, border: `1px solid ${themeSpec.colors.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
                  <CodeMirrorEditor value={diff.rollbackSql} language="sql" readOnly height="180px" />
                </div>
              </Space>
            )}
          </div>
        </div>
      </Card>

      <Modal open={capOpen} onCancel={() => setCapOpen(false)} title="采集表结构 DDL 快照" onOk={() => void handleCapture()}>
        <Space direction="vertical" size={8} style={{ width: '100%' }}>
          <Input addonBefore="Schema" value={capSchema} onChange={(e) => setCapSchema(e.target.value)} placeholder="可选" />
          <Input addonBefore="表名" value={capTable} onChange={(e) => setCapTable(e.target.value)} placeholder="例如 orders" />
          <Input addonBefore="备注" value={capNote} onChange={(e) => setCapNote(e.target.value)} placeholder="如：发版前基线" />
          <Input.TextArea rows={5} className="qs-mono" value={capDdl} onChange={(e) => setCapDdl(e.target.value)} placeholder="留空则自动尝试从在线数据库读取 DDL；也可直接粘贴" />
        </Space>
      </Modal>
    </div>
  );
};
