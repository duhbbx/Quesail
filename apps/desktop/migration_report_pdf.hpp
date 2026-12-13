#pragma once

#include <QString>

namespace quesail::ui {

/**
 * Renders HTML reports to an A4 PDF file.
 */
bool exportHtmlReportToPdf(const QString &html,
                           const QString &filePath,
                           const QString &title = QStringLiteral("Quesail 迁移报告"),
                           QString *errorOut = nullptr);

/**
 * Exports HTML reports into an OOXML Word (.docx) document.
 */
bool exportHtmlReportToDocx(const QString &html,
                            const QString &filePath,
                            const QString &title = QStringLiteral("Quesail 迁移报告"),
                            QString *errorOut = nullptr);

} // namespace quesail::ui
