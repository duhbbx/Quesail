#include "migration_report_pdf.hpp"
#include "quesail/pro_runtime.hpp"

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
namespace {

bool fallbackExportPdfOnly(const QString &html, const QString &filePath, const QString &title, QString *errorOut) {
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    bool rendered = false;
    {
        QPdfWriter writer(&file);
        writer.setResolution(96);
        writer.setTitle(title);
        writer.setCreator(QStringLiteral("Quesail"));
        writer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4), QPageLayout::Portrait,
                                         QMarginsF(14.0, 14.0, 14.0, 14.0), QPageLayout::Millimeter));
        const QRectF pageRect(0.0, 0.0, static_cast<qreal>(writer.width()), static_cast<qreal>(writer.height()));
        if (pageRect.width() > 0.0 && pageRect.height() > 0.0) {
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
            if (painter.begin(&writer)) {
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setRenderHint(QPainter::TextAntialiasing, true);
                bool ok = true;
                const int pages = qMax(1, doc.pageCount());
                for (int page = 0; page < pages; ++page) {
                    if (page > 0 && !writer.newPage()) {
                        ok = false;
                        break;
                    }
                    const QRectF win(0.0, static_cast<qreal>(page) * pageRect.height(),
                                     pageRect.width(), pageRect.height());
                    painter.save();
                    painter.translate(0.0, -win.top());
                    painter.setClipRect(win);
                    doc.drawContents(&painter, win);
                    painter.restore();
                }
                if (!painter.end())
                    ok = false;
                rendered = ok;
            }
        }
    }
    if (!rendered) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

} // namespace

bool exportHtmlReportToPdf(const QString &html,
                           const QString &filePath,
                           const QString &title,
                           QString *errorOut,
                           int maxFreePages,
                           bool *watermarkedOut,
                           const QString &storageDirOverride) {
    if (watermarkedOut)
        *watermarkedOut = false;
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("PDF output file path is empty.");
        return false;
    }

    auto &rt = quesail::ProRuntime::instance();
    QString loadErr;
    if (rt.ensureDocExportLoaded(&loadErr)) {
        int pages = 0;
        return rt.exportPdf(html, filePath, title, maxFreePages, {},
                            &pages, watermarkedOut, errorOut, storageDirOverride);
    }

    // Pure open-source fallback when built with QUESAIL_PRO_MODE=OFF
    return fallbackExportPdfOnly(html, filePath, title, errorOut);
}

bool exportHtmlReportToDocx(const QString &html,
                            const QString &filePath,
                            const QString &title,
                            QString *errorOut,
                            int maxFreePages,
                            bool *watermarkedOut,
                            const QString &storageDirOverride) {
    if (watermarkedOut)
        *watermarkedOut = false;
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Word output file path is empty.");
        return false;
    }

    auto &rt = quesail::ProRuntime::instance();
    if (!rt.ensureDocExportLoaded(errorOut)) {
        if (errorOut && errorOut->isEmpty())
            *errorOut = QStringLiteral("未加载文档导出组件，请确认 libquesail_doc_export 已安装。");
        return false;
    }
    int pages = 0;
    return rt.exportDocx(html, filePath, title, maxFreePages, {},
                         &pages, watermarkedOut, errorOut, storageDirOverride);
}

} // namespace quesail::ui
