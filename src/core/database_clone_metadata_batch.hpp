// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_clone_internal.hpp"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

namespace quesail::clone_internal {

struct PgCloneBatchMeta {
    QHash<QString, QVector<QVector<QVariant>>> columnsByTable;
    QHash<QString, QVector<QVector<QVariant>>> constraintsByTable;
    QHash<QString, QStringList> extraIndexesByTable;
    QSet<QString> loadedTables;
};

struct OracleDamengCloneBatchMeta {
    QHash<QString, QString> tableDdl;
    QHash<QString, QStringList> tableColumns;
    QHash<QString, QString> routineDdl; // key: UPPER(OBJECT_TYPE) + "|" + OBJECT_NAME
    QHash<QString, QString> triggerDdl;
};

PgCloneBatchMeta prefetchPostgresCloneTables(Database &db,
                                             const QString &escSchema,
                                             const QStringList &tableNames,
                                             const Cancellation &cancel);

OracleDamengCloneBatchMeta prefetchOracleOrDamengCloneMeta(Database &db,
                                                           const QString &escScope,
                                                           const QStringList &tableNames,
                                                           const QStringList &routineNames,
                                                           const QStringList &triggerNames,
                                                           const Cancellation &cancel);

struct SqlServerCloneBatchMeta {
    QHash<QString, CloneTableInfo> tables;
};

SqlServerCloneBatchMeta prefetchSqlServerCloneTables(Database &db,
                                                     DatabaseKind kind,
                                                     const QString &scope,
                                                     const QString &escScope,
                                                     const QStringList &tableNames,
                                                     const Cancellation &cancel);

} // namespace quesail::clone_internal
