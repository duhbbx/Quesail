// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/result_export.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace quesail {

struct WorkerScriptErrorCollector {
    bool enabled = false;
    int failedStatements = 0;
    int firstFailedStatement = -1;
    QStringList messages;

    void recordFailure(int stmtIndex, const QString &err) {
        if (firstFailedStatement < 0)
            firstFailedStatement = stmtIndex;
        ++failedStatements;
        if (messages.size() < 8)
            messages.append(QStringLiteral("statement %1 failed: %2").arg(stmtIndex + 1).arg(err));
    }

    QString summary() const {
        if (failedStatements <= 0)
            return {};
        if (failedStatements == 1 && messages.size() == 1)
            return messages.front();
        return QStringLiteral("%1 statement(s) failed:\n%2")
            .arg(failedStatements)
            .arg(messages.join(QLatin1Char('\n')));
    }
};

inline QStringList parseStringArrayParam(const QJsonValue &val) {
    QStringList out;
    if (!val.isArray())
        return out;
    const QJsonArray arr = val.toArray();
    out.reserve(arr.size());
    for (const auto &item : arr)
        out.append(item.toString());
    return out;
}

inline ExportOptions parseWorkerExportOptions(const QJsonObject &params) {
    ExportOptions opts;
    const QJsonObject oo = params.value(QStringLiteral("options")).toObject();
    if (!oo.isEmpty()) {
        opts.minimalIdentifierQuoting = oo.value(QStringLiteral("minimalIdentifierQuoting")).toBool(false);
        opts.escapeSpreadsheetFormulas = oo.value(QStringLiteral("escapeSpreadsheetFormulas")).toBool(false);
        opts.csvNullText = oo.value(QStringLiteral("csvNullText")).toString();
        const QString mode = oo.value(QStringLiteral("xlsxHeaderMode")).toString().trimmed().toLower();
        if (mode == QLatin1String("name_and_comment"))
            opts.xlsxHeaderMode = XlsxHeaderMode::NameAndComment;
        else if (mode == QLatin1String("two_row") || mode == QLatin1String("two_row_name_and_comment"))
            opts.xlsxHeaderMode = XlsxHeaderMode::TwoRowNameAndComment;
        if (oo.contains(QStringLiteral("columnComments")))
            opts.columnComments = parseStringArrayParam(oo.value(QStringLiteral("columnComments")));
    }
    if (opts.columnComments.isEmpty() && params.contains(QStringLiteral("columnComments")))
        opts.columnComments = parseStringArrayParam(params.value(QStringLiteral("columnComments")));
    return opts;
}

inline QString resolveWorkerExportTargetName(const QJsonObject &params, const QString &format) {
    const QString tableName = params.value(QStringLiteral("tableName")).toString().trimmed();
    if (format == QLatin1String("xlsx")) {
        const QString sheetName = params.value(QStringLiteral("sheetName")).toString().trimmed();
        if (!sheetName.isEmpty())
            return sheetName;
    }
    return tableName;
}

} // namespace quesail
