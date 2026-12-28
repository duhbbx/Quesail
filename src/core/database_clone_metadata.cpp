// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"
#include "database_clone_metadata_batch.hpp"

#include "quesail/i18n.hpp"
#include "quesail/sql_file_task.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>

namespace quesail::clone_internal {
namespace {

QueryLimits metaLimits() {
    QueryLimits lim;
    lim.maxRows = 100000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QueryLimits ddlLimits() {
    QueryLimits lim;
    lim.maxRows = 1000;
    lim.maxCellBytes = 1048576;
    lim.maxBytes = 64 * 1024 * 1024;
    return lim;
}

QString firstCellText(const QueryResult &r, int row = 0, int col = 0) {
    if (row < 0 || row >= int(r.rows.size()) || col < 0 || col >= int(r.rows[row].size()))
        return {};
    return r.rows[row][col].toString();
}

qint64 firstCellInt(const QueryResult &r, int row = 0, int col = 0, qint64 fallback = 0) {
    if (row < 0 || row >= int(r.rows.size()) || col < 0 || col >= int(r.rows[row].size()))
        return fallback;
    bool ok = false;
    const qint64 v = r.rows[row][col].toLongLong(&ok);
    return ok ? v : fallback;
}

QString showCreateDdl(Database &db, const QString &sql, int ddlColumn, const Cancellation &cancel) {
    const auto r = db.execute(sql, ddlLimits(), cancel);
    if (r.rows.isEmpty())
        return {};
    if (ddlColumn < int(r.rows[0].size()))
        return r.rows[0][ddlColumn].toString();
    return firstCellText(r, 0, int(r.rows[0].size()) - 1);
}

QString extractPgConstraintFkSql(const QString &tableRef, const QString &conName, const QString &conDef) {
    return QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 %3;")
        .arg(tableRef, conName, conDef);
}

QString normalizeSqliteCreateForSchema(const QString &sql, const QString &targetAttachAlias, const QString &objName, const QString &keyword) {
    // Rewrite CREATE [UNIQUE] TABLE/INDEX/VIEW/TRIGGER [IF NOT EXISTS] <name> -> <alias>.<name>
    const QString pattern = QStringLiteral("^(\\s*CREATE\\s+(?:UNIQUE\\s+)?(?:TEMP(?:ORARY)?\\s+)?%1\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?)(?:(?:\"[^\"]+\"|`[^`]+`|\\[[^\\]]+\\]|[A-Za-z_][A-Za-z0-9_$]*)\\s*\\.\\s*)?(?:\"[^\"]+\"|`[^`]+`|\\[[^\\]]+\\]|[A-Za-z_][A-Za-z0-9_$]*)")
                                .arg(keyword);
    QRegularExpression re(pattern, QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(sql);
    if (!m.hasMatch())
        return sql;
    const QString prefix = m.captured(1);
    const QString qualified = QStringLiteral("%1.%2").arg(targetAttachAlias, quoteIdent(objName, DatabaseKind::SQLite));
    return prefix + qualified + sql.mid(m.capturedLength());
}

void inspectMySqlBundle(Database &db, const DatabaseCloneRequest &req, CloneSourceBundle &bundle,
                        const Cancellation &cancel,
                        const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcScope = req.sourceScopeName();
    const CloneFamily fam = classifyCloneFamily(req.source.driver);
    const QString escScope = escapeSqlLiteral(srcScope);

    // DB charset / collation
    try {
        const auto cr = db.execute(
            QStringLiteral("SELECT DEFAULT_CHARACTER_SET_NAME, DEFAULT_COLLATION_NAME "
                           "FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = '%1'")
                .arg(escScope),
            metaLimits(), cancel);
        if (!cr.rows.isEmpty()) {
            bundle.charset = firstCellText(cr, 0, 0);
            bundle.collation = firstCellText(cr, 0, 1);
        }
    } catch (...) {
    }

    // Tables & Views
    const auto tr = db.execute(
        QStringLiteral("SELECT TABLE_NAME, TABLE_TYPE, COALESCE(TABLE_ROWS, 0), COALESCE(AUTO_INCREMENT, 0) "
                       "FROM information_schema.TABLES WHERE TABLE_SCHEMA = '%1' ORDER BY TABLE_NAME")
            .arg(escScope),
        metaLimits(), cancel);

    QStringList tableNames;
    QStringList viewNames;
    QHash<QString, qint64> estRows;
    QHash<QString, qint64> autoIncs;
    for (int i = 0; i < int(tr.rows.size()); ++i) {
        const QString name = firstCellText(tr, i, 0);
        const QString type = firstCellText(tr, i, 1).toUpper();
        if (type.contains(QStringLiteral("VIEW"))) {
            if (req.scope.includeViews)
                viewNames.push_back(name);
        } else if (shouldIncludeTable(req.scope, name)) {
            tableNames.push_back(name);
            estRows.insert(name, firstCellInt(tr, i, 2, 0));
            autoIncs.insert(name, firstCellInt(tr, i, 3, 0));
        }
    }

    // Fetch generated columns to exclude from INSERT column lists.
    QHash<QString, QStringList> writableCols;
    try {
        const auto colRes = db.execute(
            QStringLiteral("SELECT TABLE_NAME, COLUMN_NAME, COALESCE(EXTRA, '') "
                           "FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = '%1' "
                           "ORDER BY TABLE_NAME, ORDINAL_POSITION")
                .arg(escScope),
            metaLimits(), cancel);
        for (int i = 0; i < int(colRes.rows.size()); ++i) {
            const QString tname = firstCellText(colRes, i, 0);
            const QString cname = firstCellText(colRes, i, 1);
            const QString extra = firstCellText(colRes, i, 2).toUpper();
            if (extra.contains(QStringLiteral("GENERATED")))
                continue;
            writableCols[tname].push_back(cname);
        }
    } catch (...) {
    }

    const int totalSteps = int(tableNames.size()) + int(viewNames.size());
    int doneSteps = 0;
    for (const QString &tname : tableNames) {
        throwIfCancelled(cancel);
        CloneTableInfo ti;
        ti.name = tname;
        ti.estimatedRows = estRows.value(tname, 0);
        ti.autoIncrement = autoIncs.value(tname, 0);
        ti.insertColumns = writableCols.value(tname);
        try {
            ti.createDdl = showCreateDdl(
                db, QStringLiteral("SHOW CREATE TABLE %1").arg(qualifyObject(srcScope, tname, req.source.driver)),
                1, cancel);
        } catch (...) {
        }
        bundle.tables.push_back(ti);
        ++doneSteps;
        if (onProgress)
            onProgress(tname, doneSteps, qMax(1, totalSteps));
    }

    for (const QString &vname : viewNames) {
        throwIfCancelled(cancel);
        try {
            const QString ddl = showCreateDdl(
                db, QStringLiteral("SHOW CREATE VIEW %1").arg(qualifyObject(srcScope, vname, req.source.driver)),
                1, cancel);
            if (!ddl.isEmpty()) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::View;
                obj.name = vname;
                obj.ddl = ddl;
                bundle.views.push_back(obj);
            }
        } catch (...) {
        }
        ++doneSteps;
        if (onProgress)
            onProgress(vname, doneSteps, qMax(1, totalSteps));
    }

    if (fam == CloneFamily::AnalyticalMySql)
        return;

    if (req.scope.includeRoutines) {
        try {
            const auto rr = db.execute(
                QStringLiteral("SELECT ROUTINE_NAME, ROUTINE_TYPE FROM information_schema.ROUTINES "
                               "WHERE ROUTINE_SCHEMA = '%1' ORDER BY ROUTINE_TYPE, ROUTINE_NAME")
                    .arg(escScope),
                metaLimits(), cancel);
            for (int i = 0; i < int(rr.rows.size()); ++i) {
                throwIfCancelled(cancel);
                const QString name = firstCellText(rr, i, 0);
                const QString type = firstCellText(rr, i, 1).toUpper();
                try {
                    const QString ddl = showCreateDdl(
                        db, QStringLiteral("SHOW CREATE %1 %2").arg(type, qualifyObject(srcScope, name, req.source.driver)),
                        2, cancel);
                    if (!ddl.isEmpty()) {
                        CloneObjectDdl obj;
                        obj.kind = DatabaseCloneObjectKind::Routine;
                        obj.name = name;
                        obj.ddl = ddl;
                        bundle.routines.push_back(obj);
                    }
                } catch (...) {
                }
            }
        } catch (...) {
        }
    }

    if (req.scope.includeTriggers) {
        try {
            const auto tgr = db.execute(
                QStringLiteral("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS "
                               "WHERE TRIGGER_SCHEMA = '%1' ORDER BY TRIGGER_NAME")
                    .arg(escScope),
                metaLimits(), cancel);
            for (int i = 0; i < int(tgr.rows.size()); ++i) {
                throwIfCancelled(cancel);
                const QString name = firstCellText(tgr, i, 0);
                try {
                    const QString ddl = showCreateDdl(
                        db, QStringLiteral("SHOW CREATE TRIGGER %1").arg(qualifyObject(srcScope, name, req.source.driver)),
                        2, cancel);
                    if (!ddl.isEmpty()) {
                        CloneObjectDdl obj;
                        obj.kind = DatabaseCloneObjectKind::Trigger;
                        obj.name = name;
                        obj.ddl = ddl;
                        bundle.triggers.push_back(obj);
                    }
                } catch (...) {
                }
            }
        } catch (...) {
        }
    }

    if (req.scope.includeEvents) {
        try {
            const auto evr = db.execute(
                QStringLiteral("SELECT EVENT_NAME FROM information_schema.EVENTS "
                               "WHERE EVENT_SCHEMA = '%1' ORDER BY EVENT_NAME")
                    .arg(escScope),
                metaLimits(), cancel);
            for (int i = 0; i < int(evr.rows.size()); ++i) {
                throwIfCancelled(cancel);
                const QString name = firstCellText(evr, i, 0);
                try {
                    const QString ddl = showCreateDdl(
                        db, QStringLiteral("SHOW CREATE EVENT %1").arg(qualifyObject(srcScope, name, req.source.driver)),
                        3, cancel);
                    if (!ddl.isEmpty()) {
                        CloneObjectDdl obj;
                        obj.kind = DatabaseCloneObjectKind::Event;
                        obj.name = name;
                        obj.ddl = ddl;
                        bundle.events.push_back(obj);
                    }
                } catch (...) {
                }
            }
        } catch (...) {
        }
    }
}

} // namespace

void inspectPostgresSchemaBundle(Database &db,
                                 const DatabaseCloneRequest &req,
                                 const QString &srcSchemaArg,
                                 const QString &dstSchemaArg,
                                 CloneSourceBundle &bundle,
                                 const Cancellation &cancel,
                                 const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcSchema = srcSchemaArg.trimmed().isEmpty()
        ? QStringLiteral("public")
        : srcSchemaArg.trimmed();
    const QString dstSchema = dstSchemaArg.trimmed().isEmpty()
        ? srcSchema
        : dstSchemaArg.trimmed();
    const QString escSchema = escapeSqlLiteral(srcSchema);
    const DatabaseKind kind = req.source.driver;

    // Enum, domain, and composite types
    if (req.scope.includeTypes) {
        try {
            const auto er = db.execute(
                QStringLiteral("SELECT t.typname, string_agg(quote_literal(e.enumlabel), ', ' ORDER BY e.enumsortorder) "
                               "FROM pg_type t JOIN pg_namespace n ON n.oid = t.typnamespace "
                               "JOIN pg_enum e ON e.enumtypid = t.oid "
                               "WHERE n.nspname = '%1' GROUP BY t.typname ORDER BY t.typname")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(er.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Type;
                obj.name = firstCellText(er, i, 0);
                obj.ddl = QStringLiteral("CREATE TYPE %1 AS ENUM (%2);")
                              .arg(qualifyObject(dstSchema, obj.name, kind), firstCellText(er, i, 1));
                bundle.types.push_back(obj);
            }
        } catch (...) {
        }

        // Domain types
        try {
            const auto dr = db.execute(
                QStringLiteral("SELECT t.typname, format_type(t.typbasetype, t.typtypmod), t.typdefault, t.typnotnull, "
                               "(SELECT string_agg(pg_get_constraintdef(con.oid), ' ' ORDER BY con.conname) "
                               " FROM pg_constraint con WHERE con.contypid = t.oid) "
                               "FROM pg_type t JOIN pg_namespace n ON n.oid = t.typnamespace "
                               "WHERE n.nspname = '%1' AND t.typtype = 'd' ORDER BY t.typname")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(dr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Type;
                obj.name = firstCellText(dr, i, 0);
                QString ddl = QStringLiteral("CREATE DOMAIN %1 AS %2")
                                  .arg(qualifyObject(dstSchema, obj.name, kind), firstCellText(dr, i, 1));
                const QString def = firstCellText(dr, i, 2);
                if (!def.isEmpty())
                    ddl += QStringLiteral(" DEFAULT %1").arg(def);
                if (dr.rows[i].size() > 3 && dr.rows[i][3].toBool())
                    ddl += QStringLiteral(" NOT NULL");
                const QString checks = firstCellText(dr, i, 4);
                if (!checks.isEmpty())
                    ddl += QLatin1Char(' ') + checks;
                ddl += QLatin1Char(';');
                obj.ddl = ddl;
                bundle.types.push_back(obj);
            }
        } catch (...) {
        }

        // Composite types
        try {
            const auto cr = db.execute(
                QStringLiteral("SELECT t.typname, "
                               "string_agg(quote_ident(a.attname) || ' ' || format_type(a.atttypid, a.atttypmod), ', ' ORDER BY a.attnum) "
                               "FROM pg_type t JOIN pg_namespace n ON n.oid = t.typnamespace "
                               "JOIN pg_class c ON c.oid = t.typrelid AND c.relkind = 'c' "
                               "JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped "
                               "WHERE n.nspname = '%1' AND t.typtype = 'c' GROUP BY t.typname ORDER BY t.typname")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(cr.rows.size()); ++i) {
                const QString fields = firstCellText(cr, i, 1);
                if (fields.isEmpty())
                    continue;
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Type;
                obj.name = firstCellText(cr, i, 0);
                obj.ddl = QStringLiteral("CREATE TYPE %1 AS (%2);")
                              .arg(qualifyObject(dstSchema, obj.name, kind), fields);
                bundle.types.push_back(obj);
            }
        } catch (...) {
        }
    }

    // Sequences (preserve options from pg_sequences on PG 10+ with fallback)
    if (req.scope.includeSequences) {
        QHash<QString, QString> seqDdlMap;
        try {
            const auto sdr = db.execute(
                QStringLiteral("SELECT sequencename, increment_by, min_value, max_value, start_value, cache_size, cycle "
                               "FROM pg_sequences WHERE schemaname = '%1' ORDER BY sequencename")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(sdr.rows.size()); ++i) {
                const QString sname = firstCellText(sdr, i, 0);
                const QString inc = firstCellText(sdr, i, 1);
                const QString minV = firstCellText(sdr, i, 2);
                const QString maxV = firstCellText(sdr, i, 3);
                const QString startV = firstCellText(sdr, i, 4);
                const QString cacheV = firstCellText(sdr, i, 5);
                const bool cycle = sdr.rows[i].size() > 6 && sdr.rows[i][6].toBool();
                QString ddl = QStringLiteral("CREATE SEQUENCE IF NOT EXISTS %1")
                                  .arg(qualifyObject(dstSchema, sname, kind));
                if (!inc.isEmpty())
                    ddl += QStringLiteral(" INCREMENT BY %1").arg(inc);
                if (!minV.isEmpty())
                    ddl += QStringLiteral(" MINVALUE %1").arg(minV);
                if (!maxV.isEmpty())
                    ddl += QStringLiteral(" MAXVALUE %1").arg(maxV);
                if (!startV.isEmpty())
                    ddl += QStringLiteral(" START WITH %1").arg(startV);
                if (!cacheV.isEmpty())
                    ddl += QStringLiteral(" CACHE %1").arg(cacheV);
                ddl += cycle ? QStringLiteral(" CYCLE;") : QStringLiteral(" NO CYCLE;");
                seqDdlMap.insert(sname, ddl);
            }
        } catch (...) {
        }

        try {
            const auto sr = db.execute(
                QStringLiteral("SELECT c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = '%1' AND c.relkind = 'S' ORDER BY c.relname")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(sr.rows.size()); ++i) {
                throwIfCancelled(cancel);
                CloneSequenceInfo seq;
                seq.name = firstCellText(sr, i, 0);
                seq.createDdl = seqDdlMap.contains(seq.name)
                    ? seqDdlMap.value(seq.name)
                    : QStringLiteral("CREATE SEQUENCE IF NOT EXISTS %1;")
                          .arg(qualifyObject(dstSchema, seq.name, kind));
                try {
                    const auto vr = db.execute(
                        QStringLiteral("SELECT last_value, is_called FROM %1")
                            .arg(qualifyObject(srcSchema, seq.name, kind)),
                        ddlLimits(), cancel);
                    if (!vr.rows.isEmpty()) {
                        seq.lastValue = firstCellInt(vr, 0, 0, 1);
                        seq.isCalled = vr.rows[0].size() > 1 ? vr.rows[0][1].toBool() : true;
                    }
                } catch (...) {
                }
                bundle.sequences.push_back(seq);
            }
        } catch (...) {
        }
    }

    // Tables (exclude PG child partitions so parent+children clone once with no duplicate copy)
    QueryResult tr;
    try {
        tr = db.execute(
            QStringLiteral("SELECT c.relname, GREATEST(0, COALESCE(c.reltuples::bigint, 0)), c.relkind::text "
                           "FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                           "WHERE n.nspname = '%1' AND c.relkind IN ('r','p') AND NOT c.relispartition ORDER BY c.relname")
                .arg(escSchema),
            metaLimits(), cancel);
    } catch (...) {
        tr = db.execute(
            QStringLiteral("SELECT c.relname, GREATEST(0, COALESCE(c.reltuples::bigint, 0)), c.relkind::text "
                           "FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                           "WHERE n.nspname = '%1' AND c.relkind IN ('r','p') ORDER BY c.relname")
                .arg(escSchema),
            metaLimits(), cancel);
    }
    const int totalTables = int(tr.rows.size());
    QStringList includedTables;
    for (int i = 0; i < totalTables; ++i) {
        const QString tname = firstCellText(tr, i, 0);
        if (!req.isSchemaScope ? matchPgDatabaseTableFilter(req.scope, srcSchema, tname) : shouldIncludeTable(req.scope, tname))
            includedTables.push_back(tname);
    }
    const PgCloneBatchMeta pgBatch = int(includedTables.size()) >= 2
        ? prefetchPostgresCloneTables(db, escSchema, includedTables, cancel)
        : PgCloneBatchMeta{};
    for (int i = 0; i < totalTables; ++i) {
        throwIfCancelled(cancel);
        const QString tname = firstCellText(tr, i, 0);
        const bool included = !req.isSchemaScope
            ? matchPgDatabaseTableFilter(req.scope, srcSchema, tname)
            : shouldIncludeTable(req.scope, tname);
        if (!included)
            continue;
        CloneTableInfo ti;
        ti.name = tname;
        ti.estimatedRows = firstCellInt(tr, i, 1, 0);
        const bool hasBatch = pgBatch.loadedTables.contains(tname);

        QueryResult cr;
        if (hasBatch) {
            cr.rows = pgBatch.columnsByTable.value(tname);
        } else {
        try {
            cr = db.execute(
                QStringLiteral("SELECT a.attname, format_type(a.atttypid, a.atttypmod), "
                               "a.attnotnull, pg_get_expr(ad.adbin, ad.adrelid), a.attgenerated, a.attidentity "
                               "FROM pg_attribute a "
                               "JOIN pg_class c ON c.oid = a.attrelid "
                               "JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "LEFT JOIN pg_attrdef ad ON ad.adrelid = a.attrelid AND ad.adnum = a.attnum "
                               "WHERE n.nspname = '%1' AND c.relname = '%2' "
                               "AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum")
                    .arg(escSchema, escapeSqlLiteral(tname)),
                metaLimits(), cancel);
        } catch (...) {
            // Fallback for PostgreSQL < 12 / OpenGauss / Redshift without attgenerated/attidentity.
            cr = db.execute(
                QStringLiteral("SELECT a.attname, format_type(a.atttypid, a.atttypmod), "
                               "a.attnotnull, pg_get_expr(ad.adbin, ad.adrelid), ''::text, ''::text "
                               "FROM pg_attribute a "
                               "JOIN pg_class c ON c.oid = a.attrelid "
                               "JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "LEFT JOIN pg_attrdef ad ON ad.adrelid = a.attrelid AND ad.adnum = a.attnum "
                               "WHERE n.nspname = '%1' AND c.relname = '%2' "
                               "AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum")
                    .arg(escSchema, escapeSqlLiteral(tname)),
                metaLimits(), cancel);
        }
        }
        QStringList colDefs;
        for (int r = 0; r < int(cr.rows.size()); ++r) {
            const QString col = firstCellText(cr, r, 0);
            const QString typ = firstCellText(cr, r, 1);
            const bool notNull = cr.rows[r][2].toBool();
            const QString def = firstCellText(cr, r, 3);
            const QString gen = firstCellText(cr, r, 4);
            const QString identity = firstCellText(cr, r, 5);
            if (gen.isEmpty())
                ti.insertColumns.push_back(col);
            QString line = QStringLiteral("%1 %2").arg(quoteIdent(col, kind), typ);
            if (!identity.isEmpty()) {
                ti.hasIdentityColumn = true;
                line += (identity == QLatin1String("a"))
                    ? QStringLiteral(" GENERATED ALWAYS AS IDENTITY")
                    : QStringLiteral(" GENERATED BY DEFAULT AS IDENTITY");
            } else if (!gen.isEmpty() && !def.isEmpty()) {
                line += QStringLiteral(" GENERATED ALWAYS AS (%1) STORED").arg(def);
            } else if (!def.isEmpty()) {
                line += QStringLiteral(" DEFAULT %1").arg(def);
            }
            if (notNull)
                line += QStringLiteral(" NOT NULL");
            colDefs.push_back(line);
        }

        // Primary key & unique / check / FK constraints
        try {
            QueryResult pkr;
            if (hasBatch) {
                pkr.rows = pgBatch.constraintsByTable.value(tname);
            } else {
                pkr = db.execute(
                    QStringLiteral("SELECT con.conname, con.contype, pg_get_constraintdef(con.oid) "
                                   "FROM pg_constraint con "
                                   "JOIN pg_class c ON c.oid = con.conrelid "
                                   "JOIN pg_namespace n ON n.oid = c.relnamespace "
                                   "WHERE n.nspname = '%1' AND c.relname = '%2' "
                                   "ORDER BY CASE con.contype WHEN 'p' THEN 0 WHEN 'u' THEN 1 WHEN 'c' THEN 2 ELSE 3 END, con.conname")
                        .arg(escSchema, escapeSqlLiteral(tname)),
                    metaLimits(), cancel);
            }
            for (int r = 0; r < int(pkr.rows.size()); ++r) {
                const QString conName = firstCellText(pkr, r, 0);
                const QString conType = firstCellText(pkr, r, 1);
                const QString conDef = firstCellText(pkr, r, 2);
                if (conType == QLatin1String("f") || conType == QLatin1String("p") ||
                    conType == QLatin1String("u") || conType == QLatin1String("c")) {
                    colDefs.push_back(QStringLiteral("CONSTRAINT %1 %2").arg(quoteIdent(conName, kind), conDef));
                }
            }
        } catch (...) {
        }

        ti.createDdl = QStringLiteral("CREATE TABLE %1 (\n  %2\n)")
                           .arg(qualifyObject(srcSchema, tname, kind),
                                colDefs.join(QStringLiteral(",\n  ")));
        if (firstCellText(tr, i, 2) == QLatin1String("p")) {
            ti.isPartitioned = true;
            ti.createDdl += buildPostgresPartitionBySuffix(db, srcSchema, tname, cancel);
            ti.postCreatePartitionDdls = collectPostgresChildPartitionDdls(db, kind, srcSchema, tname, cancel);
        }

        // Secondary non-constraint indexes
        if (hasBatch) {
            bundle.extraIndexes.append(pgBatch.extraIndexesByTable.value(tname));
        } else try {
            const auto ir = db.execute(
                QStringLiteral("SELECT pg_get_indexdef(i.indexrelid) "
                               "FROM pg_index i JOIN pg_class c ON c.oid = i.indrelid "
                               "JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = '%1' AND c.relname = '%2' AND NOT i.indisprimary "
                               "AND NOT EXISTS (SELECT 1 FROM pg_constraint con WHERE con.conindid = i.indexrelid)")
                    .arg(escSchema, escapeSqlLiteral(tname)),
                metaLimits(), cancel);
            for (int r = 0; r < int(ir.rows.size()); ++r)
                bundle.extraIndexes.push_back(firstCellText(ir, r, 0));
        } catch (...) {
        }

        bundle.tables.push_back(ti);
        if (onProgress)
            onProgress(tname, i + 1, qMax(1, totalTables));
    }

    // Views & Materialized Views
    if (req.scope.includeViews) {
        try {
            const auto vr = db.execute(
                QStringLiteral("SELECT c.relname, c.relkind, pg_get_viewdef(c.oid, true) "
                               "FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = '%1' AND c.relkind IN ('v','m') ORDER BY c.relname")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(vr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::View;
                obj.name = firstCellText(vr, i, 0);
                const bool mat = (firstCellText(vr, i, 1) == QLatin1String("m"));
                obj.isMaterializedView = mat;
                const QString body = firstCellText(vr, i, 2);
                obj.ddl = mat
                    ? QStringLiteral("CREATE MATERIALIZED VIEW %1 AS %2").arg(qualifyObject(srcSchema, obj.name, kind), body)
                    : QStringLiteral("CREATE OR REPLACE VIEW %1 AS %2").arg(qualifyObject(srcSchema, obj.name, kind), body);
                bundle.views.push_back(obj);
            }
        } catch (...) {
        }
    }

    // Functions & Procedures
    if (req.scope.includeRoutines) {
        try {
            const auto rr = db.execute(
                QStringLiteral("SELECT p.proname, pg_get_functiondef(p.oid) "
                               "FROM pg_proc p JOIN pg_namespace n ON n.oid = p.pronamespace "
                               "WHERE n.nspname = '%1' AND p.prokind IN ('f','p') ORDER BY p.proname")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(rr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Routine;
                obj.name = firstCellText(rr, i, 0);
                obj.ddl = firstCellText(rr, i, 1);
                if (!obj.ddl.isEmpty())
                    bundle.routines.push_back(obj);
            }
        } catch (...) {
        }
    }

    // Triggers
    if (req.scope.includeTriggers) {
        try {
            const auto tgr = db.execute(
                QStringLiteral("SELECT t.tgname, pg_get_triggerdef(t.oid, true) "
                               "FROM pg_trigger t JOIN pg_class c ON c.oid = t.tgrelid "
                               "JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = '%1' AND NOT t.tgisinternal ORDER BY t.tgname")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(tgr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Trigger;
                obj.name = firstCellText(tgr, i, 0);
                obj.ddl = firstCellText(tgr, i, 1);
                if (!obj.ddl.isEmpty())
                    bundle.triggers.push_back(obj);
            }
        } catch (...) {
        }
    }
    Q_UNUSED(extractPgConstraintFkSql);
}

namespace {

void inspectPostgresBundle(Database &db, const DatabaseCloneRequest &req, CloneSourceBundle &bundle,
                           const Cancellation &cancel,
                           const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcSchema = req.sourceSchema.trimmed().isEmpty()
        ? QStringLiteral("public")
        : req.sourceSchema.trimmed();
    const QString dstSchema = req.targetSchema.trimmed().isEmpty()
        ? srcSchema
        : req.targetSchema.trimmed();
    inspectPostgresSchemaBundle(db, req, srcSchema, dstSchema, bundle, cancel, onProgress);
}

void inspectOracleOrDamengBundle(Database &db, const DatabaseCloneRequest &req, CloneSourceBundle &bundle,
                                 const Cancellation &cancel,
                                 const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcScope = req.sourceScopeName().toUpper();
    const QString escScope = escapeSqlLiteral(srcScope);
    const DatabaseKind kind = req.source.driver;

    // Sequences
    if (req.scope.includeSequences) {
        try {
            const auto sr = db.execute(
                QStringLiteral("SELECT SEQUENCE_NAME, LAST_NUMBER, INCREMENT_BY "
                               "FROM ALL_SEQUENCES WHERE SEQUENCE_OWNER = '%1' ORDER BY SEQUENCE_NAME")
                    .arg(escScope),
                metaLimits(), cancel);
            for (int i = 0; i < int(sr.rows.size()); ++i) {
                CloneSequenceInfo seq;
                seq.name = firstCellText(sr, i, 0);
                seq.lastValue = firstCellInt(sr, i, 1, 1);
                const qint64 inc = qMax<qint64>(1, firstCellInt(sr, i, 2, 1));
                seq.createDdl = QStringLiteral("CREATE SEQUENCE %1 START WITH %2 INCREMENT BY %3")
                                    .arg(qualifyObject(req.targetScopeName(), seq.name, kind))
                                    .arg(seq.lastValue)
                                    .arg(inc);
                bundle.sequences.push_back(seq);
            }
        } catch (...) {
        }
    }

    // Tables
    const auto tr = db.execute(
        QStringLiteral("SELECT TABLE_NAME, COALESCE(NUM_ROWS, 0) FROM ALL_TABLES "
                       "WHERE OWNER = '%1' ORDER BY TABLE_NAME")
            .arg(escScope),
        metaLimits(), cancel);
    const int total = int(tr.rows.size());
    QStringList includedTables, routineNames, triggerNames;
    for (int i = 0; i < total; ++i) {
        const QString tname = firstCellText(tr, i, 0);
        if (shouldIncludeTable(req.scope, tname)) includedTables.push_back(tname);
    }
    QueryResult rr, tgr;
    if (req.scope.includeRoutines) try {
        rr = db.execute(QStringLiteral("SELECT OBJECT_NAME, OBJECT_TYPE FROM ALL_OBJECTS "
            "WHERE OWNER = '%1' AND OBJECT_TYPE IN ('PACKAGE','PACKAGE BODY','FUNCTION','PROCEDURE') "
            "ORDER BY CASE OBJECT_TYPE WHEN 'PACKAGE' THEN 0 WHEN 'FUNCTION' THEN 1 WHEN 'PROCEDURE' THEN 2 ELSE 3 END, OBJECT_NAME")
            .arg(escScope), metaLimits(), cancel);
        for (int i = 0; i < int(rr.rows.size()); ++i) routineNames.push_back(firstCellText(rr, i, 0));
    } catch (...) {}
    if (req.scope.includeTriggers) try {
        tgr = db.execute(QStringLiteral("SELECT TRIGGER_NAME FROM ALL_TRIGGERS WHERE OWNER = '%1' ORDER BY TRIGGER_NAME")
            .arg(escScope), metaLimits(), cancel);
        for (int i = 0; i < int(tgr.rows.size()); ++i) triggerNames.push_back(firstCellText(tgr, i, 0));
    } catch (...) {}
    const bool useOraBatch = int(includedTables.size()) >= 2 || int(routineNames.size()) >= 2 || int(triggerNames.size()) >= 2;
    const OracleDamengCloneBatchMeta oraBatch = useOraBatch
        ? prefetchOracleOrDamengCloneMeta(db, escScope,
            int(includedTables.size()) >= 2 ? includedTables : QStringList{},
            int(routineNames.size()) >= 2 ? routineNames : QStringList{},
            int(triggerNames.size()) >= 2 ? triggerNames : QStringList{}, cancel)
        : OracleDamengCloneBatchMeta{};
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString tname = firstCellText(tr, i, 0);
        if (!shouldIncludeTable(req.scope, tname))
            continue;
        CloneTableInfo ti;
        ti.name = tname;
        ti.estimatedRows = firstCellInt(tr, i, 1, 0);
        const auto ddlIt = oraBatch.tableDdl.constFind(tname);
        if (ddlIt != oraBatch.tableDdl.cend()) ti.createDdl = ddlIt.value();
        else try {
            const auto dr = db.execute(
                QStringLiteral("SELECT DBMS_METADATA.GET_DDL('TABLE', '%1', '%2') FROM DUAL")
                    .arg(escapeSqlLiteral(tname), escScope),
                ddlLimits(), cancel);
            ti.createDdl = firstCellText(dr, 0, 0).trimmed();
        } catch (...) {}
        const auto colIt = oraBatch.tableColumns.constFind(tname);
        if (colIt != oraBatch.tableColumns.cend()) ti.insertColumns = colIt.value();
        else try {
            const auto cr = db.execute(
                QStringLiteral("SELECT COLUMN_NAME FROM ALL_TAB_COLUMNS "
                               "WHERE OWNER = '%1' AND TABLE_NAME = '%2' ORDER BY COLUMN_ID")
                    .arg(escScope, escapeSqlLiteral(tname)),
                metaLimits(), cancel);
            for (int r = 0; r < int(cr.rows.size()); ++r)
                ti.insertColumns.push_back(firstCellText(cr, r, 0));
        } catch (...) {}
        bundle.tables.push_back(ti);
        if (onProgress)
            onProgress(tname, i + 1, qMax(1, total));
    }

    if (req.scope.includeViews) {
        try {
            const auto vr = db.execute(
                QStringLiteral("SELECT VIEW_NAME, TEXT FROM ALL_VIEWS WHERE OWNER = '%1' ORDER BY VIEW_NAME")
                    .arg(escScope),
                metaLimits(), cancel);
            for (int i = 0; i < int(vr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::View;
                obj.name = firstCellText(vr, i, 0);
                obj.ddl = QStringLiteral("CREATE OR REPLACE VIEW %1 AS %2")
                              .arg(qualifyObject(srcScope, obj.name, kind), firstCellText(vr, i, 1));
                bundle.views.push_back(obj);
            }
        } catch (...) {
        }
    }

    if (req.scope.includeRoutines) {
        for (int i = 0; i < int(rr.rows.size()); ++i) {
            throwIfCancelled(cancel);
            const QString name = firstCellText(rr, i, 0);
            const QString type = firstCellText(rr, i, 1).toUpper();
            QString ddl = oraBatch.routineDdl.value(type + QLatin1Char('|') + name);
            if (ddl.isEmpty()) try {
                const QString metaType = (type == QLatin1String("PACKAGE BODY")) ? QStringLiteral("PACKAGE_BODY") : type;
                const auto dr = db.execute(QStringLiteral("SELECT DBMS_METADATA.GET_DDL('%1', '%2', '%3') FROM DUAL")
                    .arg(metaType, escapeSqlLiteral(name), escScope), ddlLimits(), cancel);
                ddl = firstCellText(dr, 0, 0).trimmed();
            } catch (...) {}
            if (!ddl.isEmpty()) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Routine;
                obj.name = name; obj.ddl = ddl;
                obj.isPackageBody = (type == QLatin1String("PACKAGE BODY"));
                bundle.routines.push_back(obj);
            }
        }
    }

    if (req.scope.includeTriggers) {
        for (int i = 0; i < int(tgr.rows.size()); ++i) {
            const QString name = firstCellText(tgr, i, 0);
            QString ddl = oraBatch.triggerDdl.value(name);
            if (ddl.isEmpty()) try {
                const auto dr = db.execute(QStringLiteral("SELECT DBMS_METADATA.GET_DDL('TRIGGER', '%1', '%2') FROM DUAL")
                    .arg(escapeSqlLiteral(name), escScope), ddlLimits(), cancel);
                ddl = firstCellText(dr, 0, 0).trimmed();
            } catch (...) {}
            if (!ddl.isEmpty()) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Trigger;
                obj.name = name; obj.ddl = ddl;
                bundle.triggers.push_back(obj);
            }
        }
    }
}

void inspectSqlServerBundle(Database &db, const DatabaseCloneRequest &req, CloneSourceBundle &bundle,
                            const Cancellation &cancel,
                            const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcSchema = req.sourceSchema.trimmed().isEmpty()
        ? QStringLiteral("dbo")
        : req.sourceSchema.trimmed();
    const QString escSchema = escapeSqlLiteral(srcSchema);
    const DatabaseKind kind = req.source.driver;

    collectSqlServerPartitionObjects(db, srcSchema, bundle, cancel);
    const auto tr = db.execute(
        QStringLiteral("SELECT t.name, COALESCE(SUM(p.rows), 0) "
                       "FROM sys.tables t JOIN sys.schemas s ON s.schema_id = t.schema_id "
                       "LEFT JOIN sys.partitions p ON p.object_id = t.object_id AND p.index_id IN (0,1) "
                       "WHERE s.name = N'%1' AND t.is_ms_shipped = 0 "
                       "GROUP BY t.name ORDER BY t.name")
            .arg(escSchema),
        metaLimits(), cancel);
    const int total = int(tr.rows.size());
    QStringList ssNames;
    for (int i = 0; i < total; ++i) {
        const QString tn = firstCellText(tr, i, 0);
        if (shouldIncludeTable(req.scope, tn)) ssNames.push_back(tn);
    }
    const auto ssBatch = int(ssNames.size()) >= 2 ? prefetchSqlServerCloneTables(db, kind, srcSchema, escSchema, ssNames, cancel) : SqlServerCloneBatchMeta{};
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString tname = firstCellText(tr, i, 0);
        if (!shouldIncludeTable(req.scope, tname)) continue;
        const auto pf = ssBatch.tables.constFind(tname);
        CloneTableInfo ti = pf != ssBatch.tables.cend() ? pf.value() : CloneTableInfo{};
        ti.name = tname;
        ti.estimatedRows = firstCellInt(tr, i, 1, 0);
        if (ti.createDdl.isEmpty())
            ti.createDdl = buildCreateTableFromColumnsFallback(db, kind, srcSchema, tname, cancel, nullptr, &ti.insertColumns, &ti.hasIdentityColumn);
        bundle.tables.push_back(ti);
        if (onProgress) onProgress(tname, i + 1, qMax(1, total));
    }

    if (req.scope.includeViews) {
        try {
            const auto vr = db.execute(
                QStringLiteral("SELECT v.name, m.definition FROM sys.views v "
                               "JOIN sys.schemas s ON s.schema_id = v.schema_id "
                               "JOIN sys.sql_modules m ON m.object_id = v.object_id "
                               "WHERE s.name = N'%1' ORDER BY v.name")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(vr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::View;
                obj.name = firstCellText(vr, i, 0);
                obj.ddl = firstCellText(vr, i, 1);
                if (!obj.ddl.isEmpty())
                    bundle.views.push_back(obj);
            }
        } catch (...) {
        }
    }

    if (req.scope.includeRoutines) {
        try {
            const auto rr = db.execute(
                QStringLiteral("SELECT o.name, m.definition FROM sys.objects o "
                               "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                               "JOIN sys.sql_modules m ON m.object_id = o.object_id "
                               "WHERE s.name = N'%1' AND o.type IN ('P','FN','IF','TF') ORDER BY o.name")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(rr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Routine;
                obj.name = firstCellText(rr, i, 0);
                obj.ddl = firstCellText(rr, i, 1);
                if (!obj.ddl.isEmpty())
                    bundle.routines.push_back(obj);
            }
        } catch (...) {
        }
    }

    if (req.scope.includeTriggers) {
        try {
            const auto tgr = db.execute(
                QStringLiteral("SELECT tr.name, m.definition FROM sys.triggers tr "
                               "JOIN sys.tables t ON t.object_id = tr.parent_id "
                               "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                               "JOIN sys.sql_modules m ON m.object_id = tr.object_id "
                               "WHERE s.name = N'%1' ORDER BY tr.name")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(tgr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Trigger;
                obj.name = firstCellText(tgr, i, 0);
                obj.ddl = firstCellText(tgr, i, 1);
                if (!obj.ddl.isEmpty())
                    bundle.triggers.push_back(obj);
            }
        } catch (...) {
        }
    }
}

void inspectClickHouseBundle(Database &db, const DatabaseCloneRequest &req, CloneSourceBundle &bundle,
                             const Cancellation &cancel,
                             const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcScope = req.sourceScopeName();
    const QString escScope = escapeSqlLiteral(srcScope);
    const auto tr = db.execute(
        QStringLiteral("SELECT name, engine, COALESCE(total_rows, 0) FROM system.tables "
                       "WHERE database = '%1' ORDER BY name")
            .arg(escScope),
        metaLimits(), cancel);
    const int total = int(tr.rows.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString name = firstCellText(tr, i, 0);
        const QString engine = firstCellText(tr, i, 1).toUpper();
        const bool isView = engine.contains(QStringLiteral("VIEW"));
        QString ddl;
        try {
            ddl = showCreateDdl(
                db, QStringLiteral("SHOW CREATE TABLE %1").arg(qualifyObject(srcScope, name, req.source.driver)),
                0, cancel);
        } catch (...) {
        }
        if (isView) {
            if (req.scope.includeViews && !ddl.isEmpty()) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::View;
                obj.name = name;
                obj.isMaterializedView = engine.contains(QStringLiteral("MATERIALIZED"));
                obj.ddl = ddl;
                bundle.views.push_back(obj);
            }
        } else if (shouldIncludeTable(req.scope, name)) {
            CloneTableInfo ti;
            ti.name = name;
            ti.estimatedRows = firstCellInt(tr, i, 2, 0);
            ti.createDdl = ddl;
            bundle.tables.push_back(ti);
        }
        if (onProgress)
            onProgress(name, i + 1, qMax(1, total));
    }
}

void inspectSqliteBundle(Database &db, const DatabaseCloneRequest &req, CloneSourceBundle &bundle,
                         const Cancellation &cancel,
                         const std::function<void(const QString &, int, int)> &onProgress) {
    const auto mr = db.execute(
        QStringLiteral("SELECT type, name, tbl_name, sql FROM sqlite_master "
                       "WHERE sql IS NOT NULL AND name NOT LIKE 'sqlite_%' "
                       "ORDER BY CASE type WHEN 'table' THEN 0 WHEN 'index' THEN 1 WHEN 'view' THEN 2 ELSE 3 END, name"),
        metaLimits(), cancel);
    const int total = int(mr.rows.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString type = firstCellText(mr, i, 0).toLower();
        const QString name = firstCellText(mr, i, 1);
        const QString ddl = firstCellText(mr, i, 3);
        if (type == QLatin1String("table")) {
            if (!shouldIncludeTable(req.scope, name))
                continue;
            CloneTableInfo ti;
            ti.name = name;
            ti.createDdl = ddl;
            try {
                const auto cr = db.execute(
                    QStringLiteral("PRAGMA table_xinfo(%1)").arg(quoteIdent(name, DatabaseKind::SQLite)),
                    metaLimits(), cancel);
                for (int r = 0; r < int(cr.rows.size()); ++r) {
                    const qint64 hidden = cr.rows[r].size() > 6 ? cr.rows[r][6].toLongLong() : 0;
                    if (hidden == 0)
                        ti.insertColumns.push_back(firstCellText(cr, r, 1));
                }
            } catch (...) {
                try {
                    const auto cr = db.execute(
                        QStringLiteral("PRAGMA table_info(%1)").arg(quoteIdent(name, DatabaseKind::SQLite)),
                        metaLimits(), cancel);
                    for (int r = 0; r < int(cr.rows.size()); ++r)
                        ti.insertColumns.push_back(firstCellText(cr, r, 1));
                } catch (...) {
                }
            }
            try {
                const auto cnt = db.execute(
                    QStringLiteral("SELECT COUNT(*) FROM %1").arg(quoteIdent(name, DatabaseKind::SQLite)),
                    ddlLimits(), cancel);
                ti.estimatedRows = firstCellInt(cnt, 0, 0, 0);
            } catch (...) {
            }
            bundle.tables.push_back(ti);
        } else if (type == QLatin1String("index")) {
            const QString tblName = firstCellText(mr, i, 2);
            if (shouldIncludeTable(req.scope, tblName))
                bundle.extraIndexes.push_back(ddl);
        } else if (type == QLatin1String("view") && req.scope.includeViews) {
            CloneObjectDdl obj;
            obj.kind = DatabaseCloneObjectKind::View;
            obj.name = name;
            obj.ddl = ddl;
            bundle.views.push_back(obj);
        } else if (type == QLatin1String("trigger") && req.scope.includeTriggers) {
            CloneObjectDdl obj;
            obj.kind = DatabaseCloneObjectKind::Trigger;
            obj.name = name;
            obj.ddl = ddl;
            bundle.triggers.push_back(obj);
        }
        if (onProgress)
            onProgress(name, i + 1, qMax(1, total));
    }
    Q_UNUSED(normalizeSqliteCreateForSchema);
}

void inspectDuckDbBundle(Database &db, const DatabaseCloneRequest &req, CloneSourceBundle &bundle,
                         const Cancellation &cancel,
                         const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcSchema = req.sourceSchema.trimmed().isEmpty()
        ? QStringLiteral("main")
        : req.sourceSchema.trimmed();
    const QString escSchema = escapeSqlLiteral(srcSchema);
    const auto tr = db.execute(
        QStringLiteral("SELECT table_name, table_type FROM information_schema.tables "
                       "WHERE table_schema = '%1' ORDER BY table_name")
            .arg(escSchema),
        metaLimits(), cancel);
    const int total = int(tr.rows.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString name = firstCellText(tr, i, 0);
        const QString type = firstCellText(tr, i, 1).toUpper();
        if (type.contains(QStringLiteral("VIEW"))) {
            if (req.scope.includeViews) {
                try {
                    const auto vr = db.execute(
                        QStringLiteral("SELECT sql FROM duckdb_views() WHERE schema_name = '%1' AND view_name = '%2'")
                            .arg(escSchema, escapeSqlLiteral(name)),
                        ddlLimits(), cancel);
                    const QString ddl = firstCellText(vr, 0, 0);
                    if (!ddl.isEmpty()) {
                        CloneObjectDdl obj;
                        obj.kind = DatabaseCloneObjectKind::View;
                        obj.name = name;
                        obj.ddl = ddl;
                        bundle.views.push_back(obj);
                    }
                } catch (...) {
                }
            }
        } else if (shouldIncludeTable(req.scope, name)) {
            CloneTableInfo ti;
            ti.name = name;
            try {
                const auto dr = db.execute(
                    QStringLiteral("SELECT sql FROM duckdb_tables() WHERE schema_name = '%1' AND table_name = '%2'")
                        .arg(escSchema, escapeSqlLiteral(name)),
                    ddlLimits(), cancel);
                ti.createDdl = firstCellText(dr, 0, 0);
            } catch (...) {
            }
            bundle.tables.push_back(ti);
        }
        if (onProgress)
            onProgress(name, i + 1, qMax(1, total));
    }
}

} // namespace

bool isTableExistsInTarget(Database &db,
                           DatabaseKind kind,
                           const QString &scope,
                           const QString &tableName,
                           const Cancellation &cancel) {
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString escScope = escapeSqlLiteral(scope);
    const QString escTable = escapeSqlLiteral(tableName);
    try {
        QueryResult r;
        if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM information_schema.TABLES WHERE TABLE_SCHEMA = '%1' AND TABLE_NAME = '%2' LIMIT 1")
                    .arg(escScope, escTable),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::Postgres || fam == CloneFamily::DuckDb) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM information_schema.tables WHERE table_schema = '%1' AND table_name = '%2' LIMIT 1")
                    .arg(escScope, escTable),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::SQLite) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = '%1' LIMIT 1").arg(escTable),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::Oracle || fam == CloneFamily::Dameng) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM ALL_TABLES WHERE OWNER = '%1' AND TABLE_NAME = '%2' AND ROWNUM = 1")
                    .arg(escScope.toUpper(), escTable.toUpper()),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::SqlServer) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM sys.tables t JOIN sys.schemas s ON s.schema_id = t.schema_id "
                               "WHERE s.name = N'%1' AND t.name = N'%2'").arg(escScope, escTable),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::ClickHouse) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM system.tables WHERE database = '%1' AND name = '%2' LIMIT 1")
                    .arg(escScope, escTable),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::Db2 || fam == CloneFamily::Firebird ||
                   fam == CloneFamily::SapHana || fam == CloneFamily::H2Family ||
                   fam == CloneFamily::AnsiSql || fam == CloneFamily::RemoteSqlite) {
            return isExtendedTableExistsInTarget(db, kind, scope, tableName, cancel);
        } else if (fam == CloneFamily::Cql) {
            return isCqlTableExistsInTarget(db, scope, tableName, cancel);
        } else {
            return false;
        }
        return !r.rows.isEmpty();
    } catch (...) {
        return false;
    }
}

bool queryScopeExistsOnDb(Database &db,
                          DatabaseKind kind,
                          const QString &database,
                          const QString &schema,
                          bool isSchemaScope,
                          const Cancellation &cancel) {
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString name = isSchemaScope ? schema.trimmed() : database.trimmed();
    const QString esc = escapeSqlLiteral(name);
    if (name.isEmpty())
        return false;
    QueryResult r;
    if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql) {
        r = db.execute(
            QStringLiteral("SELECT 1 FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = '%1' LIMIT 1").arg(esc),
            ddlLimits(), cancel);
    } else if (fam == CloneFamily::Postgres) {
        if (isSchemaScope) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM pg_namespace WHERE nspname = '%1' LIMIT 1").arg(esc),
                ddlLimits(), cancel);
        } else {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM pg_database WHERE datname = '%1' LIMIT 1").arg(esc),
                ddlLimits(), cancel);
        }
    } else if (fam == CloneFamily::Oracle || fam == CloneFamily::Dameng) {
        r = db.execute(
            QStringLiteral("SELECT 1 FROM ALL_USERS WHERE USERNAME = '%1'").arg(esc.toUpper()),
            ddlLimits(), cancel);
    } else if (fam == CloneFamily::SqlServer) {
        if (isSchemaScope) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM sys.schemas WHERE name = N'%1'").arg(esc),
                ddlLimits(), cancel);
        } else {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM sys.databases WHERE name = N'%1'").arg(esc),
                ddlLimits(), cancel);
        }
    } else if (fam == CloneFamily::ClickHouse) {
        r = db.execute(
            QStringLiteral("SELECT 1 FROM system.databases WHERE name = '%1' LIMIT 1").arg(esc),
            ddlLimits(), cancel);
    } else if (fam == CloneFamily::DuckDb) {
        r = db.execute(
            QStringLiteral("SELECT 1 FROM information_schema.schemata WHERE schema_name = '%1' LIMIT 1").arg(esc),
            ddlLimits(), cancel);
    } else if (fam == CloneFamily::Cql) {
        return queryCqlScopeExists(db, name, cancel);
    } else if (fam == CloneFamily::Db2 || fam == CloneFamily::SapHana ||
               fam == CloneFamily::H2Family || fam == CloneFamily::AnsiSql) {
        return queryExtendedScopeExists(db, kind, database, schema, isSchemaScope, cancel);
    } else {
        return false;
    }
    return !r.rows.isEmpty();
}

QStringList queryTablesOnDb(Database &db,
                            DatabaseKind kind,
                            const QString &database,
                            const QString &schema,
                            bool isSchemaScope,
                            const Cancellation &cancel) {
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString scope = isSchemaScope
        ? (schema.trimmed().isEmpty() ? database.trimmed() : schema.trimmed())
        : (database.trimmed().isEmpty() ? schema.trimmed() : database.trimmed());
    const QString esc = escapeSqlLiteral(scope);
    QueryResult r;
    if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql) {
        r = db.execute(
            QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES "
                           "WHERE TABLE_SCHEMA = '%1' AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME")
                .arg(esc),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::Postgres) {
        if (!isSchemaScope && schema.trimmed().isEmpty()) {
            try {
                r = db.execute(
                    QStringLiteral("SELECT n.nspname, c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                                   "WHERE n.nspname NOT LIKE 'pg_%' AND n.nspname <> 'information_schema' "
                                   "AND c.relkind IN ('r','p') AND NOT c.relispartition "
                                   "ORDER BY CASE WHEN n.nspname = 'public' THEN 0 ELSE 1 END, n.nspname, c.relname"),
                    metaLimits(), cancel);
            } catch (...) {
                r = db.execute(
                    QStringLiteral("SELECT n.nspname, c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                                   "WHERE n.nspname NOT LIKE 'pg_%' AND n.nspname <> 'information_schema' "
                                   "AND c.relkind IN ('r','p') "
                                   "ORDER BY CASE WHEN n.nspname = 'public' THEN 0 ELSE 1 END, n.nspname, c.relname"),
                    metaLimits(), cancel);
            }
            QStringList qualified;
            qualified.reserve(int(r.rows.size()));
            for (int i = 0; i < int(r.rows.size()); ++i)
                qualified.push_back(QStringLiteral("%1.%2").arg(firstCellText(r, i, 0), firstCellText(r, i, 1)));
            return qualified;
        }
        const QString s = schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed();
        try {
            r = db.execute(
                QStringLiteral("SELECT c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = '%1' AND c.relkind IN ('r','p') AND NOT c.relispartition ORDER BY c.relname")
                    .arg(escapeSqlLiteral(s)),
                metaLimits(), cancel);
        } catch (...) {
            r = db.execute(
                QStringLiteral("SELECT c.relname FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = '%1' AND c.relkind IN ('r','p') ORDER BY c.relname")
                    .arg(escapeSqlLiteral(s)),
                metaLimits(), cancel);
        }
    } else if (fam == CloneFamily::SQLite) {
        r = db.execute(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name"),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::DuckDb) {
        const QString s = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
        r = db.execute(
            QStringLiteral("SELECT table_name FROM information_schema.tables "
                           "WHERE table_schema = '%1' AND table_type = 'BASE TABLE' ORDER BY table_name")
                .arg(escapeSqlLiteral(s)),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::Oracle || fam == CloneFamily::Dameng) {
        r = db.execute(
            QStringLiteral("SELECT TABLE_NAME FROM ALL_TABLES WHERE OWNER = '%1' ORDER BY TABLE_NAME")
                .arg(esc.toUpper()),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::SqlServer) {
        const QString s = schema.trimmed().isEmpty() ? QStringLiteral("dbo") : schema.trimmed();
        r = db.execute(
            QStringLiteral("SELECT t.name FROM sys.tables t JOIN sys.schemas s ON s.schema_id = t.schema_id "
                           "WHERE s.name = N'%1' AND t.is_ms_shipped = 0 ORDER BY t.name")
                .arg(escapeSqlLiteral(s)),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::ClickHouse) {
        r = db.execute(
            QStringLiteral("SELECT name FROM system.tables WHERE database = '%1' AND engine NOT LIKE '%View%' ORDER BY name")
                .arg(esc),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::Db2 || fam == CloneFamily::Firebird ||
               fam == CloneFamily::SapHana || fam == CloneFamily::H2Family ||
               fam == CloneFamily::AnsiSql || fam == CloneFamily::RemoteSqlite) {
        return queryExtendedTables(db, kind, database, schema, isSchemaScope, cancel);
    } else if (fam == CloneFamily::Cql) {
        return queryCqlTables(db, scope, cancel);
    } else {
        return db.tables();
    }
    QStringList out;
    out.reserve(int(r.rows.size()));
    for (int i = 0; i < int(r.rows.size()); ++i)
        out.push_back(firstCellText(r, i, 0));
    return out;
}

CloneSourceBundle inspectSourceBundle(Database &sourceDb,
                                      const DatabaseCloneRequest &request,
                                      const Cancellation &cancel,
                                      const std::function<void(const QString &, int, int)> &onProgress) {
    CloneSourceBundle bundle;
    switch (classifyCloneFamily(request.source.driver)) {
    case CloneFamily::MySql:
    case CloneFamily::AnalyticalMySql:
        inspectMySqlBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    case CloneFamily::Postgres:
        inspectPostgresBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    case CloneFamily::Oracle:
    case CloneFamily::Dameng:
        inspectOracleOrDamengBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    case CloneFamily::SqlServer:
        inspectSqlServerBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    case CloneFamily::ClickHouse:
        inspectClickHouseBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    case CloneFamily::SQLite:
        inspectSqliteBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    case CloneFamily::DuckDb:
        inspectDuckDbBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    case CloneFamily::Db2:
    case CloneFamily::Firebird:
    case CloneFamily::SapHana:
    case CloneFamily::H2Family:
    case CloneFamily::AnsiSql:
    case CloneFamily::RemoteSqlite:
        inspectExtendedSourceBundle(sourceDb, request, bundle, cancel, onProgress);
        break;
    default:
        throw std::runtime_error(trText("当前数据库类型暂不支持原生直拷。").toUtf8().constData());
    }
    return bundle;
}

QString createTargetScopeSql(const DatabaseCloneRequest &request,
                             const CloneSourceBundle &bundle,
                             bool dropFirst) {
    const DatabaseKind kind = request.target.driver;
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString dst = quoteIdent(request.targetScopeName(), kind);
    Q_UNUSED(dropFirst);

    if (fam == CloneFamily::MySql || fam == CloneFamily::AnalyticalMySql) {
        const QString cs = !request.options.charset.trimmed().isEmpty()
            ? request.options.charset.trimmed()
            : bundle.charset.trimmed();
        const QString coll = !request.options.collation.trimmed().isEmpty()
            ? request.options.collation.trimmed()
            : bundle.collation.trimmed();
        QString sql = QStringLiteral("CREATE DATABASE IF NOT EXISTS %1").arg(dst);
        if (fam == CloneFamily::MySql) {
            if (!cs.isEmpty())
                sql += QStringLiteral(" CHARACTER SET %1").arg(cs);
            if (!coll.isEmpty())
                sql += QStringLiteral(" COLLATE %1").arg(coll);
        }
        return sql;
    }
    if (fam == CloneFamily::Postgres || fam == CloneFamily::DuckDb) {
        if (request.isSchemaScope)
            return QStringLiteral("CREATE SCHEMA IF NOT EXISTS %1").arg(dst);
        return QStringLiteral("CREATE DATABASE %1").arg(dst);
    }
    if (fam == CloneFamily::SqlServer) {
        if (request.isSchemaScope)
            return QStringLiteral("IF NOT EXISTS (SELECT 1 FROM sys.schemas WHERE name = N'%1') EXEC(N'CREATE SCHEMA %2')")
                .arg(escapeSqlLiteral(request.targetScopeName()), escapeSqlLiteral(dst));
        return QStringLiteral("IF DB_ID(N'%1') IS NULL CREATE DATABASE %2")
            .arg(escapeSqlLiteral(request.targetScopeName()), dst);
    }
    if (fam == CloneFamily::Oracle || fam == CloneFamily::Dameng) {
        return QStringLiteral("CREATE SCHEMA %1").arg(dst);
    }
    if (fam == CloneFamily::ClickHouse) {
        return QStringLiteral("CREATE DATABASE IF NOT EXISTS %1").arg(dst);
    }
    if (fam == CloneFamily::Db2 || fam == CloneFamily::SapHana ||
        fam == CloneFamily::H2Family || fam == CloneFamily::AnsiSql) {
        return createExtendedTargetScopeSql(request, bundle);
    }
    return {};
}

QString buildCreateTableFromColumnsFallback(Database &db,
                                            DatabaseKind kind,
                                            const QString &scope,
                                            const QString &tableName,
                                            const Cancellation &cancel,
                                            QStringList *deferredFksOut,
                                            QStringList *insertColsOut,
                                            bool *hasIdentityOut) {
    if (hasIdentityOut)
        *hasIdentityOut = false;
    if (classifyCloneFamily(kind) != CloneFamily::SqlServer)
        return {};
    const QString escScope = escapeSqlLiteral(scope);
    const QString escTable = escapeSqlLiteral(tableName);
    const auto cr = db.execute(
        QStringLiteral("SELECT c.name, ty.name, c.max_length, c.precision, c.scale, c.is_nullable, c.is_identity, "
                       "OBJECT_DEFINITION(c.default_object_id) "
                       "FROM sys.columns c "
                       "JOIN sys.tables t ON t.object_id = c.object_id "
                       "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                       "JOIN sys.types ty ON ty.user_type_id = c.user_type_id "
                       "WHERE s.name = N'%1' AND t.name = N'%2' ORDER BY c.column_id")
            .arg(escScope, escTable),
        metaLimits(), cancel);
    QStringList defs;
    for (int i = 0; i < int(cr.rows.size()); ++i) {
        const QString col = firstCellText(cr, i, 0);
        const QString typ = firstCellText(cr, i, 1);
        const qint64 maxLen = firstCellInt(cr, i, 2, 0);
        const qint64 prec = firstCellInt(cr, i, 3, 0);
        const qint64 scale = firstCellInt(cr, i, 4, 0);
        const bool nullable = cr.rows[i][5].toBool();
        const bool identity = cr.rows[i][6].toBool();
        const QString def = firstCellText(cr, i, 7);
        if (insertColsOut)
            insertColsOut->push_back(col);
        if (identity && hasIdentityOut)
            *hasIdentityOut = true;
        QString typeSql = typ;
        const QString lower = typ.toLower();
        if (lower == QLatin1String("varchar") || lower == QLatin1String("char") ||
            lower == QLatin1String("varbinary") || lower == QLatin1String("binary")) {
            typeSql += maxLen < 0 ? QStringLiteral("(MAX)") : QStringLiteral("(%1)").arg(maxLen);
        } else if (lower == QLatin1String("nvarchar") || lower == QLatin1String("nchar")) {
            typeSql += maxLen < 0 ? QStringLiteral("(MAX)") : QStringLiteral("(%1)").arg(maxLen / 2);
        } else if (lower == QLatin1String("decimal") || lower == QLatin1String("numeric")) {
            typeSql += QStringLiteral("(%1, %2)").arg(prec).arg(scale);
        }
        QString line = QStringLiteral("%1 %2").arg(quoteIdent(col, kind), typeSql);
        if (identity)
            line += QStringLiteral(" IDENTITY(1,1)");
        line += nullable ? QStringLiteral(" NULL") : QStringLiteral(" NOT NULL");
        if (!def.isEmpty())
            line += QStringLiteral(" DEFAULT %1").arg(def);
        defs.push_back(line);
    }

    // Foreign keys collected separately if requested
    try {
        const auto fkr = db.execute(
            QStringLiteral("SELECT fk.name, "
                           "STUFF((SELECT ', ' + QUOTENAME(c1.name) FROM sys.foreign_key_columns fkc1 "
                           "JOIN sys.columns c1 ON c1.object_id = fkc1.parent_object_id AND c1.column_id = fkc1.parent_column_id "
                           "WHERE fkc1.constraint_object_id = fk.object_id ORDER BY fkc1.constraint_column_id FOR XML PATH('')), 1, 2, ''), "
                           "rs.name, rt.name, "
                           "STUFF((SELECT ', ' + QUOTENAME(c2.name) FROM sys.foreign_key_columns fkc2 "
                           "JOIN sys.columns c2 ON c2.object_id = fkc2.referenced_object_id AND c2.column_id = fkc2.referenced_column_id "
                           "WHERE fkc2.constraint_object_id = fk.object_id ORDER BY fkc2.constraint_column_id FOR XML PATH('')), 1, 2, '') "
                           "FROM sys.foreign_keys fk "
                           "JOIN sys.tables pt ON pt.object_id = fk.parent_object_id "
                           "JOIN sys.schemas ps ON ps.schema_id = pt.schema_id "
                           "JOIN sys.tables rt ON rt.object_id = fk.referenced_object_id "
                           "JOIN sys.schemas rs ON rs.schema_id = rt.schema_id "
                           "WHERE ps.name = N'%1' AND pt.name = N'%2'")
                .arg(escScope, escTable),
            metaLimits(), cancel);
        for (int i = 0; i < int(fkr.rows.size()); ++i) {
            const QString fkName = firstCellText(fkr, i, 0);
            const QString srcCols = firstCellText(fkr, i, 1);
            const QString refSchema = firstCellText(fkr, i, 2);
            const QString refTable = firstCellText(fkr, i, 3);
            const QString refCols = firstCellText(fkr, i, 4);
            const QString fkClause = QStringLiteral("CONSTRAINT %1 FOREIGN KEY (%2) REFERENCES %3(%4)")
                                         .arg(quoteIdent(fkName, kind), srcCols,
                                              qualifyObject(refSchema, refTable, kind), refCols);
            if (deferredFksOut)
                deferredFksOut->push_back(fkClause);
            else
                defs.push_back(fkClause);
        }
    } catch (...) {
    }
    return QStringLiteral("CREATE TABLE %1 (\n  %2\n)")
        .arg(qualifyObject(scope, tableName, kind), defs.join(QStringLiteral(",\n  ")));
}

} // namespace quesail::clone_internal
