import React, { useEffect, useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Checkbox,
  Drawer,
  Empty,
  Input,
  InputNumber,
  Progress,
  Select,
  Space,
  Steps,
  Switch,
  Table,
  Tag,
  Typography,
  message
} from 'antd';
import {
  CheckCircleOutlined,
  CodeOutlined,
  DownloadOutlined,
  FileSearchOutlined,
  HistoryOutlined,
  PlayCircleOutlined,
  ReloadOutlined,
  RocketOutlined,
  SendOutlined,
  SwapRightOutlined
} from '@ant-design/icons';
import {
  migrationApi,
  type MigrationAssessResult,
  type MigrationColumnLengthPolicy,
  type MigrationExecuteResult,
  type MigrationPlanResult,
  type MigrationSchemaSummary
} from '../../api/migrationClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';
import { inferChangeTicketKind } from '../../utils/ticketKinds';
import { AssetSelect } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { MigrationHistoryDrawer } from './MigrationHistoryDrawer';
import { MigrationPlanDiffPane } from './MigrationPlanDiffPane';

interface LiveHeteroMigrationPaneProps {
  dbAssets: AssetItem[];
  defaultSourceAssetId?: string;
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

function formatBytes(bytes: number): string {
  if (!bytes || bytes <= 0) return '0 B';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1024 * 1024) return `${(bytes / 1024).toFixed(1)} KB`;
  if (bytes < 1024 * 1024 * 1024) return `${(bytes / (1024 * 1024)).toFixed(1)} MB`;
  return `${(bytes / (1024 * 1024 * 1024)).toFixed(2)} GB`;
}

function downloadBlobText(filename: string, content: string, mime: string) {
  const blob = new Blob([content], { type: `${mime};charset=utf-8` });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  a.click();
  URL.revokeObjectURL(url);
}

export const LiveHeteroMigrationPane: React.FC<LiveHeteroMigrationPaneProps> = ({
  dbAssets,
  defaultSourceAssetId,
  onOpenInQuery
}) => {
  const { themeSpec, openTicketModal } = useApp();
  const c = themeSpec.colors;

  const [step, setStep] = useState(0);
  const [sourceAssetId, setSourceAssetId] = useState(defaultSourceAssetId || dbAssets[0]?.id || '');
  const [targetAssetId, setTargetAssetId] = useState(dbAssets[1]?.id || dbAssets[0]?.id || '');
  const [sourceDatabase, setSourceDatabase] = useState('');
  const [targetDatabase, setTargetDatabase] = useState('');
  const [targetSchema, setTargetSchema] = useState('public');
  const [autoCreateTargetSchema, setAutoCreateTargetSchema] = useState(true);
  const [caseSensitive, setCaseSensitive] = useState(false);

  const [schemasLoading, setSchemasLoading] = useState(false);
  const [schemas, setSchemas] = useState<MigrationSchemaSummary[]>([]);
  const [selectedSchemas, setSelectedSchemas] = useState<string[]>([]);

  const [assessLoading, setAssessLoading] = useState(false);
  const [assessResult, setAssessResult] = useState<MigrationAssessResult | null>(null);
  const [assessHtmlOpen, setAssessHtmlOpen] = useState(false);

  const [objectConflict, setObjectConflict] = useState<'overwrite' | 'skip' | 'rename'>('skip');
  const [dataConflict, setDataConflict] = useState<'truncate_insert' | 'append' | 'upsert'>('append');
  const [identifierCase, setIdentifierCase] = useState<'preserve' | 'lower' | 'upper' | 'target_default'>('target_default');
  const [lengthPolicy, setLengthPolicy] = useState<MigrationColumnLengthPolicy>({
    charLengthMultiplier: 1,
    promoteOverLimitToText: true,
    widenCharToVarchar: true
  });

  const [planLoading, setPlanLoading] = useState(false);
  const [planResult, setPlanResult] = useState<MigrationPlanResult | null>(null);
  const [selectedObjectKeys, setSelectedObjectKeys] = useState<Set<string>>(new Set());
  const [migrateDataKeys, setMigrateDataKeys] = useState<Set<string>>(new Set());
  const [editedDdls, setEditedDdls] = useState<Record<string, string>>({});

  const [batchSize, setBatchSize] = useState(500);
  const [workerThreads, setWorkerThreads] = useState(2);
  const [continueOnError, setContinueOnError] = useState(true);
  const [splitTableConstraints, setSplitTableConstraints] = useState(true);
  const [emulateSequencesWithTable, setEmulateSequencesWithTable] = useState(false);
  const [sampleVerifyRows, setSampleVerifyRows] = useState(50);
  const [maxRowsPerSec, setMaxRowsPerSec] = useState(0);
  const [dryRun, setDryRun] = useState(false);
  const [executing, setExecuting] = useState(false);
  const [execResult, setExecResult] = useState<MigrationExecuteResult | null>(null);

  const [historyOpen, setHistoryOpen] = useState(false);

  const sourceAsset = useMemo(() => dbAssets.find((a) => a.id === sourceAssetId) || null, [dbAssets, sourceAssetId]);
  const targetAsset = useMemo(() => dbAssets.find((a) => a.id === targetAssetId) || null, [dbAssets, targetAssetId]);
  const targetIsProtected = Boolean(targetAsset && (targetAsset.envTier === 'prod' || targetAsset.readOnly));

  useEffect(() => {
    if (sourceAsset) setSourceDatabase(sourceAsset.dbName || '');
  }, [sourceAsset]);

  useEffect(() => {
    if (targetAsset) {
      setTargetDatabase(targetAsset.dbName || '');
      if (targetAsset.envTier === 'prod' || targetAsset.readOnly) {
        setDryRun(true);
      }
    }
  }, [targetAsset]);

  const handleLoadSchemas = async () => {
    if (!sourceAssetId) {
      message.warning('请先选择源库数据源');
      return;
    }
    setSchemasLoading(true);
    try {
      const res = await migrationApi.discoverSchemas(sourceAssetId, sourceDatabase || undefined);
      const list = res.schemas || [];
      setSchemas(list);
      setSelectedSchemas(list.slice(0, 3).map((s) => s.name));
      message.success(`已发现 ${list.length} 个源端 Schema`);
    } catch (e: unknown) {
      showErrorModal({ title: '加载源端 Schema 失败', error: e });
    } finally {
      setSchemasLoading(false);
    }
  };

  const effectiveSchemas = selectedSchemas.length > 0 ? selectedSchemas : [targetSchema || 'public'];

  const handleAssess = async () => {
    if (!sourceAssetId || !targetAssetId) {
      message.warning('请选择源库与目标库');
      return;
    }
    setAssessLoading(true);
    try {
      const res = await migrationApi.assessLive({
        sourceAssetId,
        targetAssetId,
        sourceDatabase: sourceDatabase || undefined,
        targetDatabase: targetDatabase || undefined,
        sourceSchemas: effectiveSchemas,
        targetSchema: targetSchema.trim() || 'public',
        autoCreateTargetSchema,
        caseSensitive
      });
      setAssessResult(res);
      message.success(`源库画像与 pre-check 评估完成（共 ${res.strategy.totalObjects} 个对象）`);
    } catch (e: unknown) {
      showErrorModal({ title: '线上异构迁移评估失败', error: e });
    } finally {
      setAssessLoading(false);
    }
  };

  const handleGeneratePlan = async () => {
    if (!sourceAssetId || !targetAssetId) {
      message.warning('请选择源库与目标库');
      return;
    }
    setPlanLoading(true);
    try {
      const res = await migrationApi.planLive({
        sourceAssetId,
        targetAssetId,
        sourceDatabase: sourceDatabase || undefined,
        targetDatabase: targetDatabase || undefined,
        sourceSchemas: effectiveSchemas,
        targetSchema: targetSchema.trim() || 'public',
        objectConflict,
        dataConflict,
        identifierCase,
        caseSensitiveMatching: caseSensitive,
        emulateSequencesWithTable,
        lengthPolicy
      });
      setPlanResult(res);
      setSelectedObjectKeys(new Set(res.objects.filter((o) => o.selected).map((o) => o.objectKey)));
      setMigrateDataKeys(new Set(res.objects.filter((o) => o.migrateData).map((o) => o.objectKey)));
      setEditedDdls({});
      setStep(1);
      message.success(`迁移方案生成完成，共 ${res.summary.totalObjects} 个对象`);
    } catch (e: unknown) {
      showErrorModal({ title: '生成迁移方案失败', error: e });
    } finally {
      setPlanLoading(false);
    }
  };

  const handleExecute = async (forceDryRun?: boolean, resumeFailedOnly?: boolean) => {
    if (!sourceAssetId || !targetAssetId) return;
    const effectiveDryRun = Boolean(forceDryRun || dryRun || targetIsProtected);
    const failedKeys =
      resumeFailedOnly && execResult
        ? execResult.objectResults.filter((o) => o.status === 'failed' || o.errorSummary).map((o) => o.objectKey)
        : [];
    const targetKeys = resumeFailedOnly && failedKeys.length > 0 ? failedKeys : Array.from(selectedObjectKeys);
    const targetDataKeys =
      resumeFailedOnly && failedKeys.length > 0
        ? Array.from(migrateDataKeys).filter((k) => failedKeys.includes(k))
        : Array.from(migrateDataKeys);
    setExecuting(true);
    try {
      const res = await migrationApi.executeLive({
        sourceAssetId,
        targetAssetId,
        sourceDatabase: sourceDatabase || undefined,
        targetDatabase: targetDatabase || undefined,
        sourceSchemas: effectiveSchemas,
        targetSchema: targetSchema.trim() || 'public',
        objectConflict,
        dataConflict,
        identifierCase,
        caseSensitiveMatching: caseSensitive,
        emulateSequencesWithTable,
        lengthPolicy,
        selectedObjectKeys: targetKeys,
        migrateDataKeys: targetDataKeys,
        editedDdls: Object.keys(editedDdls).length > 0 ? editedDdls : undefined,
        batchSize,
        workerThreads,
        continueOnError,
        splitTableConstraints,
        autoCreateTargetSchema,
        sampleVerifyRows,
        maxRowsPerSec: maxRowsPerSec > 0 ? maxRowsPerSec : undefined,
        resumeFailedOnly: Boolean(resumeFailedOnly),
        dryRun: effectiveDryRun
      });
      setExecResult(res);
      setStep(3);
      if (res.dryRunForced) {
        message.warning(res.dryRunReason || '目标库受保护，已强制仅生成迁移脚本');
      } else if (res.dryRun) {
        message.success(`Dry-Run 迁移脚本已生成（涵盖 ${res.selectedObjects ?? res.totalObjects} 个对象）`);
      } else {
        message.success(`迁移执行完成：成功 ${res.succeededObjects}，失败 ${res.failedObjects}`);
      }
    } catch (e: unknown) {
      showErrorModal({ title: '执行异构迁移失败', error: e });
    } finally {
      setExecuting(false);
    }
  };

  const combinedPreviewSql = useMemo(() => {
    if (execResult?.generatedSql) return execResult.generatedSql;
    if (!planResult) return '';
    return planResult.objects
      .filter((o) => selectedObjectKeys.has(o.objectKey))
      .map((o) => editedDdls[o.objectKey] ?? o.convertedDdl)
      .filter(Boolean)
      .join('\n\n');
  }, [execResult, planResult, selectedObjectKeys, editedDdls]);

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12, padding: 12, height: '100%', overflow: 'auto' }}>
      <div
        style={{
          padding: '10px 14px',
          borderRadius: 8,
          background: c.bgSurface,
          border: `1px solid ${c.borderSubtle}`,
          display: 'flex',
          alignItems: 'center',
          justifyContent: 'space-between',
          gap: 16,
          flexWrap: 'wrap'
        }}
      >
        <Steps
          size="small"
          current={step}
          onChange={setStep}
          style={{ flex: 1, minWidth: 480 }}
          items={[
            { title: '1. 环境与画像评估' },
            { title: '2. 迁移方案与 DDL 对比' },
            { title: '3. 执行参数配置' },
            { title: '4. 报告与数据校验' }
          ]}
        />
        <Button size="small" icon={<HistoryOutlined />} onClick={() => setHistoryOpen(true)}>
          历史迁移任务 (SSE)
        </Button>
      </div>

      {step === 0 && (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
          <div
            style={{
              padding: 12,
              borderRadius: 8,
              background: c.bgSurface,
              border: `1px solid ${c.borderSubtle}`,
              display: 'flex',
              flexDirection: 'column',
              gap: 10
            }}
          >
            <div style={{ display: 'flex', alignItems: 'center', flexWrap: 'wrap', gap: 10 }}>
              <AssetSelect
                assets={dbAssets}
                style={{ width: 250 }}
                placeholder="选择源数据库资产"
                value={sourceAssetId || undefined}
                onChange={setSourceAssetId}
              />
              <Input
                style={{ width: 150 }}
                placeholder="源库 Database"
                value={sourceDatabase}
                onChange={(e) => setSourceDatabase(e.target.value)}
              />
              <SwapRightOutlined style={{ color: c.textMuted }} />
              <AssetSelect
                assets={dbAssets}
                style={{ width: 250 }}
                placeholder="选择目标数据库资产"
                value={targetAssetId || undefined}
                onChange={setTargetAssetId}
              />
              <Input
                style={{ width: 150 }}
                placeholder="目标库 Database"
                value={targetDatabase}
                onChange={(e) => setTargetDatabase(e.target.value)}
              />
              <Input
                style={{ width: 140 }}
                placeholder="目标 Schema"
                value={targetSchema}
                onChange={(e) => setTargetSchema(e.target.value)}
              />
              <Button icon={<ReloadOutlined />} loading={schemasLoading} onClick={handleLoadSchemas}>
                加载源端 Schema
              </Button>
            </div>

            {schemas.length > 0 && (
              <div style={{ padding: 8, borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}>
                <Typography.Text style={{ fontSize: 12, color: c.textSecondary, display: 'block', marginBottom: 6 }}>
                  选择待迁移源端 Schema ({selectedSchemas.length}/{schemas.length})：
                </Typography.Text>
                <Checkbox.Group
                  value={selectedSchemas}
                  onChange={(vals) => setSelectedSchemas(vals as string[])}
                  style={{ display: 'flex', flexWrap: 'wrap', gap: 10 }}
                >
                  {schemas.map((s) => (
                    <Checkbox key={s.name} value={s.name}>
                      {s.name} ({s.tableCount} 表 / {formatBytes(s.estimatedBytes)})
                    </Checkbox>
                  ))}
                </Checkbox.Group>
              </div>
            )}

            <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', flexWrap: 'wrap', gap: 10 }}>
              <Space wrap size={16}>
                <Space size={6}>
                  <Switch size="small" checked={autoCreateTargetSchema} onChange={setAutoCreateTargetSchema} />
                  <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>自动创建目标 Schema</Typography.Text>
                </Space>
                <Space size={6}>
                  <Switch size="small" checked={caseSensitive} onChange={setCaseSensitive} />
                  <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>标识符严格区分大小写</Typography.Text>
                </Space>
              </Space>
              <Space>
                <Button icon={<FileSearchOutlined />} loading={assessLoading} onClick={handleAssess}>
                  运行画像与 Pre-Check
                </Button>
                <Button type="primary" icon={<RocketOutlined />} loading={planLoading} onClick={handleGeneratePlan}>
                  生成 7 阶段迁移方案
                </Button>
              </Space>
            </div>
          </div>

          {assessResult && (
            <div style={{ display: 'flex', flexDirection: 'column', gap: 10 }}>
              <div style={{ display: 'grid', gridTemplateColumns: 'repeat(4, minmax(150px, 1fr))', gap: 10 }}>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>源库对象总数</div>
                  <div style={{ fontSize: 22, fontWeight: 700, color: c.textPrimary }}>
                    {assessResult.strategy.totalObjects}
                  </div>
                </div>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>预估数据行数 / 体积</div>
                  <div style={{ fontSize: 18, fontWeight: 700, color: c.textPrimary }}>
                    {assessResult.sourcePortrait.totalEstimatedRows.toLocaleString()} 行 ·{' '}
                    {formatBytes(assessResult.sourcePortrait.totalEstimatedBytes)}
                  </div>
                </div>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>无主键 / LOB / 分区表</div>
                  <div style={{ fontSize: 18, fontWeight: 700, color: c.warning }}>
                    {assessResult.sourcePortrait.noPrimaryKeyTableCount} / {assessResult.sourcePortrait.lobTableCount} /{' '}
                    {assessResult.sourcePortrait.partitionedTableCount}
                  </div>
                </div>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>目标空间与预估耗时</div>
                  <div style={{ fontSize: 16, fontWeight: 700, color: c.accentText }}>
                    {assessResult.targetPortrait.spaceStatus} · {assessResult.strategy.estimatedMinSeconds}~
                    {assessResult.strategy.estimatedMaxSeconds}s
                  </div>
                </div>
              </div>

              <div
                style={{
                  padding: 12,
                  borderRadius: 8,
                  background: c.bgSurface,
                  border: `1px solid ${c.borderSubtle}`,
                  display: 'flex',
                  flexDirection: 'column',
                  gap: 8
                }}
              >
                <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center' }}>
                  <Typography.Text strong style={{ color: c.textPrimary }}>
                    Pre-Check 迁移前检查与兼容性风险
                  </Typography.Text>
                  {assessResult.reportHtml && (
                    <Space>
                      <Button size="small" onClick={() => setAssessHtmlOpen(true)}>
                        预览 HTML 报告
                      </Button>
                      <Button
                        size="small"
                        icon={<DownloadOutlined />}
                        onClick={() => downloadBlobText('migration_assessment.html', assessResult.reportHtml, 'text/html')}
                      >
                        下载评估报告
                      </Button>
                    </Space>
                  )}
                </div>
                {assessResult.preChecks.map((pc) => (
                  <Alert
                    key={pc.id}
                    type={pc.severity === 'blocker' ? 'error' : pc.severity === 'warning' ? 'warning' : 'success'}
                    showIcon
                    message={`${pc.title} (${pc.category}) — ${pc.summary}`}
                    description={pc.detail}
                  />
                ))}
                {assessResult.sourcePortrait.compatibilityRisks.length > 0 && (
                  <Table
                    size="small"
                    pagination={false}
                    rowKey={(r) => `${r.schema}.${r.objectName}.${r.riskCategory}`}
                    dataSource={assessResult.sourcePortrait.compatibilityRisks}
                    columns={[
                      { title: '对象', render: (_, r) => `${r.schema}.${r.objectName} (${r.kindLabel})` },
                      { title: '风险类别', dataIndex: 'riskCategory' },
                      { title: '详细说明', dataIndex: 'detail' },
                      { title: '建议处理', dataIndex: 'recommendedHandling' }
                    ]}
                  />
                )}
              </div>
            </div>
          )}
        </div>
      )}

      {step === 1 && (
        <MigrationPlanDiffPane
          sourceDriver={sourceAsset?.driverKey}
          targetDriver={targetAsset?.driverKey}
          planLoading={planLoading}
          planResult={planResult}
          objectConflict={objectConflict}
          dataConflict={dataConflict}
          identifierCase={identifierCase}
          lengthPolicy={lengthPolicy}
          selectedObjectKeys={selectedObjectKeys}
          migrateDataKeys={migrateDataKeys}
          editedDdls={editedDdls}
          onChangeObjectConflict={setObjectConflict}
          onChangeDataConflict={setDataConflict}
          onChangeIdentifierCase={setIdentifierCase}
          onChangeLengthMultiplier={(v) => setLengthPolicy((p) => ({ ...p, charLengthMultiplier: v }))}
          onChangeSelectedObjectKeys={setSelectedObjectKeys}
          onChangeMigrateDataKeys={setMigrateDataKeys}
          onChangeEditedDdl={(key, ddl) => setEditedDdls((prev) => ({ ...prev, [key]: ddl }))}
          onRegeneratePlan={handleGeneratePlan}
          onNextStep={() => setStep(2)}
        />
      )}

      {step === 2 && (
        <div
          style={{
            padding: 14,
            borderRadius: 8,
            background: c.bgSurface,
            border: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            flexDirection: 'column',
            gap: 12
          }}
        >
          {targetIsProtected && (
            <Alert
              type="warning"
              showIcon
              message="目标库为生产或只读资产，服务端已强制锁定为 Dry-Run 仅生成脚本"
              description="如需在生产环境正式实施，请生成脚本后点击“提交变更工单”，走审批与定时执行流程。"
            />
          )}
          <div style={{ display: 'flex', flexWrap: 'wrap', gap: 18, alignItems: 'center' }}>
            <Space>
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>批大小：</Typography.Text>
              <InputNumber min={50} max={5000} value={batchSize} onChange={(v) => setBatchSize(v || 500)} />
            </Space>
            <Space>
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>并发线程：</Typography.Text>
              <InputNumber min={1} max={8} value={workerThreads} onChange={(v) => setWorkerThreads(v || 2)} />
            </Space>
            <Space>
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>抽样校验行数：</Typography.Text>
              <InputNumber min={0} max={1000} value={sampleVerifyRows} onChange={(v) => setSampleVerifyRows(v ?? 50)} />
            </Space>
            <Space>
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>限速控制：</Typography.Text>
              <Select
                style={{ width: 130 }}
                value={maxRowsPerSec}
                onChange={setMaxRowsPerSec}
                options={[
                  { value: 0, label: '不限速' },
                  { value: 500, label: '500 行/秒' },
                  { value: 2000, label: '2,000 行/秒' },
                  { value: 5000, label: '5,000 行/秒' }
                ]}
              />
            </Space>
            <Space>
              <Switch size="small" checked={continueOnError} onChange={setContinueOnError} />
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>遇错继续后续对象</Typography.Text>
            </Space>
            <Space>
              <Switch size="small" checked={splitTableConstraints} onChange={setSplitTableConstraints} />
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>先表数据后建外键索引</Typography.Text>
            </Space>
            <Space>
              <Switch size="small" checked={emulateSequencesWithTable} onChange={setEmulateSequencesWithTable} />
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>序列转表模拟</Typography.Text>
            </Space>
            <Space>
              <Switch size="small" checked={targetIsProtected ? true : dryRun} disabled={targetIsProtected} onChange={setDryRun} />
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>Dry-Run 仅生成迁移脚本</Typography.Text>
            </Space>
          </div>
          <Space wrap>
            <Button loading={executing} icon={<FileSearchOutlined />} onClick={() => handleExecute(true)}>
              生成迁移脚本 (Dry-Run)
            </Button>
            {!targetIsProtected && !dryRun && (
              <Button type="primary" loading={executing} icon={<PlayCircleOutlined />} onClick={() => handleExecute(false)}>
                立即执行全量迁移
              </Button>
            )}
            <Button
              type="primary"
              ghost
              icon={<SendOutlined />}
              onClick={() =>
                openTicketModal({
                  sql: combinedPreviewSql,
                  assetId: targetAssetId || undefined,
                  kind: inferChangeTicketKind(combinedPreviewSql),
                  title: `异构库迁移 (${sourceAsset?.assetName || '源库'} -> ${targetAsset?.assetName || '目标库'})`
                })
              }
            >
              提交变更工单
            </Button>
          </Space>
        </div>
      )}

      {step === 3 && (
        <div style={{ display: 'flex', flexDirection: 'column', gap: 12 }}>
          {execResult ? (
            <>
              <div style={{ display: 'grid', gridTemplateColumns: 'repeat(4, minmax(140px, 1fr))', gap: 10 }}>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>健康评分</div>
                  <div style={{ display: 'flex', alignItems: 'center', gap: 8 }}>
                    <span style={{ fontSize: 22, fontWeight: 700, color: c.success }}>
                      {execResult.analysis ? `${execResult.analysis.healthScore} (${execResult.analysis.healthGrade})` : execResult.ok ? 'Dry-Run OK' : '完成'}
                    </span>
                    {execResult.analysis && (
                      <Progress percent={execResult.analysis.healthScore} size="small" showInfo={false} style={{ flex: 1, marginBottom: 0 }} />
                    )}
                  </div>
                </div>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>对象执行结果</div>
                  <div style={{ fontSize: 18, fontWeight: 700, color: c.textPrimary }}>
                    成功 {execResult.succeededObjects} / 失败 {execResult.failedObjects}
                  </div>
                </div>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>已迁移数据行数</div>
                  <div style={{ fontSize: 22, fontWeight: 700, color: c.accentText }}>
                    {execResult.totalRowsMigrated.toLocaleString()}
                  </div>
                </div>
                <div style={{ padding: 10, borderRadius: 6, background: c.bgSurface, border: `1px solid ${c.borderSubtle}` }}>
                  <div style={{ fontSize: 12, color: c.textMuted }}>总耗时</div>
                  <div style={{ fontSize: 22, fontWeight: 700, color: c.textPrimary }}>{execResult.elapsedMs} ms</div>
                </div>
              </div>

              <Space wrap>
                <Button
                  size="small"
                  icon={<DownloadOutlined />}
                  onClick={() => downloadBlobText('migration_bundle.sql', execResult.generatedSql, 'text/plain')}
                >
                  下载完整迁移 SQL
                </Button>
                {execResult.failedObjects > 0 && !execResult.dryRun && (
                  <Button
                    size="small"
                    type="primary"
                    loading={executing}
                    onClick={() => void handleExecute(false, true)}
                  >
                    断点续传（重试 {execResult.failedObjects} 个失败对象）
                  </Button>
                )}
                {execResult.failedObjectsSql && (
                  <Button
                    size="small"
                    danger
                    icon={<DownloadOutlined />}
                    onClick={() => downloadBlobText('failed_objects_retry.sql', execResult.failedObjectsSql, 'text/plain')}
                  >
                    下载失败对象重试 SQL
                  </Button>
                )}
                {execResult.reportHtml && (
                  <Button
                    size="small"
                    icon={<DownloadOutlined />}
                    onClick={() => downloadBlobText('migration_execution_report.html', execResult.reportHtml, 'text/html')}
                  >
                    下载 HTML 迁移报告
                  </Button>
                )}
                <Button
                  size="small"
                  icon={<CodeOutlined />}
                  onClick={() => onOpenInQuery(execResult.generatedSql, '迁移目标 SQL', targetAssetId || undefined)}
                >
                  在查询页打开
                </Button>
              </Space>

              {execResult.errors.map((err, i) => (
                <Alert
                  key={i}
                  type="error"
                  showIcon
                  message={`${err.objectName} (${err.phase} · ${err.category})`}
                  description={`${err.rawMessage} | 建议：${err.suggestedAction}`}
                />
              ))}

              {execResult.verification && execResult.verification.rowCounts.length > 0 && (
                <Table
                  size="small"
                  pagination={false}
                  rowKey={(r) => `${r.schema}.${r.tableName}`}
                  dataSource={execResult.verification.rowCounts}
                  columns={[
                    { title: '表名', render: (_, r) => `${r.schema}.${r.tableName}` },
                    { title: '源表行数', dataIndex: 'sourceRows' },
                    { title: '目标行数', dataIndex: 'targetRows' },
                    {
                      title: '校验结果',
                      render: (_, r) =>
                        r.matched ? (
                          <Tag color="success" icon={<CheckCircleOutlined />}>
                            一致
                          </Tag>
                        ) : (
                          <Tag color="error">存在差异</Tag>
                        )
                    }
                  ]}
                />
              )}

              <div style={{ border: `1px solid ${c.borderSubtle}`, borderRadius: 8, overflow: 'hidden' }}>
                <CodeMirrorEditor value={execResult.generatedSql} dialect={targetAsset?.driverKey} readOnly height="260px" />
              </div>
            </>
          ) : (
            <Empty description="尚未生成脚本或执行迁移" />
          )}
        </div>
      )}

      <Drawer
        title="迁移前评估 HTML 报告"
        open={assessHtmlOpen}
        onClose={() => setAssessHtmlOpen(false)}
        width={820}
      >
        {assessResult?.reportHtml ? (
          <iframe
            title="assessment-report"
            srcDoc={assessResult.reportHtml}
            style={{ width: '100%', height: '78vh', border: 'none' }}
          />
        ) : null}
      </Drawer>

      <MigrationHistoryDrawer open={historyOpen} onClose={() => setHistoryOpen(false)} onOpenInQuery={onOpenInQuery} />
    </div>
  );
};
