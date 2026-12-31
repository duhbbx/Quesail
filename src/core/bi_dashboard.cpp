// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/bi_dashboard.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

namespace quesail {
namespace {

constexpr qint64 kMaxDashboardFileBytes = 16 * 1024 * 1024;
constexpr int kMaxHtmlTableRows = 100;

QString chartKindToKey(ChartKind kind) {
    switch (kind) {
    case ChartKind::Bar: return QStringLiteral("bar");
    case ChartKind::Line: return QStringLiteral("line");
    case ChartKind::Area: return QStringLiteral("area");
    case ChartKind::Pie: return QStringLiteral("pie");
    case ChartKind::Scatter: return QStringLiteral("scatter");
    case ChartKind::HorizontalBar: return QStringLiteral("hbar");
    case ChartKind::StackedBar: return QStringLiteral("stacked_bar");
    case ChartKind::Donut: return QStringLiteral("donut");
    case ChartKind::Combo: return QStringLiteral("combo");
    case ChartKind::Kpi: return QStringLiteral("kpi");
    }
    return QStringLiteral("bar");
}

ChartKind chartKindFromValue(const QJsonValue &val) {
    if (val.isString()) {
        const QString key = val.toString().trimmed().toLower();
        if (key == QLatin1String("line")) return ChartKind::Line;
        if (key == QLatin1String("area")) return ChartKind::Area;
        if (key == QLatin1String("pie")) return ChartKind::Pie;
        if (key == QLatin1String("scatter")) return ChartKind::Scatter;
        if (key == QLatin1String("hbar") || key == QLatin1String("horizontal_bar"))
            return ChartKind::HorizontalBar;
        if (key == QLatin1String("stacked_bar") || key == QLatin1String("stackedbar"))
            return ChartKind::StackedBar;
        if (key == QLatin1String("donut")) return ChartKind::Donut;
        if (key == QLatin1String("combo")) return ChartKind::Combo;
        if (key == QLatin1String("kpi")) return ChartKind::Kpi;
        return ChartKind::Bar;
    }
    const int idx = val.toInt(0);
    if (idx >= static_cast<int>(ChartKind::Bar) && idx <= static_cast<int>(ChartKind::Kpi))
        return static_cast<ChartKind>(idx);
    return ChartKind::Bar;
}

QString chartAggregationToKey(ChartAggregation agg) {
    switch (agg) {
    case ChartAggregation::Raw: return QStringLiteral("raw");
    case ChartAggregation::Sum: return QStringLiteral("sum");
    case ChartAggregation::Count: return QStringLiteral("count");
    case ChartAggregation::Avg: return QStringLiteral("avg");
    case ChartAggregation::Min: return QStringLiteral("min");
    case ChartAggregation::Max: return QStringLiteral("max");
    }
    return QStringLiteral("sum");
}

ChartAggregation chartAggregationFromValue(const QJsonValue &val) {
    if (val.isString()) {
        const QString key = val.toString().trimmed().toLower();
        if (key == QLatin1String("raw")) return ChartAggregation::Raw;
        if (key == QLatin1String("count")) return ChartAggregation::Count;
        if (key == QLatin1String("avg")) return ChartAggregation::Avg;
        if (key == QLatin1String("min")) return ChartAggregation::Min;
        if (key == QLatin1String("max")) return ChartAggregation::Max;
        return ChartAggregation::Sum;
    }
    const int idx = val.toInt(static_cast<int>(ChartAggregation::Sum));
    if (idx >= static_cast<int>(ChartAggregation::Raw) && idx <= static_cast<int>(ChartAggregation::Max))
        return static_cast<ChartAggregation>(idx);
    return ChartAggregation::Sum;
}

QString sortOrderToKey(ChartSortOrder order) {
    switch (order) {
    case ChartSortOrder::Original: return QStringLiteral("original");
    case ChartSortOrder::Descending: return QStringLiteral("desc");
    case ChartSortOrder::Ascending: return QStringLiteral("asc");
    }
    return QStringLiteral("original");
}

ChartSortOrder sortOrderFromValue(const QJsonValue &val) {
    const QString key = val.toString().trimmed().toLower();
    if (key == QLatin1String("desc") || key == QLatin1String("descending")) return ChartSortOrder::Descending;
    if (key == QLatin1String("asc") || key == QLatin1String("ascending")) return ChartSortOrder::Ascending;
    return ChartSortOrder::Original;
}

QString numberFormatToKey(ChartNumberFormat fmt) {
    switch (fmt) {
    case ChartNumberFormat::AutoCompact: return QStringLiteral("auto");
    case ChartNumberFormat::CompactZh: return QStringLiteral("zh");
    case ChartNumberFormat::CompactEn: return QStringLiteral("en");
    case ChartNumberFormat::Exact: return QStringLiteral("exact");
    case ChartNumberFormat::Percent: return QStringLiteral("percent");
    }
    return QStringLiteral("auto");
}

ChartNumberFormat numberFormatFromValue(const QJsonValue &val) {
    const QString key = val.toString().trimmed().toLower();
    if (key == QLatin1String("zh") || key == QLatin1String("compact_zh")) return ChartNumberFormat::CompactZh;
    if (key == QLatin1String("en") || key == QLatin1String("compact_en")) return ChartNumberFormat::CompactEn;
    if (key == QLatin1String("exact")) return ChartNumberFormat::Exact;
    if (key == QLatin1String("percent")) return ChartNumberFormat::Percent;
    return ChartNumberFormat::AutoCompact;
}

QString cardTypeToKey(BiCardType type) {
    switch (type) {
    case BiCardType::Chart: return QStringLiteral("chart");
    case BiCardType::Kpi: return QStringLiteral("kpi");
    case BiCardType::Table: return QStringLiteral("table");
    case BiCardType::Markdown: return QStringLiteral("markdown");
    }
    return QStringLiteral("chart");
}

BiCardType cardTypeFromValue(const QJsonValue &val) {
    const QString key = val.toString().trimmed().toLower();
    if (key == QLatin1String("kpi")) return BiCardType::Kpi;
    if (key == QLatin1String("table")) return BiCardType::Table;
    if (key == QLatin1String("markdown") || key == QLatin1String("note")) return BiCardType::Markdown;
    return BiCardType::Chart;
}

QJsonObject chartSpecToJson(const ChartSpec &spec) {
    return QJsonObject{
        {QStringLiteral("kind"), chartKindToKey(spec.kind)},
        {QStringLiteral("aggregation"), chartAggregationToKey(spec.aggregation)},
        {QStringLiteral("xColumn"), spec.xColumn},
        {QStringLiteral("yColumn"), spec.yColumn},
        {QStringLiteral("seriesColumn"), spec.seriesColumn},
        {QStringLiteral("y2Column"), spec.y2Column},
        {QStringLiteral("maxCategories"), spec.maxCategories},
        {QStringLiteral("title"), spec.title},
        {QStringLiteral("sortOrder"), sortOrderToKey(spec.sortOrder)},
        {QStringLiteral("groupOther"), spec.groupOther},
        {QStringLiteral("numberFormat"), numberFormatToKey(spec.numberFormat)},
        {QStringLiteral("showDataLabels"), spec.showDataLabels},
        {QStringLiteral("showGrid"), spec.showGrid},
        {QStringLiteral("smoothLine"), spec.smoothLine},
    };
}

ChartSpec chartSpecFromJson(const QJsonObject &obj) {
    ChartSpec spec;
    spec.kind = chartKindFromValue(obj.value(QStringLiteral("kind")));
    spec.aggregation = chartAggregationFromValue(obj.value(QStringLiteral("aggregation")));
    spec.xColumn = std::max(0, obj.value(QStringLiteral("xColumn")).toInt(0));
    spec.yColumn = std::max(0, obj.value(QStringLiteral("yColumn")).toInt(1));
    spec.seriesColumn = obj.value(QStringLiteral("seriesColumn")).toInt(-1);
    spec.y2Column = obj.value(QStringLiteral("y2Column")).toInt(-1);
    spec.maxCategories = std::clamp(obj.value(QStringLiteral("maxCategories")).toInt(25), 1, 10000);
    spec.title = obj.value(QStringLiteral("title")).toString();
    spec.sortOrder = sortOrderFromValue(obj.value(QStringLiteral("sortOrder")));
    spec.groupOther = obj.value(QStringLiteral("groupOther")).toBool(false);
    spec.numberFormat = numberFormatFromValue(obj.value(QStringLiteral("numberFormat")));
    spec.showDataLabels = obj.value(QStringLiteral("showDataLabels")).toBool(true);
    spec.showGrid = obj.value(QStringLiteral("showGrid")).toBool(true);
    spec.smoothLine = obj.value(QStringLiteral("smoothLine")).toBool(false);
    return spec;
}

QJsonObject paramToJson(const BiDashboardParam &p) {
    QJsonArray opts;
    for (const QString &o : p.options)
        opts.append(o);
    return QJsonObject{
        {QStringLiteral("name"), p.name},
        {QStringLiteral("label"), p.label},
        {QStringLiteral("defaultValue"), p.defaultValue},
        {QStringLiteral("currentValue"), p.currentValue},
        {QStringLiteral("options"), opts},
    };
}

BiDashboardParam paramFromJson(const QJsonObject &obj) {
    BiDashboardParam p;
    p.name = obj.value(QStringLiteral("name")).toString().trimmed();
    p.label = obj.value(QStringLiteral("label")).toString();
    p.defaultValue = obj.value(QStringLiteral("defaultValue")).toString();
    p.currentValue = obj.value(QStringLiteral("currentValue")).toString();
    const auto arr = obj.value(QStringLiteral("options")).toArray();
    for (const auto &v : arr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty())
            p.options.push_back(s);
    }
    return p;
}

QJsonObject cardToJson(const BiDashboardCard &card) {
    return QJsonObject{
        {QStringLiteral("id"), card.id},
        {QStringLiteral("title"), card.title},
        {QStringLiteral("cardType"), cardTypeToKey(card.cardType)},
        {QStringLiteral("connectionId"), card.connectionId},
        {QStringLiteral("database"), card.database},
        {QStringLiteral("schema"), card.schema},
        {QStringLiteral("sql"), card.sql},
        {QStringLiteral("markdownContent"), card.markdownContent},
        {QStringLiteral("spec"), chartSpecToJson(card.spec)},
        {QStringLiteral("colSpan"), std::clamp(card.colSpan, 1, 12)},
        {QStringLiteral("heightPx"), std::clamp(card.heightPx, 160, 960)},
        {QStringLiteral("refreshSeconds"), std::max(0, card.refreshSeconds)},
    };
}

BiDashboardCard cardFromJson(const QJsonObject &obj, int gridVersion) {
    BiDashboardCard card;
    card.id = obj.value(QStringLiteral("id")).toString();
    card.title = obj.value(QStringLiteral("title")).toString();
    card.cardType = cardTypeFromValue(obj.value(QStringLiteral("cardType")));
    card.connectionId = obj.value(QStringLiteral("connectionId")).toString();
    card.database = obj.value(QStringLiteral("database")).toString();
    card.schema = obj.value(QStringLiteral("schema")).toString();
    card.sql = obj.value(QStringLiteral("sql")).toString();
    card.markdownContent = obj.value(QStringLiteral("markdownContent")).toString();
    card.spec = chartSpecFromJson(obj.value(QStringLiteral("spec")).toObject());
    const int rawSpan = obj.value(QStringLiteral("colSpan")).toInt(gridVersion >= 2 ? 6 : 1);
    if (gridVersion < 2 && rawSpan <= 2)
        card.colSpan = rawSpan == 2 ? 12 : 6;
    else
        card.colSpan = std::clamp(rawSpan, 1, 12);
    const int defaultHeight = card.cardType == BiCardType::Kpi ? 210 : 360;
    card.heightPx = std::clamp(obj.value(QStringLiteral("heightPx")).toInt(defaultHeight), 160, 960);
    card.refreshSeconds = std::max(0, obj.value(QStringLiteral("refreshSeconds")).toInt(0));
    return card;
}

QString escapeHtml(const QString &text) {
    QString out = text.toHtmlEscaped();
    out.replace(QLatin1Char('\''), QStringLiteral("&#39;"));
    return out;
}

QString sanitizeInlineSvg(const QByteArray &rawSvg) {
    if (rawSvg.isEmpty())
        return {};
    QString svg = QString::fromUtf8(rawSvg).trimmed();
    static const QRegularExpression xmlDeclRe(QStringLiteral("^<\\?xml[^>]*\\?>\\s*"),
                                              QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression doctypeRe(QStringLiteral("^<!DOCTYPE[^>]*>\\s*"),
                                              QRegularExpression::CaseInsensitiveOption);
    svg.remove(xmlDeclRe);
    svg.remove(doctypeRe);
    svg = svg.trimmed();

    const int svgStart = svg.indexOf(QStringLiteral("<svg"), 0, Qt::CaseInsensitive);
    const int svgEnd = svg.lastIndexOf(QStringLiteral("</svg>"), -1, Qt::CaseInsensitive);
    if (svgStart != 0 || svgEnd < 0)
        return {};
    svg = svg.left(svgEnd + 6);

    static const QRegularExpression scriptTagRe(QStringLiteral("<script\\b[^>]*>[\\s\\S]*?</script>"),
                                                QRegularExpression::CaseInsensitiveOption);
    svg.remove(scriptTagRe);
    return svg;
}

QString renderTableHtml(const QueryResult &result) {
    if (result.columns.isEmpty() || result.rows.isEmpty()) {
        return QStringLiteral("    <div class=\"empty\">%1</div>\n")
            .arg(escapeHtml(trText(QStringLiteral("暂无表格数据"))));
    }
    QString out;
    out += QStringLiteral("    <div class=\"table-wrap\"><table><thead><tr>");
    for (const QString &col : result.columns)
        out += QStringLiteral("<th>%1</th>").arg(escapeHtml(col));
    out += QStringLiteral("</tr></thead><tbody>");
    const int rowCount = std::min<int>(int(result.rows.size()), kMaxHtmlTableRows);
    for (int r = 0; r < rowCount; ++r) {
        out += QStringLiteral("<tr>");
        const auto &row = result.rows.at(r);
        for (int c = 0; c < int(result.columns.size()); ++c) {
            const QVariant cell = c < int(row.size()) ? row.at(c) : QVariant();
            const QString txt = (!cell.isValid() || cell.isNull()) ? QStringLiteral("NULL") : cell.toString();
            out += QStringLiteral("<td>%1</td>").arg(escapeHtml(txt));
        }
        out += QStringLiteral("</tr>");
    }
    out += QStringLiteral("</tbody></table></div>\n");
    return out;
}

QString renderMarkdownLiteHtml(const QString &md) {
    QString out = QStringLiteral("    <div class=\"md\">");
    const QStringList lines = md.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) {
            out += QStringLiteral("<br>");
            continue;
        }
        if (line.startsWith(QStringLiteral("### ")))
            out += QStringLiteral("<h4>%1</h4>").arg(escapeHtml(line.mid(4)));
        else if (line.startsWith(QStringLiteral("## ")))
            out += QStringLiteral("<h3>%1</h3>").arg(escapeHtml(line.mid(3)));
        else if (line.startsWith(QStringLiteral("# ")))
            out += QStringLiteral("<h2>%1</h2>").arg(escapeHtml(line.mid(2)));
        else if (line.startsWith(QStringLiteral("- ")) || line.startsWith(QStringLiteral("* ")))
            out += QStringLiteral("<div>• %1</div>").arg(escapeHtml(line.mid(2)));
        else
            out += QStringLiteral("<p>%1</p>").arg(escapeHtml(line));
    }
    out += QStringLiteral("</div>\n");
    return out;
}

} // namespace

QString substituteBiDashboardParams(const QString &sql,
                                    const QVector<BiDashboardParam> &params) {
    if (sql.isEmpty() || params.isEmpty())
        return sql;
    QString out = sql;
    for (const auto &p : params) {
        if (p.name.trimmed().isEmpty())
            continue;
        const QString val = p.currentValue.isEmpty() ? p.defaultValue : p.currentValue;
        const QRegularExpression re(
            QStringLiteral("\\{\\{\\s*%1\\s*\\}\\}").arg(QRegularExpression::escape(p.name.trimmed())));
        out.replace(re, val);
    }
    return out;
}

QJsonObject biDashboardToJson(const BiDashboard &dashboard) {
    QJsonArray paramsArray;
    for (const auto &p : dashboard.params)
        paramsArray.append(paramToJson(p));
    QJsonArray cardsArray;
    for (const auto &card : dashboard.cards)
        cardsArray.append(cardToJson(card));
    return QJsonObject{
        {QStringLiteral("id"), dashboard.id},
        {QStringLiteral("name"), dashboard.name},
        {QStringLiteral("description"), dashboard.description},
        {QStringLiteral("gridVersion"), 2},
        {QStringLiteral("autoRefreshSeconds"), std::max(0, dashboard.autoRefreshSeconds)},
        {QStringLiteral("autoRefreshPaused"), dashboard.autoRefreshPaused},
        {QStringLiteral("params"), paramsArray},
        {QStringLiteral("cards"), cardsArray},
    };
}

BiDashboard biDashboardFromJson(const QJsonObject &obj) {
    BiDashboard dashboard;
    dashboard.id = obj.value(QStringLiteral("id")).toString();
    dashboard.name = obj.value(QStringLiteral("name")).toString();
    dashboard.description = obj.value(QStringLiteral("description")).toString();
    dashboard.gridVersion = obj.value(QStringLiteral("gridVersion")).toInt(1);
    dashboard.autoRefreshSeconds = std::max(0, obj.value(QStringLiteral("autoRefreshSeconds")).toInt(0));
    dashboard.autoRefreshPaused = obj.value(QStringLiteral("autoRefreshPaused")).toBool(false);

    const auto paramsArray = obj.value(QStringLiteral("params")).toArray();
    dashboard.params.reserve(paramsArray.size());
    for (const auto &v : paramsArray)
        dashboard.params.push_back(paramFromJson(v.toObject()));

    const auto cardsArray = obj.value(QStringLiteral("cards")).toArray();
    dashboard.cards.reserve(cardsArray.size());
    for (const auto &val : cardsArray)
        dashboard.cards.push_back(cardFromJson(val.toObject(), dashboard.gridVersion));
    dashboard.gridVersion = 2;
    return dashboard;
}

bool loadBiDashboards(const QString &filePath, QVector<BiDashboard> &out, QString *error) {
    out.clear();
    if (error)
        error->clear();
    if (filePath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("看板配置文件路径为空");
        return false;
    }

    const QFileInfo info(filePath);
    if (info.isSymLink()) {
        if (error)
            *error = QStringLiteral("拒绝读取符号链接看板配置文件");
        return false;
    }
    if (!info.exists())
        return true;
    if (!info.isFile()) {
        if (error)
            *error = QStringLiteral("看板配置路径不是普通文件");
        return false;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (file.size() > kMaxDashboardFileBytes) {
        if (error)
            *error = QStringLiteral("看板配置文件超过 16 MiB 上限");
        return false;
    }

    const QByteArray bytes = file.readAll();
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (error)
            *error = parseError.errorString();
        return false;
    }

    QJsonArray list;
    if (doc.isArray()) {
        list = doc.array();
    } else if (doc.isObject()) {
        const auto root = doc.object();
        if (!root.value(QStringLiteral("dashboards")).isArray()) {
            if (error)
                *error = QStringLiteral("看板配置文件缺少 dashboards 数组");
            return false;
        }
        list = root.value(QStringLiteral("dashboards")).toArray();
    } else {
        if (error)
            *error = QStringLiteral("看板配置文件 JSON 根类型无效");
        return false;
    }

    out.reserve(list.size());
    for (const auto &entry : list)
        out.push_back(biDashboardFromJson(entry.toObject()));
    return true;
}

bool saveBiDashboards(const QString &filePath, const QVector<BiDashboard> &dashboards, QString *error) {
    if (error)
        error->clear();
    if (filePath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("看板配置文件路径为空");
        return false;
    }

    const QFileInfo info(filePath);
    if (info.isSymLink()) {
        if (error)
            *error = QStringLiteral("拒绝写入符号链接看板配置文件");
        return false;
    }

    const QString dirPath = info.absolutePath();
    if (!dirPath.isEmpty() && !QDir().mkpath(dirPath)) {
        if (error)
            *error = QStringLiteral("无法创建看板配置目录");
        return false;
    }

    QJsonArray array;
    for (const auto &dashboard : dashboards)
        array.append(biDashboardToJson(dashboard));

    const QJsonObject root{
        {QStringLiteral("version"), 2},
        {QStringLiteral("dashboards"), array},
    };
    const QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Indented);

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

QByteArray exportBiDashboardHtml(const BiDashboard &dashboard,
                                 const QVector<QPair<QString, QByteArray>> &cardSvgs,
                                 bool darkTheme,
                                 const ChartRenderTheme *themePtr,
                                 const QHash<QString, QueryResult> *tableResults) {
    QHash<QString, QByteArray> svgByKey;
    for (const auto &entry : cardSvgs)
        svgByKey.insert(entry.first, entry.second);

    const QString bgCanvas = themePtr ? themePtr->bgSubtle
                                      : (darkTheme ? QStringLiteral("#0f172a") : QStringLiteral("#f1f5f9"));
    const QString bgSurface = themePtr ? themePtr->bgSurface
                                       : (darkTheme ? QStringLiteral("#162033") : QStringLiteral("#ffffff"));
    const QString bgSubtle = themePtr ? themePtr->bgSubtle
                                      : (darkTheme ? QStringLiteral("#1e293b") : QStringLiteral("#f8fafc"));
    const QString border = themePtr ? themePtr->border
                                    : (darkTheme ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1"));
    const QString textPrimary = themePtr ? themePtr->textPrimary
                                         : (darkTheme ? QStringLiteral("#e2e8f0") : QStringLiteral("#0f172a"));
    const QString textMuted = themePtr ? themePtr->textMuted
                                       : (darkTheme ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b"));
    const QString accent = themePtr ? themePtr->accent
                                    : (darkTheme ? QStringLiteral("#3b82f6") : QStringLiteral("#2563eb"));

    const QString safeName = escapeHtml(dashboard.name.isEmpty() ? QStringLiteral("BI 数据看板") : dashboard.name);
    const QString safeDesc = escapeHtml(dashboard.description);
    const QString generatedAt = escapeHtml(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));

    QString html;
    html.reserve(4096 + int(dashboard.cards.size()) * 4096);
    html += QStringLiteral("<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\">\n");
    html += QStringLiteral("<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n");
    html += QStringLiteral("<title>%1</title>\n").arg(safeName);
    html += QStringLiteral(R"(<style>
:root { --bg:%1; --surface:%2; --subtle:%3; --border:%4; --text:%5; --muted:%6; --accent:%7; }
* { box-sizing:border-box; }
body { margin:0; padding:24px; background:var(--bg); color:var(--text);
  font-family:-apple-system,BlinkMacSystemFont,"PingFang SC","Inter","Segoe UI","Noto Sans CJK SC",sans-serif; line-height:1.5; }
.container { max-width:1480px; margin:0 auto; }
.header { display:flex; flex-wrap:wrap; justify-content:space-between; align-items:flex-end; gap:12px;
  padding:16px 20px; margin-bottom:18px; background:var(--surface); border:1px solid var(--border); border-radius:12px; }
.header h1 { margin:0; font-size:22px; font-weight:700; letter-spacing:-0.01em; }
.header .desc { margin:4px 0 0; color:var(--muted); font-size:13px; }
.header .meta { color:var(--muted); font-size:12px; }
.grid { display:grid; grid-template-columns:repeat(12, minmax(0, 1fr)); gap:16px; }
.card { background:var(--surface); border:1px solid var(--border); border-radius:12px; overflow:hidden;
  display:flex; flex-direction:column; box-shadow:0 1px 3px rgba(0,0,0,0.05); grid-column:span 6; }
.card.span-3 { grid-column:span 3; } .card.span-4 { grid-column:span 4; }
.card.span-6 { grid-column:span 6; } .card.span-8 { grid-column:span 8; }
.card.span-12 { grid-column:span 12; }
.card-header { display:flex; justify-content:space-between; align-items:center; gap:10px;
  padding:10px 16px; background:var(--subtle); border-bottom:1px solid var(--border); }
.card-title { margin:0; font-size:14px; font-weight:600; }
.card-badge { font-size:11px; color:var(--accent); border:1px solid var(--border);
  background:var(--surface); border-radius:999px; padding:2px 9px; white-space:nowrap; }
.card-body { padding:12px; }
.card-body svg { width:100%; height:auto; display:block; border-radius:8px; }
.table-wrap { overflow-x:auto; max-height:360px; }
table { width:100%; border-collapse:collapse; font-size:12px; }
th, td { text-align:left; padding:7px 10px; border-bottom:1px solid var(--border); white-space:nowrap; }
th { background:var(--subtle); font-weight:600; position:sticky; top:0; }
.md { padding:4px 8px; font-size:13px; } .md h2,.md h3,.md h4 { margin:8px 0 4px; } .md p { margin:4px 0; }
.empty { padding:36px 16px; text-align:center; color:var(--muted); font-size:13px; }
@media (max-width:960px) { .card, .card.span-3, .card.span-4, .card.span-6, .card.span-8 { grid-column:span 12; } }
</style>
</head>
<body>
<div class="container">
<header class="header">
  <div>
    <h1>%8</h1>
)")
                .arg(bgCanvas, bgSurface, bgSubtle, border, textPrimary, textMuted, accent, safeName);

    if (!safeDesc.isEmpty())
        html += QStringLiteral("    <p class=\"desc\">%1</p>\n").arg(safeDesc);

    html += trText(QStringLiteral("  </div>\n  <div class=\"meta\">生成时间：%1 · 共 %2 张卡片</div>\n</header>\n<main class=\"grid\">\n"))
                .arg(generatedAt)
                .arg(int(dashboard.cards.size()));

    if (dashboard.cards.isEmpty()) {
        html += QStringLiteral("<section class=\"card span-12\"><div class=\"empty\">%1</div></section>\n")
                    .arg(escapeHtml(trText(QStringLiteral("当前看板暂无图表卡片"))));
    } else {
        for (const auto &card : dashboard.cards) {
            const int span = std::clamp(card.colSpan, 1, 12);
            QString spanClass = QStringLiteral("span-6");
            if (span <= 3) spanClass = QStringLiteral("span-3");
            else if (span <= 4) spanClass = QStringLiteral("span-4");
            else if (span <= 6) spanClass = QStringLiteral("span-6");
            else if (span <= 8) spanClass = QStringLiteral("span-8");
            else spanClass = QStringLiteral("span-12");

            const QString safeTitle = escapeHtml(card.title.isEmpty() ? QStringLiteral("未命名图表") : card.title);
            const QString badgeText = card.cardType == BiCardType::Kpi ? QStringLiteral("KPI")
                                    : card.cardType == BiCardType::Table ? QStringLiteral("TABLE")
                                    : card.cardType == BiCardType::Markdown ? QStringLiteral("NOTE")
                                    : chartKindToKey(card.spec.kind).toUpper();

            html += QStringLiteral("<section class=\"card %1\">\n  <div class=\"card-header\">\n    <h2 class=\"card-title\">%2</h2>\n    <span class=\"card-badge\">%3</span>\n  </div>\n  <div class=\"card-body\">\n")
                        .arg(spanClass, safeTitle, escapeHtml(badgeText));

            if (card.cardType == BiCardType::Markdown) {
                html += renderMarkdownLiteHtml(card.markdownContent);
            } else if (card.cardType == BiCardType::Table) {
                const QueryResult res = tableResults ? tableResults->value(card.id) : QueryResult{};
                html += renderTableHtml(res);
            } else {
                QByteArray rawSvg = svgByKey.value(card.id);
                if (rawSvg.isEmpty() && !card.title.isEmpty())
                    rawSvg = svgByKey.value(card.title);
                const QString inlineSvg = sanitizeInlineSvg(rawSvg);
                if (!inlineSvg.isEmpty()) {
                    html += inlineSvg;
                    html += QLatin1Char('\n');
                } else {
                    html += QStringLiteral("    <div class=\"empty\">%1</div>\n")
                                .arg(escapeHtml(trText(QStringLiteral("暂无图表数据"))));
                }
            }
            html += QStringLiteral("  </div>\n</section>\n");
        }
    }

    html += QStringLiteral("</main>\n</div>\n</body>\n</html>\n");
    return html.toUtf8();
}

} // namespace quesail
