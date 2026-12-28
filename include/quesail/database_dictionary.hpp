// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "table_design.hpp"
#include <QString>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

struct DatabaseDictionaryTable {
    QString name, comment;
    QVector<TableColumn> columns;
    QString kind, object;
    QVector<TableObject> objects;
    TablePartitionSpec partitionSpec;
};

struct DatabaseDictionarySection {
    int firstTable = 0;
    QString title, description;
};

struct DatabaseDictionary {
    QString scope;
    QVector<DatabaseDictionaryTable> tables;
    QVector<DatabaseDictionarySection> sections;
    QString serverVersion;
};

DatabaseDictionary loadDatabaseDictionary(const ConnectionProfile&, const QString& schema, const Cancellation&);
QString databaseDictionaryHtml(const DatabaseDictionary&, const Cancellation&);

} // namespace quesail
