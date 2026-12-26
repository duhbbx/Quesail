// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "metadata_cache.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include "quesail/sql.hpp"
#include <QHash>
#include <QVariant>

namespace quesail {
enum class QueryParameterType { Unknown, Text, Integer, ExactNumber, Real, Boolean, Date, Time, Timestamp, Binary };
struct QueryParameterLocation {
    int statement = 0, line = 0, byteColumn = 0;
};
struct QueryParameter {
    QString name;
    QueryParameterType type = QueryParameterType::Unknown;
    QString evidence;
    QVector<QueryParameterLocation> locations;
};
struct ParameterizedStatement {
    int index = 0;
    QString original, sql;
    QVector<int> parameters;
    QVector<BoundQueryMarker> markers;
};
struct QueryParameterPlan {
    QVector<QueryParameter> parameters;
    QVector<ParameterizedStatement> statements;
};
bool mayHaveQueryTemplates(DatabaseKind, const QString&);
bool mayHaveQueryParameters(DatabaseKind, const QString&);
// Completion only. Preserve byte offsets and suppress SQL candidates inside
// a client parameter. Never use this temporary buffer for execution or checks.
std::optional<std::string> completionParameterSql(DatabaseKind, std::string source, std::size_t cursor);
QueryParameterPlan inspectQueryParameters(DatabaseKind, const QString& sql, const QString& database,
                                          const QString& schema, MetadataSnapshotPtr metadata = {},
                                          std::optional<sql::Dialect> lexicalDialect = {},
                                          const sql::compiler::ServerVersionOptions& versions = {});
// Lower MySQL and analytical MySQL template parameters to native markers, preserving names, shared
// values and marker ranges for execution analysis and write-safety previews.
QString nativeQueryParameterSql(DatabaseKind, const QString &, QueryParameterPlan &);
QVector<BoundQueryStatement> bindQueryParameters(const QueryParameterPlan&, const QVector<QVariant>&);
bool rewriteQueryPredicate(DatabaseKind, QByteArray& predicate, int originalOffset,
                           const BoundQueryStatement*, QVector<QVariant>&);
QString queryParameterTypeName(QueryParameterType);
std::optional<QVariant> parseQueryParameterValue(QueryParameterType, const QString& text, bool isNull);
struct SqlPlusSubstitutionScan {
    bool defineDisabled = false;
    QStringList variableNames;
};
SqlPlusSubstitutionScan extractOracleSubstitutionVariables(const QString& sql);
QString expandOracleSubstitutionVariables(const QString& sql,
                                          const QHash<QString, QString>& values);

struct JinjaSqlRenderResult {
    bool ok = false;
    QString renderedSql;
    QStringList missingVariables;
    QString error;
};
JinjaSqlRenderResult renderJinjaSqlTemplate(const QString& templateSql,
                                            const QHash<QString, QVariant>& variables,
                                            int maxOutputBytes = 2 * 1024 * 1024);

QStringList extractNamedQueryParamsIgnoringPgCasts(const QString& sql);
struct BindParameterSpec {
    QString name;
    QString syntaxKind;
};
QVector<BindParameterSpec> extractAllBindParametersForDialog(const QString& sql);
}
