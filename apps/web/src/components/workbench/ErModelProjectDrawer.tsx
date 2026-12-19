import React, { useEffect, useState } from 'react';
import {
  Alert,
  Button,
  Drawer,
  Empty,
  Input,
  Modal,
  Select,
  Space,
  Table,
  Tabs,
  Tag,
  Typography,
  Upload,
  message
} from 'antd';
import {
  BranchesOutlined,
  CodeOutlined,
  DeleteOutlined,
  DownloadOutlined,
  InboxOutlined,
  SaveOutlined,
  SendOutlined
} from '@ant-design/icons';
import {
  enterpriseNextApi,
  type ERDiffResult,
  type ERModelProjectItem,
  type ERModelSnapshotItem,
  type ERModelTableDef
} from '../../api/enterpriseNextClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, TableDetailResponse } from '../../types/api';
import { AssetSelect } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';

interface ErModelProjectDrawerProps {
  open: boolean;
  onClose: () => void;
  asset: AssetItem | null;
  dbAssets: AssetItem[];
  currentTables: TableDetailResponse[];
  onOpenInQuery?: (sql: string, title: string, assetId?: string) => void;
}

export const ErModelProjectDrawer: React.FC<ErModelProjectDrawerProps> = ({
  open,
  onClose,
  asset,
  dbAssets,
  currentTables,
  onOpenInQuery
}) => {
  const { themeSpec, openTicketModal } = useApp();
  const c = themeSpec.colors;

  const [models, setModels] = useState<ERModelProjectItem[]>([]);
  const [selectedModelId, setSelectedModelId] = useState<string>('');
  const [snapshots, setSnapshots] = useState<ERModelSnapshotItem[]>([]);
  const [modelName, setModelName] = useState('');
  const [versionNote, setVersionNote] = useState('');
  const [saving, setSaving] = useState(false);

  const [diffMode, setDiffMode] = useState<'model_vs_live' | 'model_vs_model'>('model_vs_live');
  const [targetAssetId, setTargetAssetId] = useState<string>(asset?.id || dbAssets[0]?.id || '');
  const [baselineSnapId, setBaselineSnapId] = useState<string>('');
  const [diffLoading, setDiffLoading] = useState(false);
  const [diffResult, setDiffResult] = useState<ERDiffResult | null>(null);

  const loadModels = async () => {
    try {
      const res = await enterpriseNextApi.listERModels();
      setModels(res.items || []);
      if (!selectedModelId && res.items.length > 0) {
        setSelectedModelId(res.items[0].id);
      }
    } catch (e: unknown) {
      showErrorModal({ title: '加载离线 ER 模型列表失败', error: e });
    }
  };

  useEffect(() => {
    if (open) {
      void loadModels();
      if (asset?.id && !targetAssetId) setTargetAssetId(asset.id);
    }
  }, [open, asset?.id]);

  useEffect(() => {
    if (!selectedModelId) {
      setSnapshots([]);
      return;
    }
    enterpriseNextApi
      .listERModelSnapshots(selectedModelId)
      .then((res) => setSnapshots(res.items || []))
      .catch(() => {});
  }, [selectedModelId]);

  const toQModelTables = (): ERModelTableDef[] =>
    currentTables.map((t) => ({
      schema: t.schema,
      name: t.table,
      columns: (t.columns || []).map((col) => ({
        name: col.name,
        type: col.type,
        nullable: col.nullable,
        primaryKey: col.primaryKey
      })),
      foreignKeys: (t.foreignKeys || []).map((fk) => ({
        name: fk.name,
        column: fk.columns?.[0] || '',
        refSchema: fk.refSchema,
        refTable: fk.refTable,
        refColumn: fk.refColumns?.[0] || ''
      }))
    }));

  const handleSaveCurrentModel = async () => {
    const finalName = modelName.trim() || `${asset?.assetName || 'workspace'}_er`;
    setSaving(true);
    try {
      const res = await enterpriseNextApi.saveERModel({
        id: selectedModelId || undefined,
        modelName: finalName,
        driverKey: asset?.driverKey || 'postgresql',
        databaseName: asset?.dbName,
        note: versionNote.trim() || '画布离线模型快照',
        modelJson: { tables: toQModelTables() }
      });
      setSelectedModelId(res.model.id);
      setModelName(res.model.modelName);
      setVersionNote('');
      await loadModels();
      message.success(`已保存 .qmodel 工程「${res.model.modelName}」v${res.model.versionNo}`);
    } catch (e: unknown) {
      showErrorModal({ title: '保存离线 ER 模型失败', error: e });
    } finally {
      setSaving(false);
    }
  };

  const handleRunDiff = async () => {
    if (!selectedModelId) {
      message.warning('请先选择或保存一个离线 .qmodel 工程');
      return;
    }
    setDiffLoading(true);
    try {
      if (diffMode === 'model_vs_model') {
        const snap = snapshots.find((s) => s.id === baselineSnapId) || snapshots[1] || snapshots[0];
        if (!snap) {
          message.warning('该模型暂无历史快照可对比');
          return;
        }
        const res = await enterpriseNextApi.diffERModels({
          mode: 'model_vs_model',
          modelId: selectedModelId,
          baselineModelJson: snap.modelJson
        });
        setDiffResult(res);
      } else {
        const res = await enterpriseNextApi.diffERModels({
          mode: 'model_vs_live',
          modelId: selectedModelId,
          targetAssetId
        });
        setDiffResult(res);
      }
    } catch (e: unknown) {
      showErrorModal({ title: 'ER 结构 Diff 计算失败', error: e });
    } finally {
      setDiffLoading(false);
    }
  };

  const selectedModel = models.find((m) => m.id === selectedModelId) || null;

  return (
    <Drawer title="离线 ER 建模工程 (.qmodel)" open={open} onClose={onClose} width={780}>
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <div
          style={{
            padding: 10,
            borderRadius: 6,
            background: c.bgSubtle,
            border: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            flexWrap: 'wrap',
            gap: 8,
            alignItems: 'center'
          }}
        >
          <Input
            size="small"
            style={{ width: 190 }}
            placeholder="工程名称 (.qmodel)"
            value={modelName}
            onChange={(e) => setModelName(e.target.value)}
          />
          <Input
            size="small"
            style={{ width: 180 }}
            placeholder="版本变更说明"
            value={versionNote}
            onChange={(e) => setVersionNote(e.target.value)}
          />
          <Button
            size="small"
            type="primary"
            icon={<SaveOutlined />}
            loading={saving}
            disabled={currentTables.length === 0}
            onClick={handleSaveCurrentModel}
          >
            保存当前画布为新版本 ({currentTables.length} 表)
          </Button>
          <Upload
            accept=".qmodel,.json"
            showUploadList={false}
            beforeUpload={(file) => {
              void file.text().then(async (txt) => {
                try {
                  const doc = JSON.parse(txt) as Record<string, unknown>;
                  const res = await enterpriseNextApi.importERModel(doc);
                  setSelectedModelId(res.model.id);
                  await loadModels();
                  message.success(`已导入 ${res.model.modelName}`);
                } catch (err) {
                  showErrorModal({ title: '导入 .qmodel 失败', error: err });
                }
              });
              return false;
            }}
          >
            <Button size="small" icon={<InboxOutlined />}>
              导入 .qmodel
            </Button>
          </Upload>
        </div>

        <Tabs
          size="small"
          items={[
            {
              key: 'projects',
              label: `已保存工程 (${models.length})`,
              children: (
                <Table
                  size="small"
                  pagination={{ pageSize: 6 }}
                  rowKey="id"
                  dataSource={models}
                  columns={[
                    { title: '模型名称', dataIndex: 'modelName' },
                    { title: '基准方言', dataIndex: 'driverKey', width: 110, render: (v: string) => <Tag>{v}</Tag> },
                    { title: '版本', dataIndex: 'versionNo', width: 70, render: (v: number) => `v${v}` },
                    {
                      title: '表数量',
                      width: 80,
                      render: (_, r) => r.modelJson?.tables?.length ?? 0
                    },
                    {
                      title: '操作',
                      width: 210,
                      render: (_, r) => (
                        <Space size={4}>
                          <Button size="small" type={r.id === selectedModelId ? 'primary' : 'default'} onClick={() => setSelectedModelId(r.id)}>
                            选中
                          </Button>
                          <Button
                            size="small"
                            icon={<DownloadOutlined />}
                            onClick={() => window.open(`/api/v1/er-models/${r.id}/export`, '_blank')}
                          >
                            导出
                          </Button>
                          <Button
                            size="small"
                            danger
                            icon={<DeleteOutlined />}
                            onClick={() =>
                              Modal.confirm({
                                title: `删除模型「${r.modelName}」`,
                                onOk: async () => {
                                  await enterpriseNextApi.deleteERModel(r.id);
                                  await loadModels();
                                }
                              })
                            }
                          />
                        </Space>
                      )
                    }
                  ]}
                />
              )
            },
            {
              key: 'diff',
              label: '持续结构 Diff 与跨方言迁移',
              children: (
                <Space direction="vertical" size={10} style={{ width: '100%' }}>
                  <Space wrap>
                    <Typography.Text style={{ fontSize: 12 }}>当前模型：</Typography.Text>
                    <Select
                      size="small"
                      style={{ width: 170 }}
                      value={selectedModelId || undefined}
                      onChange={setSelectedModelId}
                      options={models.map((m) => ({ label: `${m.modelName} (v${m.versionNo})`, value: m.id }))}
                    />
                    <Select
                      size="small"
                      style={{ width: 145 }}
                      value={diffMode}
                      onChange={setDiffMode}
                      options={[
                        { label: '对比线上数据库', value: 'model_vs_live' },
                        { label: '对比历史快照', value: 'model_vs_model' }
                      ]}
                    />
                    {diffMode === 'model_vs_live' ? (
                      <AssetSelect
                        assets={dbAssets}
                        showEnv={false}
                        size="small"
                        style={{ width: 210 }}
                        value={targetAssetId || undefined}
                        onChange={setTargetAssetId}
                      />
                    ) : (
                      <Select
                        size="small"
                        style={{ width: 170 }}
                        value={baselineSnapId || undefined}
                        onChange={setBaselineSnapId}
                        placeholder="选择对比历史版本"
                        options={snapshots.map((s) => ({ label: `v${s.versionNo} · ${s.note}`, value: s.id }))}
                      />
                    )}
                    <Button size="small" type="primary" icon={<BranchesOutlined />} loading={diffLoading} onClick={handleRunDiff}>
                      生成 Diff 与迁移脚本
                    </Button>
                  </Space>

                  {diffResult ? (
                    <Space direction="vertical" size={8} style={{ width: '100%' }}>
                      <Alert
                        type={diffResult.diffCount === 0 ? 'success' : 'warning'}
                        showIcon
                        message={`方言转换 ${diffResult.sourceDriver} -> ${diffResult.targetDriver} · 发现 ${diffResult.diffCount} 处结构差异`}
                      />
                      {diffResult.diffs.length > 0 && (
                        <Table
                          size="small"
                          pagination={{ pageSize: 5 }}
                          rowKey={(r, i) => `${r.object}-${i}`}
                          dataSource={diffResult.diffs}
                          columns={[
                            { title: '对象', dataIndex: 'object' },
                            { title: '变更类型', dataIndex: 'changeKind', render: (v: string) => <Tag color="blue">{v}</Tag> },
                            { title: '模型期望值', dataIndex: 'modelValue' },
                            { title: '基线/线上值', dataIndex: 'baselineValue' }
                          ]}
                        />
                      )}
                      {diffResult.migrationSql && (
                        <>
                          <Space>
                            {onOpenInQuery && (
                              <Button
                                size="small"
                                icon={<CodeOutlined />}
                                onClick={() => onOpenInQuery(diffResult.migrationSql, `${selectedModel?.modelName || 'ER'} 迁移 DDL`, targetAssetId)}
                              >
                                在查询页打开 DDL
                              </Button>
                            )}
                            <Button
                              size="small"
                              type="primary"
                              icon={<SendOutlined />}
                              onClick={() =>
                                openTicketModal({
                                  sql: diffResult.migrationSql,
                                  assetId: targetAssetId || undefined,
                                  kind: 'ddl_change',
                                  title: `ER 模型同步 (${selectedModel?.modelName || 'ER'} -> ${diffResult.targetDriver})`
                                })
                              }
                            >
                              提交 DDL 变更工单
                            </Button>
                          </Space>
                          <CodeMirrorEditor value={diffResult.migrationSql} dialect={diffResult.targetDriver} readOnly height="200px" />
                        </>
                      )}
                    </Space>
                  ) : (
                    <Empty description="选择目标环境或历史版本后点击生成结构 Diff" />
                  )}
                </Space>
              )
            }
          ]}
        />
      </Space>
    </Drawer>
  );
};
