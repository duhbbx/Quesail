#include "host_guard.hpp"
#include "license_core.hpp"
#include "quesail/pro_abi/quesail_pro_abi.h"

#include <QAbstractTextDocumentLayout>
#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QDataStream>
#include <QFont>
#include <QGuiApplication>
#include <QMarginsF>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QRectF>
#include <QSaveFile>
#include <QString>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

using namespace quesail::pro_internal;

QString effectiveWatermarkText(const char *watermarkUtf8) {
    const QString custom = watermarkUtf8 ? QString::fromUtf8(watermarkUtf8).trimmed() : QString{};
    return custom.isEmpty() ? QStringLiteral("Quesail Community · 超出免费页数限制 · 商业版去水印") : custom;
}

void drawDiagonalPdfWatermark(QPainter &painter, const QRectF &pageWindow, const QString &text) {
    painter.save();
    painter.setClipRect(pageWindow);
    QFont wmFont = painter.font();
    wmFont.setPointSizeF(22.0);
    wmFont.setBold(true);
    painter.setFont(wmFont);
    painter.setPen(QColor(150, 158, 172, 72));

    const qreal cx = pageWindow.center().x();
    const qreal cy = pageWindow.center().y();
    painter.translate(cx, cy);
    painter.rotate(-34.0);
    const QRectF box(-pageWindow.width() * 0.65, -240.0, pageWindow.width() * 1.3, 480.0);
    for (int row = -1; row <= 1; ++row) {
        const QRectF band(box.left(), row * 180.0 - 40.0, box.width(), 80.0);
        painter.drawText(band, Qt::AlignCenter, text);
    }
    painter.restore();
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

void appendParagraphXml(QString &xml, const QTextBlock &block) {
    const QString text = block.text();
    const int heading = block.blockFormat().headingLevel();
    xml += QStringLiteral("<w:p>");
    if (heading >= 1 && heading <= 6) {
        xml += QStringLiteral("<w:pPr><w:pStyle w:val=\"Heading%1\"/></w:pPr>").arg(heading);
    }
    if (!text.isEmpty()) {
        xml += QStringLiteral("<w:r><w:t xml:space=\"preserve\">%1</w:t></w:r>").arg(xmlEscapeText(text));
    }
    xml += QStringLiteral("</w:p>");
}

void appendFrameContentXml(QString &xml, const QTextFrame *frame) {
    if (!frame)
        return;
    for (QTextFrame::iterator it = frame->begin(); !it.atEnd(); ++it) {
        if (const auto *tbl = qobject_cast<QTextTable *>(it.currentFrame())) {
            xml += QStringLiteral(
                "<w:tbl><w:tblPr>"
                "<w:tblW w:w=\"9000\" w:type=\"dxa\"/>"
                "<w:tblBorders>"
                "<w:top w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
                "<w:left w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
                "<w:bottom w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
                "<w:right w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"CBD5E1\"/>"
                "<w:insideH w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"E2E8F0\"/>"
                "<w:insideV w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"E2E8F0\"/>"
                "</w:tblBorders></w:tblPr>");
            for (int r = 0; r < tbl->rows(); ++r) {
                xml += QStringLiteral("<w:tr>");
                for (int c = 0; c < tbl->columns(); ++c) {
                    const QTextTableCell cell = tbl->cellAt(r, c);
                    if (cell.row() != r || cell.column() != c)
                        continue;
                    xml += QStringLiteral("<w:tc><w:tcPr/>");
                    bool wrotePara = false;
                    for (QTextFrame::iterator cit = cell.begin(); !cit.atEnd(); ++cit) {
                        const QTextBlock b = cit.currentBlock();
                        if (b.isValid()) {
                            appendParagraphXml(xml, b);
                            wrotePara = true;
                        }
                    }
                    if (!wrotePara)
                        xml += QStringLiteral("<w:p/>");
                    xml += QStringLiteral("</w:tc>");
                }
                xml += QStringLiteral("</w:tr>");
            }
            xml += QStringLiteral("</w:tbl>");
            continue;
        }
        if (const QTextFrame *sub = it.currentFrame()) {
            appendFrameContentXml(xml, sub);
            continue;
        }
        const QTextBlock block = it.currentBlock();
        if (block.isValid())
            appendParagraphXml(xml, block);
    }
}

int estimateDocPageCountA4(QTextDocument &doc, const QString &html) {
    QFont defaultFont;
    if (QGuiApplication::instance() != nullptr)
        defaultFont = QGuiApplication::font();
    if (defaultFont.pointSizeF() <= 0.0)
        defaultFont.setPointSizeF(10.0);
    doc.setDefaultFont(defaultFont);
    doc.setDocumentMargin(0.0);
    // Logical A4 printable area at 96 DPI (~182mm x 269mm)
    doc.setPageSize(QSizeF(688.0, 1016.0));
    doc.setHtml(html);
    return qMax(1, doc.pageCount());
}

int effectiveMaxPages(QuesailProSession *session, const char *storageDir, int32_t requestedFreeCap, bool &unlimitedOut) {
    const LicenseEvaluation eval = evaluateStoredLicense(session, storageDir ? storageDir : "");
    unlimitedOut = eval.hasFeature("doc_export_unlimited");
    return requestedFreeCap > 0 ? requestedFreeCap : 100;
}

void docFreeString(char *s) {
    freeCString(s);
}

QuesailProStatus docExportPdf(QuesailProSession *session,
                              const char *storageDir,
                              const char *htmlUtf8,
                              const char *titleUtf8,
                              const char *outPathUtf8,
                              int32_t maxFreePages,
                              const char *watermarkTextUtf8,
                              int32_t *outPageCount,
                              int32_t *outWatermarked,
                              char **outErr) {
    if (outPageCount) *outPageCount = 0;
    if (outWatermarked) *outWatermarked = 0;
    if (outErr) *outErr = nullptr;

    if (const auto st = validateSession(session); st != QS_PRO_OK) {
        setOutString(outErr, "无效的文档导出会话或未经过宿主签名认证。");
        return st;
    }
    const QString outPath = outPathUtf8 ? QString::fromUtf8(outPathUtf8).trimmed() : QString{};
    if (!htmlUtf8 || outPath.isEmpty()) {
        setOutString(outErr, "PDF 导出参数无效。");
        return QS_PRO_ERR_INVALID_ARG;
    }

    QSaveFile file(outPath);
    if (!file.open(QIODevice::WriteOnly)) {
        setOutString(outErr, file.errorString().toStdString());
        return QS_PRO_ERR_INTERNAL;
    }

    bool unlimited = false;
    const int freeCap = effectiveMaxPages(session, storageDir, maxFreePages, unlimited);
    int totalPages = 0;
    bool applyWatermark = false;
    bool rendered = false;

    {
        QPdfWriter writer(&file);
        writer.setResolution(96);
        writer.setTitle(titleUtf8 ? QString::fromUtf8(titleUtf8) : QStringLiteral("Quesail Report"));
        writer.setCreator(QStringLiteral("Quesail"));
        writer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4),
                                         QPageLayout::Portrait,
                                         QMarginsF(14.0, 14.0, 14.0, 14.0),
                                         QPageLayout::Millimeter));

        const QRectF pageRect(0.0, 0.0, static_cast<qreal>(writer.width()), static_cast<qreal>(writer.height()));
        if (pageRect.width() <= 0.0 || pageRect.height() <= 0.0) {
            setOutString(outErr, "无效的 A4 PDF 页面尺寸。");
        } else {
            QTextDocument doc;
            doc.documentLayout()->setPaintDevice(&writer);
            doc.setDocumentMargin(0.0);
            QFont defaultFont;
            if (QGuiApplication::instance() != nullptr)
                defaultFont = QGuiApplication::font();
            if (defaultFont.pointSizeF() <= 0.0)
                defaultFont.setPointSizeF(10.0);
            doc.setDefaultFont(defaultFont);
            doc.setPageSize(pageRect.size());
            doc.setHtml(QString::fromUtf8(htmlUtf8));

            totalPages = qMax(1, doc.pageCount());
            applyWatermark = (!unlimited && totalPages > freeCap);
            const QString wmText = effectiveWatermarkText(watermarkTextUtf8);

            QPainter painter;
            if (!painter.begin(&writer)) {
                setOutString(outErr, "无法初始化 PDF 绘制引擎。");
            } else {
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setRenderHint(QPainter::TextAntialiasing, true);
                bool ok = true;
                for (int p = 0; p < totalPages; ++p) {
                    if (p > 0 && !writer.newPage()) {
                        setOutString(outErr, "无法创建后续 PDF 页面。");
                        ok = false;
                        break;
                    }
                    const QRectF pageWindow(0.0,
                                            static_cast<qreal>(p) * pageRect.height(),
                                            pageRect.width(),
                                            pageRect.height());
                    painter.save();
                    painter.translate(0.0, -pageWindow.top());
                    painter.setClipRect(pageWindow);
                    doc.drawContents(&painter, pageWindow);
                    if (applyWatermark)
                        drawDiagonalPdfWatermark(painter, pageWindow, wmText);
                    painter.restore();
                }
                if (!painter.end()) {
                    if (ok)
                        setOutString(outErr, "无法完成 PDF 渲染写入。");
                    ok = false;
                }
                rendered = ok;
            }
        }
    }

    if (!rendered) {
        file.cancelWriting();
        return QS_PRO_ERR_INTERNAL;
    }
    if (!file.commit()) {
        setOutString(outErr, file.errorString().toStdString());
        return QS_PRO_ERR_INTERNAL;
    }

    if (outPageCount) *outPageCount = totalPages;
    if (outWatermarked) *outWatermarked = applyWatermark ? 1 : 0;
    return QS_PRO_OK;
}

QuesailProStatus docExportDocx(QuesailProSession *session,
                               const char *storageDir,
                               const char *htmlUtf8,
                               const char *titleUtf8,
                               const char *outPathUtf8,
                               int32_t maxFreePages,
                               const char *watermarkTextUtf8,
                               int32_t *outPageCount,
                               int32_t *outWatermarked,
                               char **outErr) {
    if (outPageCount) *outPageCount = 0;
    if (outWatermarked) *outWatermarked = 0;
    if (outErr) *outErr = nullptr;

    if (const auto st = validateSession(session); st != QS_PRO_OK) {
        setOutString(outErr, "无效的 Word 导出会话或未经过宿主签名认证。");
        return st;
    }
    const QString outPath = outPathUtf8 ? QString::fromUtf8(outPathUtf8).trimmed() : QString{};
    if (!htmlUtf8 || outPath.isEmpty()) {
        setOutString(outErr, "Word 导出参数无效。");
        return QS_PRO_ERR_INVALID_ARG;
    }

    const QString html = QString::fromUtf8(htmlUtf8);
    QTextDocument doc;
    const int pageCount = estimateDocPageCountA4(doc, html);

    bool unlimited = false;
    const int freeCap = effectiveMaxPages(session, storageDir, maxFreePages, unlimited);
    const bool applyWatermark = (!unlimited && pageCount > freeCap);
    const QString wmText = effectiveWatermarkText(watermarkTextUtf8);
    const QString docTitle = (titleUtf8 && titleUtf8[0]) ? QString::fromUtf8(titleUtf8) : QStringLiteral("Quesail Report");

    QString bodyXml;
    bodyXml.reserve(html.size() * 2);
    if (!docTitle.trimmed().isEmpty()) {
        bodyXml += QStringLiteral("<w:p><w:pPr><w:pStyle w:val=\"Title\"/></w:pPr><w:r><w:t>%1</w:t></w:r></w:p>")
                       .arg(xmlEscapeText(docTitle));
    }
    appendFrameContentXml(bodyXml, doc.rootFrame());

    QString sectPr = QStringLiteral(
        "<w:sectPr>"
        "<w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
        "<w:pgMar w:top=\"1134\" w:right=\"1134\" w:bottom=\"1134\" w:left=\"1134\" w:header=\"720\" w:footer=\"720\"/>");
    if (applyWatermark) {
        sectPr += QStringLiteral("<w:headerReference w:type=\"default\" r:id=\"rIdWatermark\"/>");
    }
    sectPr += QStringLiteral("</w:sectPr>");

    const QString documentXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<w:body>%1%2</w:body></w:document>")
                                    .arg(bodyXml, sectPr);

    const QString stylesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Title\"><w:name w:val=\"Title\"/><w:rPr><w:b/><w:sz w:val=\"36\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:rPr><w:b/><w:sz w:val=\"30\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/><w:rPr><w:b/><w:sz w:val=\"26\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/><w:rPr><w:b/><w:sz w:val=\"22\"/></w:rPr></w:style>"
        "</w:styles>");

    const QString rootRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "</Relationships>");

    QString docRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rIdStyles\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>");
    if (applyWatermark) {
        docRelsXml += QStringLiteral(
            "<Relationship Id=\"rIdWatermark\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" Target=\"header1.xml\"/>");
    }
    docRelsXml += QStringLiteral("</Relationships>");

    QString contentTypesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>");
    if (applyWatermark) {
        contentTypesXml += QStringLiteral(
            "<Override PartName=\"/word/header1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>");
    }
    contentTypesXml += QStringLiteral("</Types>");

    QVector<ZipEntry> entries;
    entries.push_back({"[Content_Types].xml", contentTypesXml.toUtf8()});
    entries.push_back({"_rels/.rels", rootRelsXml.toUtf8()});
    entries.push_back({"word/_rels/document.xml.rels", docRelsXml.toUtf8()});
    entries.push_back({"word/styles.xml", stylesXml.toUtf8()});
    entries.push_back({"word/document.xml", documentXml.toUtf8()});

    if (applyWatermark) {
        const QString headerXml = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:hdr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
            "xmlns:v=\"urn:schemas-microsoft-com:vml\" "
            "xmlns:o=\"urn:schemas-microsoft-com:office:office\">"
            "<w:p><w:r><w:pict>"
            "<v:shapetype id=\"_x0000_t136\" coordsize=\"21600,21600\" o:spt=\"136\" adj=\"10800\" path=\"m@7,l@8,m@5,21600l@6,21600e\">"
            "<v:formulas><v:f eqn=\"sum #0 0 10800\"/><v:f eqn=\"prod #0 2 1\"/><v:f eqn=\"sum 21600 0 @1\"/>"
            "<v:f eqn=\"sum 0 0 @2\"/><v:f eqn=\"sum 21600 0 @3\"/><v:f eqn=\"if @0 @3 0\"/>"
            "<v:f eqn=\"if @0 21600 @1\"/><v:f eqn=\"if @0 0 @2\"/><v:f eqn=\"if @0 @4 21600\"/>"
            "<v:f eqn=\"mid @5 @6\"/><v:f eqn=\"mid @8 @5\"/><v:f eqn=\"mid @7 @8\"/><v:f eqn=\"mid @6 @7\"/>"
            "<v:f eqn=\"sum @6 0 @5\"/></v:formulas>"
            "<v:path textpathok=\"t\" o:connecttype=\"custom\" o:connectlocs=\"@9,0;@10,10800;@11,21600;@12,10800\" o:connectangles=\"270,180,90,0\"/>"
            "<v:textpath on=\"t\" fitshape=\"t\"/>"
            "</v:shapetype>"
            "<v:shape id=\"PowerPlusWaterMarkObject1\" o:spid=\"_x0000_s1025\" type=\"#_x0000_t136\" "
            "style=\"position:absolute;left:0;text-align:left;margin-left:0;margin-top:0;width:480pt;height:140pt;"
            "rotation:315;z-index:-251657216;mso-position-horizontal:center;mso-position-horizontal-relative:margin;"
            "mso-position-vertical:center;mso-position-vertical-relative:margin\" "
            "o:allowincell=\"f\" fillcolor=\"silver\" stroked=\"f\">"
            "<v:fill opacity=\".45\"/>"
            "<v:textpath style=\"font-family:&quot;PingFang SC&quot;,&quot;Microsoft YaHei&quot;,sans-serif;font-size:1pt\" string=\"%1\"/>"
            "</v:shape>"
            "</w:pict></w:r></w:p></w:hdr>")
                                      .arg(xmlEscapeText(wmText));
        entries.push_back({"word/header1.xml", headerXml.toUtf8()});
    }

    const QByteArray zipBytes = buildZipArchive(entries);
    QSaveFile file(outPath);
    if (!file.open(QIODevice::WriteOnly)) {
        setOutString(outErr, file.errorString().toStdString());
        return QS_PRO_ERR_INTERNAL;
    }
    if (file.write(zipBytes) != zipBytes.size() || !file.commit()) {
        setOutString(outErr, file.errorString().toStdString());
        file.cancelWriting();
        return QS_PRO_ERR_INTERNAL;
    }

    if (outPageCount) *outPageCount = pageCount;
    if (outWatermarked) *outWatermarked = applyWatermark ? 1 : 0;
    return QS_PRO_OK;
}

const QuesailDocExportApiV1 kDocExportApi = {
    QUESAIL_PRO_ABI_VERSION,
    &docFreeString,
    &docExportPdf,
    &docExportDocx,
};

} // namespace

extern "C" QUESAIL_PRO_EXPORT QuesailProStatus quesail_doc_export_bootstrap(uint32_t requested_abi,
                                                                           const char *host_context_json,
                                                                           QuesailProSession **out_session,
                                                                           const QuesailDocExportApiV1 **out_api) {
    if (!out_api)
        return QS_PRO_ERR_INVALID_ARG;
    *out_api = nullptr;
    const QuesailProStatus st = verifyHostAndCreateSession(requested_abi, host_context_json, out_session);
    if (st != QS_PRO_OK)
        return st;
    *out_api = &kDocExportApi;
    return QS_PRO_OK;
}
