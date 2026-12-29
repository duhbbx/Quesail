// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/types.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <functional>
#include <optional>

namespace quesail {

struct WorkerWebSyncHelpers {
    DatabaseKind (*parseDriverKind)(const QString &) = nullptr;
    bool (*parseConnectionProfile)(const QJsonObject &,
                                   const QString &,
                                   ConnectionProfile &,
                                   QString *) = nullptr;
    std::function<MetadataSnapshotPtr(const QString &tenantUserId,
                                      const QString &connectionId,
                                      const QString &database,
                                      const QString &schema)> lookupCachedMetadata;
    QJsonObject (*makeSuccess)(const QJsonValue &, const QJsonValue &) = nullptr;
    QJsonObject (*makeError)(const QJsonValue &, int, const QString &) = nullptr;
};

bool isWebSyncFastLaneMethod(const QString &method);
bool isWebSyncQueryLaneMethod(const QString &method);

std::optional<QJsonObject> dispatchWebSyncWorkerRpc(const QString &method,
                                                    const QJsonValue &id,
                                                    const QJsonObject &params,
                                                    const Cancellation &cancel,
                                                    const WorkerWebSyncHelpers &helpers);

inline void appendQueryServerOutputJson(const QueryResult &result, QJsonObject &out) {
    if (result.serverMessages.isEmpty() && !result.serverMessagesTruncated)
        return;
    QJsonArray arr;
    for (int i = 0; i < int(result.serverMessages.size()); ++i) {
        const QString &msg = result.serverMessages.at(i);
        arr.append(QJsonObject{
            {QStringLiteral("line"), i + 1},
            {QStringLiteral("channel"), QStringLiteral("output")},
            {QStringLiteral("text"), msg},
        });
    }
    out.insert(QStringLiteral("serverOutput"), arr);
    out.insert(QStringLiteral("serverMessagesTruncated"), result.serverMessagesTruncated);
}

inline void applyWorkerFormatStyleOptions(const QJsonObject &params,
                                          sql::compiler::FormatStyle &style) {
    if (params.contains(QStringLiteral("indentCaseBranches")))
        style.indentCaseBranches = params.value(QStringLiteral("indentCaseBranches")).toBool(style.indentCaseBranches);
    if (params.contains(QStringLiteral("alignCaseWhen")))
        style.alignCaseWhen = params.value(QStringLiteral("alignCaseWhen")).toBool(style.alignCaseWhen);
    const QString whenIndent = params.value(QStringLiteral("caseWhenIndent")).toString().trimmed().toLower();
    if (whenIndent == QLatin1String("samecolumn") || whenIndent == QLatin1String("same_column"))
        style.caseWhenIndent = sql::compiler::CaseWhenIndent::SameColumn;
    else if (whenIndent == QLatin1String("indented"))
        style.caseWhenIndent = sql::compiler::CaseWhenIndent::Indented;

    const QString thenStyle = params.value(QStringLiteral("caseThenStyle")).toString().trimmed().toLower();
    if (thenStyle == QLatin1String("sameline") || thenStyle == QLatin1String("same_line"))
        style.caseThenStyle = sql::compiler::CaseThenStyle::SameLine;
    else if (thenStyle == QLatin1String("newline") || thenStyle == QLatin1String("new_line"))
        style.caseThenStyle = sql::compiler::CaseThenStyle::NewLine;
    else if (thenStyle == QLatin1String("newlineindented") || thenStyle == QLatin1String("new_line_indented"))
        style.caseThenStyle = sql::compiler::CaseThenStyle::NewLineIndented;
    else if (thenStyle == QLatin1String("auto"))
        style.caseThenStyle = sql::compiler::CaseThenStyle::Auto;
}

inline DatabaseKind resolveWorkerDialectOverride(const QJsonObject &params,
                                                 DatabaseKind fallback,
                                                 DatabaseKind (*parseDriver)(const QString &)) {
    if (!parseDriver) return fallback;
    const QString ov = params.value(QStringLiteral("dialectOverride")).toString().trimmed();
    if (ov.isEmpty()) return fallback;
    const DatabaseKind k = parseDriver(ov);
    return k == DatabaseKind::Unknown ? fallback : k;
}

inline void appendDiagnosticQuickFixesJson(const sql::compiler::Diagnostic &diag,
                                           std::size_t baseOffset,
                                           QJsonObject &obj) {
    if (diag.quickFixes.empty()) return;
    QJsonArray fixes;
    for (const auto &qf : diag.quickFixes) {
        QJsonArray edits;
        for (const auto &ed : qf.edits) {
            edits.append(QJsonObject{
                {QStringLiteral("begin"), static_cast<qint64>(baseOffset + ed.range.begin)},
                {QStringLiteral("end"), static_cast<qint64>(baseOffset + ed.range.end)},
                {QStringLiteral("replacement"), QString::fromStdString(ed.replacement)},
            });
        }
        fixes.append(QJsonObject{
            {QStringLiteral("id"), QString::fromStdString(qf.id)},
            {QStringLiteral("title"), QString::fromStdString(qf.title)},
            {QStringLiteral("isPreferred"), qf.isPreferred},
            {QStringLiteral("edits"), edits},
        });
    }
    obj.insert(QStringLiteral("quickFixes"), fixes);
}

} // namespace quesail
