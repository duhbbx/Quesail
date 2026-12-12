#include "migration_report_pdf.hpp"

#include <QAbstractTextDocumentLayout>
#include <QFont>
#include <QGuiApplication>
#include <QMarginsF>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QRectF>
#include <QSaveFile>
#include <QTextDocument>

namespace quesail::ui {

bool exportHtmlReportToPdf(const QString &html, const QString &filePath, const QString &title,
                           QString *errorOut) {
    if (filePath.trimmed().isEmpty()) {
        if (errorOut) {
            *errorOut = QStringLiteral("PDF output file path is empty.");
        }
        return false;
    }

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut) {
            *errorOut = file.errorString().isEmpty()
                            ? QStringLiteral("Failed to open PDF output file: %1").arg(filePath)
                            : file.errorString();
        }
        return false;
    }

    bool rendered = false;
    {
        QPdfWriter writer(&file);
        writer.setResolution(96);
        writer.setTitle(title);
        writer.setCreator(QStringLiteral("Quesail"));
        const QPageLayout pageLayout(QPageSize(QPageSize::A4),
                                     QPageLayout::Portrait,
                                     QMarginsF(14.0, 14.0, 14.0, 14.0),
                                     QPageLayout::Millimeter);
        writer.setPageLayout(pageLayout);

        const QRectF pageRect(0.0,
                              0.0,
                              static_cast<qreal>(writer.width()),
                              static_cast<qreal>(writer.height()));
        if (pageRect.width() <= 0.0 || pageRect.height() <= 0.0) {
            if (errorOut) {
                *errorOut = QStringLiteral("Invalid A4 PDF page geometry for %1").arg(filePath);
            }
        } else {
            QTextDocument doc;
            doc.documentLayout()->setPaintDevice(&writer);
            doc.setDocumentMargin(0.0);

            QFont defaultFont;
            if (QGuiApplication::instance() != nullptr) {
                defaultFont = QGuiApplication::font();
            }
            if (defaultFont.pointSizeF() <= 0.0) {
                defaultFont.setPointSizeF(10.0);
            }
            doc.setDefaultFont(defaultFont);
            doc.setPageSize(pageRect.size());
            doc.setHtml(html);

            QPainter painter;
            if (!painter.begin(&writer)) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Failed to initialize PDF painter for %1").arg(filePath);
                }
            } else {
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setRenderHint(QPainter::TextAntialiasing, true);

                bool ok = true;
                const int pageCount = qMax(1, doc.pageCount());
                for (int page = 0; page < pageCount; ++page) {
                    if (page > 0 && !writer.newPage()) {
                        if (errorOut) {
                            *errorOut = QStringLiteral("Failed to create PDF page %1").arg(page + 1);
                        }
                        ok = false;
                        break;
                    }

                    const QRectF pageWindow(0.0,
                                            static_cast<qreal>(page) * pageRect.height(),
                                            pageRect.width(),
                                            pageRect.height());
                    painter.save();
                    painter.translate(0.0, -pageWindow.top());
                    painter.setClipRect(pageWindow);
                    doc.drawContents(&painter, pageWindow);
                    painter.restore();
                }

                if (!painter.end()) {
                    if (ok && errorOut) {
                        *errorOut = QStringLiteral("Failed to finalize PDF rendering for %1").arg(filePath);
                    }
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
        if (errorOut) {
            *errorOut = file.errorString().isEmpty()
                            ? QStringLiteral("Failed to commit PDF file: %1").arg(filePath)
                            : file.errorString();
        }
        return false;
    }

    if (errorOut) {
        errorOut->clear();
    }
    return true;
}

} // namespace quesail::ui
