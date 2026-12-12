#pragma once

#include <QString>

namespace quesail::ui {

/** Renders HTML migration assessment or summary reports to an A4 PDF file without external dependencies. */
bool exportHtmlReportToPdf(const QString &html, const QString &filePath, const QString &title,
                           QString *errorOut = nullptr);

} // namespace quesail::ui
