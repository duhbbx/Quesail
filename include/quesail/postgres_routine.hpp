// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "jdbc_routine_call.hpp"

namespace quesail {
void resolvePostgresRoutineOidIfNeeded(Database&, const ConnectionProfile&, CatalogNode&, const Cancellation&);
void readPostgresRoutineCall(Database&, const ConnectionProfile&, SourceDefinition&, const Cancellation&,
                             bool genericJdbc = false);
QString postgresRoutineCallSql(const SourceDefinition&, const QHash<int,JdbcRoutineArgument>& = {});
QueryResult executePostgresRoutine(const ConnectionProfile&, const SourceDefinition&,
                                   const QHash<int,JdbcRoutineArgument>&, const Cancellation&, bool trace = false);
QString postgresRoutineValidationPreview(const ConnectionProfile&, const CatalogNode&);
void validatePostgresRoutine(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);

struct PgRoutineParam {
    QString name;
    QString mode;
    QString dataType;
};
QString buildPostgresProcedureCallPreviewSql(const QString& schema,
                                             const QString& procName,
                                             const QVector<PgRoutineParam>& params);
QString buildPostgresRoutinesCatalogSql(const QString& schema,
                                        bool includeProcedures = true,
                                        bool includeFunctions = true);
QString buildYugabyteMaterializedViewsCatalogSql(const QString& schema);
bool containsPostgresBeginAtomicRoutineBody(const QString& sql);
QString buildEdbCompatibleFunctionsCatalogSql(const QString& schema, int pgMajorVersion = 14);
}
