// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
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

struct XlsxRowChunkPlan {
    int totalRows = 0;
    int maxRowsPerSheet = 50000;
    int sheetCount = 0;
    bool splitRequired = false;
};

XlsxRowChunkPlan planXlsxRowChunking(int totalRows, int maxRowsPerSheet = 50000);
QString formatOpenOfficeCompatibleXlsxCellRef(int rowZeroBased, int colZeroBased);
QString formatBinaryCellForXlsxExport(const QByteArray &bytes, int maxBytes = 4096);
QString decodeSpreadsheetImportTextSafely(const QByteArray &rawBytes,
                                          bool *usedFallbackEncoding = nullptr);

} // namespace quesail
