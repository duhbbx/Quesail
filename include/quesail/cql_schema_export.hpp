// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

#include <QMap>
#include <QStringList>

namespace quesail {

struct CqlDumpOptions {
    bool includeStructure = true;
    bool includeData = false;
    QStringList includeTablePatterns;
    QStringList excludeTablePatterns;
    QString globalWhereClause;
    QMap<QString, QString> tableWhereClauses;
    int maxRowsPerTable = 200000;
};

QString buildCqlInsertJsonStatement(DatabaseKind driver, const QString& keyspace,
                                    const QString& table, const QString& rowJson);
QString exportCqlSchema(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                        const TaskContext&);
QString exportCqlDumpSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                         const TaskContext&, const CqlDumpOptions& options);
QString cqlCopyDefinition(const ConnectionProfile&, const CatalogNode&, const QString& ddl, const QString& target);
}
