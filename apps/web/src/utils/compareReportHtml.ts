export interface CompareReportSection {
  id: string;
  title: string;
  badge?: string;
  bodyHtml: string;
}

function esc(s: string): string {
  return s
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;');
}

export function escapeHtmlForReport(s: string): string {
  return esc(s);
}

export function downloadTocCompareReportHtml(opts: {
  filename: string;
  title: string;
  summaryItems: Array<{ label: string; value: string }>;
  sections: CompareReportSection[];
}): void {
  const toc = opts.sections
    .map(
      (sec) =>
        `<li><a href="#${esc(sec.id)}">${esc(sec.title)}${sec.badge ? ` <span class="badge">${esc(sec.badge)}</span>` : ''}</a></li>`
    )
    .join('\n');
  const summary = opts.summaryItems
    .map((item) => `<div class="kpi"><div class="kpi-l">${esc(item.label)}</div><div class="kpi-v">${esc(item.value)}</div></div>`)
    .join('\n');
  const body = opts.sections
    .map(
      (sec) =>
        `<section id="${esc(sec.id)}"><h2>${esc(sec.title)}${sec.badge ? ` <span class="badge">${esc(sec.badge)}</span>` : ''}</h2>${sec.bodyHtml}</section>`
    )
    .join('\n');

  const html = `<!doctype html><html lang="zh-CN"><head><meta charset="utf-8"><title>${esc(opts.title)}</title>
<style>
body{margin:0;font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif;background:#f8fafc;color:#0f172a;display:flex;min-height:100vh}
nav{position:sticky;top:0;align-self:flex-start;width:260px;max-height:100vh;overflow:auto;background:#fff;border-right:1px solid #e2e8f0;padding:16px;box-sizing:border-box}
nav h1{font-size:15px;margin:0 0 12px}
nav ul{list-style:none;padding:0;margin:0}
nav li{margin:6px 0}
nav a{color:#334155;text-decoration:none;font-size:13px;display:block;padding:4px 6px;border-radius:6px}
nav a:hover{background:#eff6ff;color:#1d4ed8}
main{flex:1;padding:24px 32px;min-width:0}
.kpis{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:12px;margin-bottom:20px}
.kpi{background:#fff;border:1px solid #e2e8f0;border-radius:8px;padding:12px}
.kpi-l{font-size:12px;color:#64748b}
.kpi-v{font-size:20px;font-weight:600;margin-top:4px}
section{background:#fff;border:1px solid #e2e8f0;border-radius:8px;padding:16px;margin-bottom:16px}
section h2{font-size:15px;margin:0 0 10px}
.badge{font-size:11px;padding:2px 6px;border-radius:4px;background:#e0f2fe;color:#0369a1;font-weight:500}
pre{background:#f1f5f9;padding:10px;border-radius:6px;overflow:auto;font-size:12px;white-space:pre-wrap}
table{width:100%;border-collapse:collapse;font-size:12px}
th,td{border:1px solid #e2e8f0;padding:6px 8px;text-align:left}
th{background:#f8fafc}
</style></head><body>
<nav><h1>${esc(opts.title)}</h1><ul>${toc}</ul></nav>
<main><div class="kpis">${summary}</div>${body}</main>
</body></html>`;

  const blob = new Blob([html], { type: 'text/html;charset=utf-8' });
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = opts.filename;
  a.click();
  URL.revokeObjectURL(url);
}
