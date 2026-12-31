// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/informix.hpp"
#include "quesail/metadata_cache.hpp"

#include <QSet>
#include <QString>
#include <QVariant>
#include <QVector>
#include <exception>
#include <stdexcept>

namespace quesail::jdbc_extras_detail {

inline void supplementGenericJdbcMetadataExtras(Database &db,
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
                               const std::optional<MetadataOracleSynonym> &synTarget = std::nullopt) {
        if (!roomLeft() || name.isEmpty()) return;
        const QString cleanSchema = schema.trimmed();
        const QString cleanName = name.trimmed();
        if (cleanName.isEmpty()) return;
        const QString sig = kind + QChar(0x1f) + cleanSchema + QChar(0x1f) + cleanName;
        if (seen.contains(sig)) return;
        seen.insert(sig);
        MetadataObject obj;
        obj.database = out.database;
        obj.schema = cleanSchema;
        obj.name = cleanName;
        obj.kind = kind;
        obj.type = type.trimmed();
        obj.comments = comments;
        obj.key = metadataObjectFingerprint(kind, cleanSchema, cleanName);
        if (synTarget)
            obj.oracleSynonym = *synTarget;
        out.objects.push_back(std::move(obj));
    };

    const auto runSafe = [&](const QString &sql, const QVector<QVariant> &params = {}) -> QueryResult {
        try {
            const auto res = params.isEmpty()
                ? db.execute(sql, limits, cancel)
                : db.executeBound(sql, params, limits, cancel);
            if (res.cancelled || isCancelled())
                throw std::runtime_error("JDBC metadata refresh cancelled");
            if (!res.error.isEmpty())
                return {};
            return res;
        } catch (const std::exception &) {
            if (isCancelled()) throw;
            return {};
        }
    };

    const auto k = p.driver;
    const QVector<QVariant> scopeParam = scope.isEmpty() ? QVector<QVariant>{} : QVector<QVariant>{scope};

    if (k == DatabaseKind::Db2) {
        const auto where = [&](const QString &col) { return scope.isEmpty() ? QString{} : QStringLiteral(" WHERE %1=?").arg(col); };
        for (const auto &r : runSafe(QStringLiteral("SELECT SEQSCHEMA, SEQNAME, COALESCE(REMARKS,'') FROM SYSCAT.SEQUENCES") + where(QStringLiteral("SEQSCHEMA")), scopeParam).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString(), {}, r.value(2).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT INDSCHEMA, INDNAME, TABNAME, COALESCE(REMARKS,'') FROM SYSCAT.INDEXES") + where(QStringLiteral("INDSCHEMA")), scopeParam).rows)
            addObject(QStringLiteral("index"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString(), r.value(3).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIGSCHEMA, TRIGNAME, TABNAME, COALESCE(REMARKS,'') FROM SYSCAT.TRIGGERS") + where(QStringLiteral("TRIGSCHEMA")), scopeParam).rows)
            addObject(QStringLiteral("trigger"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString(), r.value(3).toString());
        const QString aliasSql = QStringLiteral("SELECT TABSCHEMA, TABNAME, BASE_TABSCHEMA, BASE_TABNAME, COALESCE(REMARKS,'') FROM SYSCAT.TABLES WHERE TYPE='A'") +
                                 (scope.isEmpty() ? QString{} : QStringLiteral(" AND TABSCHEMA=?"));
        for (const auto &r : runSafe(aliasSql, scopeParam).rows) {
            const QString tSchema = r.value(2).toString().trimmed();
            const QString tName = r.value(3).toString().trimmed();
            std::optional<MetadataOracleSynonym> syn;
            if (!tName.isEmpty()) syn = MetadataOracleSynonym{tSchema, tName, false};
            addObject(QStringLiteral("synonym"), r.value(0).toString(), r.value(1).toString(), {}, r.value(4).toString(), syn);
        }
        for (const auto &r : runSafe(QStringLiteral("SELECT TBSPACE FROM SYSCAT.TABLESPACES ORDER BY TBSPACE")).rows)
            addObject(QStringLiteral("tablespace"), {}, r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT ROLENAME FROM SYSCAT.ROLES ORDER BY ROLENAME")).rows)
            addObject(QStringLiteral("role"), {}, r.value(0).toString());
        return;
    }

    if (k == DatabaseKind::SapHana) {
        const auto where = [&](const QString &col) { return scope.isEmpty() ? QString{} : QStringLiteral(" WHERE %1=?").arg(col); };
        for (const auto &r : runSafe(QStringLiteral("SELECT SCHEMA_NAME, SEQUENCE_NAME FROM SYS.SEQUENCES") + where(QStringLiteral("SCHEMA_NAME")), scopeParam).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT SCHEMA_NAME, INDEX_NAME, TABLE_NAME FROM SYS.INDEXES") + where(QStringLiteral("SCHEMA_NAME")), scopeParam).rows)
            addObject(QStringLiteral("index"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT SCHEMA_NAME, TRIGGER_NAME, SUBJECT_TABLE_NAME FROM SYS.TRIGGERS") + where(QStringLiteral("SCHEMA_NAME")), scopeParam).rows)
            addObject(QStringLiteral("trigger"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT SCHEMA_NAME, SYNONYM_NAME, OBJECT_SCHEMA, OBJECT_NAME FROM SYS.SYNONYMS") + where(QStringLiteral("SCHEMA_NAME")), scopeParam).rows) {
            const QString tSchema = r.value(2).toString().trimmed();
            const QString tName = r.value(3).toString().trimmed();
            std::optional<MetadataOracleSynonym> syn;
            if (!tName.isEmpty()) syn = MetadataOracleSynonym{tSchema, tName, false};
            addObject(QStringLiteral("synonym"), r.value(0).toString(), r.value(1).toString(), {}, {}, syn);
        }
        return;
    }

    if (isH2Family(k)) {
        const QString seqSchema = scope.isEmpty() ? QString{} : QStringLiteral(" WHERE SEQUENCE_SCHEMA=?");
        const QString tblSchema = scope.isEmpty() ? QString{} : QStringLiteral(" WHERE TABLE_SCHEMA=?");
        const QString idxSchema = scope.isEmpty() ? QString{} : QStringLiteral(" WHERE INDEX_SCHEMA=?");
        for (const auto &r : runSafe(QStringLiteral("SELECT SEQUENCE_SCHEMA, SEQUENCE_NAME FROM INFORMATION_SCHEMA.SEQUENCES") + seqSchema, scopeParam).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT INDEX_SCHEMA, INDEX_NAME, TABLE_NAME FROM INFORMATION_SCHEMA.INDEXES") + idxSchema, scopeParam).rows)
            addObject(QStringLiteral("index"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIGGER_SCHEMA, TRIGGER_NAME, TABLE_NAME FROM INFORMATION_SCHEMA.TRIGGERS") + tblSchema, scopeParam).rows)
            addObject(QStringLiteral("trigger"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        return;
    }

    if (k == DatabaseKind::HsqlDb) {
        const QString seqWhere = scope.isEmpty() ? QString{} : QStringLiteral(" WHERE SEQUENCE_SCHEMA=?");
        const QString trgWhere = scope.isEmpty() ? QString{} : QStringLiteral(" WHERE TRIGGER_SCHEMA=?");
        for (const auto &r : runSafe(QStringLiteral("SELECT SEQUENCE_SCHEMA, SEQUENCE_NAME FROM INFORMATION_SCHEMA.SEQUENCES") + seqWhere, scopeParam).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIGGER_SCHEMA, TRIGGER_NAME, EVENT_OBJECT_TABLE FROM INFORMATION_SCHEMA.TRIGGERS") + trgWhere, scopeParam).rows)
            addObject(QStringLiteral("trigger"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        return;
    }

    if (k == DatabaseKind::Derby) {
        const QString where = scope.isEmpty() ? QString{} : QStringLiteral(" WHERE s.SCHEMANAME=?");
        for (const auto &r : runSafe(QStringLiteral("SELECT s.SCHEMANAME, q.SEQUENCENAME FROM SYS.SYSSEQUENCES q JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=q.SCHEMAID") + where, scopeParam).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT s.SCHEMANAME, tr.TRIGGERNAME, t.TABLENAME FROM SYS.SYSTRIGGERS tr JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=tr.SCHEMAID JOIN SYS.SYSTABLES t ON t.TABLEID=tr.TABLEID") + where, scopeParam).rows)
            addObject(QStringLiteral("trigger"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        return;
    }

    if (usesInformixObjectCatalog(k)) {
        const QString ownerFilter = scope.isEmpty() ? QString{} : QStringLiteral(" AND t.owner=?");
        for (const auto &r : runSafe(QStringLiteral("SELECT t.owner, t.tabname FROM systables t WHERE t.tabtype='Q' AND t.tabid>=100") + ownerFilter, scopeParam).rows)
            addObject(QStringLiteral("sequence"), r.value(0).toString(), r.value(1).toString());
        const QString synSql = QStringLiteral(
            "SELECT t.owner, t.tabname, COALESCE(bt.owner, s.owner), COALESCE(bt.tabname, s.tabname), "
            "CASE WHEN s.servername IS NOT NULL AND s.servername<>'' THEN 1 ELSE 0 END "
            "FROM systables t JOIN syssyntable s ON s.tabid=t.tabid "
            "LEFT JOIN systables bt ON bt.tabid=s.btabid "
            "WHERE t.tabtype IN ('S','P') AND t.tabid>=100") + ownerFilter;
        for (const auto &r : runSafe(synSql, scopeParam).rows) {
            const QString tSchema = r.value(2).toString().trimmed();
            const QString tName = r.value(3).toString().trimmed();
            const bool remote = r.value(4).toInt() == 1;
            std::optional<MetadataOracleSynonym> syn;
            if (!tName.isEmpty() || remote) syn = MetadataOracleSynonym{tSchema, tName, remote};
            addObject(QStringLiteral("synonym"), r.value(0).toString(), r.value(1).toString(), {}, {}, syn);
        }
        const QString trgSql = QStringLiteral(
            "SELECT t.owner, tr.trigname, t.tabname FROM systriggers tr "
            "JOIN systables t ON t.tabid=tr.tabid WHERE t.tabid>=100") + ownerFilter;
        for (const auto &r : runSafe(trgSql, scopeParam).rows)
            addObject(QStringLiteral("trigger"), r.value(0).toString(), r.value(1).toString(), r.value(2).toString());
        return;
    }

    if (k == DatabaseKind::Firebird) {
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$GENERATOR_NAME) FROM RDB$GENERATORS WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 ORDER BY 1")).rows)
            addObject(QStringLiteral("sequence"), {}, r.value(0).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$INDEX_NAME), TRIM(RDB$RELATION_NAME) FROM RDB$INDICES WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 ORDER BY 1")).rows)
            addObject(QStringLiteral("index"), {}, r.value(0).toString(), r.value(1).toString());
        for (const auto &r : runSafe(QStringLiteral("SELECT TRIM(RDB$TRIGGER_NAME), TRIM(RDB$RELATION_NAME) FROM RDB$TRIGGERS WHERE COALESCE(RDB$SYSTEM_FLAG, 0)=0 ORDER BY 1")).rows)
            addObject(QStringLiteral("trigger"), {}, r.value(0).toString(), r.value(1).toString());
    }
}

} // namespace quesail::jdbc_extras_detail
