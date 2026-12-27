// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"

#include "quesail/i18n.hpp"

#include <QHash>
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

QString buildColumnDdlLine(DatabaseKind kind,
                           const QString &colName,
                           const QString &dataType,
                           qint64 length,
                           qint64 scale,
                           bool nullable,
                           const QString &defaultVal) {
    QString typeSql = dataType.trimmed();
    const QString upper = typeSql.toUpper();
    if (length > 0 && !typeSql.contains(QLatin1Char('('))) {
        if (upper == QLatin1String("VARCHAR") || upper == QLatin1String("CHAR") ||
            upper == QLatin1String("VARCHAR2") || upper == QLatin1String("NVARCHAR") ||
            upper == QLatin1String("NVARCHAR2") || upper == QLatin1String("VARBINARY") ||
            upper == QLatin1String("BINARY") || upper == QLatin1String("CHARACTER VARYING")) {
            typeSql += QStringLiteral("(%1)").arg(length);
        } else if (upper == QLatin1String("DECIMAL") || upper == QLatin1String("NUMERIC") ||
                   upper == QLatin1String("NUMBER")) {
            typeSql += scale > 0
                ? QStringLiteral("(%1, %2)").arg(length).arg(scale)
                : QStringLiteral("(%1)").arg(length);
        }
    }
    QString line = QStringLiteral("%1 %2").arg(quoteIdent(colName, kind), typeSql);
    if (!defaultVal.trimmed().isEmpty())
        line += QStringLiteral(" DEFAULT %1").arg(defaultVal.trimmed());
    if (!nullable)
        line += QStringLiteral(" NOT NULL");
    return line;
}

QString firebirdFieldTypeSql(int fieldType, int subType, int length, int scale) {
    switch (fieldType) {
    case 7:
        return scale < 0 ? QStringLiteral("NUMERIC(4, %1)").arg(-scale) : QStringLiteral("SMALLINT");
    case 8:
        return scale < 0 ? QStringLiteral("NUMERIC(9, %1)").arg(-scale) : QStringLiteral("INTEGER");
    case 10:
        return QStringLiteral("FLOAT");
    case 12:
        return QStringLiteral("DATE");
    case 13:
        return QStringLiteral("TIME");
    case 14:
        return QStringLiteral("CHAR(%1)").arg(qMax(1, length));
    case 16:
        if (scale < 0)
            return QStringLiteral("DECIMAL(18, %1)").arg(-scale);
        return subType == 1 ? QStringLiteral("NUMERIC(18, 0)") : QStringLiteral("BIGINT");
    case 23:
        return QStringLiteral("BOOLEAN");
    case 27:
        return QStringLiteral("DOUBLE PRECISION");
    case 35:
        return QStringLiteral("TIMESTAMP");
    case 37:
        return QStringLiteral("VARCHAR(%1)").arg(qMax(1, length));
    case 261:
        return subType == 1 ? QStringLiteral("BLOB SUB_TYPE TEXT") : QStringLiteral("BLOB");
    default:
        return QStringLiteral("VARCHAR(255)");
    }
}

void inspectDb2Bundle(Database &db,
                      const DatabaseCloneRequest &req,
                      CloneSourceBundle &bundle,
                      const Cancellation &cancel,
                      const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcSchema = req.sourceScopeName().toUpper();
    const QString dstSchema = req.targetScopeName();
    const QString escSchema = escapeSqlLiteral(srcSchema);
    const DatabaseKind kind = req.source.driver;

    if (req.scope.includeSequences) {
        try {
            const auto sr = db.execute(
                QStringLiteral("SELECT SEQNAME, START, INCREMENT FROM SYSCAT.SEQUENCES "
                               "WHERE SEQSCHEMA = '%1' AND SEQTYPE = 'S' ORDER BY SEQNAME")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(sr.rows.size()); ++i) {
                CloneSequenceInfo seq;
                seq.name = firstCellText(sr, i, 0).trimmed();
                seq.lastValue = firstCellInt(sr, i, 1, 1);
                const qint64 inc = qMax<qint64>(1, firstCellInt(sr, i, 2, 1));
                seq.createDdl = QStringLiteral("CREATE SEQUENCE %1 START WITH %2 INCREMENT BY %3")
                                    .arg(qualifyObject(dstSchema, seq.name, kind))
                                    .arg(seq.lastValue)
                                    .arg(inc);
                bundle.sequences.push_back(seq);
            }
        } catch (...) {
        }
    }

    const auto tr = db.execute(
        QStringLiteral("SELECT TABNAME, COALESCE(CARD, 0) FROM SYSCAT.TABLES "
                       "WHERE TABSCHEMA = '%1' AND TYPE = 'T' ORDER BY TABNAME")
            .arg(escSchema),
        metaLimits(), cancel);
    const int total = int(tr.rows.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString tname = firstCellText(tr, i, 0).trimmed();
        if (!shouldIncludeTable(req.scope, tname))
            continue;
        CloneTableInfo ti;
        ti.name = tname;
        ti.estimatedRows = qMax<qint64>(0, firstCellInt(tr, i, 1, 0));
        try {
            const QString nativeDdl = db.readDb2TableDdl(srcSchema, tname, cancel);
            if (!nativeDdl.trimmed().isEmpty())
                ti.createDdl = nativeDdl.trimmed();
        } catch (...) {
        }
        try {
            const auto cr = db.execute(
                QStringLiteral("SELECT COLNAME, TYPENAME, LENGTH, SCALE, NULLS, DEFAULT, GENERATED "
                               "FROM SYSCAT.COLUMNS WHERE TABSCHEMA = '%1' AND TABNAME = '%2' ORDER BY COLNO")
                    .arg(escSchema, escapeSqlLiteral(tname)),
                metaLimits(), cancel);
            QStringList defs;
            for (int r = 0; r < int(cr.rows.size()); ++r) {
                const QString col = firstCellText(cr, r, 0).trimmed();
                const QString typ = firstCellText(cr, r, 1).trimmed();
                const qint64 len = firstCellInt(cr, r, 2, 0);
                const qint64 scale = firstCellInt(cr, r, 3, 0);
                const bool nullable = (firstCellText(cr, r, 4).trimmed().toUpper() == QLatin1String("Y"));
                const QString def = firstCellText(cr, r, 5).trimmed();
                const QString gen = firstCellText(cr, r, 6).trimmed();
                if (gen.isEmpty() || gen == QLatin1String(" "))
                    ti.insertColumns.push_back(col);
                else if (gen == QLatin1String("A") || gen == QLatin1String("D"))
                    ti.hasIdentityColumn = true;
                defs.push_back(buildColumnDdlLine(kind, col, typ, len, scale, nullable, def));
            }
            if (ti.createDdl.isEmpty() && !defs.isEmpty()) {
                ti.createDdl = QStringLiteral("CREATE TABLE %1 (\n  %2\n)")
                                   .arg(qualifyObject(srcSchema, tname, kind),
                                        defs.join(QStringLiteral(",\n  ")));
            }
        } catch (...) {
        }
        bundle.tables.push_back(ti);
        if (onProgress)
            onProgress(tname, i + 1, qMax(1, total));
    }

    if (req.scope.includeViews) {
        try {
            const auto vr = db.execute(
                QStringLiteral("SELECT VIEWNAME, TEXT FROM SYSCAT.VIEWS WHERE VIEWSCHEMA = '%1' ORDER BY VIEWNAME")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(vr.rows.size()); ++i) {
                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::View;
                obj.name = firstCellText(vr, i, 0).trimmed();
                obj.ddl = firstCellText(vr, i, 1).trimmed();
                if (!obj.ddl.isEmpty())
                    bundle.views.push_back(obj);
            }
        } catch (...) {
        }
    }
}

void inspectFirebirdBundle(Database &db,
                           const DatabaseCloneRequest &req,
                           CloneSourceBundle &bundle,
                           const Cancellation &cancel,
                           const std::function<void(const QString &, int, int)> &onProgress) {
    const DatabaseKind kind = req.source.driver;
    if (req.scope.includeSequences) {
        try {
            const auto sr = db.execute(
                QStringLiteral("SELECT TRIM(RDB$GENERATOR_NAME) FROM RDB$GENERATORS "
                               "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ORDER BY RDB$GENERATOR_NAME"),
                metaLimits(), cancel);
            for (int i = 0; i < int(sr.rows.size()); ++i) {
                CloneSequenceInfo seq;
                seq.name = firstCellText(sr, i, 0).trimmed();
                seq.createDdl = QStringLiteral("CREATE SEQUENCE %1").arg(quoteIdent(seq.name, kind));
                bundle.sequences.push_back(seq);
            }
        } catch (...) {
        }
    }

    const auto tr = db.execute(
        QStringLiteral("SELECT TRIM(RDB$RELATION_NAME) FROM RDB$RELATIONS "
                       "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 AND RDB$VIEW_BLR IS NULL "
                       "ORDER BY RDB$RELATION_NAME"),
        metaLimits(), cancel);
    const int total = int(tr.rows.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString tname = firstCellText(tr, i, 0).trimmed();
        if (!shouldIncludeTable(req.scope, tname))
            continue;
        CloneTableInfo ti;
        ti.name = tname;
        try {
            const auto cr = db.execute(
                QStringLiteral("SELECT TRIM(rf.RDB$FIELD_NAME), f.RDB$FIELD_TYPE, COALESCE(f.RDB$FIELD_SUB_TYPE, 0), "
                               "COALESCE(f.RDB$CHARACTER_LENGTH, f.RDB$FIELD_LENGTH, 0), COALESCE(f.RDB$FIELD_SCALE, 0), "
                               "COALESCE(rf.RDB$NULL_FLAG, 0) "
                               "FROM RDB$RELATION_FIELDS rf JOIN RDB$FIELDS f ON f.RDB$FIELD_NAME = rf.RDB$FIELD_SOURCE "
                               "WHERE TRIM(rf.RDB$RELATION_NAME) = '%1' ORDER BY rf.RDB$FIELD_POSITION")
                    .arg(escapeSqlLiteral(tname)),
                metaLimits(), cancel);
            QStringList defs;
            for (int r = 0; r < int(cr.rows.size()); ++r) {
                const QString col = firstCellText(cr, r, 0).trimmed();
                const int ftype = int(firstCellInt(cr, r, 1, 37));
                const int sub = int(firstCellInt(cr, r, 2, 0));
                const int len = int(firstCellInt(cr, r, 3, 255));
                const int scale = int(firstCellInt(cr, r, 4, 0));
                const bool notNull = (firstCellInt(cr, r, 5, 0) != 0);
                ti.insertColumns.push_back(col);
                QString line = QStringLiteral("%1 %2").arg(quoteIdent(col, kind), firebirdFieldTypeSql(ftype, sub, len, scale));
                if (notNull)
                    line += QStringLiteral(" NOT NULL");
                defs.push_back(line);
            }
            if (!defs.isEmpty()) {
                ti.createDdl = QStringLiteral("CREATE TABLE %1 (\n  %2\n)")
                                   .arg(quoteIdent(tname, kind), defs.join(QStringLiteral(",\n  ")));
            }
        } catch (...) {
        }
        bundle.tables.push_back(ti);
        if (onProgress)
            onProgress(tname, i + 1, qMax(1, total));
    }

    if (req.scope.includeViews) {
        try {
            const auto vr = db.execute(
                QStringLiteral("SELECT TRIM(RDB$RELATION_NAME), RDB$VIEW_SOURCE FROM RDB$RELATIONS "
                               "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 AND RDB$VIEW_BLR IS NOT NULL "
                               "ORDER BY RDB$RELATION_NAME"),
                metaLimits(), cancel);
            for (int i = 0; i < int(vr.rows.size()); ++i) {
                const QString vname = firstCellText(vr, i, 0).trimmed();
                const QString src = firstCellText(vr, i, 1).trimmed();
                if (!src.isEmpty()) {
                    CloneObjectDdl obj;
                    obj.kind = DatabaseCloneObjectKind::View;
                    obj.name = vname;
                    obj.ddl = QStringLiteral("CREATE OR ALTER VIEW %1 AS %2").arg(quoteIdent(vname, kind), src);
                    bundle.views.push_back(obj);
                }
            }
        } catch (...) {
        }
    }
}

void inspectSapHanaBundle(Database &db,
                          const DatabaseCloneRequest &req,
                          CloneSourceBundle &bundle,
                          const Cancellation &cancel,
                          const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcSchema = req.sourceScopeName();
    const QString dstSchema = req.targetScopeName();
    const QString escSchema = escapeSqlLiteral(srcSchema);
    const DatabaseKind kind = req.source.driver;

    if (req.scope.includeSequences) {
        try {
            const auto sr = db.execute(
                QStringLiteral("SELECT SEQUENCE_NAME FROM SYS.SEQUENCES WHERE SCHEMA_NAME = '%1' ORDER BY SEQUENCE_NAME")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(sr.rows.size()); ++i) {
                CloneSequenceInfo seq;
                seq.name = firstCellText(sr, i, 0);
                seq.createDdl = QStringLiteral("CREATE SEQUENCE %1").arg(qualifyObject(dstSchema, seq.name, kind));
                bundle.sequences.push_back(seq);
            }
        } catch (...) {
        }
    }

    const auto tr = db.execute(
        QStringLiteral("SELECT TABLE_NAME, COALESCE(RECORD_COUNT, 0) FROM SYS.TABLES "
                       "WHERE SCHEMA_NAME = '%1' ORDER BY TABLE_NAME")
            .arg(escSchema),
        metaLimits(), cancel);
    const int total = int(tr.rows.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString tname = firstCellText(tr, i, 0);
        if (!shouldIncludeTable(req.scope, tname))
            continue;
        CloneTableInfo ti;
        ti.name = tname;
        ti.estimatedRows = qMax<qint64>(0, firstCellInt(tr, i, 1, 0));
        try {
            const auto cr = db.execute(
                QStringLiteral("SELECT COLUMN_NAME, DATA_TYPE_NAME, LENGTH, SCALE, IS_NULLABLE, DEFAULT_VALUE "
                               "FROM SYS.TABLE_COLUMNS WHERE SCHEMA_NAME = '%1' AND TABLE_NAME = '%2' ORDER BY POSITION")
                    .arg(escSchema, escapeSqlLiteral(tname)),
                metaLimits(), cancel);
            QStringList defs;
            for (int r = 0; r < int(cr.rows.size()); ++r) {
                const QString col = firstCellText(cr, r, 0);
                const QString typ = firstCellText(cr, r, 1);
                const qint64 len = firstCellInt(cr, r, 2, 0);
                const qint64 scale = firstCellInt(cr, r, 3, 0);
                const bool nullable = (firstCellText(cr, r, 4).toUpper() == QLatin1String("TRUE"));
                const QString def = firstCellText(cr, r, 5);
                ti.insertColumns.push_back(col);
                defs.push_back(buildColumnDdlLine(kind, col, typ, len, scale, nullable, def));
            }
            if (!defs.isEmpty()) {
                ti.createDdl = QStringLiteral("CREATE COLUMN TABLE %1 (\n  %2\n)")
                                   .arg(qualifyObject(srcSchema, tname, kind),
                                        defs.join(QStringLiteral(",\n  ")));
            }
        } catch (...) {
        }
        bundle.tables.push_back(ti);
        if (onProgress)
            onProgress(tname, i + 1, qMax(1, total));
    }

    if (req.scope.includeViews) {
        try {
            const auto vr = db.execute(
                QStringLiteral("SELECT VIEW_NAME, DEFINITION FROM SYS.VIEWS WHERE SCHEMA_NAME = '%1' ORDER BY VIEW_NAME")
                    .arg(escSchema),
                metaLimits(), cancel);
            for (int i = 0; i < int(vr.rows.size()); ++i) {
                const QString vname = firstCellText(vr, i, 0);
                const QString def = firstCellText(vr, i, 1).trimmed();
                if (!def.isEmpty()) {
                    CloneObjectDdl obj;
                    obj.kind = DatabaseCloneObjectKind::View;
                    obj.name = vname;
                    obj.ddl = QStringLiteral("CREATE VIEW %1 AS %2").arg(qualifyObject(srcSchema, vname, kind), def);
                    bundle.views.push_back(obj);
                }
            }
        } catch (...) {
        }
    }
}

void inspectAnsiInformationSchemaBundle(Database &db,
                                        const DatabaseCloneRequest &req,
                                        CloneSourceBundle &bundle,
                                        const Cancellation &cancel,
                                        const std::function<void(const QString &, int, int)> &onProgress) {
    const QString srcScope = req.sourceScopeName();
    const QString escScope = escapeSqlLiteral(srcScope);
    const DatabaseKind kind = req.source.driver;

    // 1. Enumerate base tables via INFORMATION_SCHEMA or JDBC metadata fallback.
    QStringList tableNames;
    QStringList viewNames;
    try {
        const auto tr = db.execute(
            QStringLiteral("SELECT TABLE_NAME, TABLE_TYPE FROM INFORMATION_SCHEMA.TABLES "
                           "WHERE UPPER(TABLE_SCHEMA) = UPPER('%1') ORDER BY TABLE_NAME")
                .arg(escScope),
            metaLimits(), cancel);
        for (int i = 0; i < int(tr.rows.size()); ++i) {
            const QString tname = firstCellText(tr, i, 0);
            const QString ttype = firstCellText(tr, i, 1).toUpper();
            if (ttype.contains(QStringLiteral("VIEW"))) {
                if (req.scope.includeViews)
                    viewNames.push_back(tname);
            } else if (shouldIncludeTable(req.scope, tname)) {
                tableNames.push_back(tname);
            }
        }
    } catch (...) {
        try {
            const auto jr = db.jdbcMetadata(JdbcMetadata::GenericRelations, srcScope, QString{}, metaLimits(), cancel);
            for (int i = 0; i < int(jr.rows.size()); ++i) {
                const QString tname = firstCellText(jr, i, 0);
                if (!tname.isEmpty() && shouldIncludeTable(req.scope, tname))
                    tableNames.push_back(tname);
            }
        } catch (...) {
            const auto fallback = db.tables();
            for (const QString &tname : fallback) {
                if (shouldIncludeTable(req.scope, tname))
                    tableNames.push_back(tname);
            }
        }
    }

    const int total = int(tableNames.size());
    for (int i = 0; i < total; ++i) {
        throwIfCancelled(cancel);
        const QString tname = tableNames[i];
        CloneTableInfo ti;
        ti.name = tname;
        QStringList defs;
        try {
            const auto cr = db.execute(
                QStringLiteral("SELECT COLUMN_NAME, DATA_TYPE, CHARACTER_MAXIMUM_LENGTH, "
                               "NUMERIC_PRECISION, NUMERIC_SCALE, IS_NULLABLE, COLUMN_DEFAULT "
                               "FROM INFORMATION_SCHEMA.COLUMNS "
                               "WHERE UPPER(TABLE_SCHEMA) = UPPER('%1') AND UPPER(TABLE_NAME) = UPPER('%2') "
                               "ORDER BY ORDINAL_POSITION")
                    .arg(escScope, escapeSqlLiteral(tname)),
                metaLimits(), cancel);
            for (int r = 0; r < int(cr.rows.size()); ++r) {
                const QString col = firstCellText(cr, r, 0);
                const QString typ = firstCellText(cr, r, 1);
                const qint64 charLen = firstCellInt(cr, r, 2, 0);
                const qint64 numPrec = firstCellInt(cr, r, 3, 0);
                const qint64 numScale = firstCellInt(cr, r, 4, 0);
                const bool nullable = (firstCellText(cr, r, 5).toUpper() != QLatin1String("NO"));
                const QString def = firstCellText(cr, r, 6);
                ti.insertColumns.push_back(col);
                defs.push_back(buildColumnDdlLine(kind, col, typ, charLen > 0 ? charLen : numPrec,
                                                  numScale, nullable, def));
            }
        } catch (...) {
            try {
                const auto jr = db.jdbcMetadata(JdbcMetadata::GenericColumns, srcScope, tname, metaLimits(), cancel);
                for (int r = 0; r < int(jr.rows.size()); ++r) {
                    const QString col = firstCellText(jr, r, 0);
                    const QString typ = jr.rows[r].size() > 1 ? firstCellText(jr, r, 1) : QStringLiteral("VARCHAR(255)");
                    if (!col.isEmpty()) {
                        ti.insertColumns.push_back(col);
                        defs.push_back(QStringLiteral("%1 %2").arg(quoteIdent(col, kind), typ));
                    }
                }
            } catch (...) {
            }
        }
        if (!defs.isEmpty()) {
            ti.createDdl = QStringLiteral("CREATE TABLE %1 (\n  %2\n)")
                               .arg(qualifyObject(srcScope, tname, kind),
                                    defs.join(QStringLiteral(",\n  ")));
        }
        bundle.tables.push_back(ti);
        if (onProgress)
            onProgress(tname, i + 1, qMax(1, total));
    }

    if (req.scope.includeViews && !viewNames.isEmpty()) {
        try {
            const auto vr = db.execute(
                QStringLiteral("SELECT TABLE_NAME, VIEW_DEFINITION FROM INFORMATION_SCHEMA.VIEWS "
                               "WHERE UPPER(TABLE_SCHEMA) = UPPER('%1') ORDER BY TABLE_NAME")
                    .arg(escScope),
                metaLimits(), cancel);
            for (int i = 0; i < int(vr.rows.size()); ++i) {
                const QString vname = firstCellText(vr, i, 0);
                const QString def = firstCellText(vr, i, 1).trimmed();
                if (!def.isEmpty()) {
                    CloneObjectDdl obj;
                    obj.kind = DatabaseCloneObjectKind::View;
                    obj.name = vname;
                    obj.ddl = def.toUpper().startsWith(QStringLiteral("CREATE"))
                        ? def
                        : QStringLiteral("CREATE VIEW %1 AS %2").arg(qualifyObject(srcScope, vname, kind), def);
                    bundle.views.push_back(obj);
                }
            }
        } catch (...) {
        }
    }
}

void inspectRemoteSqliteBundle(Database &db,
                               const DatabaseCloneRequest &req,
                               CloneSourceBundle &bundle,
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
        if (type == QLatin1String("table") && shouldIncludeTable(req.scope, name)) {
            CloneTableInfo ti;
            ti.name = name;
            ti.createDdl = ddl;
            try {
                const auto cr = db.execute(
                    QStringLiteral("PRAGMA table_info(%1)").arg(quoteIdent(name, DatabaseKind::SQLite)),
                    metaLimits(), cancel);
                for (int r = 0; r < int(cr.rows.size()); ++r)
                    ti.insertColumns.push_back(firstCellText(cr, r, 1));
            } catch (...) {
            }
            bundle.tables.push_back(ti);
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
}

} // namespace

bool isExtendedTableExistsInTarget(Database &db,
                                   DatabaseKind kind,
                                   const QString &scope,
                                   const QString &tableName,
                                   const Cancellation &cancel) {
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString escScope = escapeSqlLiteral(scope);
    const QString escTable = escapeSqlLiteral(tableName);
    try {
        QueryResult r;
        if (fam == CloneFamily::Db2) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM SYSCAT.TABLES WHERE TABSCHEMA = '%1' AND TABNAME = '%2' FETCH FIRST 1 ROWS ONLY")
                    .arg(escScope.toUpper(), escTable.toUpper()),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::Firebird) {
            r = db.execute(
                QStringLiteral("SELECT FIRST 1 1 FROM RDB$RELATIONS WHERE TRIM(RDB$RELATION_NAME) = '%1'")
                    .arg(escTable.toUpper()),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::SapHana) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM SYS.TABLES WHERE SCHEMA_NAME = '%1' AND TABLE_NAME = '%2' LIMIT 1")
                    .arg(escScope, escTable),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::RemoteSqlite) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = '%1' LIMIT 1")
                    .arg(escTable),
                ddlLimits(), cancel);
        } else {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM INFORMATION_SCHEMA.TABLES "
                               "WHERE UPPER(TABLE_SCHEMA) = UPPER('%1') AND UPPER(TABLE_NAME) = UPPER('%2')")
                    .arg(escScope, escTable),
                ddlLimits(), cancel);
        }
        return !r.rows.isEmpty();
    } catch (...) {
        return false;
    }
}

bool queryExtendedScopeExists(Database &db,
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
    try {
        QueryResult r;
        if (fam == CloneFamily::Db2) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM SYSCAT.SCHEMATA WHERE SCHEMANAME = '%1' FETCH FIRST 1 ROWS ONLY")
                    .arg(esc.toUpper()),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::SapHana) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM SYS.SCHEMAS WHERE SCHEMA_NAME = '%1' LIMIT 1").arg(esc),
                ddlLimits(), cancel);
        } else if (kind == DatabaseKind::Derby) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM SYS.SYSSCHEMAS WHERE SCHEMANAME = '%1'").arg(esc.toUpper()),
                ddlLimits(), cancel);
        } else if (fam == CloneFamily::H2Family || fam == CloneFamily::AnsiSql) {
            r = db.execute(
                QStringLiteral("SELECT 1 FROM INFORMATION_SCHEMA.SCHEMATA WHERE UPPER(SCHEMA_NAME) = UPPER('%1')")
                    .arg(esc),
                ddlLimits(), cancel);
        } else {
            return false;
        }
        return !r.rows.isEmpty();
    } catch (...) {
        return false;
    }
}

QStringList queryExtendedTables(Database &db,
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
    if (fam == CloneFamily::Db2) {
        r = db.execute(
            QStringLiteral("SELECT TABNAME FROM SYSCAT.TABLES WHERE TABSCHEMA = '%1' AND TYPE = 'T' ORDER BY TABNAME")
                .arg(esc.toUpper()),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::Firebird) {
        r = db.execute(
            QStringLiteral("SELECT TRIM(RDB$RELATION_NAME) FROM RDB$RELATIONS "
                           "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 AND RDB$VIEW_BLR IS NULL ORDER BY RDB$RELATION_NAME"),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::SapHana) {
        r = db.execute(
            QStringLiteral("SELECT TABLE_NAME FROM SYS.TABLES WHERE SCHEMA_NAME = '%1' ORDER BY TABLE_NAME")
                .arg(esc),
            metaLimits(), cancel);
    } else if (fam == CloneFamily::RemoteSqlite) {
        r = db.execute(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name"),
            metaLimits(), cancel);
    } else {
        try {
            r = db.execute(
                QStringLiteral("SELECT TABLE_NAME FROM INFORMATION_SCHEMA.TABLES "
                               "WHERE UPPER(TABLE_SCHEMA) = UPPER('%1') AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME")
                    .arg(esc),
                metaLimits(), cancel);
        } catch (...) {
            return db.tables();
        }
    }
    QStringList out;
    out.reserve(int(r.rows.size()));
    for (int i = 0; i < int(r.rows.size()); ++i)
        out.push_back(firstCellText(r, i, 0).trimmed());
    return out;
}

void inspectExtendedSourceBundle(Database &db,
                                 const DatabaseCloneRequest &req,
                                 CloneSourceBundle &bundle,
                                 const Cancellation &cancel,
                                 const std::function<void(const QString &, int, int)> &onProgress) {
    switch (classifyCloneFamily(req.source.driver)) {
    case CloneFamily::Db2:
        inspectDb2Bundle(db, req, bundle, cancel, onProgress);
        break;
    case CloneFamily::Firebird:
        inspectFirebirdBundle(db, req, bundle, cancel, onProgress);
        break;
    case CloneFamily::SapHana:
        inspectSapHanaBundle(db, req, bundle, cancel, onProgress);
        break;
    case CloneFamily::RemoteSqlite:
        inspectRemoteSqliteBundle(db, req, bundle, cancel, onProgress);
        break;
    case CloneFamily::H2Family:
    case CloneFamily::AnsiSql:
        inspectAnsiInformationSchemaBundle(db, req, bundle, cancel, onProgress);
        break;
    default:
        throw std::runtime_error(trText("当前数据库类型暂不支持原生直拷。").toUtf8().constData());
    }
}

QString createExtendedTargetScopeSql(const DatabaseCloneRequest &request,
                                     const CloneSourceBundle &bundle) {
    Q_UNUSED(bundle);
    const DatabaseKind kind = request.target.driver;
    const CloneFamily fam = classifyCloneFamily(kind);
    const QString dst = quoteIdent(request.targetScopeName(), kind);
    if (fam == CloneFamily::Db2 || fam == CloneFamily::SapHana || kind == DatabaseKind::Derby)
        return QStringLiteral("CREATE SCHEMA %1").arg(dst);
    if (fam == CloneFamily::H2Family)
        return QStringLiteral("CREATE SCHEMA IF NOT EXISTS %1").arg(dst);
    if (fam == CloneFamily::AnsiSql) {
        if (!request.isSchemaScope &&
            (isHiveThrift(kind) || kind == DatabaseKind::Databend || kind == DatabaseKind::Impala ||
             kind == DatabaseKind::Snowflake || kind == DatabaseKind::BigQuery)) {
            return QStringLiteral("CREATE DATABASE IF NOT EXISTS %1").arg(dst);
        }
        return QStringLiteral("CREATE SCHEMA IF NOT EXISTS %1").arg(dst);
    }
    return {};
}

} // namespace quesail::clone_internal
