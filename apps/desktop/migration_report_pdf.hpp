#pragma once

#include <QString>

namespace quesail::ui {

/**
 * Renders HTML reports to an A4 PDF file through the closed-source document export module.
 * Unlicensed exports exceeding `maxFreePages` (default 100, or 50 for migration assessment reports)
 * automatically embed a diagonal watermark inside the generated PDF.
 */
bool exportHtmlReportToPdf(const QString &html,
                           const QString &filePath,
                           const QString &title,
                           QString *errorOut = nullptr,
                           int maxFreePages = 100,
                           bool *watermarkedOut = nullptr,
                           const QString &storageDirOverride = {});

/**
 * Exports HTML reports into an OOXML Word (.docx) document through the closed-source module.
 * Unlicensed exports exceeding `maxFreePages` automatically embed a diagonal header watermark.
 */
bool exportHtmlReportToDocx(const QString &html,
                            const QString &filePath,
                            const QString &title,
                            QString *errorOut = nullptr,
                            int maxFreePages = 100,
                            bool *watermarkedOut = nullptr,
                            const QString &storageDirOverride = {});

} // namespace quesail::ui
