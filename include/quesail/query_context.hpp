// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "database.hpp"
namespace quesail {
QString postgresSchemaSearchPathSql(DatabaseKind driver, const QString& schema);
QString formatSessionSchemaSwitchSql(DatabaseKind driver, const QString& schema, const QString& database = {});
// Apply only to this worker-owned query connection, before a user transaction.
void applyQuerySchema(Database&,const ConnectionProfile&,const QString&,const Cancellation&);

struct SessionContextState {
    QString database;
    QString schema;
};
struct SessionContextDrift {
    bool databaseChanged = false;
    bool schemaChanged = false;
    QString summary;
    bool hasDrift() const { return databaseChanged || schemaChanged; }
};
SessionContextDrift detectSessionContextDrift(const SessionContextState &expected,
                                              const SessionContextState &actual,
                                              DatabaseKind kind = DatabaseKind::Unknown);

struct SqlMacroContext {
    QString selection;
    QString database;
    QString schema;
    QString table;
};
QString expandSqlMacroTemplate(const QString &templateSql,
                               const SqlMacroContext &ctx,
                               QString *error = nullptr);

struct ContextTransferResult {
    QString database;
    QString schema;
    bool preservedDatabase = false;
    bool preservedSchema = false;
};
ContextTransferResult resolveContextAfterDataSourceSwitch(
    const SessionContextState &previousContext,
    const QStringList &targetAvailableDatabases,
    const QStringList &targetAvailableSchemas,
    const SessionContextState &targetDefaults);
}
