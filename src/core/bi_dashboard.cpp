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

QString chartKindToKey(ChartKind kind) {
    switch (kind) {
    case ChartKind::Bar: return QStringLiteral("bar");
    case ChartKind::Line: return QStringLiteral("line");
    case ChartKind::Area: return QStringLiteral("area");
    case ChartKind::Pie: return QStringLiteral("pie");
    case ChartKind::Scatter: return QStringLiteral("scatter");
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
        return ChartKind::Bar;
    }
    const int idx = val.toInt(0);
    if (idx >= static_cast<int>(ChartKind::Bar) && idx <= static_cast<int>(ChartKind::Scatter))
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

QJsonObject chartSpecToJson(const ChartSpec &spec) {
    return QJsonObject{
        {QStringLiteral("kind"), chartKindToKey(spec.kind)},
        {QStringLiteral("aggregation"), chartAggregationToKey(spec.aggregation)},
        {QStringLiteral("xColumn"), spec.xColumn},
        {QStringLiteral("yColumn"), spec.yColumn},
        {QStringLiteral("maxCategories"), spec.maxCategories},
        {QStringLiteral("title"), spec.title},
    };
}

ChartSpec chartSpecFromJson(const QJsonObject &obj) {
    ChartSpec spec;
    spec.kind = chartKindFromValue(obj.value(QStringLiteral("kind")));
    spec.aggregation = chartAggregationFromValue(obj.value(QStringLiteral("aggregation")));
    spec.xColumn = std::max(0, obj.value(QStringLiteral("xColumn")).toInt(0));
    spec.yColumn = std::max(0, obj.value(QStringLiteral("yColumn")).toInt(1));
    spec.maxCategories = std::clamp(obj.value(QStringLiteral("maxCategories")).toInt(25), 1, 10000);
    spec.title = obj.value(QStringLiteral("title")).toString();
    return spec;
}

QJsonObject cardToJson(const BiDashboardCard &card) {
    return QJsonObject{
        {QStringLiteral("id"), card.id},
        {QStringLiteral("title"), card.title},
        {QStringLiteral("connectionId"), card.connectionId},
        {QStringLiteral("schema"), card.schema},
        {QStringLiteral("sql"), card.sql},
        {QStringLiteral("spec"), chartSpecToJson(card.spec)},
        {QStringLiteral("colSpan"), std::clamp(card.colSpan, 1, 2)},
        {QStringLiteral("refreshSeconds"), std::max(0, card.refreshSeconds)},
    };
}

BiDashboardCard cardFromJson(const QJsonObject &obj) {
    BiDashboardCard card;
    card.id = obj.value(QStringLiteral("id")).toString();
    card.title = obj.value(QStringLiteral("title")).toString();
    card.connectionId = obj.value(QStringLiteral("connectionId")).toString();
    card.schema = obj.value(QStringLiteral("schema")).toString();
    card.sql = obj.value(QStringLiteral("sql")).toString();
    card.spec = chartSpecFromJson(obj.value(QStringLiteral("spec")).toObject());
    card.colSpan = std::clamp(obj.value(QStringLiteral("colSpan")).toInt(1), 1, 2);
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
    // Strip leading <?xml ...?> and <!DOCTYPE ...> declarations for clean HTML5 embedding.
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

} // namespace

QJsonObject biDashboardToJson(const BiDashboard &dashboard) {
    QJsonArray cardsArray;
    for (const auto &card : dashboard.cards)
        cardsArray.append(cardToJson(card));
    return QJsonObject{
        {QStringLiteral("id"), dashboard.id},
        {QStringLiteral("name"), dashboard.name},
        {QStringLiteral("description"), dashboard.description},
        {QStringLiteral("cards"), cardsArray},
    };
}

BiDashboard biDashboardFromJson(const QJsonObject &obj) {
    BiDashboard dashboard;
    dashboard.id = obj.value(QStringLiteral("id")).toString();
    dashboard.name = obj.value(QStringLiteral("name")).toString();
    dashboard.description = obj.value(QStringLiteral("description")).toString();
    const auto cardsArray = obj.value(QStringLiteral("cards")).toArray();
    dashboard.cards.reserve(cardsArray.size());
    for (const auto &val : cardsArray)
        dashboard.cards.push_back(cardFromJson(val.toObject()));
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
        {QStringLiteral("version"), 1},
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
                                   bool darkTheme) {
    QHash<QString, QByteArray> svgByKey;
    for (const auto &entry : cardSvgs)
        svgByKey.insert(entry.first, entry.second);

    const QString bgCanvas = darkTheme ? QStringLiteral("#0f172a") : QStringLiteral("#f8fafc");
    const QString bgSurface = darkTheme ? QStringLiteral("#162033") : QStringLiteral("#ffffff");
    const QString bgSubtle = darkTheme ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
    const QString border = darkTheme ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString textPrimary = darkTheme ? QStringLiteral("#e2e8f0") : QStringLiteral("#1e293b");
    const QString textMuted = darkTheme ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    const QString accent = darkTheme ? QStringLiteral("#3b82f6") : QStringLiteral("#295f9b");

    const QString safeName = escapeHtml(dashboard.name.isEmpty() ? QStringLiteral("BI 数据看板") : dashboard.name);
    const QString safeDesc = escapeHtml(dashboard.description);
    const QString generatedAt = escapeHtml(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));

    QString html;
    html.reserve(4096 + dashboard.cards.size() * 4096);
    html += QStringLiteral("<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\">\n");
    html += QStringLiteral("<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n");
    html += QStringLiteral("<title>%1</title>\n").arg(safeName);
    html += QStringLiteral(R"(<style>
:root {
  --bg: %1;
  --surface: %2;
  --subtle: %3;
  --border: %4;
  --text: %5;
  --muted: %6;
  --accent: %7;
}
* { box-sizing: border-box; }
body {
  margin: 0;
  padding: 24px;
  background: var(--bg);
  color: var(--text);
  font-family: -apple-system, BlinkMacSystemFont, "PingFang SC", "Segoe UI", "Noto Sans CJK SC", sans-serif;
  line-height: 1.5;
}
.container { max-width: 1440px; margin: 0 auto; }
.header {
  display: flex;
  flex-wrap: wrap;
  justify-content: space-between;
  align-items: flex-end;
  gap: 12px;
  padding-bottom: 16px;
  margin-bottom: 20px;
  border-bottom: 1px solid var(--border);
}
.header h1 { margin: 0; font-size: 22px; font-weight: 600; }
.header .desc { margin: 4px 0 0; color: var(--muted); font-size: 13px; }
.header .meta { color: var(--muted); font-size: 12px; }
.grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 16px;
}
.card {
  background: var(--surface);
  border: 1px solid var(--border);
  border-radius: 10px;
  overflow: hidden;
  display: flex;
  flex-direction: column;
}
.card.span-2 { grid-column: span 2; }
.card-header {
  display: flex;
  justify-content: space-between;
  align-items: center;
  gap: 10px;
  padding: 12px 16px;
  background: var(--subtle);
  border-bottom: 1px solid var(--border);
}
.card-title { margin: 0; font-size: 15px; font-weight: 600; }
.card-badge {
  font-size: 11px;
  color: var(--accent);
  border: 1px solid var(--border);
  background: var(--surface);
  border-radius: 999px;
  padding: 2px 8px;
  white-space: nowrap;
}
.card-body { padding: 12px; }
.card-body svg { width: 100%; height: auto; display: block; border-radius: 6px; }
.empty {
  padding: 40px 16px;
  text-align: center;
  color: var(--muted);
  font-size: 13px;
}
@media (max-width: 900px) {
  .grid { grid-template-columns: 1fr; }
  .card.span-2 { grid-column: span 1; }
}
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

    html += quesail::trText(QStringLiteral("  </div>\n  <div class=\"meta\">生成时间：%1 · 共 %2 张卡片</div>\n</header>\n<main class=\"grid\">\n"))
                .arg(generatedAt)
                .arg(dashboard.cards.size());

    if (dashboard.cards.isEmpty()) {
        html += QStringLiteral("<section class=\"card span-2\"><div class=\"empty\">%1</div></section>\n")
                    .arg(quesail::trText(QStringLiteral("当前看板暂无图表卡片")).toHtmlEscaped());
    } else {
        for (const auto &card : dashboard.cards) {
            const int span = std::clamp(card.colSpan, 1, 2);
            const QString cardClass = span == 2 ? QStringLiteral("card span-2") : QStringLiteral("card");
            const QString safeTitle = escapeHtml(card.title.isEmpty() ? QStringLiteral("未命名图表") : card.title);
            const QString kindBadge = escapeHtml(chartKindToKey(card.spec.kind).toUpper());

            QByteArray rawSvg = svgByKey.value(card.id);
            if (rawSvg.isEmpty() && !card.title.isEmpty())
                rawSvg = svgByKey.value(card.title);
            const QString inlineSvg = sanitizeInlineSvg(rawSvg);

            html += QStringLiteral("<section class=\"%1\">\n  <div class=\"card-header\">\n    <h2 class=\"card-title\">%2</h2>\n    <span class=\"card-badge\">%3</span>\n  </div>\n  <div class=\"card-body\">\n")
                        .arg(cardClass, safeTitle, kindBadge);
            if (!inlineSvg.isEmpty()) {
                html += inlineSvg;
                html += QLatin1Char('\n');
            } else {
                html += QStringLiteral("    <div class=\"empty\">%1</div>\n")
                            .arg(quesail::trText(QStringLiteral("暂无图表数据")).toHtmlEscaped());
            }
            html += QStringLiteral("  </div>\n</section>\n");
        }
    }

    html += QStringLiteral("</main>\n</div>\n</body>\n</html>\n");
    return html.toUtf8();
}

} // namespace quesail
