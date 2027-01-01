#include "migration_report_pdf.hpp"

#include <QAbstractTextDocumentLayout>
#include <QByteArray>
#include <QDateTime>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QMarginsF>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QRectF>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextFrame>
#include <QTextList>
#include <QTextTable>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>

namespace quesail::ui {
namespace {

#ifdef Q_OS_MACOS
const char *kPrintEastAsiaFont = "PingFang SC";
const char *kPrintLatinFont = "Helvetica Neue";
const char *kPrintMonoFont = "Menlo";
#elif defined(Q_OS_WIN)
const char *kPrintEastAsiaFont = "Microsoft YaHei";
const char *kPrintLatinFont = "Segoe UI";
const char *kPrintMonoFont = "Consolas";
#else
const char *kPrintEastAsiaFont = "Noto Sans CJK SC";
const char *kPrintLatinFont = "DejaVu Sans";
const char *kPrintMonoFont = "DejaVu Sans Mono";
#endif

constexpr int kDocxContentWidthDxa = 9638; // 11906 - 2 * 1134 twips (A4 minus 20mm margins)

const QColor kAccentColor("#1D4E89"); // theme-allow: print document palette
const QColor kTableHeaderBg("#1E3A5F"); // theme-allow: print document palette
const QColor kTableHeaderFg("#FFFFFF"); // theme-allow: print document palette
const QColor kTitleDarkColor("#0F172A"); // theme-allow: print document palette
const QColor kBodyTextColor("#1E293B"); // theme-allow: print document palette
const QColor kSecondaryColor("#64748B"); // theme-allow: print document palette
const QColor kStripeBg("#F8FAFC"); // theme-allow: print document palette
const QColor kSoftTintBg("#F5F9FD"); // theme-allow: print document palette
const QColor kBorderStrong("#CBD5E1"); // theme-allow: print document palette
const QColor kBorderLight("#DCE5EF"); // theme-allow: print document palette

QString hexUpper(const QColor &color) {
    return color.name().mid(1).toUpper();
}

QString xmlEscapeText(const QString &s) {
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar ch : s) {
        switch (ch.unicode()) {
        case '&': out += QStringLiteral("&amp;"); break;
        case '<': out += QStringLiteral("&lt;"); break;
        case '>': out += QStringLiteral("&gt;"); break;
        case '"': out += QStringLiteral("&quot;"); break;
        case '\'': out += QStringLiteral("&apos;"); break;
        default:
            if (ch.unicode() >= 0x20 || ch == QLatin1Char('\t') || ch == QLatin1Char('\n') || ch == QLatin1Char('\r'))
                out.append(ch);
            break;
        }
    }
    return out;
}

int findMatchingDivClose(const QString &html, int divOpenEnd) {
    int depth = 1;
    int pos = divOpenEnd;
    while (pos < html.size() && depth > 0) {
        const int nextOpen = html.indexOf(QLatin1String("<div"), pos, Qt::CaseInsensitive);
        const int nextClose = html.indexOf(QLatin1String("</div>"), pos, Qt::CaseInsensitive);
        if (nextClose < 0)
            return -1;
        if (nextOpen >= 0 && nextOpen < nextClose) {
            ++depth;
            pos = nextOpen + 4;
        } else {
            --depth;
            if (depth == 0)
                return nextClose;
            pos = nextClose + 6;
        }
    }
    return -1;
}

QString convertFlexGridsToKpiTables(const QString &html) {
    QString out;
    out.reserve(html.size() + 512);
    int pos = 0;
    while (pos < html.size()) {
        const int gridStart = html.indexOf(QLatin1String("<div class=\"grid\">"), pos, Qt::CaseInsensitive);
        if (gridStart < 0) {
            out += html.mid(pos);
            break;
        }
        out += html.mid(pos, gridStart - pos);
        const int contentStart = gridStart + int(sizeof("<div class=\"grid\">") - 1);
        const int gridClose = findMatchingDivClose(html, contentStart);
        if (gridClose < 0) {
            out += html.mid(gridStart);
            break;
        }
        const QString inner = html.mid(contentStart, gridClose - contentStart);
        QStringList cards;
        int cPos = 0;
        while (cPos < inner.size()) {
            const int cardStart = inner.indexOf(QLatin1String("<div class=\"card\">"), cPos, Qt::CaseInsensitive);
            if (cardStart < 0)
                break;
            const int cardBodyStart = cardStart + int(sizeof("<div class=\"card\">") - 1);
            const int cardClose = findMatchingDivClose(inner, cardBodyStart);
            if (cardClose < 0)
                break;
            cards.push_back(inner.mid(cardBodyStart, cardClose - cardBodyStart));
            cPos = cardClose + 6;
        }
        if (cards.isEmpty()) {
            out += html.mid(gridStart, gridClose + 6 - gridStart);
        } else {
            const int cols = 4;
            out += QStringLiteral("<table class=\"kpi\">");
            for (int i = 0; i < cards.size(); i += cols) {
                out += QStringLiteral("<tr>");
                for (int col = 0; col < cols; ++col) {
                    const int idx = i + col;
                    if (idx < cards.size())
                        out += QStringLiteral("<td>%1</td>").arg(cards.at(idx));
                    else
                        out += QStringLiteral("<td class=\"empty-kpi\"></td>");
                }
                out += QStringLiteral("</tr>");
            }
            out += QStringLiteral("</table>");
        }
        pos = gridClose + 6;
    }
    return out;
}

QString stripeDataTables(const QString &html) {
    QString out;
    out.reserve(html.size() + 512);
    int pos = 0;
    while (pos < html.size()) {
        const int tblStart = html.indexOf(QLatin1String("<table"), pos, Qt::CaseInsensitive);
        if (tblStart < 0) {
            out += html.mid(pos);
            break;
        }
        out += html.mid(pos, tblStart - pos);
        const int tagEnd = html.indexOf(QLatin1Char('>'), tblStart);
        const int tblClose = html.indexOf(QLatin1String("</table>"), tblStart, Qt::CaseInsensitive);
        if (tagEnd < 0 || tblClose < 0) {
            out += html.mid(tblStart);
            break;
        }
        const QString openTag = html.mid(tblStart, tagEnd - tblStart + 1);
        if (openTag.contains(QLatin1String("kpi"), Qt::CaseInsensitive) ||
            openTag.contains(QLatin1String("cellpadding=\"0\""), Qt::CaseInsensitive)) {
            out += html.mid(tblStart, tblClose + 8 - tblStart);
            pos = tblClose + 8;
            continue;
        }

        // Only add data-table zebra rows cleanly inside top-level tbody sections without touching nested mini-tables.
        const int bodyStart = html.indexOf(QLatin1String("<tbody"), tagEnd, Qt::CaseInsensitive);
        const int bodyClose = bodyStart >= 0 ? html.indexOf(QLatin1String("</tbody>"), bodyStart, Qt::CaseInsensitive) : -1;
        if (bodyStart < 0 || bodyClose < 0 || bodyClose > tblClose) {
            out += html.mid(tblStart, tblClose + 8 - tblStart);
            pos = tblClose + 8;
            continue;
        }
        const int bodyTagEnd = html.indexOf(QLatin1Char('>'), bodyStart);
        out += html.mid(tblStart, bodyTagEnd - tblStart + 1);
        int cursor = bodyTagEnd + 1;
        int rowIndex = 0;
        while (cursor < bodyClose) {
            const int nextNested = html.indexOf(QLatin1String("<table"), cursor, Qt::CaseInsensitive);
            const int trPos = html.indexOf(QLatin1String("<tr"), cursor, Qt::CaseInsensitive);
            if (trPos < 0 || trPos >= bodyClose) {
                out += html.mid(cursor, bodyClose - cursor);
                break;
            }
            if (nextNested >= 0 && nextNested < trPos) {
                const int nestedClose = html.indexOf(QLatin1String("</table>"), nextNested, Qt::CaseInsensitive);
                if (nestedClose >= 0 && nestedClose < bodyClose) {
                    out += html.mid(cursor, nestedClose + 8 - cursor);
                    cursor = nestedClose + 8;
                    continue;
                }
            }
            out += html.mid(cursor, trPos - cursor);
            const int trEnd = html.indexOf(QLatin1Char('>'), trPos);
            if (trEnd < 0 || trEnd >= bodyClose) {
                out += html.mid(trPos, bodyClose - trPos);
                break;
            }
            QString trTag = html.mid(trPos, trEnd - trPos + 1);
            if ((rowIndex % 2) == 1 && !trTag.contains(QLatin1String("class="), Qt::CaseInsensitive))
                trTag.replace(QLatin1String("<tr"), QLatin1String("<tr class=\"alt\""), Qt::CaseInsensitive);
            out += trTag;
            ++rowIndex;
            cursor = trEnd + 1;
        }
        out += html.mid(bodyClose, tblClose + 8 - bodyClose);
        pos = tblClose + 8;
    }
    return out;
}

QString stripElementBlock(const QString &html, const QString &tagName, const QString &requiredAttr = {}) {
    QString out;
    out.reserve(html.size());
    const QString openPrefix = QStringLiteral("<") + tagName;
    const QString closeTag = QStringLiteral("</") + tagName + QStringLiteral(">");
    int pos = 0;
    while (pos < html.size()) {
        const int start = html.indexOf(openPrefix, pos, Qt::CaseInsensitive);
        if (start < 0) {
            out += html.mid(pos);
            break;
        }
        const int nextChPos = start + openPrefix.size();
        if (nextChPos < html.size()) {
            const QChar nc = html.at(nextChPos);
            if (nc.isLetterOrNumber() || nc == QLatin1Char('-') || nc == QLatin1Char('_')) {
                out += html.mid(pos, nextChPos - pos);
                pos = nextChPos;
                continue;
            }
        }
        const int tagEnd = html.indexOf(QLatin1Char('>'), start);
        if (tagEnd < 0) {
            out += html.mid(pos);
            break;
        }
        const QString openTag = html.mid(start, tagEnd - start + 1);
        if (!requiredAttr.isEmpty() && !openTag.contains(requiredAttr, Qt::CaseInsensitive)) {
            out += html.mid(pos, tagEnd + 1 - pos);
            pos = tagEnd + 1;
            continue;
        }
        out += html.mid(pos, start - pos);
        int depth = 1;
        int scan = tagEnd + 1;
        int endPos = -1;
        while (scan < html.size() && depth > 0) {
            const int nOpen = html.indexOf(openPrefix, scan, Qt::CaseInsensitive);
            const int nClose = html.indexOf(closeTag, scan, Qt::CaseInsensitive);
            if (nClose < 0)
                break;
            if (nOpen >= 0 && nOpen < nClose) {
                const int acPos = nOpen + openPrefix.size();
                if (acPos < html.size() &&
                    (html.at(acPos).isLetterOrNumber() || html.at(acPos) == QLatin1Char('-') || html.at(acPos) == QLatin1Char('_'))) {
                    scan = acPos;
                    continue;
                }
                ++depth;
                scan = acPos;
            } else {
                --depth;
                if (depth == 0)
                    endPos = nClose + closeTag.size();
                scan = nClose + closeTag.size();
            }
        }
        pos = (endPos >= 0) ? endPos : html.size();
    }
    return out;
}

QString stripNonPrintBlocks(QString html) {
    html = stripElementBlock(html, QStringLiteral("script"));
    html = stripElementBlock(html, QStringLiteral("aside"));
    html = stripElementBlock(html, QStringLiteral("nav"));
    html = stripElementBlock(html, QStringLiteral("button"));
    html = stripElementBlock(html, QStringLiteral("div"), QStringLiteral("sidebar-toggle-bar"));
    return html;
}

QString prepareReportHtmlForPrint(const QString &rawHtml) {
    QString html = stripNonPrintBlocks(rawHtml);
    html = convertFlexGridsToKpiTables(html);
    html = stripeDataTables(html);

    const QString printCss = QStringLiteral(
        "<style>"
        "body{font-family:'%1','%2',sans-serif;margin:0;color:#1E293B;background:#FFFFFF;font-size:9.5pt;line-height:1.55;}" // theme-allow: print document palette
        "h1{font-size:17pt;font-weight:700;color:#1D4E89;margin:0 0 6px 0;padding-bottom:6px;border-bottom:2px solid #1D4E89;}" // theme-allow: print document palette
        "h2{font-size:12pt;font-weight:700;color:#1D4E89;background:#F5F9FD;border-left:3px solid #1D4E89;padding:5px 10px;margin:16px 0 8px 0;border-bottom:0;}" // theme-allow: print document palette
        ".meta{color:#64748B;font-size:8.5pt;margin:4px 0 12px 0;line-height:1.55;}" // theme-allow: print document palette
        ".summary-box{border:1px solid #C5D7E8;border-left:3px solid #1D4E89;background:#F5F9FD;padding:10px 12px;margin:8px 0 14px 0;font-size:9pt;line-height:1.6;}" // theme-allow: print document palette
        "table.kpi{width:100%;border-collapse:separate;border-spacing:6px;margin:6px 0 14px 0;}"
        "table.kpi td{border:1px solid #CBD5E1;background:#F8FAFC;padding:8px 10px;width:25%;vertical-align:top;}" // theme-allow: print document palette
        "table.kpi td.empty-kpi{border:0;background:transparent;padding:0;}"
        ".k{font-size:8pt;color:#64748B;} .v{font-size:12pt;font-weight:700;color:#0F172A;margin:2px 0;} .sub{font-size:8pt;color:#475569;}" // theme-allow: print document palette
        "table,table.data{width:100%;border-collapse:collapse;font-size:8.5pt;margin:6px 0 14px 0;}"
        "th,table.data th{background:#1E3A5F;color:#FFFFFF;border:1px solid #1E3A5F;padding:7px 8px;font-weight:700;text-align:left;}" // theme-allow: print document palette
        "td,table.data td{border:1px solid #DCE5EF;padding:6px 8px;vertical-align:middle;}" // theme-allow: print document palette
        "table table td{border:0;padding:0;margin:0;}"
        "tr.alt td{background:#F8FAFC;}" // theme-allow: print document palette
        "tr.alt table td{background:transparent;}"
        "pre{background:#F5F9FD;border:1px solid #C5D7E8;border-left:3px solid #1D4E89;padding:8px 10px;margin:6px 0 12px 0;font-family:'%3',monospace;font-size:8.5pt;color:#0F172A;white-space:pre-wrap;}" // theme-allow: print document palette
        "code{background:#F1F5F9;padding:1px 4px;font-family:'%3',monospace;font-size:8.5pt;color:#0F172A;}" // theme-allow: print document palette
        "ul,ol{margin:4px 0 10px 18px;padding:0;}"
        "li{margin-bottom:3px;}"
        "</style>")
                                 .arg(QString::fromLatin1(kPrintEastAsiaFont),
                                      QString::fromLatin1(kPrintLatinFont),
                                      QString::fromLatin1(kPrintMonoFont));

    const int headClose = html.indexOf(QLatin1String("</head>"), 0, Qt::CaseInsensitive);
    if (headClose >= 0)
        html.insert(headClose, printCss);
    else
        html.prepend(printCss);
    return html;
}

quint32 computeCrc32(const QByteArray &data) {
    static const auto table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int j = 0; j < 8; ++j)
                c = (c >> 1) ^ ((c & 1u) ? 0xedb88320u : 0u);
            t[i] = c;
        }
        return t;
    }();
    quint32 crc = 0xffffffffu;
    for (unsigned char b : data)
        crc = table[(crc ^ b) & 0xffu] ^ (crc >> 8);
    return crc ^ 0xffffffffu;
}

struct ZipEntry {
    QByteArray name;
    QByteArray data;
};

QByteArray buildZipArchive(const QVector<ZipEntry> &entries) {
    QByteArray out;
    struct CentralRecord {
        QByteArray name;
        quint32 crc = 0;
        quint32 size = 0;
        quint32 offset = 0;
    };
    QVector<CentralRecord> records;
    records.reserve(entries.size());

    auto writeU16 = [&](QByteArray &dst, quint16 v) {
        dst.append(static_cast<char>(v & 0xffu));
        dst.append(static_cast<char>((v >> 8) & 0xffu));
    };
    auto writeU32 = [&](QByteArray &dst, quint32 v) {
        dst.append(static_cast<char>(v & 0xffu));
        dst.append(static_cast<char>((v >> 8) & 0xffu));
        dst.append(static_cast<char>((v >> 16) & 0xffu));
        dst.append(static_cast<char>((v >> 24) & 0xffu));
    };

    for (const auto &e : entries) {
        const quint32 offset = static_cast<quint32>(out.size());
        const quint32 crc = computeCrc32(e.data);
        const quint32 size = static_cast<quint32>(e.data.size());

        writeU32(out, 0x04034b50u);
        writeU16(out, 20);
        writeU16(out, 0x0800u); // UTF-8 filename flag
        writeU16(out, 0);       // store method
        writeU16(out, 0);
        writeU16(out, 0);
        writeU32(out, crc);
        writeU32(out, size);
        writeU32(out, size);
        writeU16(out, static_cast<quint16>(e.name.size()));
        writeU16(out, 0);
        out.append(e.name);
        out.append(e.data);

        records.push_back({e.name, crc, size, offset});
    }

    const quint32 cdOffset = static_cast<quint32>(out.size());
    for (const auto &r : records) {
        writeU32(out, 0x02014b50u);
        writeU16(out, 20);
        writeU16(out, 20);
        writeU16(out, 0x0800u);
        writeU16(out, 0);
        writeU16(out, 0);
        writeU16(out, 0);
        writeU32(out, r.crc);
        writeU32(out, r.size);
        writeU32(out, r.size);
        writeU16(out, static_cast<quint16>(r.name.size()));
        writeU16(out, 0);
        writeU16(out, 0);
        writeU16(out, 0);
        writeU16(out, 0);
        writeU32(out, 0);
        writeU32(out, r.offset);
        out.append(r.name);
    }

    const quint32 cdSize = static_cast<quint32>(out.size()) - cdOffset;
    writeU32(out, 0x06054b50u);
    writeU16(out, 0);
    writeU16(out, 0);
    writeU16(out, static_cast<quint16>(records.size()));
    writeU16(out, static_cast<quint16>(records.size()));
    writeU32(out, cdSize);
    writeU32(out, cdOffset);
    writeU16(out, 0);
    return out;
}

void appendParagraphXml(QString &xml,
                        const QTextBlock &block,
                        bool inTableCell = false,
                        const QColor *overrideColor = nullptr,
                        bool forceBold = false) {
    const QTextBlockFormat bf = block.blockFormat();
    const int heading = bf.headingLevel();
    const QTextList *list = block.textList();
    const bool hasShading = !inTableCell && bf.background().style() != Qt::NoBrush &&
                            bf.background().color().isValid() && bf.background().color() != QColor(Qt::white);

    QString pPr;
    if (heading >= 1 && heading <= 6)
        pPr += QStringLiteral("<w:pStyle w:val=\"Heading%1\"/>").arg(heading);
    if (inTableCell) {
        pPr += QStringLiteral("<w:spacing w:before=\"0\" w:after=\"20\" w:line=\"264\" w:lineRule=\"auto\"/>");
    } else if (list) {
        pPr += QStringLiteral("<w:spacing w:before=\"20\" w:after=\"40\" w:line=\"276\" w:lineRule=\"auto\"/>"
                              "<w:ind w:left=\"360\" w:hanging=\"220\"/>");
    } else if (hasShading) {
        pPr += QStringLiteral("<w:spacing w:before=\"60\" w:after=\"90\" w:line=\"276\" w:lineRule=\"auto\"/>"
                              "<w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:space=\"10\" w:color=\"%1\"/></w:pBdr>"
                              "<w:shd w:val=\"clear\" w:fill=\"%2\"/>")
                   .arg(hexUpper(kAccentColor), hexUpper(kSoftTintBg));
    }

    const Qt::Alignment align = bf.alignment();
    if (align.testFlag(Qt::AlignRight))
        pPr += QStringLiteral("<w:jc w:val=\"right\"/>");
    else if (align.testFlag(Qt::AlignHCenter))
        pPr += QStringLiteral("<w:jc w:val=\"center\"/>");

    xml += QStringLiteral("<w:p>");
    if (!pPr.isEmpty())
        xml += QStringLiteral("<w:pPr>%1</w:pPr>").arg(pPr);

    if (list) {
        const QString bullet = list->format().style() == QTextListFormat::ListDecimal
            ? QStringLiteral("%1. ").arg(list->itemNumber(block) + 1)
            : QStringLiteral("• ");
        xml += QStringLiteral("<w:r><w:rPr><w:b/><w:color w:val=\"%1\"/></w:rPr><w:t xml:space=\"preserve\">%2</w:t></w:r>")
                   .arg(hexUpper(kAccentColor), xmlEscapeText(bullet));
    }

    for (QTextBlock::iterator fit = block.begin(); !fit.atEnd(); ++fit) {
        const QTextFragment frag = fit.fragment();
        if (!frag.isValid())
            continue;
        QString text = frag.text();
        text.replace(QChar(QChar::LineSeparator), QLatin1Char('\n'));
        text.replace(QChar(QChar::ObjectReplacementCharacter), QLatin1Char(' '));
        if (text.isEmpty())
            continue;

        const QTextCharFormat cf = frag.charFormat();
        const bool isBold = forceBold || cf.fontWeight() >= QFont::DemiBold;
        const bool isItalic = cf.fontItalic();
        const bool isCode = cf.fontFixedPitch() || cf.font().family().contains(QLatin1String("mono"), Qt::CaseInsensitive) ||
                            cf.font().family().contains(QLatin1String("Menlo"), Qt::CaseInsensitive) ||
                            cf.font().family().contains(QLatin1String("Consolas"), Qt::CaseInsensitive);

        QString rPr;
        if (isCode) {
            rPr += QStringLiteral("<w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:eastAsia=\"%2\"/>")
                       .arg(QString::fromLatin1(kPrintMonoFont), QString::fromLatin1(kPrintEastAsiaFont));
            if (!hasShading)
                rPr += QStringLiteral("<w:shd w:val=\"clear\" w:fill=\"F1F5F9\"/>"); // theme-allow: print document palette
        }
        if (isBold)
            rPr += QStringLiteral("<w:b/>");
        if (isItalic)
            rPr += QStringLiteral("<w:i/>");
        if (overrideColor) {
            rPr += QStringLiteral("<w:color w:val=\"%1\"/>").arg(hexUpper(*overrideColor));
        } else if (cf.foreground().style() != Qt::NoBrush && cf.foreground().color().isValid()) {
            const QColor fg = cf.foreground().color();
            if (fg != QColor(Qt::black))
                rPr += QStringLiteral("<w:color w:val=\"%1\"/>").arg(hexUpper(fg));
        }
        const qreal pt = cf.fontPointSize();
        if (pt > 0.0 && heading == 0) {
            const int halfPt = qBound(14, qRound(pt * 2.0), 44);
            rPr += QStringLiteral("<w:sz w:val=\"%1\"/><w:szCs w:val=\"%1\"/>").arg(halfPt);
        }

        const QStringList lines = text.split(QLatin1Char('\n'));
        xml += QStringLiteral("<w:r>");
        if (!rPr.isEmpty())
            xml += QStringLiteral("<w:rPr>%1</w:rPr>").arg(rPr);
        for (int i = 0; i < lines.size(); ++i) {
            if (i > 0)
                xml += QStringLiteral("<w:br/>");
            xml += QStringLiteral("<w:t xml:space=\"preserve\">%1</w:t>").arg(xmlEscapeText(lines.at(i)));
        }
        xml += QStringLiteral("</w:r>");
    }
    xml += QStringLiteral("</w:p>");
}

bool isKpiTable(const QTextTable *tbl) {
    if (!tbl || tbl->columns() < 2)
        return false;
    if (tbl->format().headerRowCount() > 0)
        return false;
    const QTextTableCell first = tbl->cellAt(0, 0);
    const QBrush bg = first.format().background();
    if (bg.style() != Qt::NoBrush && bg.color().isValid() && bg.color() == kTableHeaderBg)
        return false;
    // Migration / Assessment KPI grid cards wrap multi-line key+value blocks without a header row.
    return tbl->rows() <= 3 && tbl->columns() == 4;
}

bool isProgressBarTable(const QTextTable *tbl) {
    if (!tbl || tbl->rows() != 1 || tbl->columns() > 2)
        return false;
    for (int c = 0; c < tbl->columns(); ++c) {
        const QTextTableCell cell = tbl->cellAt(0, c);
        if (!cell.begin().currentBlock().text().trimmed().isEmpty())
            return false;
    }
    return true;
}

QVector<int> computeTableColWidths(const QTextTable *tbl, int totalWidthDxa) {
    const int cols = qMax(1, tbl->columns());
    QVector<int> weights(cols, 12);
    for (int c = 0; c < cols; ++c) {
        int maxLen = 4;
        const int sampleRows = qMin(tbl->rows(), 24);
        for (int r = 0; r < sampleRows; ++r) {
            const QTextTableCell cell = tbl->cellAt(r, c);
            if (cell.row() != r || cell.column() != c)
                continue;
            int cellLen = 0;
            for (QTextFrame::iterator it = cell.begin(); !it.atEnd(); ++it) {
                const QTextBlock b = it.currentBlock();
                if (b.isValid())
                    cellLen = qMax(cellLen, b.text().trimmed().size());
            }
            maxLen = qMax(maxLen, qMin(cellLen, r == 0 ? 22 : 38));
        }
        weights[c] = qBound(8, maxLen, 36);
    }
    int sum = 0;
    for (int w : weights)
        sum += w;
    QVector<int> widths(cols);
    int assigned = 0;
    for (int c = 0; c < cols; ++c) {
        widths[c] = (c == cols - 1) ? qMax(400, totalWidthDxa - assigned)
                                    : qMax(400, totalWidthDxa * weights[c] / qMax(1, sum));
        assigned += widths[c];
    }
    return widths;
}

void appendFrameContentXml(QString &xml,
                           const QTextFrame *frame,
                           int containerWidthDxa = kDocxContentWidthDxa,
                           bool skipFirstH1 = false) {
    if (!frame)
        return;
    bool skippedFirstH1 = false;
    for (QTextFrame::iterator it = frame->begin(); !it.atEnd(); ++it) {
        if (const auto *tbl = qobject_cast<QTextTable *>(it.currentFrame())) {
            if (isProgressBarTable(tbl)) {
                const int barCols = qMax(1, tbl->columns());
                xml += QStringLiteral(
                    "<w:tbl><w:tblPr><w:tblW w:w=\"%1\" w:type=\"dxa\"/><w:tblLayout w:type=\"fixed\"/>"
                    "<w:tblBorders><w:top w:val=\"none\"/><w:left w:val=\"none\"/><w:bottom w:val=\"none\"/>"
                    "<w:right w:val=\"none\"/><w:insideH w:val=\"none\"/><w:insideV w:val=\"none\"/></w:tblBorders>"
                    "<w:tblCellMar><w:top w:w=\"0\" w:type=\"dxa\"/><w:left w:w=\"0\" w:type=\"dxa\"/>"
                    "<w:bottom w:w=\"0\" w:type=\"dxa\"/><w:right w:w=\"0\" w:type=\"dxa\"/></w:tblCellMar>"
                    "</w:tblPr><w:tblGrid>")
                           .arg(containerWidthDxa);
                QVector<int> barWidths(barCols, containerWidthDxa / barCols);
                const auto constraints = tbl->format().columnWidthConstraints();
                for (int c = 0; c < barCols; ++c) {
                    const QTextLength len = c < constraints.size() ? constraints.at(c) : QTextLength{};
                    if (len.type() == QTextLength::PercentageLength && len.rawValue() > 0.0)
                        barWidths[c] = qMax(120, qRound(containerWidthDxa * len.rawValue() / 100.0));
                    xml += QStringLiteral("<w:gridCol w:w=\"%1\"/>").arg(barWidths[c]);
                }
                xml += QStringLiteral("</w:tblGrid><w:tr><w:trPr><w:trHeight w:val=\"140\" w:hRule=\"exact\"/></w:trPr>");
                for (int c = 0; c < barCols; ++c) {
                    const QTextTableCell cell = tbl->cellAt(0, c);
                    const QColor bg = cell.format().background().color();
                    const QString fill = bg.isValid() ? hexUpper(bg) : QStringLiteral("E5E7EB"); // theme-allow: print document palette
                    xml += QStringLiteral("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/><w:shd w:val=\"clear\" w:fill=\"%2\"/></w:tcPr>"
                                          "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"120\" w:lineRule=\"exact\"/></w:pPr></w:p></w:tc>")
                               .arg(barWidths[c]).arg(fill);
                }
                xml += QStringLiteral("</w:tr></w:tbl>");
                continue;
            }

            const bool kpi = isKpiTable(tbl);
            const QVector<int> colWidths = kpi
                ? QVector<int>(qMax(1, tbl->columns()), containerWidthDxa / qMax(1, tbl->columns()))
                : computeTableColWidths(tbl, containerWidthDxa);
            const QString outerBorder = hexUpper(kpi ? kBorderStrong : kTableHeaderBg);
            const QString innerBorder = hexUpper(kBorderLight);

            xml += QStringLiteral(
                "<w:tbl><w:tblPr>"
                "<w:tblW w:w=\"%1\" w:type=\"dxa\"/><w:jc w:val=\"center\"/><w:tblLayout w:type=\"fixed\"/>"
                "<w:tblBorders>"
                "<w:top w:val=\"single\" w:sz=\"%2\" w:space=\"0\" w:color=\"%3\"/>"
                "<w:left w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"%4\"/>"
                "<w:bottom w:val=\"single\" w:sz=\"%2\" w:space=\"0\" w:color=\"%3\"/>"
                "<w:right w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"%4\"/>"
                "<w:insideH w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"%5\"/>"
                "<w:insideV w:val=\"single\" w:sz=\"%6\" w:space=\"0\" w:color=\"%5\"/>"
                "</w:tblBorders>"
                "<w:tblCellMar><w:top w:w=\"%7\" w:type=\"dxa\"/><w:left w:w=\"130\" w:type=\"dxa\"/>"
                "<w:bottom w:w=\"%7\" w:type=\"dxa\"/><w:right w:w=\"130\" w:type=\"dxa\"/></w:tblCellMar>"
                "</w:tblPr><w:tblGrid>")
                       .arg(containerWidthDxa)
                       .arg(kpi ? 6 : 10)
                       .arg(outerBorder, hexUpper(kBorderStrong), innerBorder)
                       .arg(kpi ? 4 : 2)
                       .arg(kpi ? 110 : 90);
            for (int w : colWidths)
                xml += QStringLiteral("<w:gridCol w:w=\"%1\"/>").arg(w);
            xml += QStringLiteral("</w:tblGrid>");

            for (int r = 0; r < tbl->rows(); ++r) {
                const bool isHeader = !kpi && r == 0;
                xml += isHeader
                    ? QStringLiteral("<w:tr><w:trPr><w:cantSplit/><w:tblHeader/></w:trPr>")
                    : QStringLiteral("<w:tr><w:trPr><w:cantSplit/></w:trPr>");
                for (int c = 0; c < tbl->columns(); ++c) {
                    const QTextTableCell cell = tbl->cellAt(r, c);
                    if (cell.row() != r || cell.column() != c)
                        continue;
                    int spanWidth = 0;
                    for (int sc = 0; sc < cell.columnSpan() && (c + sc) < colWidths.size(); ++sc)
                        spanWidth += colWidths[c + sc];
                    QString fill = QStringLiteral("FFFFFF"); // theme-allow: print document palette
                    if (kpi)
                        fill = hexUpper(kStripeBg);
                    else if (isHeader)
                        fill = hexUpper(kTableHeaderBg);
                    else if (r % 2 == 0)
                        fill = hexUpper(kStripeBg);

                    QString tcPr = QStringLiteral("<w:tcW w:w=\"%1\" w:type=\"dxa\"/>").arg(qMax(300, spanWidth));
                    if (cell.columnSpan() > 1)
                        tcPr += QStringLiteral("<w:gridSpan w:val=\"%1\"/>").arg(cell.columnSpan());
                    tcPr += QStringLiteral("<w:shd w:val=\"clear\" w:fill=\"%1\"/><w:vAlign w:val=\"%2\"/>")
                                .arg(fill, isHeader ? QStringLiteral("center") : QStringLiteral("top"));

                    xml += QStringLiteral("<w:tc><w:tcPr>%1</w:tcPr>").arg(tcPr);
                    bool wrotePara = false;
                    const int cellInnerWidth = qMax(400, spanWidth - 260);
                    for (QTextFrame::iterator cit = cell.begin(); !cit.atEnd(); ++cit) {
                        if (const auto *nestedTbl = qobject_cast<QTextTable *>(cit.currentFrame())) {
                            if (isProgressBarTable(nestedTbl)) {
                                QTextFrame::iterator dummy = cit;
                                // Render nested mini progress bar directly inside the table cell.
                                const int barCols = qMax(1, nestedTbl->columns());
                                xml += QStringLiteral(
                                    "<w:tbl><w:tblPr><w:tblW w:w=\"%1\" w:type=\"dxa\"/><w:tblLayout w:type=\"fixed\"/>"
                                    "<w:tblBorders><w:top w:val=\"none\"/><w:left w:val=\"none\"/><w:bottom w:val=\"none\"/>"
                                    "<w:right w:val=\"none\"/><w:insideH w:val=\"none\"/><w:insideV w:val=\"none\"/></w:tblBorders>"
                                    "<w:tblCellMar><w:top w:w=\"0\" w:type=\"dxa\"/><w:left w:w=\"0\" w:type=\"dxa\"/>"
                                    "<w:bottom w:w=\"0\" w:type=\"dxa\"/><w:right w:w=\"0\" w:type=\"dxa\"/></w:tblCellMar>"
                                    "</w:tblPr><w:tblGrid>")
                                           .arg(cellInnerWidth);
                                QVector<int> barWidths(barCols, cellInnerWidth / barCols);
                                const auto nestedConstraints = nestedTbl->format().columnWidthConstraints();
                                for (int bc = 0; bc < barCols; ++bc) {
                                    const QTextLength len = bc < nestedConstraints.size() ? nestedConstraints.at(bc) : QTextLength{};
                                    if (len.type() == QTextLength::PercentageLength && len.rawValue() > 0.0)
                                        barWidths[bc] = qMax(80, qRound(cellInnerWidth * len.rawValue() / 100.0));
                                    xml += QStringLiteral("<w:gridCol w:w=\"%1\"/>").arg(barWidths[bc]);
                                }
                                xml += QStringLiteral("</w:tblGrid><w:tr><w:trPr><w:trHeight w:val=\"140\" w:hRule=\"exact\"/></w:trPr>");
                                for (int bc = 0; bc < barCols; ++bc) {
                                    const QColor barBg = nestedTbl->cellAt(0, bc).format().background().color();
                                    const QString barFill = barBg.isValid() ? hexUpper(barBg) : QStringLiteral("E5E7EB"); // theme-allow: print document palette
                                    xml += QStringLiteral("<w:tc><w:tcPr><w:tcW w:w=\"%1\" w:type=\"dxa\"/><w:shd w:val=\"clear\" w:fill=\"%2\"/></w:tcPr>"
                                                          "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"120\" w:lineRule=\"exact\"/></w:pPr></w:p></w:tc>")
                                               .arg(barWidths[bc]).arg(barFill);
                                }
                                xml += QStringLiteral("</w:tr></w:tbl>");
                                Q_UNUSED(dummy);
                                continue;
                            }
                        }
                        const QTextBlock b = cit.currentBlock();
                        if (b.isValid()) {
                            appendParagraphXml(xml, b, true, isHeader ? &kTableHeaderFg : nullptr, isHeader);
                            wrotePara = true;
                        }
                    }
                    if (!wrotePara)
                        xml += QStringLiteral("<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\"/></w:pPr></w:p>");
                    xml += QStringLiteral("</w:tc>");
                }
                xml += QStringLiteral("</w:tr>");
            }
            xml += QStringLiteral("</w:tbl><w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"100\" w:line=\"120\" w:lineRule=\"exact\"/></w:pPr></w:p>");
            continue;
        }
        if (const QTextFrame *sub = it.currentFrame()) {
            appendFrameContentXml(xml, sub, containerWidthDxa, false);
            continue;
        }
        const QTextBlock block = it.currentBlock();
        if (block.isValid()) {
            if (skipFirstH1 && !skippedFirstH1 && block.blockFormat().headingLevel() == 1 && !block.text().trimmed().isEmpty()) {
                skippedFirstH1 = true;
                continue;
            }
            appendParagraphXml(xml, block, false, nullptr, false);
        }
    }
}

} // namespace

bool exportHtmlReportToPdf(const QString &html,
                           const QString &filePath,
                           const QString &title,
                           QString *errorOut) {
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("PDF output file path is empty.");
        return false;
    }

    QSaveFile file(cleanPath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }

    const QString cleanTitle = title.trimmed().isEmpty() ? QStringLiteral("Quesail Report") : title.trimmed();
    const QString printHtml = prepareReportHtmlForPrint(html);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));

    bool rendered = false;
    {
        QPdfWriter writer(&file);
        writer.setResolution(150);
        writer.setTitle(cleanTitle);
        writer.setCreator(QStringLiteral("Quesail"));
        writer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4),
                                         QPageLayout::Portrait,
                                         QMarginsF(14.0, 14.0, 14.0, 14.0),
                                         QPageLayout::Millimeter));

        const QRectF pageRect(0.0, 0.0, static_cast<qreal>(writer.width()), static_cast<qreal>(writer.height()));
        if (pageRect.width() <= 0.0 || pageRect.height() <= 0.0) {
            if (errorOut)
                *errorOut = QStringLiteral("Invalid A4 PDF page dimensions.");
        } else {
            const qreal headerH = 44.0;
            const qreal footerH = 38.0;
            const qreal contentH = pageRect.height() - headerH - footerH;

            QTextDocument doc;
            doc.documentLayout()->setPaintDevice(&writer);
            doc.setDocumentMargin(0.0);
            QFont defaultFont;
            if (QGuiApplication::instance() != nullptr)
                defaultFont = QGuiApplication::font();
            defaultFont.setFamily(QString::fromLatin1(kPrintEastAsiaFont));
            defaultFont.setPointSizeF(9.5);
            doc.setDefaultFont(defaultFont);
            doc.setPageSize(QSizeF(pageRect.width(), contentH));
            doc.setHtml(printHtml);

            QFont chromeFont = defaultFont;
            chromeFont.setPointSizeF(8.0);
            chromeFont.setBold(false);

            QPainter painter;
            if (!painter.begin(&writer)) {
                if (errorOut)
                    *errorOut = QStringLiteral("Failed to initialize PDF painter.");
            } else {
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setRenderHint(QPainter::TextAntialiasing, true);
                bool ok = true;
                const int pages = qMax(1, doc.pageCount());
                for (int page = 0; page < pages; ++page) {
                    if (page > 0 && !writer.newPage()) {
                        if (errorOut)
                            *errorOut = QStringLiteral("Failed to create subsequent PDF page.");
                        ok = false;
                        break;
                    }

                    // Running Header
                    painter.save();
                    painter.setFont(chromeFont);
                    painter.setPen(Qt::NoPen);
                    painter.setBrush(kAccentColor);
                    painter.drawRoundedRect(QRectF(0.0, 6.0, 6.0, 14.0), 2.0, 2.0);
                    painter.setPen(kBodyTextColor);
                    painter.drawText(QRectF(14.0, 2.0, pageRect.width() - 120.0, 22.0), Qt::AlignLeft | Qt::AlignVCenter,
                                     QFontMetricsF(chromeFont, &writer).elidedText(cleanTitle, Qt::ElideRight, pageRect.width() - 120.0));
                    painter.setPen(kSecondaryColor);
                    painter.drawText(QRectF(0.0, 2.0, pageRect.width(), 22.0), Qt::AlignRight | Qt::AlignVCenter,
                                     QStringLiteral("Quesail"));
                    painter.setPen(QPen(kBorderStrong, 0.9));
                    painter.drawLine(QPointF(0.0, headerH - 12.0), QPointF(pageRect.width(), headerH - 12.0));
                    painter.restore();

                    // Document Body Slice
                    const QRectF contentWindow(0.0,
                                               static_cast<qreal>(page) * contentH,
                                               pageRect.width(),
                                               contentH);
                    painter.save();
                    painter.setClipRect(QRectF(0.0, headerH, pageRect.width(), contentH));
                    painter.translate(0.0, headerH - contentWindow.top());
                    doc.drawContents(&painter, contentWindow);
                    painter.restore();

                    // Running Footer
                    const qreal footerTop = headerH + contentH;
                    painter.save();
                    painter.setFont(chromeFont);
                    painter.setPen(QPen(kBorderStrong, 0.9));
                    painter.drawLine(QPointF(0.0, footerTop + 8.0), QPointF(pageRect.width(), footerTop + 8.0));
                    painter.setPen(kSecondaryColor);
                    painter.drawText(QRectF(0.0, footerTop + 13.0, pageRect.width() * 0.6, footerH - 14.0),
                                     Qt::AlignLeft | Qt::AlignVCenter, stamp);
                    painter.drawText(QRectF(0.0, footerTop + 13.0, pageRect.width(), footerH - 14.0),
                                     Qt::AlignRight | Qt::AlignVCenter,
                                     QStringLiteral("%1 / %2").arg(page + 1).arg(pages));
                    painter.restore();
                }
                if (!painter.end()) {
                    if (ok && errorOut)
                        *errorOut = QStringLiteral("Failed to finalize PDF rendering.");
                    ok = false;
                }
                rendered = ok;
            }
        }
    }

    if (!rendered) {
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    return true;
}

bool exportHtmlReportToDocx(const QString &html,
                            const QString &filePath,
                            const QString &title,
                            QString *errorOut) {
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Word output file path is empty.");
        return false;
    }

    const QString printHtml = prepareReportHtmlForPrint(html);
    QTextDocument doc;
    QFont defaultFont;
    if (QGuiApplication::instance() != nullptr)
        defaultFont = QGuiApplication::font();
    defaultFont.setFamily(QString::fromLatin1(kPrintEastAsiaFont));
    defaultFont.setPointSizeF(9.5);
    doc.setDefaultFont(defaultFont);
    doc.setDocumentMargin(0.0);
    doc.setPageSize(QSizeF(688.0, 1016.0));
    doc.setHtml(printHtml);

    const QString docTitle = title.trimmed().isEmpty() ? QStringLiteral("Quesail Report") : title.trimmed();
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));

    QString bodyXml;
    bodyXml.reserve(printHtml.size() * 2);
    if (!docTitle.isEmpty()) {
        bodyXml += QStringLiteral("<w:p><w:pPr><w:pStyle w:val=\"Title\"/></w:pPr><w:r><w:t>%1</w:t></w:r></w:p>")
                       .arg(xmlEscapeText(docTitle));
    }
    appendFrameContentXml(bodyXml, doc.rootFrame(), kDocxContentWidthDxa, !docTitle.isEmpty());

    const QString sectPr = QStringLiteral(
        "<w:sectPr>"
        "<w:footerReference w:type=\"default\" r:id=\"rIdFooter\"/>"
        "<w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
        "<w:pgMar w:top=\"1134\" w:right=\"1134\" w:bottom=\"1134\" w:left=\"1134\" w:header=\"480\" w:footer=\"480\"/>"
        "</w:sectPr>");

    const QString documentXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<w:body>%1%2</w:body></w:document>")
                                    .arg(bodyXml, sectPr);

    const QString stylesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:docDefaults><w:rPrDefault><w:rPr>"
        "<w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:eastAsia=\"%2\" w:hint=\"eastAsia\"/>"
        "<w:color w:val=\"%3\"/><w:sz w:val=\"20\"/><w:lang w:val=\"en-US\" w:eastAsia=\"zh-CN\"/>"
        "</w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after=\"100\" w:line=\"288\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Title\"><w:name w:val=\"Title\"/>"
        "<w:pPr><w:keepNext/><w:spacing w:before=\"100\" w:after=\"160\"/><w:pBdr><w:bottom w:val=\"single\" w:sz=\"12\" w:space=\"8\" w:color=\"%4\"/></w:pBdr></w:pPr>"
        "<w:rPr><w:b/><w:color w:val=\"%4\"/><w:sz w:val=\"44\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/>"
        "<w:pPr><w:keepNext/><w:spacing w:before=\"260\" w:after=\"120\"/><w:pBdr><w:bottom w:val=\"single\" w:sz=\"6\" w:space=\"4\" w:color=\"%5\"/></w:pBdr><w:outlineLvl w:val=\"0\"/></w:pPr>"
        "<w:rPr><w:b/><w:color w:val=\"%4\"/><w:sz w:val=\"30\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/>"
        "<w:pPr><w:keepNext/><w:spacing w:before=\"240\" w:after=\"110\"/><w:pBdr><w:left w:val=\"single\" w:sz=\"20\" w:space=\"8\" w:color=\"%4\"/></w:pBdr><w:shd w:val=\"clear\" w:fill=\"%6\"/><w:outlineLvl w:val=\"1\"/></w:pPr>"
        "<w:rPr><w:b/><w:color w:val=\"%4\"/><w:sz w:val=\"24\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/>"
        "<w:pPr><w:keepNext/><w:spacing w:before=\"160\" w:after=\"60\"/><w:outlineLvl w:val=\"2\"/></w:pPr>"
        "<w:rPr><w:b/><w:color w:val=\"%7\"/><w:sz w:val=\"21\"/></w:rPr></w:style>"
        "</w:styles>")
                                  .arg(QString::fromLatin1(kPrintLatinFont),
                                       QString::fromLatin1(kPrintEastAsiaFont),
                                       hexUpper(kBodyTextColor),
                                       hexUpper(kAccentColor),
                                       hexUpper(kBorderStrong),
                                       hexUpper(kSoftTintBg),
                                       hexUpper(kTitleDarkColor));

    const QString footerXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:ftr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:p><w:pPr>"
        "<w:pBdr><w:top w:val=\"single\" w:sz=\"4\" w:space=\"4\" w:color=\"%1\"/></w:pBdr>"
        "<w:tabs><w:tab w:val=\"right\" w:pos=\"%2\"/></w:tabs></w:pPr>"
        "<w:r><w:rPr><w:color w:val=\"%3\"/><w:sz w:val=\"17\"/></w:rPr><w:t xml:space=\"preserve\">%4  ·  %5</w:t></w:r>"
        "<w:r><w:tab/></w:r>"
        "<w:fldSimple w:instr=\"PAGE\"><w:r><w:rPr><w:color w:val=\"%3\"/><w:sz w:val=\"17\"/></w:rPr><w:t>1</w:t></w:r></w:fldSimple>"
        "<w:r><w:rPr><w:color w:val=\"%3\"/><w:sz w:val=\"17\"/></w:rPr><w:t xml:space=\"preserve\"> / </w:t></w:r>"
        "<w:fldSimple w:instr=\"NUMPAGES\"><w:r><w:rPr><w:color w:val=\"%3\"/><w:sz w:val=\"17\"/></w:rPr><w:t>1</w:t></w:r></w:fldSimple>"
        "</w:p></w:ftr>")
                                  .arg(hexUpper(kBorderStrong))
                                  .arg(kDocxContentWidthDxa)
                                  .arg(hexUpper(kSecondaryColor), xmlEscapeText(docTitle), xmlEscapeText(stamp));

    const QString settingsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:updateFields w:val=\"true\"/></w:settings>");

    const QString rootRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "</Relationships>");

    const QString docRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rIdStyles\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
        "<Relationship Id=\"rIdFooter\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer\" Target=\"footer.xml\"/>"
        "<Relationship Id=\"rIdSettings\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings\" Target=\"settings.xml\"/>"
        "</Relationships>");

    const QString contentTypesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "<Override PartName=\"/word/footer.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml\"/>"
        "<Override PartName=\"/word/settings.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml\"/>"
        "</Types>");

    QVector<ZipEntry> entries;
    entries.push_back({"[Content_Types].xml", contentTypesXml.toUtf8()});
    entries.push_back({"_rels/.rels", rootRelsXml.toUtf8()});
    entries.push_back({"word/_rels/document.xml.rels", docRelsXml.toUtf8()});
    entries.push_back({"word/styles.xml", stylesXml.toUtf8()});
    entries.push_back({"word/footer.xml", footerXml.toUtf8()});
    entries.push_back({"word/settings.xml", settingsXml.toUtf8()});
    entries.push_back({"word/document.xml", documentXml.toUtf8()});

    const QByteArray zipBytes = buildZipArchive(entries);
    QSaveFile file(cleanPath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    if (file.write(zipBytes) != zipBytes.size() || !file.commit()) {
        if (errorOut)
            *errorOut = file.errorString();
        file.cancelWriting();
        return false;
    }
    return true;
}

} // namespace quesail::ui
