#include "quesail/migration_engine.hpp"
#include "quesail/i18n.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_ir.hpp"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cmath>
#include <initializer_list>

namespace quesail {
namespace {

struct ReportNavSection {
    QString id;
    QString label;
    QString badge;
    QString badgeClass;
};

QString formatReportElapsed(qint64 ms) {
    if (ms < 1000)
        return QStringLiteral("%1 ms").arg(ms);
    if (ms < 60000)
        return QStringLiteral("%1 s (%2 ms)").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 2)).arg(ms);
    const qint64 sec = ms / 1000;
    return QStringLiteral("%1m %2s (%3 ms)").arg(sec / 60).arg(sec % 60).arg(ms);
}

QString htmlProgressBar(double pct, const QString &color) {
    const int w = qBound(0, static_cast<int>(std::lround(pct)), 100);
    const QString fill = (w > 0)
                             ? QStringLiteral("<td width=\"%1%\" style=\"background:%2;height:10px;\"></td>").arg(w).arg(color)
                             : QString{};
    const QString rest = (w < 100)
                             ? QStringLiteral("<td width=\"%1%\" style=\"background:#e5e7eb;height:10px;\"></td>").arg(100 - w)
                             : QString{};
    return QStringLiteral("<table width=\"100%\" cellspacing=\"0\" cellpadding=\"0\" style=\"border:0;margin:0;\"><tr>%1%2</tr></table>")
        .arg(fill, rest);
}

QString reportObjectDetail(const MigrationObjectResult &obj) {
    const auto summary = semanticAuditSummary(obj.semanticAudit);
    if (summary.isEmpty())
        return obj.errorSummary;
    return obj.errorSummary.isEmpty() ? summary : quesail::trText(QStringLiteral("%1；%2")).arg(obj.errorSummary, summary);
}

QString formatTableListLine(const QVector<SourceTablePortrait> &tables, bool showLobCols) {
    if (tables.isEmpty())
        return quesail::trText(QStringLiteral("无")).toHtmlEscaped();
    QStringList items;
    const int limit = qMin(int(tables.size()), 20);
    for (int i = 0; i < limit; ++i) {
        const auto &t = tables.at(i);
        QString entry = t.schema.isEmpty() ? t.name : (t.schema + QLatin1Char('.') + t.name);
        if (showLobCols && !t.lobColumns.isEmpty())
            entry += QStringLiteral(" [%1]").arg(t.lobColumns.join(QStringLiteral(", ")));
        items.append(entry.toHtmlEscaped());
    }
    QString out = items.join(QStringLiteral("、"));
    if (int(tables.size()) > limit)
        out += QStringLiteral(" ") + quesail::trText(QStringLiteral("等共 %1 张")).arg(int(tables.size())).toHtmlEscaped();
    return out;
}

QString renderReportCss() {
    return QStringLiteral(
        "<style>"
        "html{scroll-behavior:smooth;}"
        "*{box-sizing:border-box;}"
        "body{font-family:-apple-system,BlinkMacSystemFont,'PingFang SC','Segoe UI',sans-serif;margin:0;color:#1f2328;background:#ffffff;}"
        ".report-shell{display:flex;min-height:100vh;align-items:stretch;}"
        ".report-sidebar{width:248px;flex:0 0 248px;position:sticky;top:0;height:100vh;overflow-y:auto;background:#f8fafc;border-right:1px solid #d0d7de;padding:14px 12px;display:flex;flex-direction:column;gap:10px;z-index:20;}"
        ".report-shell.sidebar-collapsed .report-sidebar{display:none;}"
        ".sidebar-head{padding-bottom:10px;border-bottom:1px solid #e2e8f0;}"
        ".sidebar-title-row{display:flex;align-items:center;justify-content:space-between;gap:8px;}"
        ".sidebar-title{font-size:13px;font-weight:700;color:#0f172a;}"
        ".sidebar-route{font-size:11px;color:#475569;margin-top:4px;word-break:break-word;}"
        ".sidebar-score{display:inline-block;margin-top:6px;padding:2px 8px;border-radius:10px;font-size:11px;font-weight:600;background:#eef2f7;color:#0f172a;}"
        ".sidebar-toggle-btn{border:1px solid #cbd5e1;background:#ffffff;color:#334155;border-radius:4px;padding:2px 8px;font-size:11px;cursor:pointer;line-height:1.5;}"
        ".sidebar-toggle-btn:hover{background:#f1f5f9;color:#0f172a;}"
        ".sidebar-nav{display:flex;flex-direction:column;gap:2px;}"
        ".nav-item{display:flex;align-items:center;justify-content:space-between;gap:6px;padding:6px 8px;border-radius:4px;text-decoration:none;font-size:12px;color:#334155;border-left:3px solid transparent;transition:background .12s,color .12s;}"
        ".nav-item:hover{background:#eef2f6;color:#0f172a;}"
        ".nav-item.active{background:#e0ecff;color:#1d4ed8;border-left-color:#1d4ed8;font-weight:600;}"
        ".nav-label{flex:1;min-width:0;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}"
        ".nav-badge{flex:none;font-size:10px;font-weight:600;padding:1px 6px;border-radius:9px;background:#e2e8f0;color:#475569;}"
        ".nav-badge.ok{background:#dcfce7;color:#166534;}"
        ".nav-badge.warn{background:#fef3c7;color:#92400e;}"
        ".nav-badge.err{background:#fee2e2;color:#991b1b;}"
        ".nav-badge.info{background:#dbeafe;color:#1e40af;}"
        ".report-main{flex:1;min-width:0;padding:22px 28px 40px 28px;max-width:1280px;}"
        ".sidebar-toggle-bar{display:none;margin-bottom:10px;}"
        "section[id]{scroll-margin-top:16px;}"
        "h1{font-size:20px;margin:0 0 6px 0;} h2{font-size:14px;margin:20px 0 8px 0;border-bottom:1px solid #d0d7de;padding-bottom:4px;color:#0f172a;}"
        "h3{font-size:12.5px;margin:12px 0 6px 0;color:#1e293b;}"
        ".meta{color:#57606a;font-size:12px;margin-bottom:12px;line-height:1.6;}"
        ".summary-box{border:1px solid #d0d7de;background:#f8fafc;padding:12px 14px;margin-bottom:14px;font-size:12px;line-height:1.65;}"
        "table.data{width:100%;border-collapse:collapse;font-size:12px;margin-bottom:12px;}"
        "table.data th,table.data td{border:1px solid #d0d7de;padding:6px 8px;text-align:left;vertical-align:middle;}"
        "table.data th{background:#f1f5f9;font-weight:600;color:#1e293b;}"
        "table.kv th{width:16%;background:#f8fafc;color:#475569;font-weight:600;}"
        "table.kv td{width:34%;}"
        "table.kpi{width:100%;border-collapse:separate;border-spacing:6px;margin-bottom:12px;}"
        "table.kpi td{border:1px solid #d0d7de;background:#f8fafc;padding:8px 10px;width:25%;vertical-align:top;}"
        ".k{font-size:11px;color:#64748b;} .v{font-size:15px;font-weight:700;color:#0f172a;margin:3px 0;} .sub{font-size:11px;color:#475569;}"
        ".ok{color:#1a7f37;font-weight:600;} .warn{color:#9a6700;font-weight:600;} .err{color:#cf222e;font-weight:600;} .info{color:#0969da;font-weight:600;}"
        ".num{text-align:right;font-variant-numeric:tabular-nums;}"
        "code{background:#f1f5f9;padding:1px 4px;font-family:ui-monospace,monospace;font-size:11px;}"
        "@media (max-width:960px){"
        ".report-sidebar{position:fixed;left:0;top:0;bottom:0;transform:translateX(-100%);transition:transform .2s ease;box-shadow:0 8px 24px rgba(15,23,42,.18);}"
        ".report-shell.mobile-open .report-sidebar{transform:translateX(0);display:flex;}"
        ".sidebar-toggle-bar{display:block;}"
        ".report-main{padding:16px 14px 32px 14px;}"
        "}"
        "@media print{"
        ".report-sidebar,.sidebar-toggle-bar{display:none!important;}"
        ".report-shell{display:block;}"
        ".report-main{max-width:none;padding:0;}"
        "}"
        "</style>");
}

QString renderSidebarScript() {
    return QStringLiteral(
        "<script>(function(){"
        "var shell=document.getElementById('reportShell');"
        "var toggle=document.getElementById('sidebarToggle');"
        "var openBtn=document.getElementById('sidebarOpenBtn');"
        "var links=Array.prototype.slice.call(document.querySelectorAll('.nav-item'));"
        "function isMobile(){return window.innerWidth<=960;}"
        "function setActive(id){links.forEach(function(a){a.classList.toggle('active',a.getAttribute('data-target')===id);});}"
        "if(toggle&&shell){toggle.addEventListener('click',function(){if(isMobile()){shell.classList.remove('mobile-open');}else{shell.classList.toggle('sidebar-collapsed');if(openBtn)openBtn.parentElement.style.display=shell.classList.contains('sidebar-collapsed')?'block':'';}});}"
        "if(openBtn&&shell){openBtn.addEventListener('click',function(){if(isMobile()){shell.classList.toggle('mobile-open');}else{shell.classList.remove('sidebar-collapsed');openBtn.parentElement.style.display='';}});}"
        "links.forEach(function(a){a.addEventListener('click',function(){var id=a.getAttribute('data-target');if(id)setActive(id);if(isMobile()&&shell)shell.classList.remove('mobile-open');});});"
        "var sections=links.map(function(a){return document.getElementById(a.getAttribute('data-target'));}).filter(Boolean);"
        "if(sections.length>0){setActive(sections[0].id);}"
        "if('IntersectionObserver' in window&&sections.length>0){"
        "var io=new IntersectionObserver(function(entries){var vis=entries.filter(function(e){return e.isIntersecting;}).sort(function(x,y){return x.boundingClientRect.top-y.boundingClientRect.top;});if(vis.length>0)setActive(vis[0].target.id);},{rootMargin:'-10% 0px -70% 0px',threshold:[0,0.1]});"
        "sections.forEach(function(s){io.observe(s);});"
        "}else if(sections.length>0){"
        "window.addEventListener('scroll',function(){var best=sections[0].id;for(var i=0;i<sections.length;i++){if(sections[i].getBoundingClientRect().top<=100)best=sections[i].id;}setActive(best);},{passive:true});"
        "}"
        "})();</script>");
}

} // namespace

QString renderMigrationReportHtml(const MigrationTaskReport &report) {
    auto esc = [](const QString &s) { return s.toHtmlEscaped(); };
    const auto trH = [&](const QString &s) { return esc(quesail::trText(s)); };
    const auto headerRow = [&](std::initializer_list<const char *> cols) {
        QString r = QStringLiteral("<table class=\"data\"><thead><tr>");
        for (const char *c : cols)
            r += QStringLiteral("<th>%1</th>").arg(trH(QString::fromUtf8(c)));
        r += QStringLiteral("</tr></thead><tbody>");
        return r;
    };

    const MigrationReportAnalysis a = analyzeMigrationReport(report);
    const QString stateText = report.cancelled ? QStringLiteral("已取消")
                                               : (report.paused ? QStringLiteral("已暂停（可断点续传）")
                                                                : (a.unresolvedErrorCount == 0 ? QStringLiteral("全部完成") : QStringLiteral("完成（含失败项）")));
    const QString gradeColor = (a.healthScore >= 90) ? QStringLiteral("#1a7f37")
                                                     : ((a.healthScore >= 75) ? QStringLiteral("#0969da")
                                                                              : ((a.healthScore >= 50) ? QStringLiteral("#9a6700")
                                                                                                       : QStringLiteral("#cf222e")));
    const QString srcVer = report.sourceVersion.trimmed().isEmpty() ? QString{} : QStringLiteral(" ") + report.sourceVersion.trimmed();
    const QString dstVer = report.targetVersion.trimmed().isEmpty() ? QString{} : QStringLiteral(" ") + report.targetVersion.trimmed();

    QVector<ReportNavSection> nav;
    QString body;
    body.reserve(32768);

    // Overview & KPI Section
    nav.append(ReportNavSection{QStringLiteral("sec-overview"), quesail::trText(QStringLiteral("总览与评分")),
                                QString::number(a.healthScore),
                                (a.healthScore >= 90) ? QStringLiteral("ok") : ((a.healthScore >= 60) ? QStringLiteral("warn") : QStringLiteral("err"))});
    body += QStringLiteral("<section id=\"sec-overview\">");
    body += QStringLiteral("<h1>%1</h1>").arg(trH(QStringLiteral("Quesail 跨库迁移详细分析报告")));
    body += QStringLiteral("<div class=\"meta\">%1 · %2<br>%3</div>")
                .arg(quesail::trText(QStringLiteral("任务 ID: %1 · 源库: %2 (%3%4) → 目标库: %5 (%6%7)"))
                         .arg(QStringLiteral("<code>%1</code>").arg(esc(report.taskId)),
                              QStringLiteral("<b>%1</b>").arg(esc(report.sourceName)),
                              esc(databaseKindName(report.sourceDriver)), esc(srcVer),
                              QStringLiteral("<b>%1</b>").arg(esc(report.targetName)),
                              esc(databaseKindName(report.targetDriver)), esc(dstVer)),
                     trH(report.modeSummary),
                     quesail::trText(QStringLiteral("开始: %1 · 结束: %2 · 执行状态: %3"))
                         .arg(esc(report.startedAt),
                              esc(report.finishedAt),
                              QStringLiteral("<b>%1</b>").arg(trH(stateText))));

    body += QStringLiteral("<div class=\"summary-box\"><div style=\"font-size:14px;font-weight:700;color:%1;margin-bottom:4px;\">%2</div>%3</div>")
                .arg(gradeColor,
                     quesail::trText(QStringLiteral("迁移健康度评分：%1 / 100（%2） · 对象成功率：%3%"))
                         .arg(a.healthScore)
                         .arg(trH(a.healthGrade), QString::number(a.objectSuccessRatePercent, 'f', 1)),
                     trH(a.executiveSummary));

    const QString srcSpaceText = a.sourceTotalBytes > 0 ? formatMigrationBytes(a.sourceTotalBytes)
                                                      : quesail::trText(QStringLiteral("未采集"));
    const QString tgtSpaceText = a.targetTotalBytes > 0 ? formatMigrationBytes(a.targetTotalBytes)
                                                      : quesail::trText(QStringLiteral("未采集"));
    const QString ratioSub = a.storageRatio > 0.0
                                 ? quesail::trText(QStringLiteral("源库 %1 · 倍率 %2x")).arg(srcSpaceText, QString::number(a.storageRatio, 'f', 2))
                                 : quesail::trText(QStringLiteral("源库 %1")).arg(srcSpaceText);

    body += QStringLiteral("<table class=\"kpi\"><tr>"
                           "<td><div class=\"k\">%1</div><div class=\"v\">%2 / %3</div><div class=\"sub\">%4</div></td>"
                           "<td><div class=\"k\">%5</div><div class=\"v\">%6</div><div class=\"sub\">%7</div></td>"
                           "<td><div class=\"k\">%8</div><div class=\"v\"><span class=\"ok\">%9</span> / <span class=\"err\">%10</span></div><div class=\"sub\">%11</div></td>"
                           "<td><div class=\"k\">%12</div><div class=\"v\">%13</div><div class=\"sub\">S4 %14 · S5 %15</div></td>"
                           "</tr><tr>"
                           "<td><div class=\"k\">%16</div><div class=\"v\">%17</div><div class=\"sub\">%18</div></td>"
                           "<td><div class=\"k\">%19</div><div class=\"v\">%20</div><div class=\"sub\">%21</div></td>"
                           "<td><div class=\"k\">%22</div><div class=\"v\">%23</div><div class=\"sub\">%24</div></td>"
                           "<td><div class=\"k\">%25</div><div class=\"v\">%26</div><div class=\"sub\">%27</div></td>"
                           "</tr></table>")
                .arg(trH(QStringLiteral("迁移总条目 / 结构对象")))
                .arg(a.totalItems)
                .arg(a.schemaObjectCount)
                .arg(esc(quesail::trText(QStringLiteral("已创建结构对象 %1 个 · 数据表 %2 张")).arg(a.createdObjectCount).arg(a.dataTableCount)),
                     trH(QStringLiteral("迁移数据总量与速率")),
                     esc(quesail::trText(QStringLiteral("%1 行")).arg(a.migratedRows)),
                     esc(quesail::trText(QStringLiteral("失败 %1 行 · 均速 %2 行/秒"))
                             .arg(a.failedRows)
                             .arg(a.throughputRowsPerSec > 0.0 ? QString::number(a.throughputRowsPerSec, 'f', 1) : QStringLiteral("0"))),
                     trH(QStringLiteral("对象结果分布")),
                     esc(quesail::trText(QStringLiteral("%1 成功")).arg(a.successCount + a.resolvedCount)),
                     esc(quesail::trText(QStringLiteral("%1 失败")).arg(a.failedCount)),
                     esc(quesail::trText(QStringLiteral("告警 %1 · 跳过 %2 · 已修复 %3")).arg(a.warningCount).arg(a.skippedCount).arg(a.resolvedCount)))
                .arg(trH(QStringLiteral("迁移总耗时")),
                     esc(formatReportElapsed(a.totalElapsedMs)),
                     esc(formatReportElapsed(a.schemaElapsedMs)),
                     esc(formatReportElapsed(a.dataElapsedMs)),
                     trH(QStringLiteral("加索引耗时 (S6)")),
                     esc(formatReportElapsed(a.indexElapsedMs)),
                     trH(QStringLiteral("二级索引 / 唯一索引重建耗时")),
                     trH(QStringLiteral("加约束与外键耗时 (S6)")),
                     esc(formatReportElapsed(a.postConstraintsElapsedMs)),
                     esc(quesail::trText(QStringLiteral("加外键 %1 · 加约束 %2"))
                             .arg(formatReportElapsed(a.foreignKeyElapsedMs), formatReportElapsed(a.constraintElapsedMs))),
                     trH(QStringLiteral("后置校验耗时 (S7)")),
                     esc(formatReportElapsed(a.verifyElapsedMs)),
                     trH(QStringLiteral("对象/行数/例程/抽样/外键校验")),
                     trH(QStringLiteral("迁移后目标占用空间")),
                     esc(tgtSpaceText),
                     esc(ratioSub));
    body += QStringLiteral("</section>");

    // AI Health Summary & Pre-Go-Live Checklist (Phase 2)
    if (!report.aiHealthSummary.trimmed().isEmpty()
        || !report.aiResidualRisks.isEmpty()
        || !report.aiPreGoLiveChecklist.isEmpty()
        || !report.aiIndexRecommendations.isEmpty()) {
        nav.append(ReportNavSection{QStringLiteral("sec-ai"), quesail::trText(QStringLiteral("AI 总结与清单")),
                                    QStringLiteral("AI"), QStringLiteral("info")});
        auto renderListBlock = [&](const QString &heading, const QStringList &items) {
            if (items.isEmpty())
                return;
            body += QStringLiteral("<div style=\"margin-top:8px;\"><b>%1</b><ul style=\"margin:4px 0 4px 18px;padding:0;\">")
                        .arg(trH(heading));
            for (const QString &item : items) {
                if (!item.trimmed().isEmpty())
                    body += QStringLiteral("<li>%1</li>").arg(trH(item));
            }
            body += QStringLiteral("</ul></div>");
        };
        body += QStringLiteral("<section id=\"sec-ai\"><h2>%1</h2>").arg(trH(QStringLiteral("AI 迁移健康总结与上线前检查清单")));
        body += QStringLiteral("<div class=\"summary-box\">");
        if (!report.aiHealthSummary.trimmed().isEmpty()) {
            body += QStringLiteral("<div style=\"font-weight:600;color:#0f172a;margin-bottom:4px;\">%1</div><div>%2</div>")
                        .arg(trH(QStringLiteral("AI 综合诊断结论")), trH(report.aiHealthSummary));
        }
        renderListBlock(QStringLiteral("遗留风险与注意事项"), report.aiResidualRisks);
        renderListBlock(QStringLiteral("上线前核对清单"), report.aiPreGoLiveChecklist);
        renderListBlock(QStringLiteral("迁移后索引与存储优化建议"), report.aiIndexRecommendations);
        body += QStringLiteral("</div></section>");
    }

    // Source Database Portrait Section
    const SourceDatabasePortrait &sp = report.sourcePortrait;
    const bool hasSourcePortrait = (sp.databaseKind != DatabaseKind::Unknown);
    const int srcRiskCount = int(sp.compatibilityRisks.size());
    nav.append(ReportNavSection{QStringLiteral("sec-source-portrait"), quesail::trText(QStringLiteral("源库画像")),
                                srcRiskCount > 0 ? QString::number(srcRiskCount) : (hasSourcePortrait ? quesail::trText(QStringLiteral("已采集")) : QString{}),
                                srcRiskCount > 0 ? QStringLiteral("warn") : (hasSourcePortrait ? QStringLiteral("ok") : QString{})});
    body += QStringLiteral("<section id=\"sec-source-portrait\"><h2>%1</h2>").arg(trH(QStringLiteral("源库画像")));
    const QString spVersion = !sp.version.trimmed().isEmpty() ? sp.version.trimmed()
                              : (!report.sourceVersion.trimmed().isEmpty() ? report.sourceVersion.trimmed() : quesail::trText(QStringLiteral("未知")));
    const DatabaseKind spKind = hasSourcePortrait ? sp.databaseKind : report.sourceDriver;
    const QString spCharset = QStringLiteral("%1 / %2")
                                  .arg(sp.charset.trimmed().isEmpty() ? quesail::trText(QStringLiteral("未采集")) : sp.charset.trimmed(),
                                       sp.collation.trimmed().isEmpty() ? quesail::trText(QStringLiteral("默认")) : sp.collation.trimmed());
    const qint64 spBytes = sp.totalEstimatedBytes > 0 ? sp.totalEstimatedBytes : report.sourceTotalBytes;
    const QString spBytesText = spBytes > 0 ? formatMigrationBytes(spBytes) : quesail::trText(QStringLiteral("未采集"));
    int spTotalObjects = 0;
    for (auto it = sp.objectCounts.cbegin(); it != sp.objectCounts.cend(); ++it)
        spTotalObjects += it.value();
    if (spTotalObjects == 0)
        spTotalObjects = a.schemaObjectCount;

    body += QStringLiteral("<table class=\"data kv\"><tbody>"
                           "<tr><th>%1</th><td>%2</td><th>%3</th><td>%4</td></tr>"
                           "<tr><th>%5</th><td>%6</td><th>%7</th><td>%8</td></tr>"
                           "<tr><th>%9</th><td>%10</td><th>%11</th><td>%12</td></tr>"
                           "<tr><th>%13</th><td>%14</td><th>%15</th><td>%16</td></tr>"
                           "</tbody></table>")
                .arg(trH(QStringLiteral("源库名称")), esc(report.sourceName.isEmpty() ? QStringLiteral("-") : report.sourceName),
                     trH(QStringLiteral("数据库类型与版本")), esc(QStringLiteral("%1 %2").arg(databaseKindName(spKind), spVersion).trimmed()),
                     trH(QStringLiteral("实例名称")), esc(sp.instanceName.trimmed().isEmpty() ? QStringLiteral("-") : sp.instanceName.trimmed()),
                     trH(QStringLiteral("字符集 / 排序规则")), esc(spCharset),
                     trH(QStringLiteral("预估总行数")), esc(hasSourcePortrait ? QString::number(sp.totalEstimatedRows) : quesail::trText(QStringLiteral("未采集"))),
                     trH(QStringLiteral("预估总体积")), esc(spBytesText),
                     trH(QStringLiteral("涉及 Schema 数")), esc(hasSourcePortrait ? QString::number(int(sp.schemas.size())) : quesail::trText(QStringLiteral("未采集"))),
                     trH(QStringLiteral("源库对象总数")), esc(QString::number(spTotalObjects)));

    if (!hasSourcePortrait) {
        body += QStringLiteral("<div class=\"summary-box\">%1</div>")
                    .arg(trH(QStringLiteral("本次任务未采集迁前源库画像，仅展示执行阶段记录的源库基础信息。")));
    } else {
        if (!sp.schemas.isEmpty()) {
            body += QStringLiteral("<h3>%1</h3>").arg(trH(QStringLiteral("Schema 概览")));
            body += headerRow({"Schema", "表数量", "对象总数", "预估体积"});
            for (const auto &s : sp.schemas) {
                body += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td><td class=\"num\">%3</td><td class=\"num\">%4</td></tr>")
                            .arg(esc(s.name)).arg(s.tableCount).arg(s.objectCount)
                            .arg(esc(formatMigrationBytes(s.estimatedBytes)));
            }
            body += QStringLiteral("</tbody></table>");
        }
        if (!sp.objectCounts.isEmpty()) {
            body += QStringLiteral("<h3>%1</h3>").arg(trH(QStringLiteral("源库对象类型分布")));
            body += headerRow({"对象类型", "数量"});
            for (auto it = sp.objectCounts.cbegin(); it != sp.objectCounts.cend(); ++it) {
                if (it.value() > 0) {
                    body += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td></tr>")
                                .arg(trH(migrationObjectKindLabel(it.key()))).arg(it.value());
                }
            }
            body += QStringLiteral("</tbody></table>");
        }
        if (!sp.topLargestTables.isEmpty()) {
            body += QStringLiteral("<h3>%1</h3>").arg(trH(QStringLiteral("源库大表清单")));
            body += headerRow({"Schema", "表名", "行数", "预估体积", "特征标记"});
            for (const auto &t : sp.topLargestTables) {
                QStringList flags;
                if (!t.hasPrimaryKey) flags.append(quesail::trText(QStringLiteral("无主键")));
                if (t.hasLob) flags.append(quesail::trText(QStringLiteral("含 LOB")));
                if (t.isPartitioned) flags.append(quesail::trText(QStringLiteral("分区表")));
                if (t.hasTrigger) flags.append(quesail::trText(QStringLiteral("含触发器")));
                body += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"num\">%3</td><td class=\"num\">%4</td><td>%5</td></tr>")
                            .arg(esc(t.schema), esc(t.name))
                            .arg(t.rowCount)
                            .arg(esc(formatMigrationBytes(t.sizeBytes)),
                                 esc(flags.isEmpty() ? quesail::trText(QStringLiteral("标准表")) : flags.join(QStringLiteral("、"))));
            }
            body += QStringLiteral("</tbody></table>");
        }
        body += QStringLiteral("<h3>%1</h3>").arg(trH(QStringLiteral("重点结构特征")));
        body += headerRow({"特征维度", "数量", "对象示例"});
        body += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td><td>%3</td></tr>")
                    .arg(trH(QStringLiteral("大对象 LOB 表"))).arg(int(sp.lobTables.size())).arg(formatTableListLine(sp.lobTables, true));
        body += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td><td>%3</td></tr>")
                    .arg(trH(QStringLiteral("分区表"))).arg(int(sp.partitionedTables.size())).arg(formatTableListLine(sp.partitionedTables, false));
        body += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td><td>%3</td></tr>")
                    .arg(trH(QStringLiteral("无主键表"))).arg(int(sp.noPrimaryKeyTables.size())).arg(formatTableListLine(sp.noPrimaryKeyTables, false));
        body += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td><td>%3</td></tr>")
                    .arg(trH(QStringLiteral("含触发器表"))).arg(int(sp.triggeredTables.size())).arg(formatTableListLine(sp.triggeredTables, false));
        QStringList cycleTexts;
        for (const auto &cycle : sp.circularFkTables)
            cycleTexts.append(esc(cycle.tables.join(QStringLiteral(" → "))));
        body += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td><td>%3</td></tr>")
                    .arg(trH(QStringLiteral("外键循环依赖"))).arg(int(sp.circularFkTables.size()))
                    .arg(cycleTexts.isEmpty() ? trH(QStringLiteral("无")) : cycleTexts.join(QStringLiteral("；")));
        body += QStringLiteral("</tbody></table>");

        if (!sp.compatibilityRisks.isEmpty()) {
            body += QStringLiteral("<h3>%1</h3>").arg(trH(QStringLiteral("源库兼容性风险清单")));
            body += headerRow({"对象", "类型", "风险类别", "详情", "建议处理"});
            for (const auto &rk : sp.compatibilityRisks) {
                body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td></tr>")
                            .arg(esc(rk.schema.isEmpty() ? rk.objectName : rk.schema + QLatin1Char('.') + rk.objectName),
                                 trH(migrationObjectKindLabel(rk.kind)),
                                 trH(rk.riskCategory),
                                 trH(rk.detail),
                                 trH(rk.recommendedHandling));
            }
            body += QStringLiteral("</tbody></table>");
        }
        if (!sp.warnings.isEmpty()) {
            body += QStringLiteral("<div class=\"summary-box\"><b>%1</b><ul style=\"margin:4px 0 0 18px;padding:0;\">")
                        .arg(trH(QStringLiteral("源库画像采集提醒")));
            for (const QString &w : sp.warnings)
                body += QStringLiteral("<li>%1</li>").arg(trH(w));
            body += QStringLiteral("</ul></div>");
        }
    }
    body += QStringLiteral("</section>");

    // Target Database Overview Section
    const TargetDatabasePortrait &tp = report.targetPortrait;
    const bool hasTargetPortrait = (tp.databaseKind != DatabaseKind::Unknown);
    const QString tpSpaceCls = (tp.spaceStatus == QLatin1String("充足")) ? QStringLiteral("ok")
                               : ((tp.spaceStatus == QLatin1String("警告")) ? QStringLiteral("warn")
                                  : ((tp.spaceStatus == QLatin1String("不足")) ? QStringLiteral("err") : QString{}));
    nav.append(ReportNavSection{QStringLiteral("sec-target-portrait"), quesail::trText(QStringLiteral("目标库概况")),
                                tp.spaceStatus.trimmed().isEmpty() ? QString{} : quesail::trText(tp.spaceStatus.trimmed()),
                                tpSpaceCls});
    body += QStringLiteral("<section id=\"sec-target-portrait\"><h2>%1</h2>").arg(trH(QStringLiteral("目标库概况")));
    const QString tpVersion = !tp.version.trimmed().isEmpty() ? tp.version.trimmed()
                              : (!report.targetVersion.trimmed().isEmpty() ? report.targetVersion.trimmed() : quesail::trText(QStringLiteral("未知")));
    const DatabaseKind tpKind = hasTargetPortrait ? tp.databaseKind : report.targetDriver;
    const QString tpSchemaStatus = !hasTargetPortrait
                                       ? quesail::trText(QStringLiteral("未采集"))
                                       : (tp.exists ? quesail::trText(QStringLiteral("已存在（迁前已有 %1 个对象）")).arg(tp.existingObjectCount)
                                                    : quesail::trText(QStringLiteral("迁移前不存在（自动创建）")));
    const QString tpSchemaLine = tp.schemaName.trimmed().isEmpty()
                                     ? tpSchemaStatus
                                     : QStringLiteral("%1 · %2").arg(tp.schemaName.trimmed(), tpSchemaStatus);
    const bool charsetMismatch = !sp.charset.trimmed().isEmpty() && !tp.charset.trimmed().isEmpty() &&
                                 sp.charset.trimmed().compare(tp.charset.trimmed(), Qt::CaseInsensitive) != 0;
    QString tpCharsetHtml = esc(QStringLiteral("%1 / %2")
                                    .arg(tp.charset.trimmed().isEmpty() ? quesail::trText(QStringLiteral("未采集")) : tp.charset.trimmed(),
                                         tp.collation.trimmed().isEmpty() ? quesail::trText(QStringLiteral("默认")) : tp.collation.trimmed()));
    if (charsetMismatch)
        tpCharsetHtml += QStringLiteral(" <span class=\"warn\">(%1)</span>").arg(trH(QStringLiteral("与源库字符集不同")));
    const QString availText = (tp.availableBytes >= 0) ? formatMigrationBytes(tp.availableBytes) : quesail::trText(QStringLiteral("未采集"));
    const QString tsCapText = (tp.tablespaceCapacityBytes >= 0) ? formatMigrationBytes(tp.tablespaceCapacityBytes) : quesail::trText(QStringLiteral("未采集"));
    const QString reqText = (tp.estimatedRequiredBytes > 0)
                                ? QStringLiteral("%1 (%2x)").arg(formatMigrationBytes(tp.estimatedRequiredBytes), QString::number(tp.indexOverheadFactor, 'f', 2))
                                : quesail::trText(QStringLiteral("未估算"));
    const QString spaceBadgeHtml = tp.spaceStatus.trimmed().isEmpty()
                                       ? trH(QStringLiteral("未评估"))
                                       : QStringLiteral("<span class=\"%1\">%2</span>").arg(tpSpaceCls, trH(tp.spaceStatus.trimmed()));
    const QString actualTargetHtml = (a.storageRatio > 0.0)
                                         ? QStringLiteral("%1 (%2x)").arg(esc(tgtSpaceText), QString::number(a.storageRatio, 'f', 2))
                                         : esc(tgtSpaceText);

    body += QStringLiteral("<table class=\"data kv\"><tbody>"
                           "<tr><th>%1</th><td>%2</td><th>%3</th><td>%4</td></tr>"
                           "<tr><th>%5</th><td>%6</td><th>%7</th><td>%8</td></tr>"
                           "<tr><th>%9</th><td>%10</td><th>%11</th><td>%12</td></tr>"
                           "<tr><th>%13</th><td>%14</td><th>%15</th><td>%16</td></tr>"
                           "</tbody></table>")
                .arg(trH(QStringLiteral("目标库名称")), esc(report.targetName.isEmpty() ? QStringLiteral("-") : report.targetName),
                     trH(QStringLiteral("数据库类型与版本")), esc(QStringLiteral("%1 %2").arg(databaseKindName(tpKind), tpVersion).trimmed()),
                     trH(QStringLiteral("目标 Schema 与迁前状态")), esc(tpSchemaLine),
                     trH(QStringLiteral("字符集 / 排序规则")), tpCharsetHtml,
                     trH(QStringLiteral("迁前可用空间 / 表空间容量")), esc(QStringLiteral("%1 / %2").arg(availText, tsCapText)),
                     trH(QStringLiteral("预计所需空间与膨胀系数")), esc(reqText),
                     trH(QStringLiteral("空间容量评估状态")), spaceBadgeHtml,
                     trH(QStringLiteral("迁移后实际占用 / 落地结果")),
                     quesail::trText(QStringLiteral("%1 · 结构 %2 个 · 写入 %3 行")).arg(actualTargetHtml).arg(a.createdObjectCount).arg(a.migratedRows));

    if (!tp.existingObjects.isEmpty()) {
        const int limit = qMin(int(tp.existingObjects.size()), 20);
        QStringList sample;
        for (int i = 0; i < limit; ++i)
            sample.append(esc(tp.existingObjects.at(i)));
        QString line = sample.join(QStringLiteral("、"));
        if (int(tp.existingObjects.size()) > limit)
            line += QStringLiteral(" ") + esc(quesail::trText(QStringLiteral("等共 %1 个")).arg(int(tp.existingObjects.size())));
        body += QStringLiteral("<p style=\"font-size:12px;\"><b>%1</b> %2</p>")
                    .arg(trH(QStringLiteral("迁前已存在对象：")), line);
    }
    if (!tp.detail.trimmed().isEmpty()) {
        body += QStringLiteral("<div class=\"summary-box\">%1</div>").arg(trH(tp.detail.trimmed()));
    }
    if (!report.preChecks.isEmpty()) {
        body += QStringLiteral("<h3>%1</h3>").arg(trH(QStringLiteral("迁移前检查摘要")));
        body += headerRow({"类别", "检查项", "结果", "说明"});
        for (const auto &chk : report.preChecks) {
            const QString cls = (chk.severity == PreCheckSeverity::Blocker) ? QStringLiteral("err")
                                : ((chk.severity == PreCheckSeverity::Warning) ? QStringLiteral("warn") : QStringLiteral("ok"));
            const QString res = (chk.severity == PreCheckSeverity::Blocker)
                                    ? (chk.userOverridden ? QStringLiteral("阻断（已放行）") : QStringLiteral("阻断"))
                                    : ((chk.severity == PreCheckSeverity::Warning) ? QStringLiteral("警告") : QStringLiteral("通过"));
            body += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td><td>%5</td></tr>")
                        .arg(trH(chk.category), trH(chk.title), cls, trH(res),
                             trH(chk.summary.isEmpty() ? chk.detail : chk.summary));
        }
        body += QStringLiteral("</tbody></table>");
    }
    body += QStringLiteral("</section>");

    // Phase Timing Visual Chart Table
    nav.append(ReportNavSection{QStringLiteral("sec-phases"), quesail::trText(QStringLiteral("阶段耗时拆解")), {}, {}});
    body += QStringLiteral("<section id=\"sec-phases\"><h2>%1</h2><table class=\"data\"><thead><tr><th>%2</th><th>%3</th><th>%4</th><th width=\"36%\">%5</th></tr></thead><tbody>")
                .arg(trH(QStringLiteral("一、全流程耗时拆解与可视化分布")),
                     trH(QStringLiteral("执行阶段")),
                     trH(QStringLiteral("耗时")),
                     trH(QStringLiteral("占比")),
                     trH(QStringLiteral("时间占比图示")));
    const QHash<QString, QString> phaseColors{
        {QStringLiteral("S4"), QStringLiteral("#2563eb")},
        {QStringLiteral("S5"), QStringLiteral("#16a34a")},
        {QStringLiteral("S6_INDEX"), QStringLiteral("#9333ea")},
        {QStringLiteral("S6_CONSTRAINT"), QStringLiteral("#0891b2")},
        {QStringLiteral("S6_FK"), QStringLiteral("#ea580c")},
        {QStringLiteral("S7"), QStringLiteral("#4f46e5")},
    };
    for (const auto &pt : a.phaseTimings) {
        body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3%</td><td>%4</td></tr>")
                    .arg(trH(pt.label),
                         esc(formatReportElapsed(pt.elapsedMs)),
                         QString::number(pt.sharePercent, 'f', 1),
                         htmlProgressBar(pt.sharePercent, phaseColors.value(pt.key, QStringLiteral("#3b82f6"))));
    }
    body += QStringLiteral("</tbody></table></section>");

    // Object Kind Breakdown
    if (!a.kindStats.isEmpty()) {
        nav.append(ReportNavSection{QStringLiteral("sec-kinds"), quesail::trText(QStringLiteral("对象分类统计")),
                                    QString::number(int(a.kindStats.size())), {}});
        body += QStringLiteral("<section id=\"sec-kinds\"><h2>%1</h2><table class=\"data\"><thead><tr><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th><th>%7</th><th>%8</th><th>%9</th><th width=\"26%\">%10</th></tr></thead><tbody>")
                    .arg(trH(QStringLiteral("二、各类对象迁移结果统计")),
                         trH(QStringLiteral("对象类型")),
                         trH(QStringLiteral("总数")),
                         trH(QStringLiteral("成功")),
                         trH(QStringLiteral("告警")),
                         trH(QStringLiteral("失败")),
                         trH(QStringLiteral("跳过")),
                         trH(QStringLiteral("已修复")),
                         trH(QStringLiteral("累计耗时")),
                         trH(QStringLiteral("成功率图示")));
        for (const auto &ks : a.kindStats) {
            const int denom = qMax(1, ks.total - ks.skipped);
            const double rate = qBound(0.0, 100.0 * static_cast<double>(ks.success + ks.warning + ks.resolved) / denom, 100.0);
            body += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"ok\">%3</td><td class=\"warn\">%4</td><td class=\"err\">%5</td><td>%6</td><td>%7</td><td>%8</td><td>%9</td></tr>")
                        .arg(trH(migrationObjectKindLabel(ks.kind)))
                        .arg(ks.total).arg(ks.success).arg(ks.warning).arg(ks.failed).arg(ks.skipped).arg(ks.resolved)
                        .arg(esc(formatReportElapsed(ks.totalElapsedMs)))
                        .arg(htmlProgressBar(rate, ks.failed > 0 ? QStringLiteral("#f59e0b") : QStringLiteral("#16a34a")));
        }
        body += QStringLiteral("</tbody></table></section>");
    }

    // Potential Issues & Risk Analysis
    nav.append(ReportNavSection{QStringLiteral("sec-issues"), quesail::trText(QStringLiteral("诊断与问题分析")),
                                QString::number(int(a.issues.size())),
                                a.issues.isEmpty() ? QStringLiteral("ok") : QStringLiteral("warn")});
    body += QStringLiteral("<section id=\"sec-issues\"><h2>%1</h2>").arg(trH(QStringLiteral("三、迁移过程诊断与潜在问题分析")));
    if (a.issues.isEmpty()) {
        body += QStringLiteral("<div class=\"summary-box\" style=\"border-color:#bbf7d0;background:#f0fdf4;color:#166534;\">%1</div>")
                    .arg(trH(QStringLiteral("本次迁移未检测到阻断性异常、数据一致性差异或外键/例程失效问题，可按正常上线流程安排后续切流。")));
    } else {
        body += headerRow({"级别", "问题分类", "问题描述", "详细分析", "改进建议"});
        for (const auto &iss : a.issues) {
            const QString cls = (iss.severity == QLatin1String("high")) ? QStringLiteral("err")
                                                                        : ((iss.severity == QLatin1String("medium")) ? QStringLiteral("warn") : QStringLiteral("info"));
            const QString sevLabel = (iss.severity == QLatin1String("high")) ? QStringLiteral("高风险")
                                                                             : ((iss.severity == QLatin1String("medium")) ? QStringLiteral("警告") : QStringLiteral("分析建议"));
            body += QStringLiteral("<tr><td class=\"%1\">%2</td><td>%3</td><td><b>%4</b></td><td>%5</td><td>%6</td></tr>")
                        .arg(cls, trH(sevLabel), trH(iss.category), trH(iss.title), trH(iss.detail), trH(iss.suggestion));
        }
        body += QStringLiteral("</tbody></table>");
    }
    body += QStringLiteral("</section>");

    // Slowest Objects
    if (!a.slowestObjects.isEmpty()) {
        nav.append(ReportNavSection{QStringLiteral("sec-slowest"), quesail::trText(QStringLiteral("最慢对象排行")),
                                    QString::number(int(a.slowestObjects.size())), {}});
        const qint64 maxObjMs = qMax<qint64>(1, a.slowestObjects.first().elapsedMs);
        body += QStringLiteral("<section id=\"sec-slowest\"><h2>%1</h2><table class=\"data\"><thead><tr><th>#</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th><th width=\"26%\">%7</th></tr></thead><tbody>")
                    .arg(esc(quesail::trText(QStringLiteral("四、最慢对象耗时排行（Top %1）")).arg(a.slowestObjects.size())),
                         trH(QStringLiteral("对象")),
                         trH(QStringLiteral("类型")),
                         trH(QStringLiteral("状态")),
                         trH(QStringLiteral("写入行数")),
                         trH(QStringLiteral("耗时")),
                         trH(QStringLiteral("相对耗时图示")));
        for (int i = 0; i < a.slowestObjects.size(); ++i) {
            const auto &obj = a.slowestObjects[i];
            const double relPct = (100.0 * static_cast<double>(qMax<qint64>(0, obj.elapsedMs))) / static_cast<double>(maxObjMs);
            body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td><td>%7</td></tr>")
                        .arg(i + 1)
                        .arg(esc(obj.schema.isEmpty() ? obj.objectName : obj.schema + QLatin1Char('.') + obj.objectName),
                             trH(migrationObjectKindLabel(obj.kind)),
                             trH(obj.status))
                        .arg(obj.migratedRows)
                        .arg(esc(formatReportElapsed(obj.elapsedMs)),
                             htmlProgressBar(relPct, QStringLiteral("#2563eb")));
        }
        body += QStringLiteral("</tbody></table></section>");
    }

    if (!report.errorCategoryCounts.isEmpty()) {
        int totalErrs = 0;
        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it)
            totalErrs += it.value();
        nav.append(ReportNavSection{QStringLiteral("sec-error-categories"), quesail::trText(QStringLiteral("错误分类统计")),
                                    QString::number(totalErrs), QStringLiteral("err")});
        body += QStringLiteral("<section id=\"sec-error-categories\"><h2>%1</h2>").arg(trH(QStringLiteral("五、错误分类统计")))
                + headerRow({"错误类别", "次数"});
        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it) {
            body += QStringLiteral("<tr><td>%1</td><td class=\"err\">%2</td></tr>")
                        .arg(trH(migrationErrorCategoryLabel(it.key())))
                        .arg(it.value());
        }
        body += QStringLiteral("</tbody></table></section>");
    }

    if (!report.objects.isEmpty()) {
        nav.append(ReportNavSection{QStringLiteral("sec-objects"), quesail::trText(QStringLiteral("逐对象明细")),
                                    QString::number(int(report.objects.size())), {}});
        const qint64 objTimeDenom = qMax<qint64>(1, a.totalElapsedMs);
        body += QStringLiteral("<section id=\"sec-objects\"><h2>%1</h2>")
                    .arg(esc(quesail::trText(QStringLiteral("六、逐对象迁移与耗时明细（共 %1 项）")).arg(report.objects.size())))
                + headerRow({"执行阶段", "对象", "类型", "源 → 目标", "状态",
                             "源行数", "写入行数", "目标行数", "耗时 (ms)", "耗时占比", "备注"});
        for (const auto &obj : report.objects) {
            const MigrationStage st = obj.stageOrder > 0
                                          ? static_cast<MigrationStage>(qBound(1, obj.stageOrder, 7))
                                          : migrationStageForKind(obj.kind);
            const QString cls = (obj.status == QLatin1String("failed"))
                                    ? QStringLiteral("err")
                                    : (obj.status == QLatin1String("warning") || obj.status == QLatin1String("skipped") ||
                                               obj.status == QLatin1String("pending") || obj.status == QLatin1String("cancelled")
                                           ? QStringLiteral("warn")
                                           : QStringLiteral("ok"));
            const double share = qBound(0.0, (100.0 * static_cast<double>(qMax<qint64>(0, obj.elapsedMs))) / objTimeDenom, 100.0);
            body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4 → %5</td><td class=\"%6\">%7</td>"
                                   "<td>%8</td><td>%9</td><td>%10</td><td>%11</td><td>%12%</td><td>%13</td></tr>")
                        .arg(trH(migrationStageShortLabel(st)),
                             esc(obj.schema.isEmpty() ? obj.objectName : obj.schema + QLatin1Char('.') + obj.objectName),
                             trH(migrationObjectKindLabel(obj.kind)),
                             esc(obj.objectName),
                             esc(obj.targetName.isEmpty() ? obj.objectName : obj.targetName),
                             cls,
                             trH(obj.status),
                             QString::number(obj.sourceRows),
                             QString::number(obj.migratedRows),
                             QString::number(obj.targetRows),
                             QString::number(obj.elapsedMs),
                             QString::number(share, 'f', 1),
                             trH(reportObjectDetail(obj)));
        }
        body += QStringLiteral("</tbody></table></section>");
    }

    if (!report.verification.objectCounts.isEmpty() || !report.verification.rowCounts.isEmpty() ||
        !report.verification.routineChecks.isEmpty() || !report.verification.sampledDiffs.isEmpty() ||
        !report.verification.foreignKeyChecks.isEmpty()) {
        nav.append(ReportNavSection{QStringLiteral("sec-verify"), quesail::trText(QStringLiteral("后置一致性校验")), {}, {}});
        body += QStringLiteral("<section id=\"sec-verify\"><h2>%1</h2>").arg(trH(QStringLiteral("七、迁移后一致性校验")));
        if (!report.verification.objectCounts.isEmpty()) {
            body += headerRow({"对象类型", "源数量", "目标存在数量"});
            for (const auto &oc : report.verification.objectCounts) {
                body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td></tr>")
                            .arg(trH(migrationObjectKindLabel(oc.kind)))
                            .arg(oc.sourceCount)
                            .arg(oc.targetCount);
            }
            body += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.rowCounts.isEmpty()) {
            body += headerRow({"表名", "源表行数", "目标表行数", "校验结果"});
            for (const auto &rc : report.verification.rowCounts) {
                body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td class=\"%4\">%5</td></tr>")
                            .arg(esc(rc.schema.isEmpty() ? rc.tableName : rc.schema + QLatin1Char('.') + rc.tableName))
                            .arg(rc.sourceRows)
                            .arg(rc.targetRows)
                            .arg(rc.matched ? QStringLiteral("ok") : QStringLiteral("err"))
                            .arg(trH(rc.matched ? QStringLiteral("一致") : QStringLiteral("不一致")));
            }
            body += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.routineChecks.isEmpty()) {
            body += headerRow({"例程/视图", "类型", "编译/状态"});
            for (const auto &rc : report.verification.routineChecks) {
                body += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td></tr>")
                            .arg(esc(rc.schema + QLatin1Char('.') + rc.objectName),
                                 trH(migrationObjectKindLabel(rc.kind)),
                                 rc.valid ? QStringLiteral("ok") : QStringLiteral("err"),
                                 trH(rc.statusText));
            }
            body += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.sampledDiffs.isEmpty()) {
            body += headerRow({"抽样表", "抽样行数", "差异行数", "示例"});
            for (const auto &sd : report.verification.sampledDiffs) {
                body += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td><td>%5</td></tr>")
                            .arg(esc(sd.schema + QLatin1Char('.') + sd.tableName))
                            .arg(sd.sampledRows)
                            .arg(sd.mismatchedRows == 0 ? QStringLiteral("ok") : QStringLiteral("err"))
                            .arg(sd.mismatchedRows)
                            .arg(esc(sd.mismatchExamples.join(QStringLiteral("; "))));
            }
            body += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.foreignKeyChecks.isEmpty()) {
            body += headerRow({"表", "外键约束", "引用表", "目标存在", "详情"});
            for (const auto &fk : report.verification.foreignKeyChecks) {
                body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td class=\"%4\">%5</td><td>%6</td></tr>")
                            .arg(esc(fk.schema + QLatin1Char('.') + fk.tableName),
                                 esc(fk.constraintName.isEmpty() ? QStringLiteral("<unnamed>") : fk.constraintName),
                                 esc(fk.referenceTable),
                                 fk.existsInTarget ? QStringLiteral("ok") : QStringLiteral("err"),
                                 trH(fk.existsInTarget ? QStringLiteral("通过") : QStringLiteral("缺失")),
                                 trH(fk.detail));
            }
            body += QStringLiteral("</tbody></table>");
        }
        body += QStringLiteral("</section>");
    }

    if (!report.errors.isEmpty()) {
        nav.append(ReportNavSection{QStringLiteral("sec-errors"), quesail::trText(QStringLiteral("错误明细与建议")),
                                    QString::number(int(report.errors.size())), QStringLiteral("err")});
        body += QStringLiteral("<section id=\"sec-errors\"><h2>%1</h2>").arg(trH(QStringLiteral("八、错误明细与恢复建议")))
                + headerRow({"对象", "阶段", "分类", "错误码", "错误信息", "重试次数", "建议操作"});
        for (const auto &e : report.errors) {
            body += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td><code>%4</code></td><td>%5</td><td>%6</td><td>%7</td></tr>")
                        .arg(esc(e.objectName),
                             trH(migrationPhaseLabel(e.phase)),
                             trH(migrationErrorCategoryLabel(e.category)),
                             esc(e.errorCode),
                             trH(e.rawMessage),
                             QString::number(e.retryCount),
                             trH(e.suggestedAction));
        }
        body += QStringLiteral("</tbody></table></section>");
    }

    QString sidebar;
    sidebar.reserve(4096);
    sidebar += QStringLiteral("<aside class=\"report-sidebar\" id=\"reportSidebar\">");
    sidebar += QStringLiteral("<div class=\"sidebar-head\">"
                              "<div class=\"sidebar-title-row\">"
                              "<span class=\"sidebar-title\">%1</span>"
                              "<button type=\"button\" class=\"sidebar-toggle-btn\" id=\"sidebarToggle\">%2</button>"
                              "</div>"
                              "<div class=\"sidebar-route\">%3 → %4</div>"
                              "<span class=\"sidebar-score\" style=\"color:%5;\">%6</span>"
                              "</div><nav class=\"sidebar-nav\">")
                   .arg(trH(QStringLiteral("目录导航")),
                        trH(QStringLiteral("收起")),
                        esc(databaseKindName(report.sourceDriver)),
                        esc(databaseKindName(report.targetDriver)),
                        gradeColor,
                        esc(quesail::trText(QStringLiteral("评分 %1 / 100")).arg(a.healthScore)));
    for (const auto &item : nav) {
        const QString badgeHtml = item.badge.isEmpty()
                                      ? QString{}
                                      : QStringLiteral("<span class=\"nav-badge %1\">%2</span>").arg(item.badgeClass, esc(item.badge));
        sidebar += QStringLiteral("<a class=\"nav-item\" href=\"#%1\" data-target=\"%1\"><span class=\"nav-label\">%2</span>%3</a>")
                       .arg(item.id, esc(item.label), badgeHtml);
    }
    sidebar += QStringLiteral("</nav></aside>");

    QString html;
    html.reserve(sidebar.size() + body.size() + 6144);
    html += QStringLiteral("<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"UTF-8\"><title>%1</title>")
                .arg(trH(QStringLiteral("Quesail 异构数据库迁移分析报告")));
    html += renderReportCss();
    html += QStringLiteral("</head><body><div class=\"report-shell\" id=\"reportShell\">");
    html += sidebar;
    html += QStringLiteral("<main class=\"report-main\">"
                           "<div class=\"sidebar-toggle-bar\"><button type=\"button\" class=\"sidebar-toggle-btn\" id=\"sidebarOpenBtn\">%1</button></div>")
                .arg(trH(QStringLiteral("展开目录")));
    html += body;
    html += QStringLiteral("</main></div>");
    html += renderSidebarScript();
    html += QStringLiteral("</body></html>");
    return html;
}

} // namespace quesail
