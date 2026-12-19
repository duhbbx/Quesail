import React, { useMemo, useState } from 'react';
import {
  Alert,
  Button,
  Empty,
  Input,
  Progress,
  Segmented,
  Select,
  Space,
  Switch,
  Tabs,
  Tag,
  Typography,
  Upload,
  message
} from 'antd';
import type { UploadFile } from 'antd/es/upload/interface';
import {
  CheckCircleOutlined,
  CodeOutlined,
  DownloadOutlined,
  FileTextOutlined,
  InboxOutlined,
  PlayCircleOutlined,
  SendOutlined,
  SwapRightOutlined,
  SyncOutlined,
  WarningOutlined
} from '@ant-design/icons';
import {
  migrationApi,
  type AssessmentTier,
  type ConversionMode,
  type FidelityLevel,
  type SQLBatchAssessResult,
  type SQLBatchItemResult
} from '../../api/migrationClient';
import { useApp } from '../../contexts/AppContext';
import type { AssetItem } from '../../types/api';
import { inferChangeTicketKind } from '../../utils/ticketKinds';
import { AssetSelect } from '../AssetSelect';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { showErrorModal } from '../ErrorDialog';
import { SplitPane } from './SplitPane';

interface SqlBatchAssessmentPaneProps {
  dbAssets: AssetItem[];
  onOpenInQuery: (sql: string, title: string, assetId?: string) => void;
}

interface DialectPreset {
  label: string;
  sourceDriver: string;
  targetDriver: string;
  sampleSql: string;
}

const DIALECT_OPTIONS = [
  { value: 'oracle', label: 'Oracle' },
  { value: 'dameng', label: '达梦 DM8' },
  { value: 'postgresql', label: 'PostgreSQL' },
  { value: 'mysql', label: 'MySQL 8' },
  { value: 'mariadb', label: 'MariaDB' },
  { value: 'tidb', label: 'TiDB' },
  { value: 'sqlserver', label: 'SQL Server' },
  { value: 'sqlite', label: 'SQLite' },
  { value: 'kingbase', label: '人大金仓 KingbaseES' },
  { value: 'opengauss', label: 'openGauss' },
  { value: 'oceanbase_oracle', label: 'OceanBase (Oracle)' },
  { value: 'oceanbase_mysql', label: 'OceanBase (MySQL)' },
  { value: 'gbase8s', label: '南大通用 GBase 8s' },
  { value: 'yashandb', label: '崖山 YashanDB' },
  { value: 'polardb_pg', label: 'PolarDB PG' }
];

const PRESETS: DialectPreset[] = [
  {
    label: 'Oracle → PostgreSQL',
    sourceDriver: 'oracle',
    targetDriver: 'postgresql',
    sampleSql: [
      'CREATE TABLE scott.orders (',
      '  id NUMBER(19) PRIMARY KEY,',
      '  order_no VARCHAR2(64) NOT NULL,',
      '  amount NUMBER(12,2) DEFAULT 0,',
      '  created_at DATE DEFAULT SYSDATE',
      ');',
      'SELECT NVL(order_no, \'UNKNOWN\'), TO_CHAR(SYSDATE, \'YYYY-MM-DD\') FROM scott.orders WHERE ROWNUM <= 20;',
      'CREATE SEQUENCE scott.seq_orders START WITH 100 INCREMENT BY 1;'
    ].join('\n')
  },
  {
    label: '达梦 DM8 → PostgreSQL',
    sourceDriver: 'dameng',
    targetDriver: 'postgresql',
    sampleSql: [
      'CREATE TABLE dm_app.customers (',
      '  cust_id NUMBER(10) PRIMARY KEY,',
      '  full_name VARCHAR2(120 CHAR) NOT NULL,',
      '  created_at DATETIME DEFAULT SYSDATE',
      ');',
      'SELECT NVL(full_name, \'匿名\'), WM_CONCAT(cust_id) FROM dm_app.customers GROUP BY full_name;'
    ].join('\n')
  },
  {
    label: 'Oracle → MySQL 8',
    sourceDriver: 'oracle',
    targetDriver: 'mysql',
    sampleSql: [
      'SELECT DECODE(status, 1, \'已支付\', \'待处理\') AS status_label, SYSDATE FROM orders WHERE ROWNUM <= 50;'
    ].join('\n')
  },
  {
    label: 'SQL Server → PostgreSQL',
    sourceDriver: 'sqlserver',
    targetDriver: 'postgresql',
    sampleSql: [
      'SELECT TOP 20 ISNULL(title, \'N/A\'), GETDATE() FROM dbo.articles ORDER BY id DESC;'
    ].join('\n')
  },
  {
    label: 'MySQL → 达梦 DM8',
    sourceDriver: 'mysql',
    targetDriver: 'dameng',
    sampleSql: [
      'CREATE TABLE shop_items (id BIGINT AUTO_INCREMENT PRIMARY KEY, name VARCHAR(100) NOT NULL, created_at DATETIME);',
      'SELECT IFNULL(name, \'unnamed\'), NOW() FROM shop_items LIMIT 25;'
    ].join('\n')
  },
  {
    label: 'PostgreSQL → TiDB',
    sourceDriver: 'postgresql',
    targetDriver: 'tidb',
    sampleSql: [
      'SELECT COALESCE(region, \'default\'), CURRENT_TIMESTAMP FROM public.metrics LIMIT 50;'
    ].join('\n')
  }
];

function escapeHtml(text: string): string {
  return text
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;');
}

function downloadTextFile(filename: string, content: string, mime: string) {
  const blob = new Blob([content], { type: `${mime};charset=utf-8` });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  a.click();
  URL.revokeObjectURL(url);
}

function buildBatchAssessmentHtml(res: SQLBatchAssessResult, bg: string, surface: string, fg: string, border: string): string {
  const rows = res.items
    .map(
      (it) =>
        `<tr><td>${escapeHtml(it.fileName)} #${it.statement}</td><td>${escapeHtml(it.tier)}</td><td>${escapeHtml(
          it.fidelityLevel
        )}</td><td><pre>${escapeHtml(it.sourceSql)}</pre></td><td><pre>${escapeHtml(it.targetSql)}</pre></td></tr>`
    )
    .join('\n');
  return [
    '<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">',
    `<title>Quesail SQL 异构迁移评估报告 (${escapeHtml(res.sourceDialect)} -> ${escapeHtml(res.targetDialect)})</title>`,
    `<style>body{font-family:system-ui,-apple-system,sans-serif;margin:24px;background:${bg};color:${fg}}table{width:100%;border-collapse:collapse;margin-top:16px;background:${surface}}th,td{border:1px solid ${border};padding:8px;vertical-align:top;text-align:left;font-size:12px}pre{margin:0;white-space:pre-wrap;word-break:break-word}.kpi{display:flex;gap:16px;margin:16px 0}.card{background:${surface};border:1px solid ${border};border-radius:8px;padding:12px 16px;min-width:140px}</style>`,
    `</head><body><h1>Quesail 存量 SQL 批量异构迁移评估报告</h1>`,
    `<p>源方言：<b>${escapeHtml(res.sourceDialect)}</b> → 目标方言：<b>${escapeHtml(res.targetDialect)}</b> | 转换模式：${escapeHtml(res.mode)} | 总兼容度评分：<b>${res.compatibilityScore.toFixed(1)}%</b></p>`,
    `<div class="kpi"><div class="card">总语句：<b>${res.totalStatements}</b></div><div class="card">可直接运行：<b>${res.directRunCount}</b></div><div class="card">自动改写：<b>${res.autoRewrittenCount}</b></div><div class="card">需人工复核：<b>${res.manualReviewCount}</b></div></div>`,
    '<table><thead><tr><th>来源</th><th>分级</th><th>保真度</th><th>源 SQL</th><th>改写目标 SQL</th></tr></thead><tbody>',
    rows,
    '</tbody></table></body></html>'
  ].join('\n');
}

export const SqlBatchAssessmentPane: React.FC<SqlBatchAssessmentPaneProps> = ({ dbAssets, onOpenInQuery }) => {
  const { themeSpec, openTicketModal } = useApp();
  const c = themeSpec.colors;
  const ed = themeSpec.editor;

  const [sourceDriver, setSourceDriver] = useState('oracle');
  const [targetDriver, setTargetDriver] = useState('postgresql');
  const [mode, setMode] = useState<ConversionMode>('portable');
  const [enableCanonicalMatrix, setEnableCanonicalMatrix] = useState(true);
  const [topologicalSchema, setTopologicalSchema] = useState(true);
  const [sourceQualifier, setSourceQualifier] = useState('');
  const [targetQualifier, setTargetQualifier] = useState('');
  const [targetAssetId, setTargetAssetId] = useState<string>(dbAssets[0]?.id || '');

  const [sqlInput, setSqlInput] = useState<string>(PRESETS[0].sampleSql);
  const [fileList, setFileList] = useState<UploadFile[]>([]);
  const [assessing, setAssessing] = useState(false);
  const [result, setResult] = useState<SQLBatchAssessResult | null>(null);

  const [tierFilter, setTierFilter] = useState<'all' | AssessmentTier>('all');
  const [categoryFilter, setCategoryFilter] = useState<string>('');
  const [searchText, setSearchText] = useState('');
  const [selectedIndex, setSelectedIndex] = useState<number>(0);

  const filteredItems = useMemo(() => {
    if (!result) return [];
    const kw = searchText.trim().toLowerCase();
    return result.items.filter((item) => {
      if (tierFilter !== 'all' && item.tier !== tierFilter) return false;
      if (categoryFilter && !item.fidelityEntries.some((f) => f.category === categoryFilter)) return false;
      if (!kw) return true;
      return (
        item.fileName.toLowerCase().includes(kw) ||
        item.sourceSql.toLowerCase().includes(kw) ||
        item.targetSql.toLowerCase().includes(kw)
      );
    });
  }, [result, tierFilter, categoryFilter, searchText]);

  const activeItem: SQLBatchItemResult | null = useMemo(() => {
    if (filteredItems.length === 0) return null;
    return filteredItems.find((it) => it.index === selectedIndex) || filteredItems[0];
  }, [filteredItems, selectedIndex]);

  const handleApplyPreset = (preset: DialectPreset) => {
    setSourceDriver(preset.sourceDriver);
    setTargetDriver(preset.targetDriver);
    if (!sqlInput.trim() || PRESETS.some((p) => p.sampleSql === sqlInput.trim())) {
      setSqlInput(preset.sampleSql);
    }
  };

  const handleRunAssessment = async () => {
    if (fileList.length === 0 && !sqlInput.trim()) {
      message.warning('请上传 SQL / 慢日志 / ZIP 压缩包或输入待评估的 SQL');
      return;
    }
    setAssessing(true);
    try {
      let data: SQLBatchAssessResult;
      if (fileList.length > 0) {
        const fd = new FormData();
        fd.append('sourceDriver', sourceDriver);
        fd.append('targetDriver', targetDriver);
        fd.append('mode', mode);
        fd.append('enableCanonicalMatrix', String(enableCanonicalMatrix));
        fd.append('topologicalSchema', String(topologicalSchema));
        if (sourceQualifier.trim()) fd.append('sourceQualifier', sourceQualifier.trim());
        if (targetQualifier.trim()) fd.append('targetQualifier', targetQualifier.trim());
        if (sqlInput.trim()) {
          fd.append('sql', sqlInput);
          fd.append('fileName', 'editor.sql');
        }
        for (const f of fileList) {
          if (f.originFileObj) fd.append('files', f.originFileObj);
        }
        data = await migrationApi.sqlAssessUpload(fd);
      } else {
        data = await migrationApi.sqlAssessJson({
          sourceDriver,
          targetDriver,
          mode,
          enableCanonicalMatrix,
          topologicalSchema,
          sourceQualifier: sourceQualifier.trim() || undefined,
          targetQualifier: targetQualifier.trim() || undefined,
          fileName: 'editor.sql',
          sql: sqlInput
        });
      }
      setResult(data);
      setTierFilter('all');
      setCategoryFilter('');
      setSelectedIndex(data.items[0]?.index ?? 0);
      message.success(`评估完成：共分析 ${data.totalStatements} 条语句，兼容度 ${data.compatibilityScore.toFixed(1)}%`);
    } catch (e: any) {
      showErrorModal({ title: '批量 SQL 迁移评估失败', error: e });
    } finally {
      setAssessing(false);
    }
  };

  const renderTierTag = (tier: AssessmentTier) => {
    if (tier === 'direct_run') {
      return (
        <Tag color="success" icon={<CheckCircleOutlined />}>
          可直接运行
        </Tag>
      );
    }
    if (tier === 'auto_rewritten') {
      return (
        <Tag color="processing" icon={<SyncOutlined />}>
          自动改写
        </Tag>
      );
    }
    return (
      <Tag color="warning" icon={<WarningOutlined />}>
        需人工复核
      </Tag>
    );
  };

  const renderFidelityTag = (level: FidelityLevel) => {
    const colorMap: Record<FidelityLevel, string> = {
      Exact: 'green',
      SemanticallyEquivalent: 'blue',
      Approximate: 'gold',
      ManualReviewRequired: 'orange',
      Unsupported: 'red'
    };
    return <Tag color={colorMap[level] || 'default'}>{level}</Tag>;
  };

  return (
    <div style={{ display: 'flex', flexDirection: 'column', gap: 12, padding: 12, height: '100%', overflow: 'auto' }}>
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
        <div style={{ display: 'flex', alignItems: 'center', justifyContent: 'space-between', flexWrap: 'wrap', gap: 8 }}>
          <Space wrap size={6}>
            <Typography.Text style={{ color: c.textSecondary, fontSize: 12 }}>常用迁移组合：</Typography.Text>
            {PRESETS.map((preset) => {
              const active = sourceDriver === preset.sourceDriver && targetDriver === preset.targetDriver;
              return (
                <Tag
                  key={preset.label}
                  color={active ? 'blue' : undefined}
                  style={{ cursor: 'pointer', marginInlineEnd: 0 }}
                  onClick={() => handleApplyPreset(preset)}
                >
                  {preset.label}
                </Tag>
              );
            })}
          </Space>
          <Segmented
            size="small"
            value={mode}
            onChange={(val) => setMode(val as ConversionMode)}
            options={[
              { label: '便携 Portable', value: 'portable' },
              { label: '尽力 BestEffort', value: 'best_effort' },
              { label: '严格 Strict', value: 'strict' }
            ]}
          />
        </div>

        <div style={{ display: 'flex', alignItems: 'center', flexWrap: 'wrap', gap: 10 }}>
          <Select
            showSearch
            optionFilterProp="label"
            style={{ width: 190 }}
            value={sourceDriver}
            onChange={setSourceDriver}
            options={DIALECT_OPTIONS}
            placeholder="源端方言"
          />
          <SwapRightOutlined style={{ color: c.textMuted }} />
          <Select
            showSearch
            optionFilterProp="label"
            style={{ width: 190 }}
            value={targetDriver}
            onChange={setTargetDriver}
            options={DIALECT_OPTIONS}
            placeholder="目标方言"
          />
          <Input
            style={{ width: 140 }}
            placeholder="源 Schema (可选)"
            value={sourceQualifier}
            onChange={(e) => setSourceQualifier(e.target.value)}
          />
          <Input
            style={{ width: 140 }}
            placeholder="目标 Schema (可选)"
            value={targetQualifier}
            onChange={(e) => setTargetQualifier(e.target.value)}
          />
          <Space size={6}>
            <Switch size="small" checked={enableCanonicalMatrix} onChange={setEnableCanonicalMatrix} />
            <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>标准矩阵映射</Typography.Text>
          </Space>
          <Space size={6}>
            <Switch size="small" checked={topologicalSchema} onChange={setTopologicalSchema} />
            <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>拓扑依赖重排</Typography.Text>
          </Space>
          <Button type="primary" icon={<PlayCircleOutlined />} loading={assessing} onClick={handleRunAssessment}>
            开始评估与改写
          </Button>
        </div>
      </div>

      <div
        style={{
          display: 'grid',
          gridTemplateColumns: '320px 1fr',
          gap: 12,
          minHeight: result ? 200 : 280
        }}
      >
        <div
          style={{
            padding: 10,
            borderRadius: 8,
            background: c.bgSurface,
            border: `1px solid ${c.borderSubtle}`,
            display: 'flex',
            flexDirection: 'column',
            gap: 8
          }}
        >
          <Upload.Dragger
            multiple
            accept=".sql,.ddl,.dml,.txt,.log,.slow,.zip"
            fileList={fileList}
            beforeUpload={() => false}
            onChange={({ fileList: next }) => setFileList(next)}
            style={{ padding: '6px 8px', background: c.bgSubtle }}
          >
            <p className="ant-upload-drag-icon" style={{ marginBottom: 4 }}>
              <InboxOutlined style={{ color: c.accent }} />
            </p>
            <Typography.Text style={{ fontSize: 12, color: c.textPrimary }}>
              拖拽上传 SQL 脚本 / 慢 SQL 日志 / ZIP 压缩包
            </Typography.Text>
            <div style={{ fontSize: 11, color: c.textMuted, marginTop: 2 }}>
              支持 .sql .ddl .log .slow .zip (MySQL / PG 慢日志自动抽取)
            </div>
          </Upload.Dragger>
          <Space style={{ justifyContent: 'space-between', width: '100%' }}>
            <Button
              size="small"
              icon={<FileTextOutlined />}
              onClick={() => {
                const matched = PRESETS.find((p) => p.sourceDriver === sourceDriver && p.targetDriver === targetDriver);
                setSqlInput(matched ? matched.sampleSql : PRESETS[0].sampleSql);
              }}
            >
              填充示例 SQL
            </Button>
            <Button size="small" onClick={() => { setSqlInput(''); setFileList([]); }}>
              清空输入
            </Button>
          </Space>
        </div>

        <div
          style={{
            borderRadius: 8,
            border: `1px solid ${c.borderSubtle}`,
            overflow: 'hidden',
            background: c.bgSurface,
            display: 'flex',
            flexDirection: 'column'
          }}
        >
          <div
            style={{
              padding: '6px 12px',
              background: c.bgPanelHeader,
              borderBottom: `1px solid ${c.borderSubtle}`,
              display: 'flex',
              justifyContent: 'space-between',
              alignItems: 'center'
            }}
          >
            <Typography.Text style={{ fontSize: 12, fontWeight: 600, color: c.textPrimary }}>
              待评估 SQL 脚本 (可与上传文件合并评估)
            </Typography.Text>
            <Typography.Text style={{ fontSize: 11, color: c.textMuted }}>
              {fileList.length > 0 ? `已挂载 ${fileList.length} 个文件` : '仅评估编辑器文本'}
            </Typography.Text>
          </div>
          <div style={{ flex: 1, minHeight: 165 }}>
            <CodeMirrorEditor value={sqlInput} onChange={setSqlInput} dialect={sourceDriver} height="180px" />
          </div>
        </div>
      </div>

      {result && (
        <div
          style={{
            display: 'flex',
            flexDirection: 'column',
            gap: 10,
            padding: 12,
            borderRadius: 8,
            background: c.bgSurface,
            border: `1px solid ${c.borderSubtle}`,
            flex: 1,
            minHeight: 460
          }}
        >
          <div style={{ display: 'grid', gridTemplateColumns: 'repeat(4, minmax(150px, 1fr))', gap: 10 }}>
            <div style={{ padding: 10, borderRadius: 6, background: c.bgSubtle, border: `1px solid ${c.borderSubtle}` }}>
              <div style={{ fontSize: 12, color: c.textMuted }}>兼容度评分 ({result.overallFidelity})</div>
              <div style={{ display: 'flex', alignItems: 'center', gap: 10, marginTop: 4 }}>
                <span style={{ fontSize: 22, fontWeight: 700, color: c.textPrimary }}>
                  {result.compatibilityScore.toFixed(1)}%
                </span>
                <Progress
                  percent={Math.round(result.compatibilityScore)}
                  size="small"
                  showInfo={false}
                  style={{ flex: 1, marginBottom: 0 }}
                />
              </div>
            </div>
            <div
              onClick={() => setTierFilter((cur) => (cur === 'direct_run' ? 'all' : 'direct_run'))}
              style={{
                padding: 10,
                borderRadius: 6,
                background: tierFilter === 'direct_run' ? c.bgSelected : c.bgSubtle,
                border: `1px solid ${tierFilter === 'direct_run' ? c.accentBorder : c.borderSubtle}`,
                cursor: 'pointer'
              }}
            >
              <div style={{ fontSize: 12, color: c.textMuted }}>可直接运行</div>
              <div style={{ fontSize: 22, fontWeight: 700, color: c.success }}>{result.directRunCount}</div>
            </div>
            <div
              onClick={() => setTierFilter((cur) => (cur === 'auto_rewritten' ? 'all' : 'auto_rewritten'))}
              style={{
                padding: 10,
                borderRadius: 6,
                background: tierFilter === 'auto_rewritten' ? c.bgSelected : c.bgSubtle,
                border: `1px solid ${tierFilter === 'auto_rewritten' ? c.accentBorder : c.borderSubtle}`,
                cursor: 'pointer'
              }}
            >
              <div style={{ fontSize: 12, color: c.textMuted }}>自动改写</div>
              <div style={{ fontSize: 22, fontWeight: 700, color: c.accentText }}>{result.autoRewrittenCount}</div>
            </div>
            <div
              onClick={() => setTierFilter((cur) => (cur === 'manual_review' ? 'all' : 'manual_review'))}
              style={{
                padding: 10,
                borderRadius: 6,
                background: tierFilter === 'manual_review' ? c.bgSelected : c.bgSubtle,
                border: `1px solid ${tierFilter === 'manual_review' ? c.accentBorder : c.borderSubtle}`,
                cursor: 'pointer'
              }}
            >
              <div style={{ fontSize: 12, color: c.textMuted }}>需人工复核</div>
              <div style={{ fontSize: 22, fontWeight: 700, color: c.warning }}>{result.manualReviewCount}</div>
            </div>
          </div>

          <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
            <Space wrap size={6}>
              <Typography.Text style={{ fontSize: 12, color: c.textSecondary }}>
                保真度分布：Exact {result.fidelityCounts.exact} / Equivalent {result.fidelityCounts.equivalent} / Approx{' '}
                {result.fidelityCounts.approximate} / Manual {result.fidelityCounts.manualReview} / Unsupported{' '}
                {result.fidelityCounts.unsupported}
              </Typography.Text>
              {result.categoryBreakdown.map((cat) => (
                <Tag
                  key={cat.category}
                  color={categoryFilter === cat.category ? 'blue' : undefined}
                  style={{ cursor: 'pointer' }}
                  onClick={() => setCategoryFilter((cur) => (cur === cat.category ? '' : cat.category))}
                >
                  {cat.category} ({cat.count})
                </Tag>
              ))}
            </Space>

            <Space wrap size={8}>
              <AssetSelect
                assets={dbAssets}
                showEnv={false}
                allowClear
                style={{ width: 200 }}
                size="small"
                placeholder="工单目标数据源"
                value={targetAssetId || undefined}
                onChange={(v) => setTargetAssetId(v || '')}
              />
              <Button
                size="small"
                icon={<DownloadOutlined />}
                onClick={() =>
                  downloadTextFile(`migrated_${result.sourceDialect}_to_${result.targetDialect}.sql`, result.combinedTargetSql, 'text/plain')
                }
              >
                导出改写 SQL
              </Button>
              <Button
                size="small"
                icon={<DownloadOutlined />}
                onClick={() =>
                  downloadTextFile(
                    `sql_assessment_${result.sourceDialect}_to_${result.targetDialect}.html`,
                    buildBatchAssessmentHtml(result, c.bgCanvas, c.bgSurface, c.textPrimary, c.border),
                    'text/html'
                  )
                }
              >
                导出 HTML 报告
              </Button>
              <Button
                size="small"
                icon={<CodeOutlined />}
                onClick={() =>
                  onOpenInQuery(result.combinedTargetSql, `改写结果 (${result.targetDialect})`, targetAssetId || undefined)
                }
              >
                在查询页打开
              </Button>
              <Button
                size="small"
                type="primary"
                icon={<SendOutlined />}
                onClick={() =>
                  openTicketModal({
                    sql: result.combinedTargetSql,
                    assetId: targetAssetId || undefined,
                    kind: inferChangeTicketKind(result.combinedTargetSql),
                    title: `异构 SQL 迁移 (${result.sourceDialect} -> ${result.targetDialect})`
                  })
                }
              >
                提交变更工单
              </Button>
            </Space>
          </div>

          <Tabs
            size="small"
            style={{ flex: 1 }}
            items={[
              {
                key: 'statements',
                label: `语句明细 (${filteredItems.length}/${result.items.length})`,
                children: (
                  <div style={{ height: 420 }}>
                    <SplitPane
                      direction="horizontal"
                      storageKey="quesail_sql_assess_split"
                      defaultRatio={0.34}
                      minFirstPx={240}
                      minSecondPx={340}
                      first={
                        <div style={{ display: 'flex', flexDirection: 'column', gap: 8, paddingRight: 8, height: '100%' }}>
                          <Space size={6} style={{ width: '100%' }}>
                            <Input.Search
                              size="small"
                              allowClear
                              placeholder="搜索文件名或 SQL 片段"
                              value={searchText}
                              onChange={(e) => setSearchText(e.target.value)}
                            />
                            <Select
                              size="small"
                              style={{ width: 118 }}
                              value={tierFilter}
                              onChange={setTierFilter}
                              options={[
                                { label: '全部级别', value: 'all' },
                                { label: '可直接运行', value: 'direct_run' },
                                { label: '自动改写', value: 'auto_rewritten' },
                                { label: '需人工复核', value: 'manual_review' }
                              ]}
                            />
                          </Space>
                          <div style={{ flex: 1, overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 6 }}>
                            {filteredItems.map((it) => {
                              const selected = activeItem?.index === it.index;
                              return (
                                <div
                                  key={it.index}
                                  onClick={() => setSelectedIndex(it.index)}
                                  style={{
                                    padding: 8,
                                    borderRadius: 6,
                                    cursor: 'pointer',
                                    background: selected ? c.bgSelected : c.bgSubtle,
                                    border: `1px solid ${selected ? c.accentBorder : c.borderSubtle}`
                                  }}
                                >
                                  <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', gap: 6 }}>
                                    <Typography.Text strong style={{ fontSize: 12, color: c.textPrimary }} ellipsis>
                                      {it.fileName} #{it.statement}
                                    </Typography.Text>
                                    {renderTierTag(it.tier)}
                                  </div>
                                  <Typography.Text
                                    style={{
                                      display: 'block',
                                      fontSize: 11,
                                      color: c.textMuted,
                                      fontFamily: 'monospace',
                                      marginTop: 4
                                    }}
                                    ellipsis
                                  >
                                    {it.sourceSql}
                                  </Typography.Text>
                                </div>
                              );
                            })}
                          </div>
                        </div>
                      }
                      second={
                        activeItem ? (
                          <div style={{ display: 'flex', flexDirection: 'column', gap: 10, paddingLeft: 10, height: '100%', overflow: 'auto' }}>
                            <div style={{ display: 'flex', justifyContent: 'space-between', alignItems: 'center', flexWrap: 'wrap', gap: 8 }}>
                              <Space size={6}>
                                <Typography.Text strong style={{ color: c.textPrimary }}>
                                  {activeItem.fileName} · 语句 #{activeItem.statement}
                                </Typography.Text>
                                {renderTierTag(activeItem.tier)}
                                {renderFidelityTag(activeItem.fidelityLevel)}
                                <Tag>{activeItem.disposition}</Tag>
                              </Space>
                              <Button
                                size="small"
                                icon={<CodeOutlined />}
                                onClick={() =>
                                  onOpenInQuery(
                                    activeItem.targetSql,
                                    `${activeItem.fileName} #${activeItem.statement}`,
                                    targetAssetId || undefined
                                  )
                                }
                              >
                                在查询页打开此语句
                              </Button>
                            </div>

                            <div style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 8 }}>
                              <div style={{ border: `1px solid ${c.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
                                <div style={{ padding: '4px 8px', background: c.bgPanelHeader, fontSize: 11, color: c.textSecondary }}>
                                  源 SQL ({result.sourceDialect})
                                </div>
                                <CodeMirrorEditor value={activeItem.sourceSql} dialect={sourceDriver} readOnly height="145px" />
                              </div>
                              <div style={{ border: `1px solid ${c.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
                                <div style={{ padding: '4px 8px', background: c.bgPanelHeader, fontSize: 11, color: c.textSecondary }}>
                                  改写目标 SQL ({result.targetDialect})
                                </div>
                                <CodeMirrorEditor value={activeItem.targetSql} dialect={targetDriver} readOnly height="145px" />
                              </div>
                            </div>

                            {activeItem.diffLines.length > 0 && (
                              <div style={{ border: `1px solid ${c.borderSubtle}`, borderRadius: 6, overflow: 'hidden' }}>
                                <div style={{ padding: '4px 8px', background: c.bgPanelHeader, fontSize: 11, color: c.textSecondary }}>
                                  行级差异对比
                                </div>
                                <div style={{ maxHeight: 140, overflow: 'auto', fontFamily: 'monospace', fontSize: 11 }}>
                                  {activeItem.diffLines.map((line, idx) => {
                                    const bg = line.kind !== 'context' ? ed.diffHighlightBg : c.bgSurface;
                                    return (
                                      <div
                                        key={idx}
                                        style={{
                                          display: 'grid',
                                          gridTemplateColumns: '36px 1fr 36px 1fr',
                                          background: bg,
                                          borderBottom: `1px solid ${c.borderSubtle}`,
                                          padding: '2px 6px',
                                          gap: 6
                                        }}
                                      >
                                        <span style={{ color: c.textMuted }}>{line.sourceLine || ''}</span>
                                        <span style={{ whiteSpace: 'pre-wrap', wordBreak: 'break-word' }}>{line.sourceText}</span>
                                        <span style={{ color: c.textMuted }}>{line.targetLine || ''}</span>
                                        <span style={{ whiteSpace: 'pre-wrap', wordBreak: 'break-word' }}>{line.targetText}</span>
                                      </div>
                                    );
                                  })}
                                </div>
                              </div>
                            )}

                            {(activeItem.changes.length > 0 || activeItem.fidelityEntries.length > 0 || activeItem.diagnostics.length > 0) && (
                              <div style={{ display: 'flex', flexDirection: 'column', gap: 6 }}>
                                {activeItem.changes.map((chg, idx) => (
                                  <div
                                    key={`c-${idx}`}
                                    style={{
                                      padding: '6px 10px',
                                      borderRadius: 6,
                                      background: c.bgSubtle,
                                      border: `1px solid ${c.borderSubtle}`,
                                      fontSize: 12
                                    }}
                                  >
                                    <Tag color="blue">{chg.kind || 'rewrite'}</Tag>
                                    <code>{chg.before}</code> → <code>{chg.after}</code>
                                  </div>
                                ))}
                                {activeItem.fidelityEntries.map((fe, idx) => (
                                  <div
                                    key={`f-${idx}`}
                                    style={{
                                      padding: '6px 10px',
                                      borderRadius: 6,
                                      background: c.bgSubtle,
                                      border: `1px solid ${c.borderSubtle}`,
                                      fontSize: 12
                                    }}
                                  >
                                    {renderFidelityTag(fe.level)}
                                    <Tag>{fe.category}</Tag>
                                    <span style={{ color: c.textPrimary }}>{fe.detail || `${fe.sourceConstruct} -> ${fe.targetConstruct}`}</span>
                                  </div>
                                ))}
                                {activeItem.diagnostics.map((d, idx) => (
                                  <Alert
                                    key={`d-${idx}`}
                                    type={d.severity === 'error' ? 'error' : d.severity === 'warning' ? 'warning' : 'info'}
                                    showIcon
                                    message={`L${d.line}:${d.column} ${d.message}`}
                                  />
                                ))}
                              </div>
                            )}
                          </div>
                        ) : (
                          <Empty description="暂无匹配过滤条件的 SQL 语句" />
                        )
                      }
                    />
                  </div>
                )
              },
              ...(result.topological
                ? [
                    {
                      key: 'topological',
                      label: `拓扑依赖编排 (${result.topological.stages.length})`,
                      children: (
                        <div style={{ display: 'flex', flexDirection: 'column', gap: 8 }}>
                          <Space wrap>
                            <Tag color={result.topological.ok ? 'success' : 'warning'}>
                              编排状态: {result.topological.ok ? '通过' : '存在需关注项'}
                            </Tag>
                            <Tag color={result.topological.targetValidated ? 'success' : 'default'}>
                              目标方言校验: {result.topological.targetValidated ? '通过' : '部分未校验'}
                            </Tag>
                            {result.topological.cyclicForeignKeysDeferred && <Tag color="gold">已自动延迟循环外键约束</Tag>}
                          </Space>
                          {result.topological.stages.map((st, idx) => (
                            <div
                              key={idx}
                              style={{
                                padding: 8,
                                borderRadius: 6,
                                background: c.bgSubtle,
                                border: `1px solid ${c.borderSubtle}`
                              }}
                            >
                              <Space style={{ marginBottom: 4 }}>
                                <Tag color="blue">{st.stage}</Tag>
                                <Typography.Text strong>{st.objectName || `#${idx + 1}`}</Typography.Text>
                                {st.deferredForeignKey && <Tag color="gold">Deferred FK</Tag>}
                                {renderFidelityTag(st.fidelityLevel)}
                              </Space>
                              <pre style={{ margin: 0, fontSize: 11, whiteSpace: 'pre-wrap' }}>{st.targetSql}</pre>
                            </div>
                          ))}
                        </div>
                      )
                    }
                  ]
                : [])
            ]}
          />
        </div>
      )}
    </div>
  );
};
