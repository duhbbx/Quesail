// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include <QPair>
#include <QVariant>
#include <QVector>

class QIODevice;

namespace quesail {
QStringList readSqlServerViewIndexReplay(Database&, const CatalogNode&, int objectId, const Cancellation&);
void writeSqlServerSchemaSql(Database&, const ConnectionProfile&, const CatalogNode&,
                             QIODevice&, const TaskContext&, bool withData = false);
qint64 copySqlServerTable(Database&, const ConnectionProfile&, const CatalogNode&, const QString& targetName,
                          const TaskContext&, bool withData);
QString exportSqlServerSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                                 const TaskContext&, bool withData = false);
QString buildSqlServerComputedColumnDdl(const QString& columnName,
                                        const QString& expression,
                                        bool persisted = false,
                                        bool notNull = false);
QString buildSqlServerExtendedPropertyDdl(const QString& schema,
                                          const QString& tableName,
                                          const QString& columnName,
                                          const QString& description);
struct SqlServerIndexDdlSpec {
    QString schema;
    QString tableName;
    QString indexName;
    QStringList keyColumns;
    QStringList includeColumns;
    QString filterPredicate;
    bool unique = false;
    bool clustered = false;
};
QString buildSqlServerIndexSourceDdl(const SqlServerIndexDdlSpec& spec);
QString buildSqlServerXmlSafeSelectExpr(const QString& columnName, const QString& columnType);
QString qualifySqlServerIndexTargetTable(const QString& schemaName, const QString& tableName);
QString formatSqlServerBitExportLiteral(const QVariant& val);
QString buildSqlServerExplicitInsertSql(const QString& schema,
                                        const QString& tableName,
                                        const QStringList& columns,
                                        const QStringList& valueLiterals);
QString buildSqlServerFastCatalogTablesSql(const QString& schema,
                                           bool includeExtendedDescriptions = false);
QString ensureSqlServerCteLeadingSemicolon(const QString& sql);
bool isSqlServerDisconnectError(const QString& errorText);
QString diagnoseSqlServerTlsOrNtlmError(const QString& errorText);
QVector<QPair<QString, QString>> buildSqlServerNtlmAuthProperties(const QString& domain,
                                                                  bool useIntegratedSecurity = false);
}
