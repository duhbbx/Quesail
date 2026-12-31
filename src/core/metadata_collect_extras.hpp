// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/metadata_cache.hpp"

#include <QSet>
#include <QString>
#include <QVariant>
#include <QVector>
#include <exception>
#include <stdexcept>

namespace quesail::metadata_extras_detail {

inline void supplementClusterAndDdlObjects(Database &db,
                                           const ConnectionProfile &p,
                                           MetadataSnapshot &out,
                                           const Cancellation &cancel) {
    const auto isCancelled = [&] { return cancel && cancel->load(); };
    const auto roomLeft = [&] { return out.objects.size() < 20000; };
    const QueryLimits limits{2048, 2 * 1024 * 1024, 1024};

    QSet<QString> seen;
    for (const auto &existing : out.objects)
        seen.insert(existing.kind + QChar(0x1f) + existing.schema + QChar(0x1f) + existing.name);

    const auto addObject = [&](const QString &kind, const QString &name, const QString &oidKey = {}) {
        if (!roomLeft()) return;
        const QString clean = name.trimmed();
        if (clean.isEmpty()) return;
        const QString sig = kind + QChar(0x1f) + QChar(0x1f) + clean;
        if (seen.contains(sig)) return;
        seen.insert(sig);
        MetadataObject obj;
        obj.database = out.database;
        obj.kind = kind;
        obj.name = clean;
        obj.key = metadataObjectFingerprint(kind, {}, oidKey.isEmpty() ? clean : oidKey);
        out.objects.push_back(std::move(obj));
    };

    const auto runSafe = [&](const QString &sql) -> QueryResult {
        try {
            const auto res = db.execute(sql, limits, cancel);
            if (res.cancelled || isCancelled())
                throw std::runtime_error("metadata refresh cancelled");
            if (!res.error.isEmpty())
                return {};
            return res;
        } catch (const std::exception &) {
            if (isCancelled()) throw;
            return {};
        }
    };

    if (usesNativePostgres(p.driver)) {
        for (const auto &r : runSafe(QStringLiteral("SELECT pubname, oid::text FROM pg_catalog.pg_publication ORDER BY pubname")).rows)
            addObject(QStringLiteral("publication"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT subname, oid::text FROM pg_catalog.pg_subscription ORDER BY subname")).rows)
            addObject(QStringLiteral("subscription"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT spcname, oid::text FROM pg_catalog.pg_tablespace ORDER BY spcname")).rows)
            addObject(QStringLiteral("tablespace"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT rolname, oid::text FROM pg_catalog.pg_roles ORDER BY rolname")).rows)
            addObject(QStringLiteral("role"), r.value(0).toString(), r.value(1).toString());
        return;
    }

    if (usesOracleSql(p.driver) || p.driver == DatabaseKind::Dameng) {
        for (const auto &r : runSafe(QStringLiteral("SELECT tablespace_name FROM user_tablespaces ORDER BY tablespace_name")).rows)
            addObject(QStringLiteral("tablespace"), r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT role FROM session_roles ORDER BY role")).rows)
            addObject(QStringLiteral("role"), r.value(0).toString());
        return;
    }

    if (isMySqlFamily(p.driver)) {
        for (const auto &r : runSafe(QStringLiteral("SELECT DISTINCT tablespace_name FROM information_schema.files WHERE tablespace_name IS NOT NULL AND tablespace_name<>'' ORDER BY tablespace_name")).rows)
            addObject(QStringLiteral("tablespace"), r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT CONCAT('''', user, '''@''', host, '''') FROM mysql.user ORDER BY user, host")).rows)
            addObject(QStringLiteral("mysqlAccount"), r.value(0).toString());
        return;
    }

    if (p.driver == DatabaseKind::SQLServer) {
        for (const auto &r : runSafe(QStringLiteral("SELECT name COLLATE DATABASE_DEFAULT FROM sys.database_principals WHERE type IN ('R','A') ORDER BY name")).rows)
            addObject(QStringLiteral("role"), r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT name COLLATE DATABASE_DEFAULT FROM sys.partition_functions ORDER BY name")).rows)
            addObject(QStringLiteral("partitionFunction"), r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT name COLLATE DATABASE_DEFAULT FROM sys.partition_schemes ORDER BY name")).rows)
            addObject(QStringLiteral("partitionScheme"), r.value(0).toString());
    }
}

} // namespace quesail::metadata_extras_detail
