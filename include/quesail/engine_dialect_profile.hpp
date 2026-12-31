// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "engine_registry.hpp"

#include <QString>

namespace quesail {

enum class SqlDialectFamily : quint8 {
    GenericSql = 0,
    Postgres = 1,
    MySql = 2,
    Oracle = 3,
    SqlServer = 4,
    Sqlite = 5,
    ClickHouse = 6,
    DuckDb = 7,
    Db2 = 8,
    Firebird = 9,
    SapHana = 10,
    Redis = 11,
    Mongo = 12,
    Search = 13,
    MessageQueue = 14,
    Graph = 15,
    TimeSeries = 16,
};

QString sqlDialectFamilyKey(SqlDialectFamily family);
SqlDialectFamily engineFamilyKind(DatabaseKind kind);
QString quoteEngineIdentifier(DatabaseKind kind, const QString &identifier);
QString formatEngineLimitClause(DatabaseKind kind,
                                const QString &selectSql,
                                int limit,
                                int offset = 0);
QString engineUriScheme(DatabaseKind kind);
QString engineDefaultSchema(DatabaseKind kind);
bool engineSupportsTransactionalDdl(DatabaseKind kind);
bool engineSupportsSavepoints(DatabaseKind kind);
bool engineStatementErrorAbortsTransaction(DatabaseKind kind);
QString engineSavepointSql(DatabaseKind kind, const QString &name);
QString engineRollbackToSavepointSql(DatabaseKind kind, const QString &name);
QString engineReleaseSavepointSql(DatabaseKind kind, const QString &name);

} // namespace quesail
