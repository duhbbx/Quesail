// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/engine_dialect_profile.hpp"

#include <QHash>

namespace quesail {

namespace {

struct FamilyKeyEntry {
    const char *familyName;
    SqlDialectFamily family;
};

constexpr FamilyKeyEntry kFamilyTable[] = {
    {"postgres", SqlDialectFamily::Postgres},
    {"mysql", SqlDialectFamily::MySql},
    {"oracle", SqlDialectFamily::Oracle},
    {"sqlserver", SqlDialectFamily::SqlServer},
    {"sqlite", SqlDialectFamily::Sqlite},
    {"clickhouse", SqlDialectFamily::ClickHouse},
    {"db2", SqlDialectFamily::Db2},
    {"firebird", SqlDialectFamily::Firebird},
    {"saphana", SqlDialectFamily::SapHana},
    {"redis", SqlDialectFamily::Redis},
    {"mongodb", SqlDialectFamily::Mongo},
    {"search", SqlDialectFamily::Search},
    {"messaging", SqlDialectFamily::MessageQueue},
    {"graph", SqlDialectFamily::Graph},
    {"timeseries", SqlDialectFamily::TimeSeries},
};

SqlDialectFamily familyFromManifest(const EngineManifest &m) {
    if (m.dialect == QLatin1String("duckdb"))
        return SqlDialectFamily::DuckDb;
    for (int i = 0; i < int(sizeof(kFamilyTable) / sizeof(kFamilyTable[0])); ++i) {
        if (m.family == QLatin1String(kFamilyTable[i].familyName))
            return kFamilyTable[i].family;
    }
    return SqlDialectFamily::GenericSql;
}

} // namespace

QString sqlDialectFamilyKey(SqlDialectFamily family) {
    static const QStringList kKeys{
        QStringLiteral("generic"),
        QStringLiteral("postgres"),
        QStringLiteral("mysql"),
        QStringLiteral("oracle"),
        QStringLiteral("sqlserver"),
        QStringLiteral("sqlite"),
        QStringLiteral("clickhouse"),
        QStringLiteral("duckdb"),
        QStringLiteral("db2"),
        QStringLiteral("firebird"),
        QStringLiteral("saphana"),
        QStringLiteral("redis"),
        QStringLiteral("mongodb"),
        QStringLiteral("search"),
        QStringLiteral("messaging"),
        QStringLiteral("graph"),
        QStringLiteral("timeseries"),
    };
    const int idx = int(family);
    return (idx >= 0 && idx < int(kKeys.size())) ? kKeys.at(idx) : kKeys.at(0);
}

SqlDialectFamily engineFamilyKind(DatabaseKind kind) {
    if (const auto manifest = EngineRegistry::instance().find(kind)) {
        return familyFromManifest(*manifest);
    }
    if (usesPostgresCompatibleSql(kind))
        return SqlDialectFamily::Postgres;
    if (isMySqlFamily(kind))
        return SqlDialectFamily::MySql;
    if (usesOracleSql(kind))
        return SqlDialectFamily::Oracle;
    if (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind))
        return SqlDialectFamily::Sqlite;
    if (isRedisFamily(kind))
        return SqlDialectFamily::Redis;
    if (kind == DatabaseKind::DuckDb)
        return SqlDialectFamily::DuckDb;
    if (kind == DatabaseKind::ClickHouse)
        return SqlDialectFamily::ClickHouse;
    if (kind == DatabaseKind::SQLServer)
        return SqlDialectFamily::SqlServer;
    if (kind == DatabaseKind::Db2)
        return SqlDialectFamily::Db2;
    if (kind == DatabaseKind::Firebird)
        return SqlDialectFamily::Firebird;
    if (kind == DatabaseKind::SapHana)
        return SqlDialectFamily::SapHana;
    return SqlDialectFamily::GenericSql;
}

QString quoteEngineIdentifier(DatabaseKind kind, const QString &identifier) {
    QString open = QStringLiteral("\"");
    QString close = QStringLiteral("\"");
    if (const auto manifest = EngineRegistry::instance().find(kind)) {
        if (!manifest->identifierQuoteOpen.isEmpty())
            open = manifest->identifierQuoteOpen;
        if (!manifest->identifierQuoteClose.isEmpty())
            close = manifest->identifierQuoteClose;
    } else if (isMySqlFamily(kind) || kind == DatabaseKind::ClickHouse) {
        open = QStringLiteral("`");
        close = QStringLiteral("`");
    } else if (kind == DatabaseKind::SQLServer) {
        open = QStringLiteral("[");
        close = QStringLiteral("]");
    }
    QString escaped = identifier;
    escaped.replace(close, close + close);
    return open + escaped + close;
}

QString formatEngineLimitClause(DatabaseKind kind,
                                const QString &selectSql,
                                int limit,
                                int offset) {
    QString base = selectSql.trimmed();
    while (base.endsWith(QLatin1Char(';')))
        base.chop(1);
    base = base.trimmed();
    if (base.isEmpty() || limit <= 0)
        return base;

    QString style = QStringLiteral("limit_offset");
    if (const auto manifest = EngineRegistry::instance().find(kind)) {
        if (!manifest->paginationStyle.isEmpty())
            style = manifest->paginationStyle;
    } else if (kind == DatabaseKind::SQLServer) {
        style = QStringLiteral("top");
    } else if (usesOracleSql(kind) || kind == DatabaseKind::Db2) {
        style = QStringLiteral("fetch_first");
    }

    if (style == QLatin1String("none"))
        return base;
    if (style == QLatin1String("top")) {
        if (offset > 0) {
            return QStringLiteral("%1 OFFSET %2 ROWS FETCH NEXT %3 ROWS ONLY")
                .arg(base)
                .arg(offset)
                .arg(limit);
        }
        return QStringLiteral("SELECT TOP %1 * FROM (%2) AS q").arg(limit).arg(base);
    }
    if (style == QLatin1String("fetch_first")) {
        if (offset > 0) {
            return QStringLiteral("%1 OFFSET %2 ROWS FETCH NEXT %3 ROWS ONLY")
                .arg(base)
                .arg(offset)
                .arg(limit);
        }
        return QStringLiteral("%1 FETCH FIRST %2 ROWS ONLY").arg(base).arg(limit);
    }
    if (offset > 0)
        return QStringLiteral("%1 LIMIT %2 OFFSET %3").arg(base).arg(limit).arg(offset);
    return QStringLiteral("%1 LIMIT %2").arg(base).arg(limit);
}

QString engineUriScheme(DatabaseKind kind) {
    if (const auto manifest = EngineRegistry::instance().find(kind)) {
        if (!manifest->uriScheme.isEmpty())
            return manifest->uriScheme;
    }
    return databaseKindKey(kind);
}

QString engineDefaultSchema(DatabaseKind kind) {
    if (const auto manifest = EngineRegistry::instance().find(kind))
        return manifest->defaultSchema;
    return {};
}

bool engineSupportsTransactionalDdl(DatabaseKind kind) {
    if (const auto manifest = EngineRegistry::instance().find(kind))
        return manifest->capabilities.supportsTransactionalDdl;
    return usesPostgresCompatibleSql(kind) || kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind);
}

bool engineSupportsSavepoints(DatabaseKind kind) {
    if (const auto manifest = EngineRegistry::instance().find(kind))
        return manifest->capabilities.supportsSavepoints;
    return usesPostgresCompatibleSql(kind) || isMySqlFamily(kind) || usesOracleSql(kind);
}

bool engineStatementErrorAbortsTransaction(DatabaseKind kind) {
    if (const auto manifest = EngineRegistry::instance().find(kind))
        return manifest->capabilities.statementErrorAbortsTransaction;
    return usesPostgresCompatibleSql(kind);
}

QString engineSavepointSql(DatabaseKind kind, const QString &name) {
    if (name.isEmpty())
        return {};
    const auto manifest = EngineRegistry::instance().find(kind);
    if (manifest && !manifest->capabilities.supportsSavepoints)
        return {};
    const QString style = manifest ? manifest->savepointStyle : QStringLiteral("standard");
    if (style == QLatin1String("none"))
        return {};
    if (style == QLatin1String("tsql"))
        return QStringLiteral("SAVE TRANSACTION ") + name;
    if (style == QLatin1String("db2"))
        return QStringLiteral("SAVEPOINT ") + name + QStringLiteral(" ON ROLLBACK RETAIN CURSORS");
    return QStringLiteral("SAVEPOINT ") + name;
}

QString engineRollbackToSavepointSql(DatabaseKind kind, const QString &name) {
    if (name.isEmpty())
        return {};
    const auto manifest = EngineRegistry::instance().find(kind);
    if (manifest && !manifest->capabilities.supportsSavepoints)
        return {};
    const QString style = manifest ? manifest->savepointStyle : QStringLiteral("standard");
    if (style == QLatin1String("none"))
        return {};
    if (style == QLatin1String("tsql"))
        return QStringLiteral("ROLLBACK TRANSACTION ") + name;
    return QStringLiteral("ROLLBACK TO SAVEPOINT ") + name;
}

QString engineReleaseSavepointSql(DatabaseKind kind, const QString &name) {
    if (name.isEmpty())
        return {};
    const auto manifest = EngineRegistry::instance().find(kind);
    if (manifest && (!manifest->capabilities.supportsSavepoints || !manifest->capabilities.supportsReleaseSavepoint))
        return {};
    const QString style = manifest ? manifest->savepointStyle : QStringLiteral("standard");
    if (style == QLatin1String("none") || style == QLatin1String("tsql") || style == QLatin1String("db2"))
        return {};
    return QStringLiteral("RELEASE SAVEPOINT ") + name;
}

} // namespace quesail
