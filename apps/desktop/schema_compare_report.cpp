#include "schema_compare_pane.hpp"
#include "migration_report_pdf.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QDateTime>
#include <QSet>
#include <QStringList>

namespace {

constexpr int kMaxReportSqlStatements = 4000;
constexpr int kMaxTocObjectLinks = 500;
constexpr int kMaxDocxObjectSections = 200;

QString joinReportSqlStatements(const QStringList &stmts, int maxCount = kMaxReportSqlStatements) {
    if (stmts.isEmpty())
        return {};
    const int limit = (maxCount > 0) ? qMin(stmts.size(), maxCount) : stmts.size();
    QString out;
    for (int i = 0; i < limit; ++i) {
        QString s = stmts.at(i).trimmed();
        if (s.isEmpty())
            continue;
        if (!s.endsWith(QLatin1Char(';')))
            s.append(QLatin1Char(';'));
        out += s + QStringLiteral("\n\n");
    }
    if (maxCount > 0 && stmts.size() > maxCount) {
        out += quesail::trText(QStringLiteral("-- 预览已截断，仅显示前 %1 条，共 %2 条语句。\n"))
                   .arg(maxCount)
                   .arg(stmts.size());
    }
    return out.trimmed();
}

QString reportTimestamp(const SchemaComparePane::ChangeReviewReportInput &input) {
    return input.generatedAtIso.trimmed().isEmpty()
               ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
               : input.generatedAtIso.trimmed();
}

QString reportDirectionText(const SchemaComparePane::ChangeReviewReportInput &input) {
    return input.reverseDirection
               ? quesail::trText(QStringLiteral("反向同步（目标 → 源端）"))
               : quesail::trText(QStringLiteral("正向同步（源端 → 目标）"));
}

QString reportSourceDesc(const SchemaComparePane::ChangeReviewReportInput &input) {
    return QStringLiteral("%1 (%2 / %3)")
        .arg(input.sourceLabel.isEmpty() ? QStringLiteral("-") : input.sourceLabel,
             quesail::databaseKindName(input.sourceDriver),
             input.sourceSchema.isEmpty() ? QStringLiteral("-") : input.sourceSchema);
}

QString reportTargetDesc(const SchemaComparePane::ChangeReviewReportInput &input) {
    return QStringLiteral("%1 (%2 / %3 · %4)")
        .arg(input.targetLabel.isEmpty() ? QStringLiteral("-") : input.targetLabel,
             quesail::databaseKindName(input.targetDriver),
             input.targetSchema.isEmpty() ? QStringLiteral("-") : input.targetSchema,
             quesail::connectionEnvironmentLabel(input.targetEnvironment));
}

QString diffKindKey(quesail::SchemaDiffKind kind) {
    switch (kind) {
    case quesail::SchemaDiffKind::OnlyInSource:
        return QStringLiteral("only-source");
    case quesail::SchemaDiffKind::OnlyInTarget:
        return QStringLiteral("only-target");
    case quesail::SchemaDiffKind::Modified:
        return QStringLiteral("modified");
    case quesail::SchemaDiffKind::Identical:
        return QStringLiteral("identical");
    }
    return QStringLiteral("identical");
}

QString diffKindSymbol(quesail::SchemaDiffKind kind) {
    switch (kind) {
    case quesail::SchemaDiffKind::OnlyInSource:
        return QStringLiteral("+");
    case quesail::SchemaDiffKind::OnlyInTarget:
        return QStringLiteral("-");
    case quesail::SchemaDiffKind::Modified:
        return QStringLiteral("~");
    case quesail::SchemaDiffKind::Identical:
        return QStringLiteral("=");
    }
    return QStringLiteral("=");
}

QString diffKindLabel(quesail::SchemaDiffKind kind) {
    switch (kind) {
    case quesail::SchemaDiffKind::OnlyInSource:
        return quesail::trText(QStringLiteral("仅源端"));
    case quesail::SchemaDiffKind::OnlyInTarget:
        return quesail::trText(QStringLiteral("仅目标"));
    case quesail::SchemaDiffKind::Modified:
        return quesail::trText(QStringLiteral("有差异"));
    case quesail::SchemaDiffKind::Identical:
        return quesail::trText(QStringLiteral("完全一致"));
    }
    return quesail::trText(QStringLiteral("完全一致"));
}

QString objectKindLabel(const QString &kind) {
    const QString lower = kind.trimmed().toLower();
    if (lower == QLatin1String("table"))
        return quesail::trText(QStringLiteral("表"));
    if (lower == QLatin1String("view"))
        return quesail::trText(QStringLiteral("视图"));
    if (lower == QLatin1String("materialized_view"))
        return quesail::trText(QStringLiteral("物化视图"));
    return kind.trimmed().isEmpty() ? quesail::trText(QStringLiteral("对象")) : kind.trimmed();
}

QString diffSummaryText(const quesail::SchemaObjectDiff &diff) {
    switch (diff.kind) {
    case quesail::SchemaDiffKind::Identical:
        return quesail::trText(QStringLiteral("结构完全一致"));
    case quesail::SchemaDiffKind::OnlyInSource: {
        const int cols = diff.sourceTable ? int(diff.sourceTable->columns.size()) : 0;
        return cols > 0
                   ? quesail::trText(QStringLiteral("源端独有（%1 个字段）")).arg(cols)
                   : quesail::trText(QStringLiteral("源端独有"));
    }
    case quesail::SchemaDiffKind::OnlyInTarget: {
        const int cols = diff.targetTable ? int(diff.targetTable->columns.size()) : 0;
        return cols > 0
                   ? quesail::trText(QStringLiteral("目标独有（%1 个字段）")).arg(cols)
                   : quesail::trText(QStringLiteral("目标独有"));
    }
    case quesail::SchemaDiffKind::Modified: {
        const QString prefix = diff.sourceMatchedName.isEmpty()
                                   ? QString()
                                   : quesail::trText(QStringLiteral("重命名自 %1；")).arg(diff.sourceMatchedName);
        return prefix + quesail::trText(QStringLiteral("%1 项差异")).arg(int(diff.properties.size()));
    }
    }
    return {};
}

QSet<QString> buildSelectedSet(const QStringList &selectedObjectNames) {
    QSet<QString> set;
    for (const QString &name : selectedObjectNames) {
        const QString trimmed = name.trimmed();
        if (!trimmed.isEmpty())
            set.insert(trimmed);
    }
    return set;
}

bool isObjectSelected(const QSet<QString> &selectedSet, const quesail::SchemaObjectDiff &diff) {
    if (selectedSet.isEmpty())
        return false;
    return selectedSet.contains(diff.objectName) ||
           (!diff.sourceMatchedName.isEmpty() && selectedSet.contains(diff.sourceMatchedName));
}

QString escapeMdCell(QString text) {
    text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    text.replace(QLatin1Char('\n'), QStringLiteral(" "));
    text.replace(QLatin1Char('\r'), QString());
    return text;
}

QString buildReportCss(const quesail::ThemeSpec &theme) {
    const auto &c = theme.colors;
    const auto &e = theme.editor;
    QString css = QStringLiteral(
        ":root{"
        "--bg-canvas:%1;--bg-surface:%2;--bg-subtle:%3;--bg-hover:%4;"
        "--border:%5;--border-subtle:%6;"
        "--text-primary:%7;--text-secondary:%8;--text-muted:%9;"
        "--accent:%10;--accent-soft:%11;--accent-border:%12;--accent-text:%13;")
                      .arg(c.bgCanvas, c.bgSurface, c.bgSubtle, c.bgHover,
                           c.border, c.borderSubtle,
                           c.textPrimary, c.textSecondary, c.textMuted,
                           c.accent, c.accentSoft, c.accentBorder, c.accentText);
    css += QStringLiteral(
        "--success:%1;--warning:%2;--danger:%3;"
        "--code-bg:%4;--code-fg:%5;"
        "--badge-src-bg:%6;--badge-src-fg:%7;"
        "--badge-dst-bg:%8;--badge-dst-fg:%9;"
        "--badge-mod-bg:%10;--badge-mod-fg:%11;"
        "--toc-w:276px;}")
               .arg(c.success, c.warning, c.danger,
                    e.background, e.foreground,
                    c.badgeDevBg, c.badgeDevFg,
                    c.badgeProdBg, c.badgeProdFg,
                    c.badgeStagingBg, c.badgeStagingFg);

    css += QStringLiteral(
        "*{box-sizing:border-box;}"
        "html{scroll-behavior:smooth;}"
        "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI','PingFang SC','Microsoft YaHei',sans-serif;"
        "margin:0;background:var(--bg-canvas);color:var(--text-primary);line-height:1.55;font-size:14px;}"
        ".report-shell{display:flex;min-height:100vh;align-items:stretch;}"
        ".toc-sidebar{width:var(--toc-w);flex:0 0 var(--toc-w);background:var(--bg-surface);"
        "border-right:1px solid var(--border);position:sticky;top:0;height:100vh;display:flex;"
        "flex-direction:column;padding:16px 12px;overflow:hidden;z-index:20;}"
        ".toc-header{display:flex;align-items:center;justify-content:space-between;padding:0 4px 10px;"
        "border-bottom:1px solid var(--border-subtle);margin-bottom:10px;}"
        ".toc-title{font-size:13px;font-weight:700;color:var(--text-primary);letter-spacing:0.02em;}"
        ".toc-search{width:100%;border:1px solid var(--border);background:var(--bg-subtle);"
        "color:var(--text-primary);border-radius:6px;padding:7px 10px;font-size:12px;"
        "margin-bottom:10px;outline:none;}"
        ".toc-search:focus{border-color:var(--accent);background:var(--bg-surface);}"
        ".toc-nav{flex:1 1 auto;overflow-y:auto;padding-right:2px;}"
        ".toc-link{display:flex;align-items:center;justify-content:space-between;gap:8px;"
        "padding:7px 10px;border-radius:6px;color:var(--text-secondary);text-decoration:none;"
        "font-size:13px;font-weight:500;margin-bottom:2px;border-left:2px solid transparent;}"
        ".toc-link:hover{background:var(--bg-hover);color:var(--text-primary);}"
        ".toc-link.active{background:var(--accent-soft);color:var(--accent-text);"
        "border-left-color:var(--accent);font-weight:600;}"
        ".toc-count{font-size:11px;color:var(--text-muted);background:var(--bg-subtle);"
        "border:1px solid var(--border-subtle);border-radius:10px;padding:1px 7px;flex-shrink:0;}"
        ".toc-link.active .toc-count{background:var(--bg-surface);color:var(--accent-text);"
        "border-color:var(--accent-border);}"
        ".toc-sublist{margin:2px 0 8px 10px;padding-left:8px;border-left:1px solid var(--border-subtle);}"
        ".toc-sublink{display:flex;align-items:center;gap:6px;padding:4px 8px;border-radius:5px;"
        "color:var(--text-secondary);text-decoration:none;font-size:12px;margin-bottom:1px;"
        "white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}"
        ".toc-sublink:hover{background:var(--bg-hover);color:var(--text-primary);}"
        ".toc-sublink.active{background:var(--accent-soft);color:var(--accent-text);font-weight:600;}"
        ".toc-sym{display:inline-flex;align-items:center;justify-content:center;width:16px;height:16px;"
        "border-radius:4px;font-size:11px;font-weight:700;flex-shrink:0;}"
        ".sym-only-source{background:var(--badge-src-bg);color:var(--badge-src-fg);}"
        ".sym-only-target{background:var(--badge-dst-bg);color:var(--badge-dst-fg);}"
        ".sym-modified{background:var(--badge-mod-bg);color:var(--badge-mod-fg);}"
        ".sym-identical{background:var(--bg-subtle);color:var(--text-muted);}"
        ".toc-obj-name{overflow:hidden;text-overflow:ellipsis;}"
        ".toc-note{font-size:11px;color:var(--text-muted);padding:4px 8px;}"
        ".toc-footer{padding-top:10px;margin-top:8px;border-top:1px solid var(--border-subtle);}"
        ".toc-top{display:block;text-align:center;padding:6px 10px;border-radius:6px;"
        "border:1px solid var(--border);background:var(--bg-subtle);color:var(--text-secondary);"
        "text-decoration:none;font-size:12px;}"
        ".toc-top:hover{background:var(--bg-hover);color:var(--text-primary);}"
        ".toc-backdrop{display:none;position:fixed;inset:0;background:transparent;z-index:15;}"
        ".report-main{flex:1 1 auto;min-width:0;max-width:1160px;padding:24px 32px 48px;margin:0 auto;}"
        ".report-header{display:flex;align-items:center;justify-content:space-between;gap:12px;"
        "margin-bottom:18px;padding-bottom:12px;border-bottom:2px solid var(--accent);}"
        "h1{margin:0;font-size:24px;line-height:1.3;color:var(--text-primary);}"
        "h2{margin:0 0 12px;font-size:17px;line-height:1.35;color:var(--text-primary);}"
        "h3{margin:0;font-size:14px;line-height:1.35;color:var(--text-primary);}"
        ".mobile-toc-btn{display:none;border:1px solid var(--border);background:var(--bg-surface);"
        "color:var(--text-primary);border-radius:6px;padding:6px 12px;font-size:13px;cursor:pointer;}"
        "section{background:var(--bg-surface);border:1px solid var(--border);border-radius:10px;"
        "padding:18px 20px;margin-bottom:16px;scroll-margin-top:16px;}"
        ".section-head{display:flex;align-items:center;justify-content:space-between;gap:12px;"
        "flex-wrap:wrap;margin-bottom:12px;}"
        ".section-head h2{margin:0;}"
        ".meta-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px 16px;}"
        ".meta-item{background:var(--bg-subtle);border:1px solid var(--border-subtle);"
        "border-radius:8px;padding:10px 12px;}"
        ".meta-label{font-size:12px;color:var(--text-muted);margin-bottom:2px;}"
        ".meta-value{font-size:13px;color:var(--text-primary);font-weight:500;word-break:break-word;}"
        ".kpi-grid{display:grid;grid-template-columns:repeat(6,minmax(0,1fr));gap:10px;margin-bottom:14px;}"
        ".kpi-card{background:var(--bg-subtle);border:1px solid var(--border-subtle);"
        "border-radius:8px;padding:10px 12px;}"
        ".kpi-label{font-size:11px;color:var(--text-muted);margin-bottom:4px;}"
        ".kpi-value{font-size:20px;font-weight:700;color:var(--text-primary);}"
        ".kpi-src .kpi-value{color:var(--badge-src-fg);}"
        ".kpi-dst .kpi-value{color:var(--badge-dst-fg);}"
        ".kpi-mod .kpi-value{color:var(--badge-mod-fg);}"
        ".kpi-ok .kpi-value{color:var(--success);}"
        "table{border-collapse:collapse;width:100%;margin-top:8px;}"
        "th,td{border:1px solid var(--border);padding:7px 10px;text-align:left;font-size:13px;"
        "vertical-align:top;word-break:break-word;}"
        "th{background:var(--bg-subtle);color:var(--text-primary);font-weight:600;}"
        "td.num,th.num{text-align:right;white-space:nowrap;}"
        ".table-wrap{overflow-x:auto;}"
        ".obj-filters{display:flex;flex-wrap:wrap;gap:6px;margin-bottom:12px;}"
        ".filter-btn{border:1px solid var(--border);background:var(--bg-subtle);color:var(--text-secondary);"
        "border-radius:14px;padding:4px 12px;font-size:12px;cursor:pointer;}"
        ".filter-btn:hover{background:var(--bg-hover);color:var(--text-primary);}"
        ".filter-btn.active{background:var(--accent-soft);border-color:var(--accent-border);"
        "color:var(--accent-text);font-weight:600;}"
        ".obj-link{color:var(--accent-text);text-decoration:none;font-weight:500;}"
        ".obj-link:hover{text-decoration:underline;}"
        ".badge{display:inline-block;border-radius:10px;padding:2px 8px;font-size:11px;font-weight:600;"
        "white-space:nowrap;border:1px solid transparent;}"
        ".badge-only-source{background:var(--badge-src-bg);color:var(--badge-src-fg);}"
        ".badge-only-target{background:var(--badge-dst-bg);color:var(--badge-dst-fg);}"
        ".badge-modified{background:var(--badge-mod-bg);color:var(--badge-mod-fg);}"
        ".badge-identical{background:var(--bg-subtle);color:var(--text-muted);border-color:var(--border-subtle);}"
        ".badge-selected{background:var(--accent-soft);color:var(--accent-text);border-color:var(--accent-border);}"
        ".obj-card{border:1px solid var(--border-subtle);background:var(--bg-canvas);"
        "border-radius:8px;padding:12px 14px;margin-top:10px;scroll-margin-top:16px;}"
        ".obj-card-head{display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap;}"
        ".obj-card-title{display:flex;align-items:center;gap:8px;flex-wrap:wrap;}"
        ".obj-note{font-size:12px;color:var(--text-secondary);margin:6px 0 0;}"
        "ul.warn-list{margin:0;padding-left:20px;}"
        "ul.warn-list li{margin-bottom:4px;}"
        ".warn{color:var(--warning);}"
        ".ok{color:var(--success);}"
        ".copy-btn{border:1px solid var(--border);background:var(--bg-subtle);color:var(--text-secondary);"
        "border-radius:6px;padding:4px 10px;font-size:12px;cursor:pointer;}"
        ".copy-btn:hover{background:var(--bg-hover);color:var(--text-primary);}"
        "pre{margin:0;background:var(--code-bg);color:var(--code-fg);border:1px solid var(--border);"
        "border-left:3px solid var(--accent);border-radius:6px;padding:12px 14px;overflow-x:auto;"
        "font-family:'SFMono-Regular',Menlo,Consolas,'DejaVu Sans Mono',monospace;font-size:12px;"
        "line-height:1.5;white-space:pre;}"
        ".is-hidden{display:none !important;}"
        "@media (max-width:1080px){.kpi-grid{grid-template-columns:repeat(3,minmax(0,1fr));}}"
        "@media (max-width:860px){"
        ".toc-sidebar{position:fixed;left:0;top:0;bottom:0;transform:translateX(-100%);"
        "transition:transform .18s ease;box-shadow:none;}"
        ".toc-sidebar.open{transform:translateX(0);}"
        ".toc-backdrop.open{display:block;}"
        ".mobile-toc-btn{display:inline-flex;align-items:center;}"
        ".report-main{padding:16px 16px 36px;}"
        ".meta-grid{grid-template-columns:1fr;}"
        ".kpi-grid{grid-template-columns:repeat(2,minmax(0,1fr));}}"
        "@media print{"
        ".toc-sidebar,.toc-backdrop,.mobile-toc-btn,.copy-btn,.obj-filters{display:none !important;}"
        ".report-shell{display:block;}"
        ".report-main{max-width:none;padding:0;margin:0;}"
        "section,.obj-card{break-inside:avoid;border-color:var(--border);}"
        "pre{white-space:pre-wrap;word-break:break-word;}}");
    return css;
}

QString buildReportScript(const QString &copiedText, const QString &copyDefaultText) {
    QString js = QStringLiteral(
        "(function(){"
        "var sidebar=document.getElementById('tocSidebar');"
        "var backdrop=document.getElementById('tocBackdrop');"
        "var toggle=document.getElementById('tocToggleBtn');"
        "function setOpen(open){"
        "if(!sidebar)return;"
        "sidebar.classList.toggle('open',open);"
        "if(backdrop)backdrop.classList.toggle('open',open);"
        "if(toggle)toggle.setAttribute('aria-expanded',open?'true':'false');}"
        "if(toggle){toggle.addEventListener('click',function(){setOpen(!sidebar.classList.contains('open'));});}"
        "if(backdrop){backdrop.addEventListener('click',function(){setOpen(false);});}"
        "var navLinks=Array.prototype.slice.call(document.querySelectorAll('.toc-link,.toc-sublink'));"
        "navLinks.forEach(function(link){link.addEventListener('click',function(){setOpen(false);});});"
        "function activateLink(id){"
        "if(!id)return;"
        "navLinks.forEach(function(link){"
        "var match=link.getAttribute('href')==='#'+id;"
        "link.classList.toggle('active',match);});}"
        "var targets=Array.prototype.slice.call(document.querySelectorAll('main section[id], .obj-card[id]'));"
        "if('IntersectionObserver' in window && targets.length){"
        "var io=new IntersectionObserver(function(entries){"
        "var visible=entries.filter(function(e){return e.isIntersecting;});"
        "if(!visible.length)return;"
        "visible.sort(function(a,b){return a.boundingClientRect.top-b.boundingClientRect.top;});"
        "activateLink(visible[0].target.id);"
        "},{rootMargin:'-8% 0px -70% 0px',threshold:[0,0.1]});"
        "targets.forEach(function(t){io.observe(t);});"
        "}else{"
        "window.addEventListener('scroll',function(){"
        "var current=targets.length?targets[0].id:'';"
        "for(var i=0;i<targets.length;i++){"
        "if(targets[i].getBoundingClientRect().top<=96)current=targets[i].id;}"
        "activateLink(current);},{passive:true});}"
        "if(targets.length){activateLink(targets[0].id);}"
        "var search=document.getElementById('tocSearch');"
        "if(search){search.addEventListener('input',function(){"
        "var q=search.value.trim().toLowerCase();"
        "var sublinks=Array.prototype.slice.call(document.querySelectorAll('.toc-sublink'));"
        "var shown=0;"
        "sublinks.forEach(function(el){"
        "var label=(el.getAttribute('data-label')||el.textContent||'').toLowerCase();"
        "var match=!q||label.indexOf(q)!==-1;"
        "el.classList.toggle('is-hidden',!match);"
        "if(match)shown++;});"
        "var sublist=document.getElementById('tocSublist');"
        "if(sublist){sublist.classList.toggle('is-hidden',Boolean(q)&&shown===0);}});}"
        "var filterBtns=Array.prototype.slice.call(document.querySelectorAll('.filter-btn'));"
        "filterBtns.forEach(function(btn){btn.addEventListener('click',function(){"
        "var f=btn.getAttribute('data-filter')||'all';"
        "filterBtns.forEach(function(b){b.classList.toggle('active',b===btn);});"
        "var items=Array.prototype.slice.call(document.querySelectorAll('[data-diff-kind]'));"
        "items.forEach(function(el){"
        "var k=el.getAttribute('data-diff-kind');"
        "el.classList.toggle('is-hidden',f!=='all'&&k!==f);});});});"
        "var copyBtns=Array.prototype.slice.call(document.querySelectorAll('.copy-btn'));"
        "function fallbackCopy(text){"
        "var ta=document.createElement('textarea');"
        "ta.value=text;ta.style.position='fixed';ta.style.opacity='0';"
        "document.body.appendChild(ta);ta.select();"
        "try{document.execCommand('copy');}catch(err){}"
        "document.body.removeChild(ta);}"
        "copyBtns.forEach(function(btn){btn.addEventListener('click',function(){"
        "var id=btn.getAttribute('data-copy-target');"
        "var pre=id?document.getElementById(id):null;"
        "if(!pre)return;"
        "var text=pre.textContent||'';"
        "function done(){btn.textContent='%1';setTimeout(function(){btn.textContent='%2';},1500);}"
        "if(navigator.clipboard&&navigator.clipboard.writeText){"
        "navigator.clipboard.writeText(text).then(done,function(){fallbackCopy(text);done();});"
        "}else{fallbackCopy(text);done();}});});"
        "})();");
    QString safeCopied = copiedText;
    safeCopied.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    safeCopied.replace(QLatin1Char('\''), QStringLiteral("\\'"));
    QString safeDefault = copyDefaultText;
    safeDefault.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    safeDefault.replace(QLatin1Char('\''), QStringLiteral("\\'"));
    return js.arg(safeCopied, safeDefault);
}

QString buildChangeReviewDocxHtml(const SchemaComparePane::ChangeReviewReportInput &input) {
    const QString title = quesail::trText(QStringLiteral("结构变更审查报告"));
    const QString ts = reportTimestamp(input);
    const QString directionText = reportDirectionText(input);
    const QString srcDesc = reportSourceDesc(input);
    const QString dstDesc = reportTargetDesc(input);
    const QSet<QString> selectedSet = buildSelectedSet(input.selectedObjectNames);

    auto statRow = [](const QString &label, int value) {
        return QStringLiteral("<tr><td>%1</td><td style=\"text-align:right;\">%2</td></tr>")
            .arg(label.toHtmlEscaped(), QString::number(value));
    };

    QStringList html;
    html << QStringLiteral("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>%1</title></head><body>")
                .arg(title.toHtmlEscaped());
    html << QStringLiteral("<h1>%1</h1>").arg(title.toHtmlEscaped());
    html << QStringLiteral("<div class=\"meta\">%1: %2<br>%3: %4<br>%5: %6<br>%7: %8</div>")
                .arg(quesail::trText(QStringLiteral("生成时间 (UTC)")).toHtmlEscaped(), ts.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("同步方向")).toHtmlEscaped(), directionText.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("源端")).toHtmlEscaped(), srcDesc.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("目标端")).toHtmlEscaped(), dstDesc.toHtmlEscaped());

    html << QStringLiteral("<h2>%1</h2>").arg(quesail::trText(QStringLiteral("差异统计")).toHtmlEscaped());
    html << QStringLiteral("<div class=\"grid\">");
    auto kpiCard = [](const QString &label, int value) {
        return QStringLiteral("<div class=\"card\"><div class=\"k\">%1</div><div class=\"v\">%2</div></div>")
            .arg(label.toHtmlEscaped(), QString::number(value));
    };
    html << kpiCard(quesail::trText(QStringLiteral("比对对象总数")), input.totalObjects);
    html << kpiCard(quesail::trText(QStringLiteral("仅源端（新增）")), input.onlyInSourceCount);
    html << kpiCard(quesail::trText(QStringLiteral("仅目标（删除）")), input.onlyInTargetCount);
    html << kpiCard(quesail::trText(QStringLiteral("有差异（修改）")), input.modifiedCount);
    html << QStringLiteral("</div>");

    html << QStringLiteral("<table><thead><tr><th>%1</th><th>%2</th></tr></thead><tbody>%3%4%5%6%7%8</tbody></table>")
                .arg(quesail::trText(QStringLiteral("指标")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("数量")).toHtmlEscaped(),
                     statRow(quesail::trText(QStringLiteral("比对对象总数")), input.totalObjects),
                     statRow(quesail::trText(QStringLiteral("仅源端（新增）")), input.onlyInSourceCount),
                     statRow(quesail::trText(QStringLiteral("仅目标（删除）")), input.onlyInTargetCount),
                     statRow(quesail::trText(QStringLiteral("有差异（修改）")), input.modifiedCount),
                     statRow(quesail::trText(QStringLiteral("完全一致")), input.identicalCount),
                     statRow(quesail::trText(QStringLiteral("本次勾选同步对象")), input.selectedCount));

    if (!input.objectDiffs.isEmpty()) {
        html << QStringLiteral("<h2>%1</h2>").arg(quesail::trText(QStringLiteral("对象差异明细")).toHtmlEscaped());
        html << QStringLiteral("<table><thead><tr><th>%1</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th></tr></thead><tbody>")
                    .arg(quesail::trText(QStringLiteral("对象")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("类型")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("状态")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("勾选同步")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("变更说明")).toHtmlEscaped());
        for (int i = 0; i < int(input.objectDiffs.size()); ++i) {
            const auto &diff = input.objectDiffs.at(i);
            const QString selectedText = isObjectSelected(selectedSet, diff)
                                             ? quesail::trText(QStringLiteral("是"))
                                             : quesail::trText(QStringLiteral("否"));
            html << QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td></tr>")
                        .arg(diff.objectName.toHtmlEscaped(),
                             objectKindLabel(diff.objectKind).toHtmlEscaped(),
                             diffKindLabel(diff.kind).toHtmlEscaped(),
                             selectedText.toHtmlEscaped(),
                             diffSummaryText(diff).toHtmlEscaped());
        }
        html << QStringLiteral("</tbody></table>");

        int detailCount = 0;
        for (int i = 0; i < int(input.objectDiffs.size()) && detailCount < kMaxDocxObjectSections; ++i) {
            const auto &diff = input.objectDiffs.at(i);
            if (diff.kind == quesail::SchemaDiffKind::Identical)
                continue;
            if (diff.kind != quesail::SchemaDiffKind::Modified && diff.properties.isEmpty())
                continue;
            ++detailCount;
            html << QStringLiteral("<h3>%1 · %2</h3>")
                        .arg(diff.objectName.toHtmlEscaped(),
                             diffKindLabel(diff.kind).toHtmlEscaped());
            if (!diff.sourceMatchedName.isEmpty()) {
                html << QStringLiteral("<p>%1</p>")
                            .arg(quesail::trText(QStringLiteral("检测为重命名对象，源端原名：%1"))
                                     .arg(diff.sourceMatchedName)
                                     .toHtmlEscaped());
            }
            if (!diff.properties.isEmpty()) {
                html << QStringLiteral("<table><thead><tr><th>%1</th><th>%2</th><th>%3</th></tr></thead><tbody>")
                            .arg(quesail::trText(QStringLiteral("属性")).toHtmlEscaped(),
                                 quesail::trText(QStringLiteral("源端定义")).toHtmlEscaped(),
                                 quesail::trText(QStringLiteral("目标端定义")).toHtmlEscaped());
                for (const auto &prop : diff.properties) {
                    html << QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td></tr>")
                                .arg(prop.property.toHtmlEscaped(),
                                     prop.sourceValue.toHtmlEscaped(),
                                     prop.targetValue.toHtmlEscaped());
                }
                html << QStringLiteral("</tbody></table>");
            } else {
                html << QStringLiteral("<p>%1</p>").arg(diffSummaryText(diff).toHtmlEscaped());
            }
        }
    }

    html << QStringLiteral("<h2>%1</h2>").arg(quesail::trText(QStringLiteral("风险告警与策略预检")).toHtmlEscaped());
    html << QStringLiteral("<ul>");
    if (input.rollbackPlan.riskWarnings.isEmpty()) {
        html << QStringLiteral("<li>%1</li>")
                    .arg(quesail::trText(QStringLiteral("未检测到高危策略告警。")).toHtmlEscaped());
    } else {
        for (const QString &w : input.rollbackPlan.riskWarnings)
            html << QStringLiteral("<li>%1</li>").arg(w.toHtmlEscaped());
    }
    html << QStringLiteral("</ul>");

    if (!input.rollbackPlan.preChangeBackupStatements.isEmpty()) {
        html << QStringLiteral("<h2>%1</h2>").arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")).toHtmlEscaped());
        html << QStringLiteral("<pre><code>%1</code></pre>")
                    .arg(input.rollbackPlan.preChangeBackupStatements.join(QStringLiteral("\n")).toHtmlEscaped());
    }

    const QString fwdSql = joinReportSqlStatements(input.forwardStatements, kMaxReportSqlStatements);
    const QString rbSql = input.rollbackPlan.rollbackScript.trimmed();

    html << QStringLiteral("<h2>%1</h2>")
                .arg(quesail::trText(QStringLiteral("正向同步 SQL（%1 条）"))
                         .arg(int(input.forwardStatements.size()))
                         .toHtmlEscaped());
    html << QStringLiteral("<pre><code>%1</code></pre>")
                .arg((fwdSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无正向同步语句")) : fwdSql).toHtmlEscaped());

    html << QStringLiteral("<h2>%1</h2>")
                .arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）"))
                         .arg(int(input.rollbackPlan.rollbackStatements.size()))
                         .toHtmlEscaped());
    html << QStringLiteral("<pre><code>%1</code></pre>")
                .arg((rbSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无逆向回滚语句")) : rbSql).toHtmlEscaped());

    html << QStringLiteral("</body></html>");
    return html.join(QLatin1Char('\n'));
}

} // namespace

QString SchemaComparePane::formatChangeReviewMarkdown(const ChangeReviewReportInput &input) {
    const QString ts = reportTimestamp(input);
    const QString directionText = reportDirectionText(input);
    const QString srcDesc = reportSourceDesc(input);
    const QString dstDesc = reportTargetDesc(input);

    QStringList md;
    md << QStringLiteral("# %1").arg(quesail::trText(QStringLiteral("结构变更审查报告")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("- **生成时间 (UTC)**: %1")).arg(ts);
    md << quesail::trText(QStringLiteral("- **同步方向**: %1")).arg(directionText);
    md << quesail::trText(QStringLiteral("- **源端**: %1")).arg(srcDesc);
    md << quesail::trText(QStringLiteral("- **目标端**: %1")).arg(dstDesc);
    md << QStringLiteral("");
    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("差异统计")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("| 指标 | 数量 |"));
    md << QStringLiteral("| --- | ---: |");
    md << quesail::trText(QStringLiteral("| 比对对象总数 | %1 |")).arg(input.totalObjects);
    md << quesail::trText(QStringLiteral("| 仅源端（新增） | %1 |")).arg(input.onlyInSourceCount);
    md << quesail::trText(QStringLiteral("| 仅目标（删除） | %1 |")).arg(input.onlyInTargetCount);
    md << quesail::trText(QStringLiteral("| 有差异（修改） | %1 |")).arg(input.modifiedCount);
    md << quesail::trText(QStringLiteral("| 完全一致 | %1 |")).arg(input.identicalCount);
    md << quesail::trText(QStringLiteral("| 本次勾选同步对象 | %1 |")).arg(input.selectedCount);
    md << QStringLiteral("");

    if (!input.objectDiffs.isEmpty()) {
        const QSet<QString> selectedSet = buildSelectedSet(input.selectedObjectNames);
        md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("对象差异明细")));
        md << QStringLiteral("");
        md << quesail::trText(QStringLiteral("| 对象 | 类型 | 状态 | 勾选同步 | 变更说明 |"));
        md << QStringLiteral("| --- | --- | --- | --- | --- |");
        for (int i = 0; i < int(input.objectDiffs.size()); ++i) {
            const auto &diff = input.objectDiffs.at(i);
            const QString selectedText = isObjectSelected(selectedSet, diff)
                                             ? quesail::trText(QStringLiteral("是"))
                                             : quesail::trText(QStringLiteral("否"));
            md << QStringLiteral("| %1 | %2 | %3 | %4 | %5 |")
                      .arg(escapeMdCell(diff.objectName),
                           escapeMdCell(objectKindLabel(diff.objectKind)),
                           escapeMdCell(diffKindLabel(diff.kind)),
                           escapeMdCell(selectedText),
                           escapeMdCell(diffSummaryText(diff)));
        }
        md << QStringLiteral("");
    }

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("风险告警与策略预检")));
    md << QStringLiteral("");
    if (input.rollbackPlan.riskWarnings.isEmpty()) {
        md << quesail::trText(QStringLiteral("- 未检测到高危策略告警。"));
    } else {
        for (const QString &w : input.rollbackPlan.riskWarnings)
            md << QStringLiteral("- %1").arg(w);
    }
    md << QStringLiteral("");

    if (!input.rollbackPlan.preChangeBackupStatements.isEmpty()) {
        md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")));
        md << QStringLiteral("");
        md << QStringLiteral("```sql");
        md << input.rollbackPlan.preChangeBackupStatements.join(QStringLiteral("\n"));
        md << QStringLiteral("```");
        md << QStringLiteral("");
    }

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("正向同步 SQL（%1 条）")).arg(int(input.forwardStatements.size())));
    md << QStringLiteral("");
    md << QStringLiteral("```sql");
    const QString fwdSql = joinReportSqlStatements(input.forwardStatements, kMaxReportSqlStatements);
    md << (fwdSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无正向同步语句")) : fwdSql);
    md << QStringLiteral("```");
    md << QStringLiteral("");

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）")).arg(int(input.rollbackPlan.rollbackStatements.size())));
    md << QStringLiteral("");
    md << QStringLiteral("```sql");
    md << (input.rollbackPlan.rollbackScript.trimmed().isEmpty()
               ? quesail::trText(QStringLiteral("-- 无逆向回滚语句"))
               : input.rollbackPlan.rollbackScript.trimmed());
    md << QStringLiteral("```");
    return md.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString SchemaComparePane::formatChangeReviewHtml(const ChangeReviewReportInput &input) {
    const auto theme = quesail::activeThemeSpec();
    const QString title = quesail::trText(QStringLiteral("结构变更审查报告"));
    const QString ts = reportTimestamp(input);
    const QString directionText = reportDirectionText(input);
    const QString srcDesc = reportSourceDesc(input);
    const QString dstDesc = reportTargetDesc(input);
    const QSet<QString> selectedSet = buildSelectedSet(input.selectedObjectNames);
    const bool hasObjects = !input.objectDiffs.isEmpty();
    const bool hasBackup = !input.rollbackPlan.preChangeBackupStatements.isEmpty();

    const QString fwdSql = joinReportSqlStatements(input.forwardStatements, kMaxReportSqlStatements);
    const QString rbSql = input.rollbackPlan.rollbackScript.trimmed();
    const QString copyLabel = quesail::trText(QStringLiteral("复制 SQL"));
    const QString copiedLabel = quesail::trText(QStringLiteral("已复制"));

    QStringList html;
    html << QStringLiteral("<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                           "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
                           "<title>%1</title><style>%2</style></head><body>")
                .arg(title.toHtmlEscaped(), buildReportCss(theme));

    html << QStringLiteral("<div class=\"report-shell\">");
    html << QStringLiteral("<div class=\"toc-backdrop\" id=\"tocBackdrop\"></div>");

    // Left sticky navigation sidebar
    html << QStringLiteral("<aside class=\"toc-sidebar\" id=\"tocSidebar\" aria-label=\"%1\">")
                .arg(quesail::trText(QStringLiteral("目录导航")).toHtmlEscaped());
    html << QStringLiteral("<div class=\"toc-header\"><span class=\"toc-title\">%1</span></div>")
                .arg(quesail::trText(QStringLiteral("目录导航")).toHtmlEscaped());
    html << QStringLiteral("<input id=\"tocSearch\" class=\"toc-search\" type=\"search\" placeholder=\"%1\" aria-label=\"%1\">")
                .arg(quesail::trText(QStringLiteral("筛选目录与对象")).toHtmlEscaped());
    html << QStringLiteral("<nav class=\"toc-nav\" aria-label=\"%1\">")
                .arg(quesail::trText(QStringLiteral("报告目录")).toHtmlEscaped());
    html << QStringLiteral("<a class=\"toc-link\" href=\"#sec-overview\"><span>%1</span></a>")
                .arg(quesail::trText(QStringLiteral("概览信息")).toHtmlEscaped());
    html << QStringLiteral("<a class=\"toc-link\" href=\"#sec-stats\"><span>%1</span><span class=\"toc-count\">%2</span></a>")
                .arg(quesail::trText(QStringLiteral("差异统计")).toHtmlEscaped(), QString::number(input.totalObjects));

    if (hasObjects) {
        html << QStringLiteral("<a class=\"toc-link\" href=\"#sec-objects\"><span>%1</span><span class=\"toc-count\">%2</span></a>")
                    .arg(quesail::trText(QStringLiteral("对象差异明细")).toHtmlEscaped(),
                         QString::number(int(input.objectDiffs.size())));
        QStringList subLinks;
        int changedCount = 0;
        int shownLinks = 0;
        for (int i = 0; i < int(input.objectDiffs.size()); ++i) {
            const auto &diff = input.objectDiffs.at(i);
            if (diff.kind == quesail::SchemaDiffKind::Identical)
                continue;
            ++changedCount;
            if (shownLinks >= kMaxTocObjectLinks)
                continue;
            ++shownLinks;
            const QString key = diffKindKey(diff.kind);
            const QString sym = diffKindSymbol(diff.kind);
            const QString label = QStringLiteral("%1 %2").arg(diff.objectName, diffKindLabel(diff.kind));
            subLinks << QStringLiteral("<a class=\"toc-sublink\" href=\"#obj-%1\" data-label=\"%2\" title=\"%3\">"
                                       "<span class=\"toc-sym sym-%4\">%5</span>"
                                       "<span class=\"toc-obj-name\">%6</span></a>")
                            .arg(QString::number(i),
                                 label.toHtmlEscaped(),
                                 diff.objectName.toHtmlEscaped(),
                                 key,
                                 sym.toHtmlEscaped(),
                                 diff.objectName.toHtmlEscaped());
        }
        if (!subLinks.isEmpty()) {
            html << QStringLiteral("<div class=\"toc-sublist\" id=\"tocSublist\">");
            html << subLinks.join(QString());
            if (changedCount > shownLinks) {
                html << QStringLiteral("<div class=\"toc-note\">%1</div>")
                            .arg(quesail::trText(QStringLiteral("其余 %1 个变更对象见正文明细"))
                                     .arg(changedCount - shownLinks)
                                     .toHtmlEscaped());
            }
            html << QStringLiteral("</div>");
        }
    }

    html << QStringLiteral("<a class=\"toc-link\" href=\"#sec-warnings\"><span>%1</span><span class=\"toc-count\">%2</span></a>")
                .arg(quesail::trText(QStringLiteral("风险告警与策略预检")).toHtmlEscaped(),
                     QString::number(int(input.rollbackPlan.riskWarnings.size())));
    if (hasBackup) {
        html << QStringLiteral("<a class=\"toc-link\" href=\"#sec-backup\"><span>%1</span><span class=\"toc-count\">%2</span></a>")
                    .arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")).toHtmlEscaped(),
                         QString::number(int(input.rollbackPlan.preChangeBackupStatements.size())));
    }
    html << QStringLiteral("<a class=\"toc-link\" href=\"#sec-forward\"><span>%1</span><span class=\"toc-count\">%2</span></a>")
                .arg(quesail::trText(QStringLiteral("正向同步 SQL")).toHtmlEscaped(),
                     QString::number(int(input.forwardStatements.size())));
    html << QStringLiteral("<a class=\"toc-link\" href=\"#sec-rollback\"><span>%1</span><span class=\"toc-count\">%2</span></a>")
                .arg(quesail::trText(QStringLiteral("逆向回滚 SQL")).toHtmlEscaped(),
                     QString::number(int(input.rollbackPlan.rollbackStatements.size())));
    html << QStringLiteral("</nav>");
    html << QStringLiteral("<div class=\"toc-footer\"><a class=\"toc-top\" href=\"#top\">%1</a></div>")
                .arg(quesail::trText(QStringLiteral("返回顶部")).toHtmlEscaped());
    html << QStringLiteral("</aside>");

    // Main report content
    html << QStringLiteral("<main class=\"report-main\" id=\"top\">");
    html << QStringLiteral("<header class=\"report-header\"><h1>%1</h1>"
                           "<button type=\"button\" class=\"mobile-toc-btn\" id=\"tocToggleBtn\" "
                           "aria-controls=\"tocSidebar\" aria-expanded=\"false\">%2</button></header>")
                .arg(title.toHtmlEscaped(), quesail::trText(QStringLiteral("目录")).toHtmlEscaped());

    auto metaItem = [](const QString &label, const QString &value) {
        return QStringLiteral("<div class=\"meta-item\"><div class=\"meta-label\">%1</div>"
                              "<div class=\"meta-value\">%2</div></div>")
            .arg(label.toHtmlEscaped(), value.toHtmlEscaped());
    };
    html << QStringLiteral("<section id=\"sec-overview\"><h2>%1</h2><div class=\"meta-grid\">%2%3%4%5</div></section>")
                .arg(quesail::trText(QStringLiteral("概览信息")).toHtmlEscaped(),
                     metaItem(quesail::trText(QStringLiteral("生成时间 (UTC)")), ts),
                     metaItem(quesail::trText(QStringLiteral("同步方向")), directionText),
                     metaItem(quesail::trText(QStringLiteral("源端")), srcDesc),
                     metaItem(quesail::trText(QStringLiteral("目标端")), dstDesc));

    auto kpiCard = [](const QString &label, int value, const QString &extraClass) {
        return QStringLiteral("<div class=\"kpi-card %1\"><div class=\"kpi-label\">%2</div>"
                              "<div class=\"kpi-value\">%3</div></div>")
            .arg(extraClass, label.toHtmlEscaped(), QString::number(value));
    };
    auto statRow = [](const QString &label, int value) {
        return QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td></tr>")
            .arg(label.toHtmlEscaped(), QString::number(value));
    };
    html << QStringLiteral("<section id=\"sec-stats\"><h2>%1</h2><div class=\"kpi-grid\">%2%3%4%5%6%7</div>"
                           "<div class=\"table-wrap\"><table><thead><tr><th>%8</th><th class=\"num\">%9</th></tr></thead>"
                           "<tbody>%10%11%12%13%14%15</tbody></table></div></section>")
                .arg(quesail::trText(QStringLiteral("差异统计")).toHtmlEscaped(),
                     kpiCard(quesail::trText(QStringLiteral("比对对象总数")), input.totalObjects, QString()),
                     kpiCard(quesail::trText(QStringLiteral("仅源端（新增）")), input.onlyInSourceCount, QStringLiteral("kpi-src")),
                     kpiCard(quesail::trText(QStringLiteral("仅目标（删除）")), input.onlyInTargetCount, QStringLiteral("kpi-dst")),
                     kpiCard(quesail::trText(QStringLiteral("有差异（修改）")), input.modifiedCount, QStringLiteral("kpi-mod")),
                     kpiCard(quesail::trText(QStringLiteral("完全一致")), input.identicalCount, QStringLiteral("kpi-ok")),
                     kpiCard(quesail::trText(QStringLiteral("本次勾选同步对象")), input.selectedCount, QString()),
                     quesail::trText(QStringLiteral("指标")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("数量")).toHtmlEscaped(),
                     statRow(quesail::trText(QStringLiteral("比对对象总数")), input.totalObjects),
                     statRow(quesail::trText(QStringLiteral("仅源端（新增）")), input.onlyInSourceCount),
                     statRow(quesail::trText(QStringLiteral("仅目标（删除）")), input.onlyInTargetCount),
                     statRow(quesail::trText(QStringLiteral("有差异（修改）")), input.modifiedCount),
                     statRow(quesail::trText(QStringLiteral("完全一致")), input.identicalCount),
                     statRow(quesail::trText(QStringLiteral("本次勾选同步对象")), input.selectedCount));

    if (hasObjects) {
        html << QStringLiteral("<section id=\"sec-objects\"><h2>%1</h2>")
                    .arg(quesail::trText(QStringLiteral("对象差异明细")).toHtmlEscaped());
        html << QStringLiteral("<div class=\"obj-filters\">"
                               "<button type=\"button\" class=\"filter-btn active\" data-filter=\"all\">%1</button>"
                               "<button type=\"button\" class=\"filter-btn\" data-filter=\"only-source\">%2</button>"
                               "<button type=\"button\" class=\"filter-btn\" data-filter=\"only-target\">%3</button>"
                               "<button type=\"button\" class=\"filter-btn\" data-filter=\"modified\">%4</button>"
                               "<button type=\"button\" class=\"filter-btn\" data-filter=\"identical\">%5</button>"
                               "</div>")
                    .arg(quesail::trText(QStringLiteral("全部")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("仅源端")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("仅目标")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("有差异")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("完全一致")).toHtmlEscaped());

        html << QStringLiteral("<div class=\"table-wrap\"><table><thead><tr><th>%1</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th></tr></thead><tbody>")
                    .arg(quesail::trText(QStringLiteral("对象")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("类型")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("状态")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("勾选同步")).toHtmlEscaped(),
                         quesail::trText(QStringLiteral("变更说明")).toHtmlEscaped());
        for (int i = 0; i < int(input.objectDiffs.size()); ++i) {
            const auto &diff = input.objectDiffs.at(i);
            const QString key = diffKindKey(diff.kind);
            const bool selected = isObjectSelected(selectedSet, diff);
            const QString selectedBadge = selected
                                              ? QStringLiteral("<span class=\"badge badge-selected\">%1</span>")
                                                    .arg(quesail::trText(QStringLiteral("已勾选")).toHtmlEscaped())
                                              : quesail::trText(QStringLiteral("未勾选")).toHtmlEscaped();
            html << QStringLiteral("<tr data-diff-kind=\"%1\">"
                                   "<td><a class=\"obj-link\" href=\"#obj-%2\">%3</a></td>"
                                   "<td>%4</td>"
                                   "<td><span class=\"badge badge-%1\">%5</span></td>"
                                   "<td>%6</td><td>%7</td></tr>")
                        .arg(key,
                             QString::number(i),
                             diff.objectName.toHtmlEscaped(),
                             objectKindLabel(diff.objectKind).toHtmlEscaped(),
                             diffKindLabel(diff.kind).toHtmlEscaped(),
                             selectedBadge,
                             diffSummaryText(diff).toHtmlEscaped());
        }
        html << QStringLiteral("</tbody></table></div>");

        for (int i = 0; i < int(input.objectDiffs.size()); ++i) {
            const auto &diff = input.objectDiffs.at(i);
            const QString key = diffKindKey(diff.kind);
            const bool selected = isObjectSelected(selectedSet, diff);
            const QString selectedBadge = selected
                                              ? QStringLiteral("<span class=\"badge badge-selected\">%1</span>")
                                                    .arg(quesail::trText(QStringLiteral("已勾选同步")).toHtmlEscaped())
                                              : QString();
            html << QStringLiteral("<div class=\"obj-card\" id=\"obj-%1\" data-diff-kind=\"%2\">"
                                   "<div class=\"obj-card-head\">"
                                   "<div class=\"obj-card-title\"><h3>%3</h3>"
                                   "<span class=\"badge badge-%2\">%4</span>%5</div>"
                                   "<span class=\"meta-label\">%6</span></div>")
                        .arg(QString::number(i),
                             key,
                             diff.objectName.toHtmlEscaped(),
                             diffKindLabel(diff.kind).toHtmlEscaped(),
                             selectedBadge,
                             objectKindLabel(diff.objectKind).toHtmlEscaped());
            if (!diff.sourceMatchedName.isEmpty()) {
                html << QStringLiteral("<p class=\"obj-note\">%1</p>")
                            .arg(quesail::trText(QStringLiteral("检测为重命名对象，源端原名：%1"))
                                     .arg(diff.sourceMatchedName)
                                     .toHtmlEscaped());
            }
            if (!diff.properties.isEmpty()) {
                html << QStringLiteral("<div class=\"table-wrap\"><table><thead><tr><th>%1</th><th>%2</th><th>%3</th></tr></thead><tbody>")
                            .arg(quesail::trText(QStringLiteral("属性")).toHtmlEscaped(),
                                 quesail::trText(QStringLiteral("源端定义")).toHtmlEscaped(),
                                 quesail::trText(QStringLiteral("目标端定义")).toHtmlEscaped());
                for (const auto &prop : diff.properties) {
                    html << QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td></tr>")
                                .arg(prop.property.toHtmlEscaped(),
                                     prop.sourceValue.toHtmlEscaped(),
                                     prop.targetValue.toHtmlEscaped());
                }
                html << QStringLiteral("</tbody></table></div>");
            } else {
                html << QStringLiteral("<p class=\"obj-note\">%1</p>").arg(diffSummaryText(diff).toHtmlEscaped());
            }
            html << QStringLiteral("</div>");
        }
        html << QStringLiteral("</section>");
    }

    QString warningsHtml;
    if (input.rollbackPlan.riskWarnings.isEmpty()) {
        warningsHtml = QStringLiteral("<li class=\"ok\">%1</li>")
                           .arg(quesail::trText(QStringLiteral("未检测到高危策略告警。")).toHtmlEscaped());
    } else {
        for (const QString &w : input.rollbackPlan.riskWarnings)
            warningsHtml += QStringLiteral("<li class=\"warn\">%1</li>").arg(w.toHtmlEscaped());
    }
    html << QStringLiteral("<section id=\"sec-warnings\"><h2>%1</h2><ul class=\"warn-list\">%2</ul></section>")
                .arg(quesail::trText(QStringLiteral("风险告警与策略预检")).toHtmlEscaped(), warningsHtml);

    if (hasBackup) {
        html << QStringLiteral("<section id=\"sec-backup\"><div class=\"section-head\"><h2>%1</h2>"
                               "<button type=\"button\" class=\"copy-btn\" data-copy-target=\"sql-backup\">%2</button></div>"
                               "<pre id=\"sql-backup\">%3</pre></section>")
                    .arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")).toHtmlEscaped(),
                         copyLabel.toHtmlEscaped(),
                         input.rollbackPlan.preChangeBackupStatements.join(QStringLiteral("\n")).toHtmlEscaped());
    }

    html << QStringLiteral("<section id=\"sec-forward\"><div class=\"section-head\"><h2>%1</h2>"
                           "<button type=\"button\" class=\"copy-btn\" data-copy-target=\"sql-forward\">%2</button></div>"
                           "<pre id=\"sql-forward\">%3</pre></section>")
                .arg(quesail::trText(QStringLiteral("正向同步 SQL（%1 条）"))
                         .arg(int(input.forwardStatements.size()))
                         .toHtmlEscaped(),
                     copyLabel.toHtmlEscaped(),
                     (fwdSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无正向同步语句")) : fwdSql).toHtmlEscaped());

    html << QStringLiteral("<section id=\"sec-rollback\"><div class=\"section-head\"><h2>%1</h2>"
                           "<button type=\"button\" class=\"copy-btn\" data-copy-target=\"sql-rollback\">%2</button></div>"
                           "<pre id=\"sql-rollback\">%3</pre></section>")
                .arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）"))
                         .arg(int(input.rollbackPlan.rollbackStatements.size()))
                         .toHtmlEscaped(),
                     copyLabel.toHtmlEscaped(),
                     (rbSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无逆向回滚语句")) : rbSql).toHtmlEscaped());

    html << QStringLiteral("</main></div>");
    html << QStringLiteral("<script>%1</script></body></html>").arg(buildReportScript(copiedLabel, copyLabel));
    return html.join(QLatin1Char('\n'));
}

bool SchemaComparePane::exportChangeReviewDocx(const ChangeReviewReportInput &input,
                                               const QString &filePath,
                                               QString *errorOut) {
    const QString docxHtml = buildChangeReviewDocxHtml(input);
    return quesail::ui::exportHtmlReportToDocx(
        docxHtml,
        filePath,
        quesail::trText(QStringLiteral("结构变更审查报告")),
        errorOut);
}
