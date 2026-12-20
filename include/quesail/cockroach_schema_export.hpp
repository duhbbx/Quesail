// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "catalog.hpp"
#include "background_tasks.hpp"
#include <QIODevice>

namespace quesail {
QString exportCockroachSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&, bool withData);
qint64 copyCockroachTable(Database&, const CatalogNode&, const QString& destination, const TaskContext&, bool withData);
void writeCockroachSchemaSql(Database&, const ConnectionProfile&, const CatalogNode&,
                            QIODevice&, const TaskContext&, bool withData);
struct CockroachIndexDefinition {
    QString name;
    QStringList keyColumns;
    QStringList storingColumns;
    bool unique = false;
    QString wherePredicate;
};
CockroachIndexDefinition parseCockroachIndexStoringClause(const QString& createIndexSql);
QString formatCockroachCreateIndexSql(const QString& tableName, const CockroachIndexDefinition& def);
}
