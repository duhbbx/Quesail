// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql.hpp"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct DumpPartitionRelation {
    bool isPartitionChildCreate = false;
    bool isAttachPartition = false;
    QString parentTable;
    QString childTable;
};

struct DumpTableBucketEntry {
    QByteArray formattedSql;
    QString targetTable;
    DumpPartitionRelation relation;
};

bool isPreTablePartitionDdl(const QStringList& upperTokens, sql::Dialect dialect);

DumpPartitionRelation inspectDumpPartitionStatement(const QByteArray& stmtBytes,
                                                    sql::Dialect dialect);

QByteArray stripPartitionClauseFromCreateTable(const QByteArray& stmtBytes,
                                               sql::Dialect dialect);

QString resolvePartitionRootParent(const QString& tableName,
                                   const QHash<QString, QString>& childToParent);

QVector<QByteArray> orderTableBucketForPartitions(const QVector<DumpTableBucketEntry>& entries);

} // namespace quesail
