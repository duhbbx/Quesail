// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/metadata_cache.hpp"

#include <QHash>
#include <QPair>
#include <QString>
#include <QVariant>
#include <QVector>
#include <exception>

namespace quesail::jdbc_gauss_detail {

inline void ensureGaussJdbcConfiguredDatabase(const ConnectionProfile &profile,
                                              const CatalogNode &parent,
                                              QVector<CatalogNode> &nodes) {
    QString configured = profile.database.trimmed();
    if (configured.isEmpty() && !profile.jdbcConnectionUrl.trimmed().isEmpty()) {
        const auto parsed = parseJdbcConnectionUrl(profile.jdbcConnectionUrl, profile.driver);
        if (parsed.valid)
            configured = parsed.database.trimmed();
    }
    if (configured.isEmpty())
        return;
    for (const auto &existing : nodes) {
        if (existing.kind == QLatin1String("database") &&
            (existing.name == configured || existing.database == configured))
            return;
    }
    CatalogNode logical = parent;
    logical.kind = QStringLiteral("database");
    logical.name = configured;
    logical.database = configured;
    logical.schema.clear();
    logical.object.clear();
    logical.key.clear();
    logical.expandable = true;
    nodes.push_back(std::move(logical));
}

inline bool tryLoadGaussJdbcSchemas(Database &db,
                                    const CatalogNode &parent,
                                    const QString &database,
                                    CatalogResult &out,
                                    const Cancellation &cancel) {
    try {
        const auto rows = db.execute(
            QStringLiteral(
                "SELECT nspname, pg_catalog.obj_description(oid,'pg_namespace') FROM pg_catalog.pg_namespace "
                "WHERE nspname NOT LIKE 'pg_temp_%' AND nspname NOT LIKE 'pg_toast_temp_%' "
                "ORDER BY nspname"),
            {10000, 4 * 1024 * 1024, 4096}, cancel);
        if (rows.cancelled || (cancel && cancel->load())) {
            out.cancelled = true;
            return true;
        }
        if (!rows.error.isEmpty() || rows.rows.isEmpty())
            return false;
        out.truncated |= rows.truncated || rows.cellTruncated;
        for (const auto &row : rows.rows) {
            const QString name = row.value(0).toString();
            if (name.isEmpty())
                continue;
            CatalogNode node = parent;
            node.kind = QStringLiteral("schema");
            node.name = name;
            node.database = database;
            node.schema = name;
            node.object.clear();
            node.detail.clear();
            node.comment = row.value(1).toString();
            node.expandable = true;
            out.nodes.push_back(std::move(node));
        }
        return true;
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
        return false;
    }
}

inline bool tryLoadGaussJdbcRelations(Database &db,
                                      const CatalogNode &parent,
                                      CatalogResult &out,
                                      const Cancellation &cancel) {
    const bool isTables = (parent.kind == QLatin1String("tables"));
    const bool isViews = (parent.kind == QLatin1String("views"));
    if (!isTables && !isViews)
        return false;
    const QueryLimits limits{10000, 8 * 1024 * 1024, 8192};
    const QVector<QVariant> params{parent.schema};
    const auto run = [&](const QString &sql) -> QueryResult {
        return db.executeBound(sql, params, limits, cancel);
    };
    try {
        QueryResult rows;
        if (isTables) {
            rows = run(QStringLiteral(
                "SELECT c.relname, "
                "CASE WHEN c.relkind='f' THEN 'FOREIGN TABLE' "
                "WHEN c.relkind='p' OR c.parttype IN ('p','s') THEN 'PARTITIONED TABLE' "
                "ELSE 'TABLE' END, "
                "pg_catalog.obj_description(c.oid,'pg_class') "
                "FROM pg_catalog.pg_class c "
                "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                "WHERE n.nspname=? AND c.relkind IN ('r','p','f') "
                "ORDER BY c.relname"));
            if (!rows.cancelled && !(cancel && cancel->load()) && !rows.error.isEmpty()) {
                rows = run(QStringLiteral(
                    "SELECT c.relname, "
                    "CASE c.relkind WHEN 'f' THEN 'FOREIGN TABLE' "
                    "WHEN 'p' THEN 'PARTITIONED TABLE' ELSE 'TABLE' END, "
                    "pg_catalog.obj_description(c.oid,'pg_class') "
                    "FROM pg_catalog.pg_class c "
                    "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                    "WHERE n.nspname=? AND c.relkind IN ('r','p','f') "
                    "ORDER BY c.relname"));
            }
        } else {
            rows = run(QStringLiteral(
                "SELECT c.relname, 'VIEW', pg_catalog.obj_description(c.oid,'pg_class') "
                "FROM pg_catalog.pg_class c "
                "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                "WHERE n.nspname=? AND c.relkind='v' "
                "ORDER BY c.relname"));
        }
        if (rows.cancelled || (cancel && cancel->load())) {
            out.cancelled = true;
            return true;
        }
        if (!rows.error.isEmpty())
            return false;
        out.truncated |= rows.truncated || rows.cellTruncated;
        const QString nodeKind = isViews ? QStringLiteral("view") : QStringLiteral("table");
        for (const auto &row : rows.rows) {
            const QString name = row.value(0).toString();
            if (name.isEmpty())
                continue;
            CatalogNode node = parent;
            node.kind = nodeKind;
            node.name = name;
            node.object = name;
            node.detail = row.value(1).toString();
            node.comment = row.value(2).toString();
            node.expandable = true;
            out.nodes.push_back(std::move(node));
        }
        return true;
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
        return false;
    }
}

inline void supplementGaussJdbcMetadataRelations(Database &db,
                                                 const QString &scope,
                                                 MetadataSnapshot &out,
                                                 QHash<QPair<QString, QString>, int> &relations,
                                                 const Cancellation &cancel) {
    try {
        const QString sql = QStringLiteral(
            "SELECT n.nspname, c.relname, "
            "CASE WHEN c.relkind='v' THEN 'view' ELSE 'table' END, "
            "pg_catalog.obj_description(c.oid,'pg_class') "
            "FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE c.relkind IN ('r','p','f','v') ") +
            (scope.isEmpty()
                 ? QStringLiteral(
                       "AND n.nspname NOT IN ('pg_catalog','information_schema','pg_toast') "
                       "AND n.nspname NOT LIKE 'pg_temp_%' ")
                 : QStringLiteral("AND n.nspname=? ")) +
            QStringLiteral("ORDER BY n.nspname, c.relname");
        const QVector<QVariant> params = scope.isEmpty() ? QVector<QVariant>{} : QVector<QVariant>{scope};
        const auto rows = db.executeBound(sql, params, {20000, 8 * 1024 * 1024, 8192}, cancel);
        if (rows.cancelled || (cancel && cancel->load()) || !rows.error.isEmpty())
            return;
        if (rows.truncated || rows.cellTruncated)
            out.tablesComplete = false;
        for (const auto &row : rows.rows) {
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            if (owner.isEmpty() || name.isEmpty())
                continue;
            if (const auto existing = relations.constFind({owner, name}); existing != relations.cend()) {
                auto &existingObj = out.objects[*existing];
                if (existingObj.comments.isEmpty()) {
                    const QString fetched = row.value(3).toString();
                    if (!fetched.isEmpty())
                        existingObj.comments = fetched;
                }
                continue;
            }
            MetadataObject object;
            object.database = out.database;
            object.schema = owner;
            object.name = name;
            object.kind = row.value(2).toString();
            object.key = object.kind + QLatin1Char(':') + owner + QLatin1Char(':') + name;
            object.comments = row.value(3).toString();
            relations.insert({owner, name}, int(out.objects.size()));
            out.objects.push_back(std::move(object));
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }
}

} // namespace quesail::jdbc_gauss_detail
