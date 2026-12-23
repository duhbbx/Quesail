// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/table_design.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct FirebirdDomainInfo {
    QString name;
    QString baseType;
    bool notNull = false;
    QString defaultExpression;
    QString checkExpression;
    QString charset;
    QString collation;
    QString comment;
};

QVector<FirebirdDomainInfo> readFirebirdUserDomains(Database &db,
                                                    const Cancellation &cancel = cancellation());

QStringList firebirdStandardColumnTypes();

QStringList firebirdColumnTypeChoices(Database &db,
                                      const Cancellation &cancel = cancellation());

QString buildFirebirdColumnDdl(const TableColumn &column);

QString buildFirebirdIndexDdl(const QString &tableName, const TableObject &index);

} // namespace quesail
