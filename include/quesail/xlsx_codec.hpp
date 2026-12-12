#pragma once

#include "background_tasks.hpp"
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <functional>

namespace quesail {

struct XlsxSheetData {
    QString name = QStringLiteral("Sheet1");
    QStringList columns;
    QVector<QVector<QVariant>> rows;
};

struct XlsxPreview {
    QStringList sheets;
    int selectedSheet = 0;
    QStringList columns;
    QVector<QVector<QVariant>> rows;
    int totalRowsEstimate = 0;
    bool truncated = false;
};

QByteArray writeXlsxBytes(const QVector<XlsxSheetData> &sheets,
                          const Cancellation &cancel = cancellation(),
                          const TaskProgressCallback &progress = {});
TaskResult writeXlsxFile(const QString &path, const QVector<XlsxSheetData> &sheets,
                         const Cancellation &cancel = cancellation(),
                         const TaskProgressCallback &progress = {});
QStringList readXlsxSheetNames(const QString &path);
XlsxPreview readXlsxPreview(const QString &path, int sheetIndex = 0,
                            int maxRows = 200, int maxCols = 256);
bool streamXlsxRows(const QString &path, int sheetIndex,
                    const std::function<bool(const QVector<QVariant> &)> &onRow,
                    const Cancellation &cancel = cancellation());

} // namespace quesail
