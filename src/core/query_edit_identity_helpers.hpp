// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "postgres_catalog_names.hpp"
#include "postgres_catalog_version.hpp"
#include "quesail/metadata_capabilities.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"

#include <QString>
#include <QStringList>
#include <QVariant>

namespace quesail::query_edit_identity_detail {

inline void setIdentityDiagnostic(QString *diagnostic, const QString &message) {
    if (!diagnostic || message.isEmpty())
        return;
    *diagnostic = message.simplified().left(240);
}

inline QString appendIdentityDiagnostic(const QString &base, const QString &diagnostic) {
    const QString detail = diagnostic.simplified().left(240);
    if (detail.isEmpty())
        return base;
    return QStringLiteral("%1 (%2)").arg(base, detail);
}

inline QString db2EditTableIdentity(Database &database,
                                    const CatalogNode &node,
                                    const Cancellation &cancel,
                                    QString *diagnostic = nullptr) {
    if (node.schema.isEmpty() || node.object.isEmpty() ||
        isSystemCatalogNode(DatabaseKind::Db2, node))
        return {};
    const auto result = database.executeBound(
        QStringLiteral(
            "SELECT CURRENT SERVER,TABLEID,COALESCE(TBSPACEID,0),CHAR(CREATE_TIME) "
            "FROM SYSCAT.TABLES "
            "WHERE RTRIM(TABSCHEMA)=? AND TABNAME=? AND TYPE='T' AND OWNERTYPE<>'S'"),
        {node.schema, node.object}, {2, 8192, 1024}, cancel);
    if (!result.error.isEmpty()) {
        setIdentityDiagnostic(diagnostic, result.error);
        return {};
    }
    if (result.cancelled)
        return {};
    if (result.truncated || result.cellTruncated) {
        setIdentityDiagnostic(diagnostic, QStringLiteral("catalog identity query truncated"));
        return {};
    }
    if (result.rows.size() != 1 || result.rows.front().size() != 4)
        return {};
    const auto &row = result.rows.front();
    const QString server = row.value(0).toString().trimmed();
    const QString createTime = row.value(3).toString();
    if (server.isEmpty() || row.value(1).isNull() ||
        row.value(2).isNull() || createTime.isEmpty())
        return {};
    return server + QLatin1Char('/') + row.value(1).toString() +
           QLatin1Char('/') + row.value(2).toString() +
           QLatin1Char('/') + createTime;
}

inline QString postgresFamilyEditTableIdentity(Database &database,
                                               const CatalogNode &node,
                                               const Cancellation &cancel,
                                               DatabaseKind driver,
                                               QString *diagnostic = nullptr) {
    if (node.database.isEmpty() || node.schema.isEmpty() ||
        node.object.isEmpty() || isSystemCatalogNode(driver, node))
        return {};
    const PostgresCatalogNames names(driver);
    const bool gaussCatalog = usesGaussCatalog(driver);
    const bool checkRelIsShared = usesPostgresDatabaseCatalogJdbc(driver) ||
                                  driver == DatabaseKind::HighGo ||
                                  usesPostgresCoordinator(driver);
    const auto pgCaps = resolveMetadataCapabilities(driver, database.serverVersion());
    const bool wantPartitionFlag = !gaussCatalog && checkRelIsShared &&
                                   (!pgCaps.version.valid || pgCaps.version.atLeast(10));

    const auto runIdentityQuery = [&](bool includeRelIsPartition) {
        QString sql = QStringLiteral("SELECT d.oid::text,n.oid::text,c.oid::text,");
        if (gaussCatalog) {
            sql += QStringLiteral("COALESCE(") + names.object(QStringLiteral("relation_filenode")) +
                   QStringLiteral("(c.oid),0)::text,c.reltype::text,c.parttype::text ");
        } else {
            sql += names.object(QStringLiteral("relation_filenode")) +
                   QStringLiteral("(c.oid)::text,c.reltype::text ");
        }
        sql += QStringLiteral("FROM ") + names.object(QStringLiteral("class")) +
               QStringLiteral(" c JOIN ") + names.object(QStringLiteral("namespace")) +
               QStringLiteral(" n ON n.oid=c.relnamespace JOIN ") +
               names.object(QStringLiteral("database")) +
               QStringLiteral(" d ON d.datname=") +
               names.builtin(QStringLiteral("current_database")) +
               QStringLiteral("() ");
        sql += usesPostgresJdbcBindings(driver)
            ? QStringLiteral("WHERE d.datname=? AND n.nspname=? AND c.relname=? AND c.relkind='r' ")
            : QStringLiteral("WHERE d.datname=$1 AND n.nspname=$2 AND c.relname=$3 AND c.relkind='r' ");
        sql += QStringLiteral("AND c.relpersistence IN ('p','u') ");
        if (driver == DatabaseKind::Cloudberry) {
            sql += QStringLiteral(
                "AND c.relam=(SELECT oid FROM pg_catalog.pg_am WHERE amname='heap' AND amtype='t') ");
        }
        if (gaussCatalog) {
            // Avoid correlated FROM unnest(c.reloptions), which fails on PG 9.2-based Gauss kernels,
            // and use a non-empty COALESCE fallback so Oracle compatibility ('' IS NULL) stays safe.
            sql += QStringLiteral(
                "AND c.parttype IN ('n','p','s') AND NOT c.relisshared "
                "AND (c.reloptions IS NULL OR NOT ("
                "',' || COALESCE(pg_catalog.array_to_string(c.reloptions, ','), 'none') || ',' LIKE '%,orientation=%' "
                "AND ',' || COALESCE(pg_catalog.array_to_string(c.reloptions, ','), 'none') || ',' NOT LIKE '%,orientation=row,%'"
                ")) ");
        } else if (checkRelIsShared) {
            sql += includeRelIsPartition
                ? QStringLiteral("AND NOT c.relisshared AND NOT c.relispartition ")
                : QStringLiteral("AND NOT c.relisshared ");
        }
        sql += QStringLiteral("AND (NOT EXISTS (SELECT 1 FROM ") +
               names.object(QStringLiteral("inherits")) +
               QStringLiteral(" i WHERE i.inhparent=c.oid OR i.inhrelid=c.oid)");
        if (driver == DatabaseKind::TimescaleDb) {
            sql += QStringLiteral(
                " OR EXISTS (SELECT 1 FROM timescaledb_information.hypertables h "
                "WHERE h.hypertable_schema=n.nspname AND h.hypertable_name=c.relname)");
        }
        sql += QLatin1Char(')');
        return database.executeBound(sql, {node.database, node.schema, node.object},
                                     {2, 8192, 1024}, cancel);
    };

    auto result = runIdentityQuery(wantPartitionFlag);
    if (wantPartitionFlag && !result.cancelled && !(cancel && cancel->load()) &&
        !result.error.isEmpty() &&
        result.error.contains(QStringLiteral("relispartition"), Qt::CaseInsensitive)) {
        result = runIdentityQuery(false);
    }
    if (!result.error.isEmpty()) {
        setIdentityDiagnostic(diagnostic, result.error);
        return {};
    }
    if (result.cancelled)
        return {};
    if (result.truncated || result.cellTruncated) {
        setIdentityDiagnostic(diagnostic, QStringLiteral("catalog identity query truncated"));
        return {};
    }
    if (result.rows.size() != 1)
        return {};
    const auto &row = result.rows.front();
    if (row.size() != 5 && !(gaussCatalog && row.size() == 6))
        return {};
    const QString partType = (gaussCatalog && row.size() == 6)
        ? row.value(5).toString().trimmed()
        : QStringLiteral("n");
    const bool allowZeroFilenode = gaussCatalog &&
        (partType == QLatin1String("p") || partType == QLatin1String("s"));
    QStringList identity;
    for (int i = 0; i < 5; ++i) {
        bool ok = false;
        const auto id = row.value(i).toUInt(&ok);
        if (!ok || (id == 0 && !(i == 3 && allowZeroFilenode)))
            return {};
        identity << QString::number(id);
    }
    return identity.join(QLatin1Char('/'));
}

} // namespace quesail::query_edit_identity_detail
