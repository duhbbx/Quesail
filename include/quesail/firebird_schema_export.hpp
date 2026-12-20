// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include <QPair>
#include <QVector>

namespace quesail {
qsizetype firebirdDataInsertOffset(const QByteArray& script);
QString exportFirebirdSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                                const TaskContext&, bool withData = false);

QString buildFirebirdDomainsCatalogSql(bool includeSystemDomains = false);
QString buildFirebirdViewsCatalogSql(bool includeSystemViews = false);
QString buildFirebirdTriggersCatalogSql(bool includeSystemTriggers = false);
QString formatFirebirdProcedureParamType(int rdbFieldType,
                                         int rdbFieldSubType,
                                         int rdbFieldScale,
                                         int rdbFieldPrecision);
QString buildFirebirdExecuteBlockWithParamsSql(const QVector<QPair<QString, QString>>& paramTypes,
                                               const QString& bodySql);
QString buildFirebirdAlterColumnTypeDdl(const QString& tableName,
                                       const QString& columnName,
                                       const QString& newType);
struct FirebirdConnectionDsn {
    bool embedded = false;
    QString host;
    int port = 3050;
    QString databasePath;
    QString formattedDsn;
    QString warning;
};
FirebirdConnectionDsn buildFirebirdConnectionDsn(bool embedded,
                                                 const QString& host,
                                                 int port,
                                                 const QString& databasePath);
QString applyFirebird25RowLimitGuard(const QString& selectSql,
                                    int maxRows,
                                    const QString& serverVersion);
}
