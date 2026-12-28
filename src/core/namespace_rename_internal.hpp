// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/namespace_rename.hpp"

#include <QString>
#include <QStringList>

namespace quesail::ns_rename_internal {

bool isPgFamily(DatabaseKind kind);
bool isLocalFileDatabase(DatabaseKind kind);
bool isCaseSensitiveIdent(DatabaseKind kind);
bool isProtectedDbName(DatabaseKind kind, const QString &lower);
bool isProtectedSchemaName(DatabaseKind kind, const QString &name);
sql::Dialect lexicalDialectForRename(DatabaseKind kind);
QString quoteIdent(const QString &name, DatabaseKind kind);
QString escapeLiteral(const QString &raw);
QString stripDefinerClause(const QString &ddl);
QString redactSecret(QString text, const QString &secret);
QString validateTargetNamespaceName(DatabaseKind kind,
                                    NamespaceKind nsKind,
                                    const QString &oldName,
                                    const QString &newName);
QString chooseMaintenanceDatabase(const ConnectionProfile &profile,
                                  const QString &targetDb);
ConnectionProfile adminProfileForNamespace(const ConnectionProfile &base,
                                           NamespaceKind nsKind,
                                           const QString &targetName);
QueryLimits renameMetaLimits();

void recordStep(NamespaceRenameReport &report,
                const QString &stage,
                const QString &objectName,
                bool succeeded,
                bool warning,
                qint64 rowsVerified,
                const QString &message,
                const QString &sql = {});

void finalizeRenameReport(NamespaceRenameReport &report,
                          qint64 elapsedMs);

NamespaceRenameReport executeMysqlFastMoveRename(const NamespaceRenameRequest &request,
                                                 const TaskContext &task);

NamespaceRenameReport executeSqlServerSchemaTransferRename(const NamespaceRenameRequest &request,
                                                           const TaskContext &task);

QStringList collectMysqlDatabaseGrants(Database &db,
                                       const QString &oldDb,
                                       const QString &newDb,
                                       const Cancellation &cancel);

QStringList collectMysqlCrossDbFkRepairSqls(Database &db,
                                            const QString &oldDb,
                                            const QString &newDb,
                                            DatabaseKind kind,
                                            const Cancellation &cancel);

} // namespace quesail::ns_rename_internal
