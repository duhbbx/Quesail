#include "quesail/brand_compatibility.hpp"
#include "quesail/i18n.hpp"
#include "quesail/partition_spec.hpp"
#include "dictionary_document.hpp"
#include <QBuffer>
#include <QDateTime>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QRegularExpression>
#include <QSet>
#include <array>
#include <cmath>
#include <stdexcept>

namespace quesail::ui {
namespace {
constexpr int imageBytes = 2 * 1024 * 1024;

struct TextSetting { const char* key; QString DictionaryLayout::*member; };
const TextSetting textSettings[] = {
    {"title", &DictionaryLayout::title}, {"subtitle", &DictionaryLayout::subtitle},
    {"coverHeader", &DictionaryLayout::coverHeader}, {"notes", &DictionaryLayout::notes},
    {"coverFooter", &DictionaryLayout::coverFooter}, {"introductionText", &DictionaryLayout::introductionText},
    {"headerText", &DictionaryLayout::headerText}, {"footerText", &DictionaryLayout::footerText}
};
struct SwitchSetting { const char* key; bool DictionaryLayout::*member; };
const SwitchSetting switchSettings[] = {
    {"cover", &DictionaryLayout::cover}, {"contents", &DictionaryLayout::contents},
    {"introduction", &DictionaryLayout::introduction}, {"header", &DictionaryLayout::header},
    {"footer", &DictionaryLayout::footer}, {"pageNumbers", &DictionaryLayout::pageNumbers},
    {"comments", &DictionaryLayout::comments}, {"details", &DictionaryLayout::details}
};
struct FontSetting { const char* key; DictionaryFont DictionaryLayout::*member; };
const FontSetting fontSettings[] = {
    {"coverHeaderFont", &DictionaryLayout::coverHeaderFont}, {"titleFont", &DictionaryLayout::titleFont},
    {"subtitleFont", &DictionaryLayout::subtitleFont}, {"notesFont", &DictionaryLayout::notesFont},
    {"coverFooterFont", &DictionaryLayout::coverFooterFont}, {"headerFont", &DictionaryLayout::headerFont},
    {"footerFont", &DictionaryLayout::footerFont}, {"headingFont", &DictionaryLayout::headingFont},
    {"objectFont", &DictionaryLayout::objectFont}, {"bodyFont", &DictionaryLayout::bodyFont}
};

QString imageData(const QImage& image) {
    if (image.isNull()) return {};
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG") || bytes.size() > imageBytes)
        throw std::runtime_error("配置图片超过保存限制");
    return QString::fromLatin1(bytes.toBase64());
}

QImage decodeImage(const QJsonValue& value) {
    const auto encoded = value.toString();
    if (encoded.isEmpty()) return {};
    if (encoded.size() > imageBytes * 4 / 3 + 4) throw std::runtime_error("配置图片过大");
    QByteArray bytes = QByteArray::fromBase64(encoded.toLatin1());
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "PNG");
    const auto size = reader.size();
    if (!size.isValid() || size.width() > 1200 || size.height() > 1200)
        throw std::runtime_error("配置中的图片无效或尺寸过大");
    const auto image = reader.read();
    if (image.isNull()) throw std::runtime_error("无法读取配置中的图片");
    return image;
}

QString htmlText(QString text) {
    return text.replace("\r\n", "\n").replace('\r', '\n').toHtmlEscaped().replace('\n', "<br>");
}

QString fontCss(const DictionaryFont& font) {
    auto css = QString("font-size:%1pt;font-weight:%2;").arg(font.size).arg(font.bold ? 700 : 400);
    auto family = font.family;
    family.remove(QRegularExpression("[^\\p{L}\\p{N} ._()-]"));
    if (!family.isEmpty()) css += "font-family:'" + family.toHtmlEscaped() + "';";
    return css;
}

QString paragraph(const QString& tag, const QString& value, const DictionaryFont& font, const QString& css = {}) {
    return "<" + tag + " style=\"" + fontCss(font) + css + "\">" + htmlText(value) + "</" + tag + ">";
}
QString inlineImage(const QImage& image, const QString& width) {
    if (image.isNull()) return {};
    return "<img width=\"" + width + "\" src=\"data:image/png;base64," + imageData(image) + "\">";
}

void checkCancel(const Cancellation& token) {
    if (token->load()) throw std::runtime_error("生成数据字典已停止");
}
}

QPageLayout DictionaryLayout::pageLayout() const {
    return {QPageSize(paper), orientation, margins, QPageLayout::Millimeter};
}

QString dictionaryScopeKey(const DictionaryScopeChoice& scope) {
    return QString::fromUtf8(QJsonDocument(QJsonArray{scope.id, scope.database, scope.schema}).toJson(QJsonDocument::Compact));
}

QString dictionaryThemeName(DictionaryTheme theme) {
    static const QStringList names{"琥珀橙", "朱砂红", "墨黑", "湖水蓝", "松石绿"};
    return names.value(int(theme), names[3]);
}

DictionaryColors dictionaryColors(DictionaryTheme theme) {
    static const std::array<DictionaryColors,5> palette{{
        {QColor("#B45309"), QColor("#FDE8CD"), QColor("#FFFBF5"), QColor("#E7D3BE")}, // theme-allow: print document palette
        {QColor("#9F1239"), QColor("#FBE2E8"), QColor("#FDF8FA"), QColor("#E4C7D0")}, // theme-allow: print document palette
        {QColor("#1E293B"), QColor("#E2E8F0"), QColor("#F8FAFC"), QColor("#CBD5E1")}, // theme-allow: print document palette
        {QColor("#1D4E89"), QColor("#DFECF7"), QColor("#F5F9FD"), QColor("#C5D7E8")}, // theme-allow: print document palette
        {QColor("#0F766E"), QColor("#D9F0EB"), QColor("#F4FAF8"), QColor("#BBDCD5")} // theme-allow: print document palette
    }};
    return palette.at(size_t(theme));
}

QString dictionaryTitle(const DatabaseDictionary& dictionary, const DictionaryLayout& layout) {
    return layout.title.trimmed().isEmpty() ? (dictionary.scope.isEmpty() ? QString("数据字典") : dictionary.scope)
                                           : dictionaryText(layout.title, dictionary);
}

QString dictionaryText(QString text, const DatabaseDictionary& dictionary) {
    text.replace("[SCOPE]", dictionary.scope);
    const auto time = QDateTime::currentDateTime();
    return text.replace("[DATE]", time.date().toString(Qt::ISODate)).replace("[TIME]", time.time().toString("HH:mm"));
}

QImage dictionaryArtwork(const DictionaryLayout& layout) {
    if (layout.background == DictionaryBackground::None ||
        (layout.background == DictionaryBackground::Image && layout.coverImage.isNull())) return {};
    const QSize size(960,300);
    QImage result(size, QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::white);
    QPainter paint(&result);
    paint.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    paint.setOpacity(layout.opacity / 100.);
    if (layout.background == DictionaryBackground::Image) {
        if (layout.imageFit == DictionaryImageFit::Tile) {
            const auto tile = layout.coverImage.scaled(240,150,Qt::KeepAspectRatio,Qt::SmoothTransformation);
            for (int y = 0; y < size.height(); y += tile.height())
                for (int x = 0; x < size.width(); x += tile.width()) paint.drawImage(x,y,tile);
        } else {
            const auto fit = layout.imageFit == DictionaryImageFit::Fit ? Qt::KeepAspectRatio : Qt::KeepAspectRatioByExpanding;
            const auto scaled = layout.coverImage.scaled(size,fit,Qt::SmoothTransformation);
            paint.drawImage((size.width()-scaled.width())/2,(size.height()-scaled.height())/2,scaled);
        }
    } else {
        const auto colors = dictionaryColors(layout.theme);
        QLinearGradient gradient(0, 0, size.width(), size.height());
        gradient.setColorAt(0.0, colors.stripe);
        gradient.setColorAt(0.6, colors.heading.lighter(108));
        gradient.setColorAt(1.0, Qt::white);
        paint.fillRect(result.rect(), gradient);
        paint.setPen(Qt::NoPen);

        auto withAlpha = [](QColor c, int alpha) {
            c.setAlpha(alpha);
            return c;
        };
        const int shift = int(layout.theme) * 28;
        paint.setBrush(withAlpha(colors.heading, 175));
        paint.drawEllipse(QPointF(size.width() * 0.78 - shift, size.height() * 0.18), 210, 210);
        paint.setBrush(withAlpha(colors.grid, 130));
        paint.drawEllipse(QPointF(size.width() * 0.90 - shift * 0.5, size.height() * 0.85), 185, 185);
        paint.setBrush(withAlpha(colors.accent, 28));
        paint.drawEllipse(QPointF(size.width() * 0.62 + shift * 0.4, size.height() * 0.65), 130, 130);

        QPolygonF ribbon;
        ribbon << QPointF(0, size.height() * 0.76)
               << QPointF(size.width() * 0.46, size.height() * 0.56)
               << QPointF(size.width(), size.height() * 0.82)
               << QPointF(size.width(), size.height())
               << QPointF(0, size.height());
        paint.setBrush(withAlpha(colors.heading, 120));
        paint.drawPolygon(ribbon);

        paint.setBrush(colors.accent);
        paint.drawRoundedRect(QRectF(0, size.height() - 8, size.width() * 0.36, 4), 2, 2);
        paint.setBrush(withAlpha(colors.grid, 210));
        paint.drawRect(QRectF(size.width() * 0.36 + 10, size.height() - 7, size.width() * 0.64 - 10, 2));
    }
    paint.end();
    return result;
}

QStringList dictionaryObjectCells(const TableObject& object) {
    QString definition = object.expression.isEmpty() ? object.method : object.expression;
    QString rules;
    if (object.kind == TableObjectKind::ForeignKey) {
        definition = (object.referenceSchema.isEmpty() ? QString{} : object.referenceSchema + ".") +
            object.referenceTable + " (" + object.referenceColumns.join(", ") + ")";
        rules = "DELETE " + object.onDelete + "\nUPDATE " + object.onUpdate;
    } else if (object.kind == TableObjectKind::Index && object.unique) rules = "UNIQUE";
    return {object.name, object.columns.join(", "), definition, rules, object.comment};
}

QString dictionaryHtml(const DatabaseDictionary& dictionary, const DictionaryLayout& layout,
                       DictionaryPreviewSection section, const Cancellation& cancel) {
    const auto colors = dictionaryColors(layout.theme);
    const auto accent = colors.accent.name(), heading = colors.heading.name(), stripe = colors.stripe.name();
    const auto grid = colors.grid.name();
    const QString textMain = QStringLiteral("#1E293B"); // theme-allow: print document palette
    const QString textMuted = QStringLiteral("#64748B"); // theme-allow: print document palette
    const QString whiteHex = QStringLiteral("#FFFFFF"); // theme-allow: print document palette
    const bool all = section == DictionaryPreviewSection::Full;
    const auto paper = layout.pageLayout().fullRect(QPageLayout::Millimeter);
    const QString margins = QString("%1mm %2mm %3mm %4mm").arg(layout.margins.top()).arg(layout.margins.right())
                                                               .arg(layout.margins.bottom()).arg(layout.margins.left());
    const auto title = dictionaryTitle(dictionary, layout);
    QString html = "<!doctype html><html lang='zh'><head><meta charset='utf-8'><title>" + htmlText(title) +
        "</title><style>@page{size:" + QString("%1mm %2mm").arg(paper.width()).arg(paper.height()) +
        ";margin:" + margins + "}body{color:" + textMain + ";font-family:'PingFang SC','Microsoft YaHei','Noto Sans CJK SC',system-ui,sans-serif;margin:0;line-height:1.6}"
        "table{width:100%;border-collapse:collapse;margin:8px 0 18px 0}"
        "th,td{border:1px solid " + grid + ";padding:8px 10px;vertical-align:top;text-align:left}"
        "th{background-color:" + accent + ";color:" + whiteHex + ";font-weight:700;border-color:" + accent + "}"
        "tbody tr:nth-child(even){background-color:" + stripe + "}"
        "table{border-bottom:2px solid " + accent + "}"
        "h1{margin:6px 0 8px 0;letter-spacing:-0.01em}"
        "h2{color:" + accent + ";border-left:4px solid " + accent + ";background-color:" + stripe + ";padding:7px 12px;margin:22px 0 10px 0;break-after:avoid}"
        "h3{color:" + accent + ";border-bottom:1.5px solid " + grid + ";padding-bottom:4px;margin:18px 0 8px 0;break-after:avoid}"
        "h4{color:" + textMain + ";margin:12px 0 6px 0;break-after:avoid}"
        "a{color:" + accent + ";text-decoration:none}"
        ".cover{page-break-after:always;padding-top:24px;border-top:4px solid " + accent + "}"
        ".cover-meta{border-left:3px solid " + accent + ";background-color:" + stripe + ";padding:8px 12px;margin:12px 0}"
        ".contents{page-break-after:always}"
        ".contents ol{padding-left:20px;line-height:1.8}"
        ".col-name{font-weight:600}"
        ".col-type{font-family:'Menlo','Consolas','DejaVu Sans Mono',monospace;color:" + textMain + "}"
        ".col-pk{color:" + accent + ";font-weight:700}"
        ".col-muted{color:" + textMuted + "}"
        "</style></head><body>";
    const auto count = quesail::trText(QString("%1 · %2 个对象")).arg(dictionary.scope).arg(dictionary.tables.size());
    if (section == DictionaryPreviewSection::Cover || (all && layout.cover)) {
        if (!layout.cover) html += QStringLiteral("<p>%1</p>").arg(quesail::trText(QStringLiteral("已隐藏封面")).toHtmlEscaped());
        else {
            html += "<div class='cover'>" + inlineImage(layout.logo, "90");
            html += paragraph("p", dictionaryText(layout.coverHeader, dictionary), layout.coverHeaderFont, "color:" + textMuted + ";");
            html += paragraph("h1", title, layout.titleFont, "color:" + accent + ";");
            html += paragraph("p", dictionaryText(layout.subtitle, dictionary), layout.subtitleFont, "color:" + textMain + ";");
            html += "<div class='cover-meta'>" + paragraph("p", count, layout.notesFont, "margin:0 0 4px 0;font-weight:600;")
                  + paragraph("p", dictionaryText(layout.notes, dictionary), layout.notesFont, "margin:0;color:" + textMuted + ";") + "</div>";
            html += inlineImage(dictionaryArtwork(layout),
                                QString::number(layout.pageLayout().paintRect(QPageLayout::Point).width()));
            html += paragraph("p", dictionaryText(layout.coverFooter, dictionary), layout.coverFooterFont, "color:" + textMuted + ";") + "</div>";
        }
    } else if (all) html += paragraph("h1", title, layout.titleFont, "color:" + accent + ";");
    if (section == DictionaryPreviewSection::Contents || (all && layout.contents)) {
        if (!layout.contents) html += QStringLiteral("<p>%1</p>").arg(quesail::trText(QStringLiteral("已隐藏目录")).toHtmlEscaped());
        else {
            html += QStringLiteral("<div class='contents'><h2>%1</h2><ol>").arg(quesail::trText(QStringLiteral("目录")).toHtmlEscaped());
            if (layout.introduction) html += QStringLiteral("<li><a href='#introduction'>%1</a></li>").arg(quesail::trText(QStringLiteral("引言")).toHtmlEscaped());
            int entry = 0;
            for (int i = 0; i <= dictionary.tables.size(); ++i) {
                checkCancel(cancel);
                while (entry < dictionary.sections.size() && dictionary.sections[entry].firstTable == i) {
                    html += "<li><a href='#section-" + QString::number(entry) + "'><b>" +
                        htmlText(dictionary.sections[entry].title) + "</b></a></li>";
                    ++entry;
                }
                if (i < dictionary.tables.size())
                    html += "<li><a href='#object-" + QString::number(i) + "'>" + htmlText(dictionary.tables[i].name) + "</a></li>";
            }
            html += "</ol></div>";
        }
    }
    if (section == DictionaryPreviewSection::Introduction || (all && layout.introduction)) {
        if (!layout.introduction) html += QStringLiteral("<p>%1</p>").arg(quesail::trText(QStringLiteral("已隐藏引言")).toHtmlEscaped());
        else html += QStringLiteral("<a name='introduction'></a><h2>%1</h2>").arg(quesail::trText(QStringLiteral("引言")).toHtmlEscaped()) +
            paragraph("p", dictionaryText(layout.introductionText, dictionary), layout.bodyFont);
    }
    if (all || section == DictionaryPreviewSection::Body) {
        if (layout.header) html += paragraph("p", layout.headerText.isEmpty() ? title : dictionaryText(layout.headerText,dictionary), layout.headerFont, "color:" + textMuted + ";border-bottom:1px solid " + grid + ";padding-bottom:4px;");
        const auto renderRow = [&](const QStringList& values, bool header) {
            const QString tag = header ? "th" : "td";
            html += "<tr>";
            for (int col = 0; col < values.size(); ++col) {
                QString extraCss;
                if (header) {
                    extraCss = "font-weight:700;background-color:" + accent + ";color:" + whiteHex + ";";
                } else if (col == 0) {
                    extraCss = "font-weight:600;color:" + textMain + ";";
                } else if (col == 1) {
                    extraCss = "font-family:'Menlo','Consolas','DejaVu Sans Mono',monospace;color:" + textMain + ";";
                } else if (col == 2 && values[col].startsWith(QLatin1String("PK "))) {
                    extraCss = "font-weight:700;color:" + accent + ";";
                } else if (col == 3) {
                    extraCss = "font-family:'Menlo','Consolas','DejaVu Sans Mono',monospace;color:" + textMuted + ";";
                }
                html += "<" + tag + " style=\"" + fontCss(layout.bodyFont) + extraCss + "\">" + htmlText(values[col]) + "</" + tag + ">";
            }
            html += "</tr>";
        };
        int entry = 0;
        for (int i = 0; i <= dictionary.tables.size(); ++i) {
            checkCancel(cancel);
            while (entry < dictionary.sections.size() && dictionary.sections[entry].firstTable == i) {
                const auto& item = dictionary.sections[entry];
                html += "<a name='section-" + QString::number(entry++) + "'></a>" + paragraph("h2", item.title,layout.headingFont) +
                    paragraph("p", item.description,layout.bodyFont);
            }
            if (i == dictionary.tables.size()) break;
            if (!all && i > 0) break;
            const auto& table = dictionary.tables[i];
            html += "<a name='object-" + QString::number(i) + "'></a>" + paragraph("h3",table.name,layout.objectFont);
            if (layout.comments && !table.comment.isEmpty()) html += paragraph("p",table.comment,layout.bodyFont,"color:" + textMuted + ";");
            if (!table.columns.isEmpty()) {
                html += "<table cellspacing='0' cellpadding='5'><thead>";
                renderRow({"字段","数据类型","约束","默认值","注释"},true);
                html += "</thead><tbody>";
                for (const auto& item : table.columns)
                    renderRow({item.name,item.type,item.primaryKey ? QString("PK %1 · %2").arg(item.primaryKey).arg(item.nullable ? "可空" : "非空")
                        : item.nullable ? "可空" : "非空",item.defaultExpression,layout.comments ? item.comment : QString{}},false);
                html += "</tbody></table>";
            }
            if (layout.details) for (auto kind : {TableObjectKind::Index,TableObjectKind::ForeignKey,TableObjectKind::Check,TableObjectKind::Trigger}) {
                bool any = false;
                for (const auto& object : table.objects) if (object.kind == kind) {
                    if (!any) {
                        html += "<h4>" + tableObjectKindName(kind) + "</h4><table cellspacing='0' cellpadding='5'><thead>";
                        renderRow({"名称","字段","定义或引用","规则","注释"},true);
                        html += "</thead><tbody>";
                        any = true;
                    }
                    auto cells = dictionaryObjectCells(object);
                    if (!layout.comments) cells[4].clear();
                    renderRow(cells,false);
                }
                if (any) html += "</tbody></table>";
            }
            if (layout.details && table.partitionSpec.enabled) {
                const auto& ps = table.partitionSpec;
                QStringList meta;
                meta << quesail::trText(QStringLiteral("策略：%1")).arg(partitionStrategyLabel(ps.strategy));
                const QString keyText = !ps.keyExpression.trimmed().isEmpty()
                    ? ps.keyExpression.trimmed()
                    : ps.keyColumns.join(QStringLiteral(", "));
                if (!keyText.isEmpty())
                    meta << quesail::trText(QStringLiteral("分区键：%1")).arg(keyText);
                if (!ps.intervalExpression.trimmed().isEmpty())
                    meta << quesail::trText(QStringLiteral("间隔：%1")).arg(ps.intervalExpression.trimmed());
                if (ps.subpartitionStrategy != PartitionStrategy::None)
                    meta << quesail::trText(QStringLiteral("子分区：%1")).arg(partitionStrategyLabel(ps.subpartitionStrategy));
                html += "<h4>" + quesail::trText(QStringLiteral("分区定义")).toHtmlEscaped() + "</h4>";
                html += paragraph("p", meta.join(QStringLiteral(" · ")), layout.bodyFont, "color:" + textMuted + ";");
                if (!ps.partitions.isEmpty()) {
                    html += "<table cellspacing='0' cellpadding='5'><thead>";
                    renderRow({quesail::trText(QStringLiteral("分区名称")),
                               quesail::trText(QStringLiteral("边界定义")),
                               quesail::trText(QStringLiteral("表空间")),
                               quesail::trText(QStringLiteral("注释"))}, true);
                    html += "</thead><tbody>";
                    for (const auto& part : ps.partitions) {
                        renderRow({part.name, formatPartitionBoundDisplay(part), part.tablespace,
                                   layout.comments ? part.comment : QString{}}, false);
                    }
                    html += "</tbody></table>";
                }
            }
            if (html.size() > 16 * 1024 * 1024) throw std::runtime_error("数据字典预览过大，请缩小范围");
        }
        if (layout.footer) html += paragraph("p",dictionaryText(layout.footerText, dictionary),layout.footerFont,"color:" + textMuted + ";border-top:1px solid " + grid + ";padding-top:4px;margin-top:16px;");
    }
    return html + "</body></html>";
}

QJsonObject dictionaryConfigurationJson(const DictionaryConfiguration& config) {
    const auto& layout = config.layout;
    QJsonObject values;
    for (const auto& field : textSettings) values[field.key] = layout.*field.member;
    for (const auto& field : switchSettings) values[field.key] = layout.*field.member;
    for (const auto& field : fontSettings) {
        const auto& font = layout.*field.member;
        values[field.key] = QJsonObject{{"family", font.family},{"size", font.size},{"bold", font.bold}};
    }
    values["theme"] = int(layout.theme);
    values["paper"] = int(layout.paper);
    values["landscape"] = layout.orientation == QPageLayout::Landscape;
    values["margins"] = QJsonArray{layout.margins.left(),layout.margins.top(),layout.margins.right(),layout.margins.bottom()};
    values["background"] = int(layout.background);
    values["fit"] = int(layout.imageFit);
    values["opacity"] = layout.opacity;
    values["logo"] = imageData(layout.logo);
    values["coverImage"] = imageData(layout.coverImage);
    QJsonArray scopes;
    for (const auto& scope : config.scopes)
        scopes.append(QJsonObject{{"connection",scope.id},{"database",scope.database},{"schema",scope.schema},{"info",scope.info},
                                  {"order",QJsonArray::fromStringList(scope.order)},{"omitted",QJsonArray::fromStringList(scope.omitted)}});
    QJsonObject servers;
    for (auto it = config.serverInfo.cbegin(); it != config.serverInfo.cend(); ++it) servers[it.key()] = it.value();
    return {{"format","quesail-dictionary"},{"version",1},{"layout",values},{"scopes",scopes},{"serverInfo",servers}};
}

DictionaryConfiguration dictionaryConfigurationFromJson(const QJsonObject& json) {
    if (!quesail::acceptsProductFormat(json.value("format").toString(), "dictionary") || json.value("version").toInt() != 1 ||
        !json.value("layout").isObject() || !json.value("scopes").isArray())
        throw std::runtime_error("无法识别此数据字典配置文件");
    DictionaryConfiguration config;
    auto& layout = config.layout;
    const auto values = json.value("layout").toObject();
    for (const auto& field : textSettings) layout.*field.member = values.value(field.key).toString(layout.*field.member).left(12000);
    for (const auto& field : switchSettings) layout.*field.member = values.value(field.key).toBool(layout.*field.member);
    for (const auto& field : fontSettings) {
        auto& font = layout.*field.member;
        const auto value = values.value(field.key).toObject();
        font.family = value.value("family").toString().left(120);
        font.size = qBound(6,value.value("size").toInt(font.size),52);
        font.bold = value.value("bold").toBool(font.bold);
    }
    layout.theme = DictionaryTheme(qBound(0,values.value("theme").toInt(int(layout.theme)),4));
    const auto paper = QPageSize::PageSizeId(values.value("paper").toInt(int(layout.paper)));
    if (paper == QPageSize::A4 || paper == QPageSize::A3 || paper == QPageSize::Letter || paper == QPageSize::Legal) layout.paper = paper;
    if (values.value("landscape").toBool()) layout.orientation = QPageLayout::Landscape;
    const auto margins = values.value("margins").toArray();
    if (margins.size() == 4) {
        const auto at = [&](int i) { return qBound(6.,margins[i].toDouble(19),40.); };
        layout.margins = {at(0),at(1),at(2),at(3)};
    }
    layout.background = DictionaryBackground(qBound(0,values.value("background").toInt(),2));
    layout.imageFit = DictionaryImageFit(qBound(0,values.value("fit").toInt(),2));
    layout.opacity = qBound(0,values.value("opacity").toInt(100),100);
    layout.logo = decodeImage(values.value("logo"));
    layout.coverImage = decodeImage(values.value("coverImage"));
    const auto scopes = json.value("scopes").toArray();
    QSet<QString> seen;
    for (const auto& entry : scopes) {
        const auto object = entry.toObject();
        DictionaryScopeChoice scope{object.value("connection").toString().left(512),object.value("database").toString().left(512),
                                    object.value("schema").toString().left(512),object.value("info").toBool(true),{},{}};
        const auto key = dictionaryScopeKey(scope);
        if (scope.id.isEmpty() || seen.contains(key)) continue;
        seen.insert(key);
        for (const auto& name : object.value("order").toArray()) scope.order << name.toString();
        for (const auto& name : object.value("omitted").toArray()) scope.omitted << name.toString();
        config.scopes.push_back(std::move(scope));
    }
    const auto servers = json.value("serverInfo").toObject();
    for (auto it = servers.begin(); it != servers.end(); ++it) config.serverInfo[it.key()] = it.value().toBool();
    return config;
}

}
