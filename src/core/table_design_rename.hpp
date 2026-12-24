// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/table_design.hpp"
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

namespace quesail::design {

bool supportsTransactionalTableDdl(DatabaseKind kind);

struct TableColumnRenameStep {
    QString fromName;
    QString toName;
    QString originalName;
    QString finalName;
    bool isTempStep = false;
    bool fromTemp = false;
};

struct TableColumnRenamePlan {
    QVector<TableColumnRenameStep> steps;
    bool usesTemporaryColumn = false;
    bool hasChainReordering = false;
    bool reusesDroppedName = false;
    bool transactionalDdl = false;
    QStringList temporaryColumnNames;
    QStringList cycleParticipants;

    bool requiresPhaseSeparation() const {
        return usesTemporaryColumn || hasChainReordering || reusesDroppedName;
    }
};

TableColumnRenamePlan planTableColumnRenames(
    DatabaseKind kind,
    const QVector<TableColumn> &beforeColumns,
    const QVector<TableColumn> &afterColumns,
    const QSet<QString> &deferredDropCanonicalNames = {});

QString buildStandardColumnRenameSql(
    DatabaseKind kind,
    const QString &tableSql,
    const QString &fromName,
    const QString &toName);

void appendInceptorColumnAlter(
    DatabaseKind kind,
    const QString &tableSql,
    const TableDefinition &before,
    const TableColumn &oldCol,
    const TableColumn &nowCol,
    const QString &fromName,
    const std::function<QString(const TableColumn &)> &formatColumnSql,
    QStringList &statements);

void appendHiveColumnAlter(
    DatabaseKind kind,
    const QString &tableSql,
    const TableDefinition &before,
    const TableColumn &oldCol,
    const TableColumn &nowCol,
    const QString &fromName,
    const std::function<QString(const QString &)> &formatHiveLiteral,
    QStringList &statements);

} // namespace quesail::design
