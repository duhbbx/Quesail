// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/metadata_cache.hpp"
#include "postgres_type_metadata.hpp"

#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QVariant>
#include <QVector>
#include <exception>
#include <stdexcept>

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

inline void supplementScopedPostgresMetadataSequences(Database &db,
                                                      DatabaseKind driver,
                                                      const QString &classTable,
                                                      const QString &namespaceTable,
                                                      const QString &objDescBuiltin,
                                                      const QString &sysSchema,
                                                      MetadataSnapshot &out,
                                                      const Cancellation &cancel) {
    try {
        QSet<QPair<QString, QString>> seen;
        for (const auto &obj : out.objects) {
            if (obj.kind == QLatin1String("sequence"))
                seen.insert({obj.schema, obj.name});
        }
        const QString relkindFilter = usesGaussJdbc(driver)
            ? QStringLiteral("c.relkind IN ('S','L')")
            : QStringLiteral("c.relkind='S'");
        const QString sql = QStringLiteral(
            "SELECT n.nspname, c.relname, %1(c.oid,'pg_class'), c.oid::text "
            "FROM %2 c JOIN %3 n ON n.oid=c.relnamespace "
            "WHERE %4 "
            "AND LOWER(n.nspname) NOT IN ('%5','information_schema','pg_toast') "
            "AND n.nspname NOT LIKE 'pg_temp_%' "
            "ORDER BY n.nspname, c.relname")
            .arg(objDescBuiltin, classTable, namespaceTable, relkindFilter, sysSchema);
        const auto rows = db.execute(sql, {4096, 4 * 1024 * 1024, 2048}, cancel);
        if (rows.cancelled || (cancel && cancel->load()) || !rows.error.isEmpty())
            return;
        for (const auto &row : rows.rows) {
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            if (owner.isEmpty() || name.isEmpty() || seen.contains({owner, name}))
                continue;
            seen.insert({owner, name});
            MetadataObject object;
            object.database = out.database;
            object.schema = owner;
            object.name = name;
            object.kind = QStringLiteral("sequence");
            object.comments = row.value(2).toString();
            const QString oid = row.value(3).toString();
            object.key = metadataObjectFingerprint(QStringLiteral("sequence"), owner, oid.isEmpty() ? name : oid);
            out.objects.push_back(std::move(object));
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }
}

struct ScopedPostgresCatalogMeta {
    QString classTable;
    QString namespaceTable;
    QString indexTable;
    QString triggerTable;
    QString typeTable;
    QString attributeTable;
    QString enumTable;
    QString databaseTable;
    QString procTable;
    QString objDescBuiltin;
    QString formatTypeBuiltin;
    QString hasDbPrivBuiltin;
    QString sysSchema;
};

inline QString normalizePgSynonymSchema(QString raw) {
    raw = raw.trimmed();
    if (raw.startsWith(QLatin1Char('{')) && raw.endsWith(QLatin1Char('}')))
        raw = raw.mid(1, raw.size() - 2);
    const int comma = raw.indexOf(QLatin1Char(','));
    if (comma >= 0)
        raw = raw.left(comma);
    raw = raw.trimmed();
    if (raw.size() >= 2 && raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"')))
        raw = raw.mid(1, raw.size() - 2);
    return raw;
}

inline void supplementScopedPostgresMetadataExtras(Database &db,
                                                   DatabaseKind driver,
                                                   const ScopedPostgresCatalogMeta &meta,
                                                   MetadataSnapshot &out,
                                                   const Cancellation &cancel) {
    const auto isCancelled = [&] { return cancel && cancel->load(); };
    const auto roomLeft = [&] { return out.objects.size() < 20000; };
    const QueryLimits limits{4096, 4 * 1024 * 1024, 2048};
    const auto execSafe = [&](const QString &sql) -> QueryResult {
        try {
            const auto r = db.execute(sql, limits, cancel);
            if (r.cancelled || isCancelled())
                throw std::runtime_error("JDBC metadata refresh cancelled");
            if (!r.error.isEmpty())
                return {};
            return r;
        } catch (const std::exception &) {
            if (isCancelled()) throw;
            return {};
        }
    };
    const auto addUnique = [&](QSet<QString> &seen, MetadataObject obj) {
        if (!roomLeft() || obj.name.isEmpty()) return;
        const QString sig = obj.kind + QChar(0x1f) + obj.schema + QChar(0x1f) + obj.packageName + QChar(0x1f) + obj.name;
        if (seen.contains(sig)) return;
        seen.insert(sig);
        out.objects.push_back(std::move(obj));
    };
    QSet<QString> seen;
    for (const auto &existing : out.objects)
        seen.insert(existing.kind + QChar(0x1f) + existing.schema + QChar(0x1f) + existing.packageName + QChar(0x1f) + existing.name);

    const QString nonSysSchema = QStringLiteral(
        "LOWER(n.nspname) NOT IN ('%1','information_schema','pg_toast') "
        "AND n.nspname NOT LIKE 'pg_temp_%'").arg(meta.sysSchema);

    // 1. Sequences
    supplementScopedPostgresMetadataSequences(
        db, driver, meta.classTable, meta.namespaceTable,
        meta.objDescBuiltin, meta.sysSchema, out, cancel);
    for (int i = 0; i < out.objects.size(); ++i) {
        const auto &existing = out.objects.at(i);
        if (existing.kind == QLatin1String("sequence"))
            seen.insert(existing.kind + QChar(0x1f) + existing.schema + QChar(0x1f) + existing.packageName + QChar(0x1f) + existing.name);
    }

    // 2. Databases
    if (roomLeft() && !isCancelled()) {
        const QString sql = QStringLiteral(
            "SELECT datname::text, oid::text FROM %1 "
            "WHERE datallowconn AND %2(oid,'CONNECT') ORDER BY datname")
            .arg(meta.databaseTable, meta.hasDbPrivBuiltin);
        for (const auto &row : execSafe(sql).rows) {
            const QString name = row.value(0).toString();
            const QString oid = row.value(1).toString();
            if (name.isEmpty()) continue;
            MetadataObject obj;
            obj.database = out.database;
            obj.kind = QStringLiteral("database");
            obj.name = name;
            obj.key = metadataObjectFingerprint(obj.kind, {}, oid.isEmpty() ? name : oid);
            addUnique(seen, std::move(obj));
        }
    }

    // 3. Indexes
    if (roomLeft() && !isCancelled()) {
        const QString sql = QStringLiteral(
            "SELECT n.nspname, c.relname, COALESCE(t.relname::text,''), c.oid::text "
            "FROM %1 c JOIN %2 n ON n.oid=c.relnamespace "
            "LEFT JOIN %3 i ON i.indexrelid=c.oid "
            "LEFT JOIN %1 t ON t.oid=i.indrelid "
            "WHERE c.relkind IN ('i','I') AND %4 "
            "ORDER BY n.nspname, c.relname")
            .arg(meta.classTable, meta.namespaceTable, meta.indexTable, nonSysSchema);
        for (const auto &row : execSafe(sql).rows) {
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            if (owner.isEmpty() || name.isEmpty()) continue;
            MetadataObject obj;
            obj.database = out.database;
            obj.schema = owner;
            obj.name = name;
            obj.kind = QStringLiteral("index");
            obj.type = row.value(2).toString();
            const QString oid = row.value(3).toString();
            obj.key = metadataObjectFingerprint(obj.kind, owner, oid.isEmpty() ? name : oid);
            addUnique(seen, std::move(obj));
        }
    }

    // 4. Triggers
    if (roomLeft() && !isCancelled()) {
        const QString sql = QStringLiteral(
            "SELECT n.nspname, t.tgname, c.relname, t.oid::text "
            "FROM %1 t JOIN %2 c ON c.oid=t.tgrelid "
            "JOIN %3 n ON n.oid=c.relnamespace "
            "WHERE NOT t.tgisinternal AND %4 "
            "ORDER BY n.nspname, t.tgname")
            .arg(meta.triggerTable, meta.classTable, meta.namespaceTable, nonSysSchema);
        for (const auto &row : execSafe(sql).rows) {
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            if (owner.isEmpty() || name.isEmpty()) continue;
            MetadataObject obj;
            obj.database = out.database;
            obj.schema = owner;
            obj.name = name;
            obj.kind = QStringLiteral("trigger");
            obj.type = row.value(2).toString();
            const QString oid = row.value(3).toString();
            obj.key = metadataObjectFingerprint(obj.kind, owner, oid.isEmpty() ? name : oid);
            addUnique(seen, std::move(obj));
        }
    }

    // 5. Custom types & domains (composite, enum, domain, range)
    if (roomLeft() && !isCancelled()) {
        QHash<QString, int> compositeRelIds;
        QHash<QString, int> enumTypeIds;
        const QString sql = QStringLiteral(
            "SELECT n.nspname, t.typname, t.typtype::text, t.oid::text, t.typrelid::text "
            "FROM %1 t JOIN %2 n ON n.oid=t.typnamespace "
            "LEFT JOIN %3 rc ON rc.oid=t.typrelid "
            "WHERE (t.typtype IN ('d','e','r') OR (t.typtype='c' AND rc.relkind='c')) AND %4 "
            "ORDER BY n.nspname, t.typname")
            .arg(meta.typeTable, meta.namespaceTable, meta.classTable, nonSysSchema);
        for (const auto &row : execSafe(sql).rows) {
            if (!roomLeft()) break;
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            const QString typtype = row.value(2).toString();
            const QString oid = row.value(3).toString();
            const QString relid = row.value(4).toString();
            if (owner.isEmpty() || name.isEmpty()) continue;
            const QString sig = QStringLiteral("type") + QChar(0x1f) + owner + QChar(0x1f) + QChar(0x1f) + name;
            if (seen.contains(sig)) continue;
            seen.insert(sig);
            MetadataObject obj;
            obj.database = out.database;
            obj.schema = owner;
            obj.name = name;
            obj.kind = QStringLiteral("type");
            if (typtype == QLatin1String("c"))
                obj.type = QString::fromLatin1(metadata_detail::postgresComposite);
            else if (typtype == QLatin1String("e"))
                obj.type = QString::fromLatin1(metadata_detail::postgresEnum);
            obj.key = metadataObjectFingerprint(obj.kind, owner, oid.isEmpty() ? name : oid);
            const int idx = int(out.objects.size());
            out.objects.push_back(std::move(obj));
            if (typtype == QLatin1String("c") && !relid.isEmpty())
                compositeRelIds.insert(relid, idx);
            else if (typtype == QLatin1String("e") && !oid.isEmpty())
                enumTypeIds.insert(oid, idx);
        }
        if (!compositeRelIds.isEmpty() && !isCancelled()) {
            const QString attrSql = QStringLiteral(
                "SELECT a.attrelid::text, a.attnum, a.attname::text, %1(a.atttypid, a.atttypmod) "
                "FROM %2 a JOIN %3 t ON t.typrelid=a.attrelid "
                "JOIN %4 n ON n.oid=t.typnamespace "
                "WHERE t.typtype='c' AND a.attnum>0 AND NOT a.attisdropped AND %5 "
                "ORDER BY a.attrelid, a.attnum")
                .arg(meta.formatTypeBuiltin, meta.attributeTable, meta.typeTable, meta.namespaceTable, nonSysSchema);
            for (const auto &row : execSafe(attrSql).rows) {
                const auto it = compositeRelIds.constFind(row.value(0).toString());
                if (it == compositeRelIds.cend()) continue;
                out.objects[*it].columns.push_back(MetadataColumn{
                    row.value(2).toString(), row.value(3).toString(), {}, row.value(1).toInt()});
            }
        }
        if (!enumTypeIds.isEmpty() && !isCancelled()) {
            QHash<QString, int> enumOrdinals;
            const QString enumSql = QStringLiteral(
                "SELECT e.enumtypid::text, e.enumlabel::text "
                "FROM %1 e JOIN %2 t ON t.oid=e.enumtypid "
                "JOIN %3 n ON n.oid=t.typnamespace "
                "WHERE t.typtype='e' AND %4 "
                "ORDER BY e.enumtypid, e.enumsortorder")
                .arg(meta.enumTable, meta.typeTable, meta.namespaceTable, nonSysSchema);
            for (const auto &row : execSafe(enumSql).rows) {
                const QString tid = row.value(0).toString();
                const auto it = enumTypeIds.constFind(tid);
                if (it == enumTypeIds.cend()) continue;
                const int ord = ++enumOrdinals[tid];
                out.objects[*it].columns.push_back(MetadataColumn{
                    row.value(1).toString(), {}, {}, ord});
            }
        }
    }

    // 6. Synonyms (with target mapping)
    if (roomLeft() && !isCancelled() &&
        (usesGaussJdbc(driver) || driver == DatabaseKind::Kingbase || driver == DatabaseKind::UxDb)) {
        const QString synTable = driver == DatabaseKind::Kingbase ? QStringLiteral("sys_catalog.sys_synonym")
            : driver == DatabaseKind::UxDb ? QStringLiteral("ux_catalog.ux_synonym")
            : QStringLiteral("pg_catalog.pg_synonym");
        const QString sql = QStringLiteral(
            "SELECT n.nspname, s.synname, COALESCE(s.synobjschema::text,''), "
            "COALESCE(s.synobjname::text,''), s.oid::text "
            "FROM %1 s JOIN %2 n ON n.oid=s.synnamespace "
            "WHERE %3 ORDER BY n.nspname, s.synname")
            .arg(synTable, meta.namespaceTable, nonSysSchema);
        for (const auto &row : execSafe(sql).rows) {
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            if (owner.isEmpty() || name.isEmpty()) continue;
            MetadataObject obj;
            obj.database = out.database;
            obj.schema = owner;
            obj.name = name;
            obj.kind = QStringLiteral("synonym");
            const QString oid = row.value(4).toString();
            obj.key = metadataObjectFingerprint(obj.kind, owner, oid.isEmpty() ? name : oid);
            const QString targetSchema = normalizePgSynonymSchema(row.value(2).toString());
            const QString targetName = row.value(3).toString().trimmed();
            if (!targetName.isEmpty())
                obj.oracleSynonym = MetadataOracleSynonym{targetSchema, targetName, false};
            addUnique(seen, std::move(obj));
        }
    }

    // 7. Packages & package members (OpenGauss / GaussDB / Kingbase)
    const bool kingbase = driver == DatabaseKind::Kingbase;
    if (roomLeft() && !isCancelled() &&
        (driver == DatabaseKind::OpenGauss || driver == DatabaseKind::GaussDb || kingbase)) {
        const QString pkgTable = kingbase ? QStringLiteral("sys_catalog.sys_package")
                                          : QStringLiteral("pg_catalog.gs_package");
        const QString pkgNsTable = kingbase ? QStringLiteral("sys_catalog.sys_namespace")
                                            : QStringLiteral("pg_catalog.pg_namespace");
        const QString pkgSql = QStringLiteral(
            "SELECT n.nspname, k.pkgname, k.oid::text "
            "FROM %1 k JOIN %2 n ON n.oid=k.pkgnamespace "
            "WHERE LOWER(n.nspname) NOT IN ('sys_catalog','pg_catalog','information_schema') "
            "ORDER BY n.nspname, k.pkgname").arg(pkgTable, pkgNsTable);
        for (const auto &row : execSafe(pkgSql).rows) {
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            if (owner.isEmpty() || name.isEmpty()) continue;
            MetadataObject obj;
            obj.database = out.database;
            obj.schema = owner;
            obj.name = name;
            obj.kind = QStringLiteral("package");
            const QString oid = row.value(2).toString();
            obj.key = metadataObjectFingerprint(obj.kind, owner, oid.isEmpty() ? name : oid);
            addUnique(seen, std::move(obj));
        }
        const QString memberSql = kingbase
            ? QStringLiteral(
                  "SELECT n.nspname, p.proname, p.prokind::text, p.oid::text, p.pronargs, p.pronargdefaults, "
                  "CASE WHEN p.provariadic<>0 THEN 1 ELSE 0 END, k.pkgname, %1(p.prorettype,NULL) "
                  "FROM %2 p JOIN sys_catalog.sys_package k ON k.pkgnamespace=p.pronamespace "
                  "AND (p.oid=ANY(k.pkgspecfuncs) OR p.oid=ANY(k.pkgbodyfuncs)) "
                  "JOIN %3 n ON n.oid=k.pkgnamespace "
                  "WHERE p.prokind IN ('f','p') AND LOWER(n.nspname) NOT IN ('sys_catalog','pg_catalog','information_schema') "
                  "ORDER BY n.nspname, k.pkgname, p.proname")
                  .arg(meta.formatTypeBuiltin, meta.procTable, pkgNsTable)
            : QStringLiteral(
                  "SELECT n.nspname, p.proname, p.prokind::text, p.oid::text, p.pronargs, p.pronargdefaults, "
                  "CASE WHEN p.provariadic<>0 THEN 1 ELSE 0 END, k.pkgname, %1(p.prorettype,NULL) "
                  "FROM %2 p JOIN pg_catalog.gs_package k ON k.oid=p.propackageid "
                  "JOIN %3 n ON n.oid=k.pkgnamespace "
                  "WHERE p.propackageid<>0 AND p.prokind IN ('f','p') "
                  "AND LOWER(n.nspname) NOT IN ('pg_catalog','information_schema') "
                  "ORDER BY n.nspname, k.pkgname, p.proname")
                  .arg(meta.formatTypeBuiltin, meta.procTable, pkgNsTable);
        for (const auto &row : execSafe(memberSql).rows) {
            const QString owner = row.value(0).toString();
            const QString name = row.value(1).toString();
            const QString oid = row.value(3).toString();
            const QString pkgName = row.value(7).toString();
            if (owner.isEmpty() || name.isEmpty() || pkgName.isEmpty()) continue;
            const bool isProc = row.value(2).toString() == QLatin1String("p");
            MetadataObject obj;
            obj.database = out.database;
            obj.schema = owner;
            obj.name = name;
            obj.packageName = pkgName;
            obj.kind = isProc ? QStringLiteral("package_procedure") : QStringLiteral("package_function");
            obj.routineKind = isProc ? sql::compiler::RoutineKind::Procedure : sql::compiler::RoutineKind::Scalar;
            obj.maxArgs = row.value(4).toInt();
            obj.minArgs = qMax(0, obj.maxArgs - row.value(5).toInt());
            obj.variadic = row.value(6).toBool();
            obj.type = row.value(8).toString();
            obj.key = metadataObjectFingerprint(QStringLiteral("package_member"), owner, oid.isEmpty() ? name : oid);
            addUnique(seen, std::move(obj));
        }
    }

    // 8. Publications, subscriptions, tablespaces & roles
    const QString catPrefix = driver == DatabaseKind::Kingbase ? QStringLiteral("sys_")
        : driver == DatabaseKind::UxDb ? QStringLiteral("ux_") : QStringLiteral("pg_");
    const auto addGlobalCatalog = [&](const QString &kind, const QString &tableSuffix, const QString &nameCol) {
        if (!roomLeft() || isCancelled()) return;
        const QString sql = QStringLiteral("SELECT %1, oid::text FROM %2.%3%4 ORDER BY %1")
            .arg(nameCol, meta.sysSchema, catPrefix, tableSuffix);
        for (const auto &row : execSafe(sql).rows) {
            const QString name = row.value(0).toString();
            const QString oid = row.value(1).toString();
            if (name.isEmpty()) continue;
            MetadataObject obj; obj.database = out.database; obj.kind = kind; obj.name = name;
            obj.key = metadataObjectFingerprint(kind, {}, oid.isEmpty() ? name : oid);
            addUnique(seen, std::move(obj));
        }
    };
    addGlobalCatalog(QStringLiteral("publication"), QStringLiteral("publication"), QStringLiteral("pubname"));
    addGlobalCatalog(QStringLiteral("subscription"), QStringLiteral("subscription"), QStringLiteral("subname"));
    addGlobalCatalog(QStringLiteral("tablespace"), QStringLiteral("tablespace"), QStringLiteral("spcname"));
    addGlobalCatalog(QStringLiteral("role"), QStringLiteral("roles"), QStringLiteral("rolname"));
}

} // namespace quesail::jdbc_gauss_detail
