// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include <QPair>
#include <QVector>

class QIODevice;

namespace quesail {
void writeDamengSchemaSql(Database&, const QString& schema, QIODevice&, const TaskContext&);
QString exportDamengSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&);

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
