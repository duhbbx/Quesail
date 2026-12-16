import React, { useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import {
  Button,
  Checkbox,
  Empty,
  Input,
  InputNumber,
  Progress,
  Select,
  Space,
  Switch,
  Table,
  Tabs,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CodeOutlined,
  ReloadOutlined,
  RocketOutlined,
  SendOutlined,
  SwapRightOutlined
} from '@ant-design/icons';
import { api, buildMigrationEventsUrl, getOfflineMode } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem, MigrationJobItem } from '../../types/api';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { SplitPane } from './SplitPane';
import { discoverAssetTableDetails } from './tableMetadataHelper';

interface MigrationTabViewProps {
  dbAssets: AssetItem[];
  defaultSourceAssetId?: string;
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

export const MigrationTabView: React.FC<MigrationTabViewProps> = ({
  dbAssets,
  defaultSourceAssetId,
  onOpenInQuery
}) => {
  const navigate = useNavigate();
  const { themeSpec } = useApp();
  const c = themeSpec.colors;

  const [jobName, setJobName] = useState('');
  const [sourceAssetId, setSourceAssetId] = useState<string>(defaultSourceAssetId || dbAssets[0]?.id || '');
  const [targetAssetId, setTargetAssetId] = useState<string>(dbAssets[1]?.id || dbAssets[0]?.id || '');
  const [availableTables, setAvailableTables] = useState<string[]>([]);
  const [selectedTables, setSelectedTables] = useState<string[]>([]);

  const [includeDdl, setIncludeDdl] = useState(true);
  const [includeData, setIncludeData] = useState(true);
  const [deferIndexesFk, setDeferIndexesFk] = useState(true);
  const [dryRun, setDryRun] = useState(true);
  const [maxRowsPerTable, setMaxRowsPerTable] = useState(500);

  const [submitting, setSubmitting] = useState(false);
  const [jobs, setJobs] = useState<MigrationJobItem[]>([]);
  const [selectedJobId, setSelectedJobId] = useState<string>('');

  const srcAsset = useMemo(() => dbAssets.find((a) => a.id === sourceAssetId) || null, [dbAssets, sourceAssetId]);
  const tgtAsset = useMemo(() => dbAssets.find((a) => a.id === targetAssetId) || null, [dbAssets, targetAssetId]);

  const loadJobs = async () => {
    try {
      const res = await api.listMigrations();
      setJobs(res.items);
      if (!selectedJobId && res.items[0]) {
        setSelectedJobId(res.items[0].id);
      }
    } catch {
      // ignore
    }
  };

  useEffect(() => {
    void loadJobs();
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    if (!srcAsset) return;
    let active = true;
    discoverAssetTableDetails(srcAsset, srcAsset.dbName, 30)
      .then((res) => {
        if (!active) return;
        const names = res.refs.map((r) => `${r.schema}.${r.table}`);
        setAvailableTables(names);
        setSelectedTables(names.slice(0, 6));
      })
      .catch(() => {
        if (active) {
          setAvailableTables([]);
          setSelectedTables([]);
        }
      });
    return () => {
      active = false;
    };
  }, [srcAsset]);

  const activeJob = useMemo(
    () => jobs.find((j) => j.id === selectedJobId) || jobs[0] || null,
    [jobs, selectedJobId]
  );

  // Subscribe to SSE updates while active job is running
  useEffect(() => {
    if (!activeJob || activeJob.jobState === 'completed' || activeJob.jobState === 'failed' || getOfflineMode()) {
      return;
    }
    const es = new EventSource(buildMigrationEventsUrl(activeJob.id));
    const onEvent = (ev: MessageEvent) => {
      try {
        const updated = JSON.parse(ev.data) as MigrationJobItem;
        setJobs((prev) => prev.map((j) => (j.id === updated.id ? updated : j)));
      } catch {
        // ignore parse errors
      }
    };
    es.addEventListener('progress', onEvent as EventListener);
    es.addEventListener('done', onEvent as EventListener);
    return () => {
      es.close();
    };
  }, [activeJob?.id, activeJob?.jobState]);

  const handleStart = async () => {
    if (!srcAsset || !tgtAsset || selectedTables.length === 0) {
      message.warning('请选择源库、目标库及至少一张迁移表');
      return;
    }
    setSubmitting(true);
    try {
      const created = await api.createMigration({
        jobName: jobName.trim() || `${srcAsset.assetName} → ${tgtAsset.assetName}`,
        sourceAssetId: srcAsset.id,
        targetAssetId: tgtAsset.id,
        sourceDb: srcAsset.dbName,
        targetDb: tgtAsset.dbName,
        tables: selectedTables,
        options: {
          includeDdl,
          includeData,
          deferIndexesFk,
          dryRun,
          maxRowsPerTable
        }
      });
      setJobs((prev) => [created, ...prev]);
      setSelectedJobId(created.id);
      message.success(`后台迁移任务已创建：${created.jobName}`);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '启动迁移任务失败');
    } finally {
      setSubmitting(false);
    }
  };

  return (
    <div className="qs-flat-pane">
      <div
        style={{
          padding: '8px 10px',
          background: c.bgPanelHeader,
          borderBottom: `1px solid ${c.borderSubtle}`,
          display: 'flex',
          flexDirection: 'column',
          gap: 8,
          flexShrink: 0
        }}
      >
        <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
          <Space wrap size={8}>
            <Input
              size="small"
              placeholder="任务名称（可选）"
              value={jobName}
              onChange={(e) => setJobName(e.target.value)}
              style={{ width: 170 }}
            />
            <Select
              size="small"
              style={{ width: 200 }}
              value={sourceAssetId}
              onChange={setSourceAssetId}
              options={dbAssets.map((a) => ({ value: a.id, label: `源: ${a.assetName} (${a.driverKey})` }))}
            />
            <SwapRightOutlined style={{ color: c.accent }} />
            <Select
              size="small"
              style={{ width: 200 }}
              value={targetAssetId}
              onChange={setTargetAssetId}
              options={dbAssets.map((a) => ({ value: a.id, label: `目标: ${a.assetName} (${a.driverKey})` }))}
            />
            <Select
              mode="multiple"
              maxTagCount={2}
              size="small"
              style={{ minWidth: 240, maxWidth: 340 }}
              placeholder="选择要迁移的表"
              value={selectedTables}
              onChange={setSelectedTables}
              options={availableTables.map((t) => ({ value: t, label: t }))}
            />
          </Space>

          <Space size={6}>
            <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadJobs()}>
              刷新列表
            </Button>
            <Button size="small" type="primary" icon={<RocketOutlined />} loading={submitting} onClick={() => void handleStart()}>
              启动后台迁移
            </Button>
          </Space>
        </div>

        <Space wrap size={14}>
          <Checkbox checked={includeDdl} onChange={(e) => setIncludeDdl(e.target.checked)}>
            生成建表 DDL
          </Checkbox>
          <Checkbox checked={includeData} onChange={(e) => setIncludeData(e.target.checked)}>
            迁移表数据
          </Checkbox>
          <Checkbox checked={deferIndexesFk} onChange={(e) => setDeferIndexesFk(e.target.checked)}>
            数据全部导入后延迟创建二级索引与外键
          </Checkbox>
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              仅生成脚本 (Dry-Run):
            </Typography.Text>
            <Switch size="small" checked={dryRun} onChange={setDryRun} />
          </Space>
          <Space size={4}>
            <Typography.Text type="secondary" style={{ fontSize: 12 }}>
              单表上限行:
            </Typography.Text>
            <InputNumber size="small" min={10} max={2000} value={maxRowsPerTable} onChange={(v) => setMaxRowsPerTable(Number(v || 500))} />
          </Space>
        </Space>
      </div>

      <SplitPane
        direction="horizontal"
        storageKey="quesail_wb_migration_split_v1"
        defaultRatio={0.4}
        minFirstPx={260}
        minSecondPx={380}
        first={
          <div className="qs-flat-pane" style={{ borderRight: `1px solid ${c.borderSubtle}`, overflow: 'auto' }}>
            <Table
              size="small"
              rowKey="id"
              pagination={{ pageSize: 15, size: 'small' }}
              dataSource={jobs}
              onRow={(row) => ({
                onClick: () => setSelectedJobId(row.id),
                style: {
                  cursor: 'pointer',
                  background: row.id === activeJob?.id ? c.bgSelected : undefined
                }
              })}
              columns={[
                { title: '任务名称', dataIndex: 'jobName', ellipsis: true },
                {
                  title: '状态',
                  dataIndex: 'jobState',
                  width: 84,
                  render: (st: MigrationJobItem['jobState']) => (
                    <Tag color={st === 'completed' ? 'green' : st === 'failed' ? 'red' : 'processing'}>
                      {st}
                    </Tag>
                  )
                },
                {
                  title: '进度',
                  dataIndex: 'progressPct',
                  width: 110,
                  render: (pct: number) => <Progress percent={pct} size="small" />
                },
                {
                  title: '表 / 行数',
                  width: 96,
                  render: (_, r) => (
                    <span className="qs-mono" style={{ fontSize: 11.5 }}>
                      {r.doneTables}/{r.totalTables} · {r.migratedRows}
                    </span>
                  )
                }
              ]}
            />
          </div>
        }
        second={
          activeJob ? (
            <Tabs
              className="qs-workbench-tabs qs-workbench-tabs--inner"
              size="small"
              style={{ flex: 1, minHeight: 0 }}
              items={[
                {
                  key: 'logs',
                  label: `执行日志 (${activeJob.logs.length})`,
                  children: (
                    <div
                      className="qs-mono"
                      style={{
                        flex: 1,
                        height: '100%',
                        overflow: 'auto',
                        padding: 10,
                        background: c.bgSubtle,
                        fontSize: 12,
                        lineHeight: 1.7
                      }}
                    >
                      {activeJob.logs.map((line, i) => (
                        <div key={i}>{line}</div>
                      ))}
                    </div>
                  )
                },
                {
                  key: 'sql',
                  label: '转换与延迟约束 SQL',
                  children: (
                    <div className="qs-flat-pane" style={{ padding: 8, gap: 8 }}>
                      <Space size={8}>
                        <Button
                          size="small"
                          icon={<CodeOutlined />}
                          disabled={!activeJob.generatedSql}
                          onClick={() =>
                            onOpenInQuery(activeJob.generatedSql || '', `迁移脚本: ${activeJob.jobName}`, activeJob.targetAssetId)
                          }
                        >
                          在查询页打开
                        </Button>
                        <Button
                          size="small"
                          type="primary"
                          icon={<SendOutlined />}
                          disabled={!activeJob.generatedSql}
                          onClick={() =>
                            navigate('/tickets', {
                              state: {
                                prefillSql: activeJob.generatedSql,
                                assetId: activeJob.targetAssetId,
                                kind: 'sql_change',
                                title: `跨库迁移脚本: ${activeJob.jobName}`
                              }
                            })
                          }
                        >
                          转工单审批执行
                        </Button>
                      </Space>
                      <div style={{ flex: '1 1 0', minHeight: 140, display: 'flex', flexDirection: 'column', overflow: 'hidden' }}>
                        <CodeMirrorEditor
                          value={activeJob.generatedSql || '-- 迁移任务执行中或未生成 SQL'}
                          language="sql"
                          dialect={tgtAsset?.driverKey}
                          readOnly
                        />
                      </div>
                    </div>
                  )
                }
              ]}
            />
          ) : (
            <div style={{ height: '100%', display: 'flex', alignItems: 'center', justifyContent: 'center' }}>
              <Empty description="在上方配置源库与目标库并启动后台迁移任务，支持实时 SSE 日志流与延迟外键索引" />
            </div>
          )
        }
      />
    </div>
  );
};
