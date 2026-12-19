import type { AssetItem, DbMonitorSnapshot, InspectionFinding, InspectionReport, SlowSqlEntry } from '../types/api';
import { buildStyledDocxBlob, wCalloutBox, wHeading1, wPara, wRun, wTable, type WTableRow } from './docxBuilder';

export interface InspectionExportInput {
  report: InspectionReport;
  asset?: AssetItem | null;
  historyReports?: InspectionReport[];
  monitor?: DbMonitorSnapshot | null;
  slowList?: SlowSqlEntry[];
}

const CATEGORY_ORDER = [
  'configuration',
  'performance',
  'locks_sessions',
  'storage_bloat',
  'security_compliance'
] as const;

export const DIAGNOSTIC_CATEGORY_LABEL: Record<string, string> = {
  configuration: '参数配置',
  performance: '查询性能',
  locks_sessions: '锁与会话',
  storage_bloat: '存储与膨胀',
  security_compliance: '安全合规'
};

const ENV_LABEL: Record<string, string> = {
  prod: '生产 (PROD)',
  staging: '预发 (STAGING)',
  test: '测试 (TEST)',
  dev: '开发 (DEV)'
};

function htmlEsc(value: string): string {
  return String(value ?? '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

function mdCell(value: string): string {
  return String(value ?? '').replace(/\|/g, '\\|').replace(/\r?\n/g, ' ').trim() || '-';
}

function pad2(n: number): string {
  return String(n).padStart(2, '0');
}

function formatDateTime(ms: number): string {
  const d = new Date(ms);
  return `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())} ${pad2(d.getHours())}:${pad2(d.getMinutes())}:${pad2(d.getSeconds())}`;
}

function formatFileStamp(ms: number): string {
  const d = new Date(ms);
  return `${d.getFullYear()}${pad2(d.getMonth() + 1)}${pad2(d.getDate())}-${pad2(d.getHours())}${pad2(d.getMinutes())}`;
}

function computeReportMeta(input: InspectionExportInput) {
  const { report, asset } = input;
  const findings: InspectionFinding[] = Array.isArray(report.findings) ? report.findings : [];
  const score = Math.max(0, Math.min(100, Math.round(Number(report.score || 0))));
  const grade =
    score >= 90
      ? { label: '优秀', color: '#059669', fill: 'ECFDF5', hex: '059669' }
      : score >= 75
        ? { label: '良好', color: '#2563EB', fill: 'EFF6FF', hex: '2563EB' }
        : score >= 60
          ? { label: '需关注', color: '#D97706', fill: 'FFFBEB', hex: 'D97706' }
          : { label: '高风险', color: '#DC2626', fill: 'FEF2F2', hex: 'DC2626' };

  const critical = findings.filter((f) => f.severity === 'critical').length;
  const warning = findings.filter((f) => f.severity === 'warning').length;
  const info = findings.filter((f) => f.severity !== 'critical' && f.severity !== 'warning').length;
  const assetName = report.assetName || asset?.assetName || report.assetId;
  const driver = (report.driver || asset?.driverKey || 'sql').toUpperCase();
  const envLabel = ENV_LABEL[asset?.envTier || ''] || (asset?.envTier || '-').toUpperCase();
  const capturedStr = formatDateTime(report.capturedMs || Date.now());
  const safeSlug = assetName.replace(/[^a-zA-Z0-9\u4e00-\u9fa5_-]+/g, '-').replace(/^-+|-+$/g, '') || 'database';
  const fileBase = `quesail-health-report-${safeSlug}-${formatFileStamp(report.capturedMs || Date.now())}`;

  const dimensions = CATEGORY_ORDER.map((cat) => {
    const items = findings.filter((f) => f.category === cat);
    const cCount = items.filter((f) => f.severity === 'critical').length;
    const wCount = items.filter((f) => f.severity === 'warning').length;
    const iCount = items.length - cCount - wCount;
    const status = cCount > 0 ? '严重' : wCount > 0 ? '警告' : '健康';
    const statusHex = cCount > 0 ? 'DC2626' : wCount > 0 ? 'D97706' : '059669';
    const statusFill = cCount > 0 ? 'FEF2F2' : wCount > 0 ? 'FFFBEB' : 'ECFDF5';
    return { cat, label: DIAGNOSTIC_CATEGORY_LABEL[cat], total: items.length, critical: cCount, warning: wCount, info: iCount, status, statusHex, statusFill };
  });

  const history = (input.historyReports || [])
    .filter((r) => r.assetId === report.assetId)
    .slice(0, 8)
    .reverse();

  return { findings, score, grade, critical, warning, info, assetName, driver, envLabel, capturedStr, fileBase, dimensions, history };
}

function downloadBlob(blob: Blob, filename: string): void {
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
  window.setTimeout(() => URL.revokeObjectURL(url), 1000);
}

// ---------------- 1. Markdown Export ----------------

export function buildInspectionMarkdown(input: InspectionExportInput): string {
  const m = computeReportMeta(input);
  const filledBlocks = Math.round(m.score / 10);
  const scoreBar = `${'█'.repeat(filledBlocks)}${'░'.repeat(10 - filledBlocks)}`;
  const lines: string[] = [
    `# Quesail 数据库健康巡检报告`,
    ``,
    `> **目标资产**：\`${m.assetName}\` ｜ **引擎**：\`${m.driver}\` ｜ **环境**：\`${m.envLabel}\` ｜ **等级**：**${m.grade.label}**`,
    `> **综合评分**：\`${scoreBar}\` **${m.score} / 100**`,
    ``,
    `## 一、报告概览`,
    ``,
    `| 项目 | 值 | 项目 | 值 |`,
    `| :--- | :--- | :--- | :--- |`,
    `| 资产名称 | ${mdCell(m.assetName)} | 数据库引擎 | ${mdCell(m.driver)} |`,
    `| 环境层级 | ${mdCell(m.envLabel)} | 综合评分 | **${m.score} / 100** (${m.grade.label}) |`,
    `| 巡检时间 | ${m.capturedStr} | 触发人员 | ${mdCell(input.report.triggeredBy || '-')} |`,
    `| 严重 / 警告 / 提示 | ${m.critical} / ${m.warning} / ${m.info} | 检查项总数 | ${m.findings.length} |`,
    ``,
    `> **核心结论**：${input.report.summaryTxt || '本次巡检已完成五大维度健康指标采集。'}`,
    ``,
    `## 二、五大维度健康分布`,
    ``,
    `| 巡检维度 | 检查项数 | 严重 (Critical) | 警告 (Warning) | 提示 (Info) | 维度状态 |`,
    `| :--- | :---: | :---: | :---: | :---: | :---: |`,
    ...m.dimensions.map((d) => `| ${d.label} | ${d.total} | ${d.critical} | ${d.warning} | ${d.info} | **${d.status}** |`),
    ``
  ];

  if (m.history.length >= 2) {
    lines.push(
      `## 三、历史巡检评分趋势`,
      ``,
      `| 巡检时间 | 评分 | 摘要 |`,
      `| :--- | :---: | :--- |`,
      ...m.history.map((r) => `| ${formatDateTime(r.capturedMs)} | **${r.score} / 100** | ${mdCell(r.summaryTxt)} |`),
      ``
    );
  }

  const sectionNum = m.history.length >= 2 ? '四' : '三';
  lines.push(`## ${sectionNum}、巡检发现明细`, ``);
  if (m.findings.length === 0) {
    lines.push(`本次巡检未发现异常项，数据库状态良好。`, ``);
  } else {
    const groups: Array<{ title: string; list: InspectionFinding[] }> = [
      { title: '严重问题（CRITICAL）', list: m.findings.filter((f) => f.severity === 'critical') },
      { title: '告警项（WARNING）', list: m.findings.filter((f) => f.severity === 'warning') },
      { title: '提示与通过项（INFO）', list: m.findings.filter((f) => f.severity !== 'critical' && f.severity !== 'warning') }
    ];
    for (const g of groups) {
      if (g.list.length === 0) continue;
      lines.push(`### ${g.title} (${g.list.length})`, ``);
      g.list.forEach((f, idx) => {
        const cat = DIAGNOSTIC_CATEGORY_LABEL[f.category] || f.category || '其他';
        lines.push(
          `#### ${idx + 1}. [${cat}] ${f.title}`,
          ``,
          `- **当前值**：\`${f.metricValue || '-'}\``,
          `- **详情说明**：${f.detail || '-'}`,
          `- **优化建议**：${f.recommendation || '-'}`,
          ``
        );
      });
    }
  }

  if (input.monitor) {
    const mt = input.monitor.metrics;
    lines.push(
      `## 附录 A：实时监控快照`,
      ``,
      `| 活跃连接数 | 执行中查询 | QPS 估算 | 缓存命中率 | 阻塞会话 |`,
      `| :---: | :---: | :---: | :---: | :---: |`,
      `| ${mt.activeConnections} | ${mt.activeQueries} | ${mt.qpsEstimate} | ${mt.bufferHitRatio}% | ${mt.blockedSessions} |`,
      ``
    );
  }

  const topSlow = (input.slowList || []).slice(0, 5);
  if (topSlow.length > 0) {
    lines.push(
      `## 附录 B：Top ${topSlow.length} 慢 SQL 摘要`,
      ``,
      `| # | SQL 指纹 | 执行次数 | 平均耗时 (ms) | 最大耗时 (ms) | 扫描行数 |`,
      `| :---: | :--- | :---: | :---: | :---: | :---: |`,
      ...topSlow.map((s, i) => `| ${i + 1} | \`${mdCell(s.sqlDigest).slice(0, 80)}\` | ${s.execCount} | ${s.avgTimeMs} | ${s.maxTimeMs} | ${s.rowsExamined} |`),
      ``
    );
  }

  lines.push(`---`, `*报告由 Quesail 数据库巡检监控平台自动生成 · ${m.capturedStr}*`, ``);
  return lines.join('\n');
}

export function exportInspectionMarkdown(input: InspectionExportInput): string {
  const m = computeReportMeta(input);
  const md = buildInspectionMarkdown(input);
  downloadBlob(new Blob([md], { type: 'text/markdown;charset=utf-8' }), `${m.fileBase}.md`);
  return `${m.fileBase}.md`;
}

// ---------------- 2. Vector A4 HTML / PDF Export ----------------

export function buildInspectionPrintHtml(input: InspectionExportInput): string {
  const m = computeReportMeta(input);
  const radius = 38;
  const circum = 2 * Math.PI * radius;
  const dashOffset = circum * (1 - m.score / 100);

  const trendSvg =
    m.history.length >= 2
      ? (() => {
          const pts = m.history.map((r, i) => {
            const x = 32 + (i / (m.history.length - 1)) * 520;
            const y = 100 - (Math.max(0, Math.min(100, r.score)) / 100) * 76;
            return { x, y, r };
          });
          const poly = pts.map((p) => `${p.x.toFixed(1)},${p.y.toFixed(1)}`).join(' ');
          const area = `32,108 ${poly} ${pts[pts.length - 1].x.toFixed(1)},108`;
          return `<div class="card section">
            <div class="section-title">历史巡检评分趋势</div>
            <svg viewBox="0 0 584 132" width="100%" height="132" xmlns="http://www.w3.org/2000/svg">
              <defs>
                <linearGradient id="scoreGrad" x1="0" y1="0" x2="0" y2="1">
                  <stop offset="0%" stop-color="#2563EB" stop-opacity="0.24"/>
                  <stop offset="100%" stop-color="#2563EB" stop-opacity="0.01"/>
                </linearGradient>
              </defs>
              <line x1="32" y1="24" x2="552" y2="24" stroke="#E2E8F0" stroke-dasharray="3,3"/>
              <line x1="32" y1="62" x2="552" y2="62" stroke="#E2E8F0" stroke-dasharray="3,3"/>
              <line x1="32" y1="100" x2="552" y2="100" stroke="#CBD5E1"/>
              <text x="6" y="28" font-size="9" fill="#64748B">100</text>
              <text x="12" y="66" font-size="9" fill="#64748B">50</text>
              <text x="18" y="104" font-size="9" fill="#64748B">0</text>
              <polygon points="${area}" fill="url(#scoreGrad)"/>
              <polyline points="${poly}" fill="none" stroke="#2563EB" stroke-width="2.4" stroke-linejoin="round" stroke-linecap="round"/>
              ${pts
                .map(
                  (p) => `<circle cx="${p.x.toFixed(1)}" cy="${p.y.toFixed(1)}" r="3.6" fill="#FFFFFF" stroke="#2563EB" stroke-width="2"/>
                  <text x="${p.x.toFixed(1)}" y="${(p.y - 8).toFixed(1)}" font-size="9.5" font-weight="600" text-anchor="middle" fill="#1E293B">${p.r.score}</text>
                  <text x="${p.x.toFixed(1)}" y="122" font-size="8.5" text-anchor="middle" fill="#64748B">${htmlEsc(formatDateTime(p.r.capturedMs).slice(5, 16))}</text>`
                )
                .join('')}
            </svg>
          </div>`;
        })()
      : '';

  const findingsHtml =
    m.findings.length === 0
      ? `<div class="empty-box">本次巡检未发现异常项，数据库整体运行健康。</div>`
      : m.findings
          .map((f) => {
            const sev = (f.severity || 'info').toLowerCase();
            const sevCls = sev === 'critical' ? 'sev-critical' : sev === 'warning' ? 'sev-warning' : 'sev-info';
            const cat = DIAGNOSTIC_CATEGORY_LABEL[f.category] || f.category || '其他';
            return `<div class="finding ${sevCls}">
              <div class="finding-head">
                <div class="finding-title-wrap">
                  <span class="pill ${sevCls}">${htmlEsc(sev.toUpperCase())}</span>
                  <span class="pill pill-cat">${htmlEsc(cat)}</span>
                  <span class="finding-title">${htmlEsc(f.title)}</span>
                </div>
                <span class="metric-chip">${htmlEsc(f.metricValue || '-')}</span>
              </div>
              <div class="finding-body">${htmlEsc(f.detail || '-')}</div>
              <div class="finding-rec"><strong>优化建议：</strong>${htmlEsc(f.recommendation || '-')}</div>
            </div>`;
          })
          .join('');

  const topSlow = (input.slowList || []).slice(0, 5);
  const appendixHtml =
    input.monitor || topSlow.length > 0
      ? `<div class="section page-break-avoid">
          <div class="section-title">附录：运行态指标与慢 SQL 摘要</div>
          ${
            input.monitor
              ? `<div class="kpi-grid kpi-5">
                  <div class="kpi"><div class="kpi-num">${input.monitor.metrics.activeConnections}</div><div class="kpi-lbl">活跃连接数</div></div>
                  <div class="kpi"><div class="kpi-num">${input.monitor.metrics.activeQueries}</div><div class="kpi-lbl">执行中查询</div></div>
                  <div class="kpi"><div class="kpi-num">${input.monitor.metrics.qpsEstimate}</div><div class="kpi-lbl">QPS 估算</div></div>
                  <div class="kpi"><div class="kpi-num">${input.monitor.metrics.bufferHitRatio}%</div><div class="kpi-lbl">缓存命中率</div></div>
                  <div class="kpi"><div class="kpi-num" style="color:${input.monitor.metrics.blockedSessions > 0 ? '#DC2626' : '#0F172A'}">${input.monitor.metrics.blockedSessions}</div><div class="kpi-lbl">阻塞会话</div></div>
                </div>`
              : ''
          }
          ${
            topSlow.length > 0
              ? `<table class="data-table" style="margin-top:10px;">
                  <thead><tr><th style="width:32px">#</th><th>SQL 指纹</th><th style="width:68px">次数</th><th style="width:82px">平均(ms)</th><th style="width:82px">最大(ms)</th><th style="width:82px">扫描行</th></tr></thead>
                  <tbody>${topSlow
                    .map(
                      (s, i) => `<tr><td>${i + 1}</td><td class="mono">${htmlEsc(s.sqlDigest.slice(0, 96))}</td><td>${s.execCount}</td><td>${s.avgTimeMs}</td><td>${s.maxTimeMs}</td><td>${s.rowsExamined}</td></tr>`
                    )
                    .join('')}</tbody>
                </table>`
              : ''
          }
        </div>`
      : '';

  return `<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8"/>
<title>${htmlEsc(m.fileBase)}</title>
<style>
  @page { size: A4 portrait; margin: 13mm 14mm; }
  * { box-sizing: border-box; -webkit-print-color-adjust: exact !important; print-color-adjust: exact !important; }
  body {
    margin: 0; padding: 0; background: #F8FAFC; color: #1E293B;
    font-family: -apple-system, BlinkMacSystemFont, "PingFang SC", "Hiragino Sans GB", "Microsoft YaHei", "Segoe UI", sans-serif;
    font-size: 12px; line-height: 1.55;
  }
  .page { max-width: 790px; margin: 0 auto; background: #FFFFFF; padding: 20px 24px 28px; }
  @media print { body { background: #FFFFFF; } .page { max-width: none; padding: 0; } }
  .cover {
    display: flex; justify-content: space-between; align-items: center; gap: 18px;
    background: linear-gradient(135deg, #0F172A 0%, #1E3A5F 68%, #1E40AF 100%);
    color: #FFFFFF; border-radius: 10px; padding: 22px 24px; margin-bottom: 14px;
  }
  .cover-eyebrow { font-size: 10px; letter-spacing: 1.4px; text-transform: uppercase; color: #93C5FD; margin-bottom: 6px; font-weight: 600; }
  .cover-title { font-size: 21px; font-weight: 700; margin: 0 0 10px; letter-spacing: 0.2px; }
  .cover-pills { display: flex; flex-wrap: wrap; gap: 6px; }
  .cover-pill { background: rgba(255,255,255,0.14); border: 1px solid rgba(255,255,255,0.22); border-radius: 999px; padding: 2px 10px; font-size: 10.5px; color: #F1F5F9; }
  .ring-wrap { position: relative; width: 96px; height: 96px; flex-shrink: 0; }
  .ring-center { position: absolute; inset: 0; display: flex; flex-direction: column; align-items: center; justify-content: center; }
  .ring-score { font-size: 25px; font-weight: 800; line-height: 1; }
  .ring-grade { font-size: 10px; color: #E2E8F0; margin-top: 3px; font-weight: 600; }
  .kpi-grid { display: grid; grid-template-columns: repeat(4, 1fr); gap: 10px; margin-bottom: 12px; }
  .kpi-5 { grid-template-columns: repeat(5, 1fr); }
  .kpi { background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 8px; padding: 10px 12px; text-align: center; }
  .kpi-num { font-size: 20px; font-weight: 700; color: #0F172A; line-height: 1.2; }
  .kpi-lbl { font-size: 10.5px; color: #64748B; margin-top: 2px; }
  .callout {
    background: #EFF6FF; border-left: 4px solid #2563EB; border-radius: 0 8px 8px 0;
    padding: 10px 14px; margin-bottom: 14px; color: #1E3A8A; font-size: 11.8px;
  }
  .section { margin-bottom: 14px; }
  .card { border: 1px solid #E2E8F0; border-radius: 8px; padding: 12px 14px; background: #FFFFFF; }
  .section-title { font-size: 13px; font-weight: 700; color: #0F172A; border-bottom: 2px solid #2563EB; padding-bottom: 4px; margin-bottom: 10px; }
  .dim-grid { display: grid; grid-template-columns: repeat(5, 1fr); gap: 8px; }
  .dim-box { border: 1px solid #E2E8F0; border-radius: 6px; padding: 8px 10px; background: #F8FAFC; }
  .dim-name { font-size: 11px; font-weight: 600; color: #334155; }
  .dim-val { font-size: 16px; font-weight: 700; margin: 2px 0; }
  .dim-bar { height: 5px; background: #E2E8F0; border-radius: 999px; overflow: hidden; margin-top: 4px; }
  .dim-fill { height: 100%; border-radius: 999px; }
  .dim-meta { font-size: 9.5px; color: #64748B; margin-top: 4px; }
  .finding { border: 1px solid #E2E8F0; border-left-width: 4px; border-radius: 6px; padding: 9px 12px; margin-bottom: 8px; background: #FFFFFF; break-inside: avoid; page-break-inside: avoid; }
  .finding.sev-critical { border-left-color: #DC2626; background: #FEFDFD; }
  .finding.sev-warning { border-left-color: #D97706; background: #FFFDF9; }
  .finding.sev-info { border-left-color: #2563EB; }
  .finding-head { display: flex; justify-content: space-between; align-items: center; gap: 8px; margin-bottom: 4px; }
  .finding-title-wrap { display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
  .finding-title { font-weight: 700; color: #0F172A; font-size: 12px; }
  .pill { display: inline-block; padding: 1px 7px; border-radius: 999px; font-size: 9.5px; font-weight: 700; }
  .pill.sev-critical { background: #FEE2E2; color: #B91C1C; }
  .pill.sev-warning { background: #FEF3C7; color: #B45309; }
  .pill.sev-info { background: #DBEAFE; color: #1D4ED8; }
  .pill-cat { background: #F1F5F9; color: #475569; font-weight: 600; }
  .metric-chip { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 10.5px; background: #F1F5F9; border: 1px solid #E2E8F0; border-radius: 4px; padding: 1px 6px; color: #0F172A; }
  .finding-body { color: #334155; font-size: 11.2px; margin-bottom: 4px; }
  .finding-rec { background: #F8FAFC; border-radius: 4px; padding: 5px 8px; font-size: 11px; color: #1E293B; }
  .data-table { width: 100%; border-collapse: collapse; font-size: 10.5px; }
  .data-table th { background: #0F172A; color: #FFFFFF; padding: 6px 8px; text-align: left; font-weight: 600; }
  .data-table td { border-bottom: 1px solid #E2E8F0; padding: 6px 8px; vertical-align: top; }
  .data-table tr:nth-child(even) td { background: #F8FAFC; }
  .mono { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; word-break: break-all; }
  .empty-box { padding: 18px; text-align: center; background: #F0FDF4; border: 1px solid #BBF7D0; color: #166534; border-radius: 6px; font-weight: 600; }
  .page-break-avoid { break-inside: avoid; page-break-inside: avoid; }
  .footer { margin-top: 18px; padding-top: 8px; border-top: 1px solid #E2E8F0; display: flex; justify-content: space-between; font-size: 10px; color: #64748B; }
</style>
</head>
<body>
<div class="page">
  <div class="cover">
    <div>
      <div class="cover-eyebrow">Quesail Database Health Inspection Report</div>
      <h1 class="cover-title">${htmlEsc(m.assetName)} 健康巡检报告</h1>
      <div class="cover-pills">
        <span class="cover-pill">引擎: ${htmlEsc(m.driver)}</span>
        <span class="cover-pill">环境: ${htmlEsc(m.envLabel)}</span>
        <span class="cover-pill">时间: ${htmlEsc(m.capturedStr)}</span>
        <span class="cover-pill">触发人: ${htmlEsc(input.report.triggeredBy || '-')}</span>
      </div>
    </div>
    <div class="ring-wrap">
      <svg viewBox="0 0 96 96" width="96" height="96">
        <circle cx="48" cy="48" r="${radius}" fill="none" stroke="rgba(255,255,255,0.2)" stroke-width="8"/>
        <circle cx="48" cy="48" r="${radius}" fill="none" stroke="${m.grade.color}" stroke-width="8"
          stroke-linecap="round" stroke-dasharray="${circum.toFixed(1)}" stroke-dashoffset="${dashOffset.toFixed(1)}"
          transform="rotate(-90 48 48)"/>
      </svg>
      <div class="ring-center">
        <span class="ring-score">${m.score}</span>
        <span class="ring-grade">${htmlEsc(m.grade.label)}</span>
      </div>
    </div>
  </div>

  <div class="kpi-grid">
    <div class="kpi"><div class="kpi-num" style="color:${m.grade.color}">${m.score}<span style="font-size:12px;color:#64748B"> / 100</span></div><div class="kpi-lbl">综合健康评分</div></div>
    <div class="kpi"><div class="kpi-num" style="color:${m.critical > 0 ? '#DC2626' : '#059669'}">${m.critical}</div><div class="kpi-lbl">严重问题 (Critical)</div></div>
    <div class="kpi"><div class="kpi-num" style="color:${m.warning > 0 ? '#D97706' : '#059669'}">${m.warning}</div><div class="kpi-lbl">告警项 (Warning)</div></div>
    <div class="kpi"><div class="kpi-num" style="color:#2563EB">${m.info}</div><div class="kpi-lbl">提示与通过 (Info)</div></div>
  </div>

  <div class="callout"><strong>执行摘要：</strong>${htmlEsc(input.report.summaryTxt || '本次健康巡检已完成五大维度指标评估，请重点关注以下严重与告警项。')}</div>

  <div class="section page-break-avoid">
    <div class="section-title">五大维度健康分布</div>
    <div class="dim-grid">
      ${m.dimensions
        .map((d) => {
          const pct = d.critical > 0 ? 35 : d.warning > 0 ? 70 : 100;
          return `<div class="dim-box">
            <div class="dim-name">${htmlEsc(d.label)}</div>
            <div class="dim-val" style="color:#${d.statusHex}">${d.status}</div>
            <div class="dim-bar"><div class="dim-fill" style="width:${pct}%;background:#${d.statusHex}"></div></div>
            <div class="dim-meta">共 ${d.total} 项 · 严${d.critical}/警${d.warning}</div>
          </div>`;
        })
        .join('')}
    </div>
  </div>

  ${trendSvg}

  <div class="section">
    <div class="section-title">巡检发现明细（共 ${m.findings.length} 项）</div>
    ${findingsHtml}
  </div>

  ${appendixHtml}

  <div class="footer">
    <span>Quesail 数据库巡检监控平台 · 自动生成报告</span>
    <span>资产：${htmlEsc(m.assetName)} · ${htmlEsc(m.capturedStr)}</span>
  </div>
</div>
</body>
</html>`;
}

export function exportInspectionPdf(input: InspectionExportInput): string {
  const m = computeReportMeta(input);
  const html = buildInspectionPrintHtml(input);
  const iframe = document.createElement('iframe');
  iframe.style.position = 'fixed';
  iframe.style.right = '0';
  iframe.style.bottom = '0';
  iframe.style.width = '0';
  iframe.style.height = '0';
  iframe.style.border = '0';
  iframe.setAttribute('aria-hidden', 'true');
  document.body.appendChild(iframe);

  const prevTitle = document.title;
  const cleanup = () => {
    document.title = prevTitle;
    window.setTimeout(() => iframe.remove(), 800);
  };

  iframe.onload = () => {
    try {
      document.title = m.fileBase;
      const win = iframe.contentWindow;
      if (win) {
        win.focus();
        win.print();
      }
    } finally {
      window.setTimeout(cleanup, 1200);
    }
  };
  iframe.srcdoc = html;
  return `${m.fileBase}.pdf`;
}

// ---------------- 3. Styled OOXML Word (.docx) Export ----------------

export function exportInspectionDocx(input: InspectionExportInput): string {
  const m = computeReportMeta(input);
  const parts: string[] = [];

  // Executive dark-navy banner with right-side grade/score cell
  parts.push(
    wTable(
      [7238, 2400],
      [
        {
          cells: [
            {
              fill: '0F172A',
              vAlign: 'center',
              xml:
                wPara(wRun('QUESAIL DATABASE HEALTH INSPECTION REPORT', { color: '93C5FD', bold: true, sizePt: 8 }), { spaceAfter: 40 }) +
                wPara(wRun(`${m.assetName} 健康巡检报告`, { color: 'FFFFFF', bold: true, sizePt: 17 }), { spaceAfter: 60 }) +
                wPara(wRun(`引擎：${m.driver}   |   环境：${m.envLabel}   |   时间：${m.capturedStr}`, { color: 'E2E8F0', sizePt: 8.5 }), { spaceAfter: 0 })
            },
            {
              fill: m.grade.hex,
              vAlign: 'center',
              xml:
                wPara(wRun(`${m.score}`, { color: 'FFFFFF', bold: true, sizePt: 26 }), { align: 'center', spaceAfter: 0 }) +
                wPara(wRun(`综合评分 · ${m.grade.label}`, { color: 'FFFFFF', bold: true, sizePt: 9 }), { align: 'center', spaceAfter: 0 })
            }
          ]
        }
      ],
      '0F172A'
    )
  );

  parts.push(wPara('', { spaceAfter: 80 }));

  // 4-column KPI summary strip
  parts.push(
    wTable(
      [2409, 2409, 2410, 2410],
      [
        {
          cells: [
            { fill: m.grade.fill, xml: wPara(wRun(`${m.score} / 100`, { bold: true, color: m.grade.hex, sizePt: 14 }), { align: 'center', spaceAfter: 20 }) + wPara(wRun('综合健康评分', { color: '64748B', sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
            { fill: m.critical > 0 ? 'FEF2F2' : 'ECFDF5', xml: wPara(wRun(`${m.critical}`, { bold: true, color: m.critical > 0 ? 'DC2626' : '059669', sizePt: 14 }), { align: 'center', spaceAfter: 20 }) + wPara(wRun('严重问题 (Critical)', { color: '64748B', sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
            { fill: m.warning > 0 ? 'FFFBEB' : 'ECFDF5', xml: wPara(wRun(`${m.warning}`, { bold: true, color: m.warning > 0 ? 'D97706' : '059669', sizePt: 14 }), { align: 'center', spaceAfter: 20 }) + wPara(wRun('告警项 (Warning)', { color: '64748B', sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
            { fill: 'EFF6FF', xml: wPara(wRun(`${m.info}`, { bold: true, color: '2563EB', sizePt: 14 }), { align: 'center', spaceAfter: 20 }) + wPara(wRun('提示与通过 (Info)', { color: '64748B', sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) }
          ]
        }
      ],
      'E2E8F0'
    )
  );

  parts.push(wHeading1('一、报告基本信息与摘要', 220));
  parts.push(
    wTable(
      [1800, 3019, 1800, 3019],
      [
        { cells: [
          { fill: 'F8FAFC', xml: wPara(wRun('资产名称', { bold: true, sizePt: 9 }), { spaceAfter: 0 }) },
          { xml: wPara(wRun(m.assetName, { sizePt: 9 }), { spaceAfter: 0 }) },
          { fill: 'F8FAFC', xml: wPara(wRun('数据库引擎', { bold: true, sizePt: 9 }), { spaceAfter: 0 }) },
          { xml: wPara(wRun(m.driver, { sizePt: 9 }), { spaceAfter: 0 }) }
        ]},
        { cells: [
          { fill: 'F8FAFC', xml: wPara(wRun('环境层级', { bold: true, sizePt: 9 }), { spaceAfter: 0 }) },
          { xml: wPara(wRun(m.envLabel, { sizePt: 9 }), { spaceAfter: 0 }) },
          { fill: 'F8FAFC', xml: wPara(wRun('触发人员', { bold: true, sizePt: 9 }), { spaceAfter: 0 }) },
          { xml: wPara(wRun(input.report.triggeredBy || '-', { sizePt: 9 }), { spaceAfter: 0 }) }
        ]},
        { cells: [
          { fill: 'F8FAFC', xml: wPara(wRun('巡检时间', { bold: true, sizePt: 9 }), { spaceAfter: 0 }) },
          { xml: wPara(wRun(m.capturedStr, { sizePt: 9 }), { spaceAfter: 0 }) },
          { fill: 'F8FAFC', xml: wPara(wRun('报告编号', { bold: true, sizePt: 9 }), { spaceAfter: 0 }) },
          { xml: wPara(wRun(input.report.id || '-', { mono: true, sizePt: 8 }), { spaceAfter: 0 }) }
        ]}
      ]
    )
  );
  parts.push(wPara('', { spaceAfter: 60 }));
  parts.push(wCalloutBox('执行摘要', input.report.summaryTxt || '本次巡检已完成五大维度健康指标评估，请重点关注以下严重与告警项。'));

  parts.push(wHeading1('二、五大维度健康分布'));
  const dimRows: WTableRow[] = [
    {
      isHeader: true,
      cells: ['巡检维度', '检查项数', '严重 (Critical)', '警告 (Warning)', '提示 (Info)', '维度状态'].map((h) => ({
        fill: '0F172A',
        xml: wPara(wRun(h, { bold: true, color: 'FFFFFF', sizePt: 9 }), { align: h === '巡检维度' ? 'left' : 'center', spaceAfter: 0 })
      }))
    },
    ...m.dimensions.map((d, idx) => {
      const bg = idx % 2 === 1 ? 'F8FAFC' : 'FFFFFF';
      return {
        cells: [
          { fill: bg, xml: wPara(wRun(d.label, { bold: true, sizePt: 9 }), { spaceAfter: 0 }) },
          { fill: bg, xml: wPara(wRun(`${d.total}`, { sizePt: 9 }), { align: 'center', spaceAfter: 0 }) },
          { fill: bg, xml: wPara(wRun(`${d.critical}`, { color: d.critical > 0 ? 'DC2626' : '334155', sizePt: 9 }), { align: 'center', spaceAfter: 0 }) },
          { fill: bg, xml: wPara(wRun(`${d.warning}`, { color: d.warning > 0 ? 'D97706' : '334155', sizePt: 9 }), { align: 'center', spaceAfter: 0 }) },
          { fill: bg, xml: wPara(wRun(`${d.info}`, { sizePt: 9 }), { align: 'center', spaceAfter: 0 }) },
          { fill: d.statusFill, xml: wPara(wRun(d.status, { bold: true, color: d.statusHex, sizePt: 9 }), { align: 'center', spaceAfter: 0 }) }
        ]
      };
    })
  ];
  parts.push(wTable([2300, 1200, 1550, 1550, 1438, 1600], dimRows));

  if (m.history.length >= 2) {
    parts.push(wHeading1('三、历史巡检评分趋势'));
    parts.push(
      wTable(
        [2400, 1400, 5838],
        [
          {
            isHeader: true,
            cells: ['巡检时间', '综合评分', '摘要'].map((h) => ({
              fill: '0F172A',
              xml: wPara(wRun(h, { bold: true, color: 'FFFFFF', sizePt: 9 }), { align: h === '综合评分' ? 'center' : 'left', spaceAfter: 0 })
            }))
          },
          ...m.history.map((r, i) => ({
            cells: [
              { fill: i % 2 === 1 ? 'F8FAFC' : 'FFFFFF', xml: wPara(wRun(formatDateTime(r.capturedMs), { sizePt: 8.5 }), { spaceAfter: 0 }) },
              { fill: i % 2 === 1 ? 'F8FAFC' : 'FFFFFF', xml: wPara(wRun(`${r.score} / 100`, { bold: true, color: '1E40AF', sizePt: 9 }), { align: 'center', spaceAfter: 0 }) },
              { fill: i % 2 === 1 ? 'F8FAFC' : 'FFFFFF', xml: wPara(wRun(r.summaryTxt || '-', { sizePt: 8.5 }), { spaceAfter: 0 }) }
            ]
          }))
        ]
      )
    );
  }

  parts.push(wHeading1(`${m.history.length >= 2 ? '四' : '三'}、巡检发现明细（共 ${m.findings.length} 项）`));
  if (m.findings.length === 0) {
    parts.push(wCalloutBox('巡检通过', '本次巡检未发现异常项，数据库整体运行健康。', '059669', 'ECFDF5'));
  } else {
    const fRows: WTableRow[] = [
      {
        isHeader: true,
        cells: ['级别', '维度', '检查项 / 当前值', '详情与优化建议'].map((h) => ({
          fill: '0F172A',
          xml: wPara(wRun(h, { bold: true, color: 'FFFFFF', sizePt: 9 }), { spaceAfter: 0 })
        }))
      },
      ...m.findings.map((f, i) => {
        const sev = (f.severity || 'info').toLowerCase();
        const sevColor = sev === 'critical' ? 'DC2626' : sev === 'warning' ? 'D97706' : '2563EB';
        const sevFill = sev === 'critical' ? 'FEE2E2' : sev === 'warning' ? 'FEF3C7' : 'DBEAFE';
        const bg = i % 2 === 1 ? 'F8FAFC' : 'FFFFFF';
        const cat = DIAGNOSTIC_CATEGORY_LABEL[f.category] || f.category || '其他';
        return {
          cells: [
            { fill: sevFill, borderLeftColor: sevColor, xml: wPara(wRun(sev.toUpperCase(), { bold: true, color: sevColor, sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
            { fill: bg, xml: wPara(wRun(cat, { bold: true, color: '334155', sizePt: 8.5 }), { spaceAfter: 0 }) },
            { fill: bg, xml: wPara(wRun(f.title, { bold: true, sizePt: 8.8 }), { spaceAfter: 30 }) + wPara(wRun(`当前值：${f.metricValue || '-'}`, { mono: true, color: '475569', sizePt: 8 }), { spaceAfter: 0 }) },
            { fill: bg, xml: wPara(wRun(f.detail || '-', { sizePt: 8.5, color: '334155' }), { spaceAfter: 40 }) + wPara(wRun('建议：', { bold: true, color: '1E40AF', sizePt: 8.5 }) + wRun(f.recommendation || '-', { sizePt: 8.5, color: '1E293B' }), { spaceAfter: 0 }) }
          ]
        };
      })
    ];
    parts.push(wTable([1050, 1200, 2600, 4788], fRows));
  }

  if (input.monitor) {
    const mt = input.monitor.metrics;
    parts.push(wHeading1('附录 A：实时监控指标快照'));
    parts.push(
      wTable(
        [1927, 1927, 1928, 1928, 1928],
        [
          { isHeader: true, cells: ['活跃连接数', '执行中查询', 'QPS 估算', '缓存命中率', '阻塞会话'].map((h) => ({ fill: '1E3A5F', xml: wPara(wRun(h, { bold: true, color: 'FFFFFF', sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) })) },
          { cells: [`${mt.activeConnections}`, `${mt.activeQueries}`, `${mt.qpsEstimate}`, `${mt.bufferHitRatio}%`, `${mt.blockedSessions}`].map((v) => ({ fill: 'F8FAFC', xml: wPara(wRun(v, { bold: true, sizePt: 11 }), { align: 'center', spaceAfter: 0 }) })) }
        ]
      )
    );
  }

  const topSlow = (input.slowList || []).slice(0, 5);
  if (topSlow.length > 0) {
    parts.push(wHeading1(`附录 B：Top ${topSlow.length} 慢 SQL 摘要`));
    parts.push(
      wTable(
        [550, 4488, 950, 1200, 1200, 1250],
        [
          { isHeader: true, cells: ['#', 'SQL 指纹', '执行次数', '平均(ms)', '最大(ms)', '扫描行数'].map((h) => ({ fill: '1E3A5F', xml: wPara(wRun(h, { bold: true, color: 'FFFFFF', sizePt: 8.5 }), { align: h === 'SQL 指纹' ? 'left' : 'center', spaceAfter: 0 }) })) },
          ...topSlow.map((s, idx) => {
            const bg = idx % 2 === 1 ? 'F8FAFC' : 'FFFFFF';
            return {
              cells: [
                { fill: bg, xml: wPara(wRun(`${idx + 1}`, { sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
                { fill: bg, xml: wPara(wRun(s.sqlDigest.slice(0, 100), { mono: true, sizePt: 7.8 }), { spaceAfter: 0 }) },
                { fill: bg, xml: wPara(wRun(`${s.execCount}`, { sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
                { fill: bg, xml: wPara(wRun(`${s.avgTimeMs}`, { sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
                { fill: bg, xml: wPara(wRun(`${s.maxTimeMs}`, { sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) },
                { fill: bg, xml: wPara(wRun(`${s.rowsExamined}`, { sizePt: 8.5 }), { align: 'center', spaceAfter: 0 }) }
              ]
            };
          })
        ]
      )
    );
  }

  const blob = buildStyledDocxBlob({
    title: `${m.assetName} 数据库健康巡检报告`,
    headerText: `Quesail 数据库健康巡检报告 · ${m.assetName} · ${m.capturedStr}`,
    bodyXml: parts.join('\n')
  });
  downloadBlob(blob, `${m.fileBase}.docx`);
  return `${m.fileBase}.docx`;
}
