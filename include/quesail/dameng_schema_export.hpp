// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include <QMap>
#include <QPair>
#include <QStringList>
#include <QVector>

class QIODevice;

namespace quesail {
struct DamengSchemaExportOptions {
    bool includeStructure = true;
    bool includeData = false;
    bool includeIndexes = true;
    bool includeConstraints = true;
    bool includeTriggers = true;
    bool includeViews = true;
    bool includeRoutines = true;
    bool includeGrants = false;
    bool cycleFreeOrder = true;
    bool addDropStatements = false;
    bool omitSchemaQualifier = false;
    QStringList includeTablePatterns;
    QStringList excludeTablePatterns;
    QString globalWhereClause;
    QMap<QString, QString> tableWhereClauses;
};

QByteArray stripDamengSchemaQualifier(const QByteArray& sqlBytes, const QString& schema);
QByteArray compactDamengInsertRows(const QByteArray& singleRowInserts, int maxRowsPerStmt = 100, int maxBytesPerStmt = 64 * 1024);

void writeDamengSchemaSql(Database&, const QString& schema, QIODevice&, const TaskContext&,
                          const DamengSchemaExportOptions& options);

void writeDamengSchemaSql(Database&, const QString& schema, QIODevice&, const TaskContext&,
                          bool withData = false);
QString exportDamengSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&, bool withData = false, bool overwrite = false);

struct DamengCliUserIdSpec {
    QString username;
    QString password; // transient runtime-only, never persisted
    QString host;
    int port = 5236;
};
struct DamengCliUserIdResult {
    bool valid = false;
    QString cliArgument;     // Never log this field
    QString redactedPreview; // Safe for UI and logs
    QString error;
};
DamengCliUserIdResult formatDamengDexpUserIdArg(const DamengCliUserIdSpec& spec);

bool isDamengSystemInternalIndex(const QString& indexName, const QString& indexType = {});
QString buildDamengUserIndexesCatalogSql(const QString& schema, const QString& tableName);
bool isDamengDbmsMetadataPermissionError(const QString& errorText);
QString buildDamengTriggerDictionaryFallbackSql(const QString& schema, const QString& triggerName = {});
QString buildDamengFastTableDdlFromColumns(const QString& schema,
                                         const QString& tableName,
                                         const QVector<QPair<QString, QString>>& columnsWithTypes,
                                         const QStringList& primaryKeyColumns = {});
QString buildDamengAccessibleSchemasSql();
QString buildDamengTableAndColumnCommentsFallbackSql(const QString& schema,
                                                   const QString& tableName,
                                                   bool useUserViews = false);
bool isDamengLegacyV6Version(const QString& serverVersion);
QString buildDamengVersionAwareTablesSql(const QString& schema, const QString& serverVersion);
}
