// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "query_parameters.hpp"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <optional>

namespace quesail {

enum class SqlParamSyntax {
    Colon,
    Mustache,
    DollarBrace,
};

struct SqlTemplateParam {
    QString name;
    SqlParamSyntax syntax = SqlParamSyntax::Colon;
    QueryParameterType inferredType = QueryParameterType::Text;
    int occurrenceCount = 1;
    int firstLine = 1;
    int firstColumn = 1;
};

struct SqlParamHistoryEntry {
    QString value;
    QueryParameterType type = QueryParameterType::Text;
    bool isNull = false;
    bool rawExpression = false;
};

struct SqlTemplateScanOptions {
    bool allowColon = true;
    bool allowMustache = true;
    bool allowDollarBrace = true;
};

QString sqlParamSyntaxBadge(const SqlTemplateParam &param);
QueryParameterType inferSqlParamType(const QString &name);
bool isSensitiveSqlParamName(const QString &name);

bool hasTemplateSqlParameters(const QString &sql, const SqlTemplateScanOptions &options = {});
QVector<SqlTemplateParam> scanTemplateSqlParameters(const QString &sql,
                                                    const SqlTemplateScanOptions &options = {});

QString formatSqlParamLiteral(DatabaseKind driver,
                              QueryParameterType type,
                              const QVariant &value,
                              bool rawExpression = false);

QString renderTemplateSqlParameters(DatabaseKind driver,
                                    const QString &sql,
                                    const QHash<QString, QVariant> &values,
                                    const QHash<QString, QueryParameterType> &types,
                                    const QSet<QString> &rawParams = {},
                                    const SqlTemplateScanOptions &options = {});

class SqlParamHistoryStore {
public:
    static constexpr int kMaxKeys = 100;
    static constexpr int kMaxEntriesPerKey = 10;

    explicit SqlParamHistoryStore(const QString &iniPathOverride = {});

    QVector<SqlParamHistoryEntry> recentEntries(const QString &paramName) const;
    std::optional<SqlParamHistoryEntry> lastEntry(const QString &paramName) const;
    void recordEntry(const QString &paramName, const SqlParamHistoryEntry &entry);
    void clearAll();

private:
    QString iniPathOverride_;
};

} // namespace quesail
