// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database_types.hpp"
#include "migration_engine.hpp"
#include "types.hpp"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

namespace quesail {

struct MigrationRollbackItem {
    QString objectKey;
    QString schema;
    QString objectName;
    MigrationObjectKind kind = MigrationObjectKind::Table;
    QString dropSql;
    bool selected = true;
    bool applied = false;
    QString error;
};

struct MigrationRollbackPlan {
    QString taskId;
    DatabaseKind targetDriver = DatabaseKind::Unknown;
    QString targetSchema;
    bool includeTargetSchemaDrop = false;
    QString targetSchemaDropSql;
    QVector<MigrationRollbackItem> items;
    QStringList warnings;
};

struct MigrationRollbackReport {
    bool succeeded = false;
    bool cancelled = false;
    int rolledBackCount = 0;
    int failedCount = 0;
    qint64 elapsedMs = 0;
    QVector<MigrationRollbackItem> items;
    QString summary;
};

QString buildMigrationObjectDropSql(DatabaseKind targetDriver,
                                    const QString &schema,
                                    const QString &objectName,
                                    MigrationObjectKind kind);

MigrationRollbackPlan buildMigrationRollbackPlan(const ConnectionProfile &target,
                                                 const MigrationTaskPlan &plan,
                                                 const MigrationTaskReport &report,
                                                 bool includeCreatedTargetSchema = false);

QString exportMigrationRollbackSql(const MigrationRollbackPlan &rollbackPlan);

MigrationRollbackReport executeMigrationRollback(
    const ConnectionProfile &target,
    MigrationRollbackPlan &rollbackPlan,
    const Cancellation &cancel = cancellation(),
    const std::function<void(int done, int total, const MigrationRollbackItem &)> &progress = {});

} // namespace quesail

Q_DECLARE_METATYPE(quesail::MigrationRollbackItem)
Q_DECLARE_METATYPE(quesail::MigrationRollbackPlan)
Q_DECLARE_METATYPE(quesail::MigrationRollbackReport)
