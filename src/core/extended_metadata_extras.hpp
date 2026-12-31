// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "postgres_type_metadata.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/metadata_cache.hpp"

#include <QSet>
#include <QString>
#include <QVariant>
#include <QVector>
#include <exception>
#include <stdexcept>

namespace quesail::extended_extras_detail {

inline QString quoteSqlLit(QString value) {
    if (value.contains(QChar::Null))
        return {};
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

inline void supplementExtendedMetadataExtras(Database &db,
                                               const ConnectionProfile &p,
                                               const QString &scope,
                                               MetadataSnapshot &out,
                                               const Cancellation &cancel) {
    const auto isCancelled = [&] { return cancel && cancel->load(); };
    const auto roomLeft = [&] { return out.objects.size() < 20000; };
    const QueryLimits limits{4096, 4 * 1024 * 1024, 2048};

    QSet<QString> seen;
    for (const auto &existing : out.objects)
        seen.insert(existing.kind + QChar(0x1f) + existing.schema + QChar(0x1f) + existing.name);

    const auto addObject = [&](const QString &kind,
                               const QString &schema,
                               const QString &name,
                               const QString &type = {},
                               const QString &comments = {},
                               const QString &oidKey = {}) -> MetadataObject * {
        if (!roomLeft()) return nullptr;
        const QString cleanSchema = schema.trimmed();
        const QString cleanName = name.trimmed();
        if (cleanName.isEmpty()) return nullptr;
        const QString sig = kind + QChar(0x1f) + cleanSchema + QChar(0x1f) + cleanName;
        if (seen.contains(sig)) return nullptr;
        seen.insert(sig);
        MetadataObject obj;
        obj.database = out.database;
        obj.schema = cleanSchema;
        obj.name = cleanName;
        obj.kind = kind;
        obj.type = type.trimmed();
        obj.comments = comments;
        obj.key = metadataObjectFingerprint(kind, cleanSchema, oidKey.isEmpty() ? cleanName : oidKey);
        out.objects.push_back(std::move(obj));
        return &out.objects.back();
    };

    const auto runSafe = [&](const QString &sql) -> QueryResult {
        try {
            const auto res = db.execute(sql, limits, cancel);
            if (res.cancelled || isCancelled())
                throw std::runtime_error("extended metadata refresh cancelled");
            if (!res.error.isEmpty())
                return {};
            return res;
        } catch (const std::exception &) {
            if (isCancelled()) throw;
            return {};
        }
    };

    const auto k = p.driver;
    const QString litScope = quoteSqlLit(scope);

    if (k == DatabaseKind::CockroachDb || k == DatabaseKind::YugabyteDb) {
        const QString nsExclude = QStringLiteral(
            "n.nspname NOT IN ('pg_catalog','information_schema','crdb_internal','pg_toast') "
            "AND n.nspname NOT LIKE 'pg_temp_%'");
        for (const auto &r : runSafe(QStringLiteral(
                 "SELECT n.nspname, c.relname, c.oid::text FROM pg_catalog.pg_class c "
                 "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                 "WHERE c.relkind='S' AND %1 ORDER BY n.nspname, c.relname").arg(nsExclude)).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString(), {}, {}, r.value(2).toString());

        for (const auto &r : runSafe(QStringLiteral(
                 "SELECT n.nspname, c.relname, COALESCE(t.relname::text,''), c.oid::text "
                 "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                 "LEFT JOIN pg_catalog.pg_index i ON i.indexrelid=c.oid "
                 "LEFT JOIN pg_catalog.pg_class t ON t.oid=i.indrelid "
                 "WHERE c.relkind IN ('i','I') AND %1 ORDER BY n.nspname, c.relname").arg(nsExclude)).rows)
            addObject(QStringLiteral("index"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString(), {}, r.value(3).toString());

        for (const auto &r : runSafe(QStringLiteral(
                 "SELECT n.nspname, t.tgname, c.relname, t.oid::text "
                 "FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid "
                 "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                 "WHERE NOT t.tgisinternal AND %1 ORDER BY n.nspname, t.tgname").arg(nsExclude)).rows)
            addObject(QStringLiteral("trigger"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString(), {}, r.value(3).toString());

        if (!litScope.isEmpty()) {
            const QString fnSql = QStringLiteral(
                "SELECT n.nspname, p.proname, p.prokind::text, p.oid::text, p.pronargs, p.pronargdefaults, "
                "CASE WHEN p.provariadic<>0 THEN 1 ELSE 0 END, pg_catalog.format_type(p.prorettype,NULL) "
                "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                "WHERE p.prokind IN ('f','p') AND n.nspname=%1 ORDER BY p.proname, p.oid").arg(litScope);
            for (const auto &r : runSafe(fnSql).rows) {
                const bool isProc = r.value(2).toString() == QLatin1String("p");
                const QString retType = r.value(7).toString();
                if (auto *obj = addObject(isProc ? QStringLiteral("procedure") : QStringLiteral("function"),
                                          r.value(0).toString(), r.value(1).toString(), retType, {}, r.value(3).toString())) {
                    obj->maxArgs = r.value(4).toInt();
                    obj->minArgs = qMax(0, obj->maxArgs - r.value(5).toInt());
                    obj->variadic = r.value(6).toBool();
                    if (isProc) obj->routineKind = sql::compiler::RoutineKind::Procedure;
                    else if (retType == QLatin1String("trigger")) obj->routineKind = sql::compiler::RoutineKind::TriggerFunction;
                    else obj->routineKind = sql::compiler::RoutineKind::Scalar;
                }
            }
        }
        for (const auto &r : runSafe(QStringLiteral(
                 "SELECT datname::text, oid::text FROM pg_catalog.pg_database WHERE datallowconn ORDER BY datname")).rows)
            addObject(QStringLiteral("database"), {}, r.value(0).toString(), {}, {}, r.value(1).toString());

        if (k == DatabaseKind::CockroachDb && !isCancelled()) {
            try {
                metadata_detail::appendPostgresTypeMetadata(out, scope, [&](const QString &sql, int rows) {
                    return db.execute(sql, {rows, 4 * 1024 * 1024, 4096}, cancel);
                });
            } catch (const std::exception &) {
                if (isCancelled()) throw;
            }
        }
        return;
    }

    if (k == DatabaseKind::Firebird) {
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$GENERATOR_NAME) FROM RDB$GENERATORS WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 ORDER BY 1")).rows)
            addObject(QStringLiteral("sequence"), {}, r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$INDEX_NAME), TRIM(RDB$RELATION_NAME) FROM RDB$INDICES WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 ORDER BY 1")).rows)
            addObject(QStringLiteral("index"), {}, r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$TRIGGER_NAME), TRIM(RDB$RELATION_NAME) FROM RDB$TRIGGERS WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 ORDER BY 1")).rows)
            addObject(QStringLiteral("trigger"), {}, r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$FIELD_NAME) FROM RDB$FIELDS WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 AND TRIM(TRAILING FROM RDB$FIELD_NAME) NOT LIKE 'RDB$%' ORDER BY 1")).rows)
            addObject(QStringLiteral("type"), {}, r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$PACKAGE_NAME) FROM RDB$PACKAGES WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 ORDER BY 1")).rows)
            addObject(QStringLiteral("package"), {}, r.value(0).toString());
        return;
    }

    if (k == DatabaseKind::DuckDb) {
        for (const auto &r : runSafe(QStringLiteral("SELECT schema_name, sequence_name FROM duckdb_sequences() WHERE NOT internal ORDER BY schema_name, sequence_name")).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT schema_name, index_name, table_name FROM duckdb_indexes() ORDER BY schema_name, index_name")).rows)
            addObject(QStringLiteral("index"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT schema_name, type_name FROM duckdb_types() WHERE NOT internal ORDER BY schema_name, type_name")).rows)
            addObject(QStringLiteral("type"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT schema_name, function_name, function_type FROM duckdb_functions() WHERE NOT internal AND function_type IN ('macro','table_macro','scalar') ORDER BY schema_name, function_name")).rows) {
            if (auto *obj = addObject(QStringLiteral("function"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString())) {
                obj->routineKind = r.value(2).toString() == QLatin1String("table_macro")
                    ? sql::compiler::RoutineKind::TableFunction : sql::compiler::RoutineKind::Scalar;
                obj->variadic = true;
                obj->maxArgs = 32;
            }
        }
        return;
    }

    if (k == DatabaseKind::ClickHouse) {
        for (const auto &r : runSafe(QStringLiteral("SELECT name FROM system.databases ORDER BY name")).rows)
            addObject(QStringLiteral("database"), {}, r.value(0).toString());
        if (!litScope.isEmpty()) {
            // Expose ClickHouse dictionaries as unresolved views so SELECT col FROM dict
            // produces zero false UnknownTable or UnknownColumn diagnostics.
            for (const auto &r : runSafe(QStringLiteral("SELECT name, comment FROM system.dictionaries WHERE database=%1 ORDER BY name").arg(litScope)).rows)
                addObject(QStringLiteral("view"), scope, r.value(0).toString(), QStringLiteral("dictionary"), r.value(1).toString());
        }
        for (const auto &r : runSafe(QStringLiteral("SELECT name FROM system.functions WHERE origin='SQLUserDefined' ORDER BY name")).rows) {
            if (auto *obj = addObject(QStringLiteral("function"), {}, r.value(0).toString())) {
                obj->variadic = true;
                obj->maxArgs = 32;
            }
        }
        return;
    }

    if (isAnalyticalMySql(k) || k == DatabaseKind::GBase8a) {
        for (const auto &r : runSafe(QStringLiteral("SELECT schema_name FROM information_schema.schemata ORDER BY schema_name")).rows)
            addObject(QStringLiteral("database"), {}, r.value(0).toString());
        if (!litScope.isEmpty()) {
            for (const auto &r : runSafe(QStringLiteral("SELECT table_schema, index_name, table_name FROM information_schema.statistics WHERE table_schema=%1 GROUP BY table_schema, table_name, index_name").arg(litScope)).rows)
                addObject(QStringLiteral("index"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        }
    }
}

} // namespace quesail::extended_extras_detail
