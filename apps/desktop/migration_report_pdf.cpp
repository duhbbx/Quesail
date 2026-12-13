#include "migration_report_pdf.hpp"

#include <QAbstractTextDocumentLayout>
#include <QByteArray>
#include <QFont>
#include <QGuiApplication>
#include <QMarginsF>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QRectF>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>
#include <QVector>

#include <array>

namespace quesail::ui {
namespace {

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
    if (heading >= 1 && heading <= 6)
        xml += QStringLiteral("<w:pPr><w:pStyle w:val=\"Heading%1\"/></w:pPr>").arg(heading);
    if (!text.isEmpty())
        xml += QStringLiteral("<w:r><w:t xml:space=\"preserve\">%1</w:t></w:r>").arg(xmlEscapeText(text));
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

    bool rendered = false;
    {
        QPdfWriter writer(&file);
        writer.setResolution(150);
        writer.setTitle(title.trimmed().isEmpty() ? QStringLiteral("Quesail Report") : title);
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
            doc.setHtml(html);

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
                    const QRectF win(0.0,
                                     static_cast<qreal>(page) * pageRect.height(),
                                     pageRect.width(),
                                     pageRect.height());
                    painter.save();
                    painter.translate(0.0, -win.top());
                    painter.setClipRect(win);
                    doc.drawContents(&painter, win);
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

    QTextDocument doc;
    QFont defaultFont;
    if (QGuiApplication::instance() != nullptr)
        defaultFont = QGuiApplication::font();
    if (defaultFont.pointSizeF() <= 0.0)
        defaultFont.setPointSizeF(10.0);
    doc.setDefaultFont(defaultFont);
    doc.setDocumentMargin(0.0);
    doc.setPageSize(QSizeF(688.0, 1016.0));
    doc.setHtml(html);

    const QString docTitle = title.trimmed().isEmpty() ? QStringLiteral("Quesail Report") : title;

    QString bodyXml;
    bodyXml.reserve(html.size() * 2);
    if (!docTitle.isEmpty()) {
        bodyXml += QStringLiteral("<w:p><w:pPr><w:pStyle w:val=\"Title\"/></w:pPr><w:r><w:t>%1</w:t></w:r></w:p>")
                       .arg(xmlEscapeText(docTitle));
    }
    appendFrameContentXml(bodyXml, doc.rootFrame());

    const QString sectPr = QStringLiteral(
        "<w:sectPr>"
        "<w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
        "<w:pgMar w:top=\"1134\" w:right=\"1134\" w:bottom=\"1134\" w:left=\"1134\" w:header=\"720\" w:footer=\"720\"/>"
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

    const QString docRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rIdStyles\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
        "</Relationships>");

    const QString contentTypesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "</Types>");

    QVector<ZipEntry> entries;
    entries.push_back({"[Content_Types].xml", contentTypesXml.toUtf8()});
    entries.push_back({"_rels/.rels", rootRelsXml.toUtf8()});
    entries.push_back({"word/_rels/document.xml.rels", docRelsXml.toUtf8()});
    entries.push_back({"word/styles.xml", stylesXml.toUtf8()});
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
