#include "firebird_pure_sql_export.hpp"

#include "quesail/table_design.hpp"
#include "table_design_internal.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void failExport(const QString &msg) {
    throw std::runtime_error(msg.toStdString());
}

QString fbLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString fbQuote(const QString &name) {
    return quoteIdentifier(name, DatabaseKind::Firebird);
}

QueryResult queryRows(Database &db, const QString &sql, const Cancellation &cancel, int maxRows = 5000) {
    if (cancel && cancel->load())
        failExport(QStringLiteral("操作已停止。"));
    const auto res = db.execute(sql, {maxRows, 16 * 1024 * 1024, 1024 * 1024}, cancel);
    if ((cancel && cancel->load()) || res.cancelled)
        failExport(QStringLiteral("操作已停止。"));
    if (!res.error.isEmpty())
        failExport(res.error);
    return res;
}

QString normDefault(QString s) {
    s = s.trimmed();
    static const QRegularExpression re(QStringLiteral("^DEFAULT\\s+"), QRegularExpression::CaseInsensitiveOption);
    s.remove(re);
    return s.trimmed();
}

QString normCheck(QString s) {
    s = s.trimmed();
    if (s.isEmpty()) return {};
    static const QRegularExpression re(QStringLiteral("^CHECK\\s*\\("), QRegularExpression::CaseInsensitiveOption);
    if (re.match(s).hasMatch() && s.endsWith(QLatin1Char(')'))) return s;
    if (s.startsWith(QLatin1Char('(')) && s.endsWith(QLatin1Char(')'))) return QStringLiteral("CHECK ") + s;
    return QStringLiteral("CHECK (%1)").arg(s);
}

void reportPhase(const TaskContext &task, qint64 bytes, const QString &msg) {
    if (task.report) task.report({bytes, 0, TaskUnit::Bytes, msg});
}

void appendComment(QStringList &comments, const QString &objectType, const QString &target, const QString &desc) {
    const QString trimmed = desc.trimmed();
    if (!trimmed.isEmpty())
        comments << QStringLiteral("COMMENT ON %1 %2 IS %3;").arg(objectType, target, fbLit(trimmed));
}

QString triggerTypeClause(int type) {
    // Firebird RDB$TRIGGER_TYPE decoding for DML & DB triggers.
    switch (type) {
    case 8192: return QStringLiteral("ON CONNECT");
    case 8193: return QStringLiteral("ON DISCONNECT");
    case 8194: return QStringLiteral("ON TRANSACTION START");
    case 8195: return QStringLiteral("ON TRANSACTION COMMIT");
    case 8196: return QStringLiteral("ON TRANSACTION ROLLBACK");
    default: break;
    }
    const QString timing = (type % 2 == 1) ? QStringLiteral("BEFORE") : QStringLiteral("AFTER");
    const int action = (type + 1) / 2;
    QStringList events;
    // Standard encoded multi-event triggers in Firebird:
    if (type == 1 || type == 2) events << QStringLiteral("INSERT");
    else if (type == 3 || type == 4) events << QStringLiteral("UPDATE");
    else if (type == 5 || type == 6) events << QStringLiteral("DELETE");
    else if (type == 17 || type == 18) events << QStringLiteral("INSERT") << QStringLiteral("UPDATE");
    else if (type == 25 || type == 26) events << QStringLiteral("INSERT") << QStringLiteral("DELETE");
    else if (type == 27 || type == 28) events << QStringLiteral("UPDATE") << QStringLiteral("DELETE");
    else if (type == 113 || type == 114) events << QStringLiteral("INSERT") << QStringLiteral("UPDATE") << QStringLiteral("DELETE");
    else {
        Q_UNUSED(action);
        events << QStringLiteral("INSERT");
    }
    return timing + QLatin1Char(' ') + events.join(QStringLiteral(" OR "));
}

} // namespace

QByteArray extractFirebirdPureSqlSchema(Database &db,
                                        const ConnectionProfile &profile,
                                        const TaskContext &task) {
    const auto &cancel = task.cancel;
    QStringList out;
    QStringList comments;
    QStringList deferredFks;
    QStringList compound;

    out << QStringLiteral("SET SQL DIALECT 3;\n");
    reportPhase(task, 0, QStringLiteral("正在导出 Firebird 角色、域、异常与序列"));

    // 1. Roles
    const auto roles = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$ROLE_NAME) FROM RDB$ROLES "
                       "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ORDER BY 1"), cancel);
    for (const auto &row : roles.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (!name.isEmpty())
            out << QStringLiteral("CREATE ROLE %1;").arg(fbQuote(name));
    }
    if (!roles.rows.isEmpty()) out << QString();

    // 2. Domains
    const auto domains = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM f.RDB$FIELD_NAME), ") +
        design::firebirdFieldTypeSql() +
        QStringLiteral(", COALESCE(f.RDB$NULL_FLAG, 0), "
                       "TRIM(TRAILING FROM CAST(SUBSTRING(f.RDB$DEFAULT_SOURCE FROM 1 FOR 4000) AS VARCHAR(4000))), "
                       "TRIM(TRAILING FROM CAST(SUBSTRING(f.RDB$VALIDATION_SOURCE FROM 1 FOR 4000) AS VARCHAR(4000))), "
                       "TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME), "
                       "TRIM(TRAILING FROM co.RDB$COLLATION_NAME), "
                       "TRIM(TRAILING FROM CAST(SUBSTRING(f.RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
                       "FROM RDB$FIELDS f "
                       "LEFT JOIN RDB$TYPES t ON t.RDB$TYPE = f.RDB$FIELD_TYPE AND t.RDB$FIELD_NAME = 'RDB$FIELD_TYPE' "
                       "LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID = f.RDB$CHARACTER_SET_ID "
                       "LEFT JOIN RDB$COLLATIONS co ON co.RDB$CHARACTER_SET_ID = f.RDB$CHARACTER_SET_ID "
                       "AND co.RDB$COLLATION_ID = f.RDB$COLLATION_ID "
                       "WHERE COALESCE(f.RDB$SYSTEM_FLAG, 0) = 0 "
                       "AND TRIM(TRAILING FROM f.RDB$FIELD_NAME) NOT STARTING WITH 'RDB$' ORDER BY 1"), cancel);
    for (const auto &row : domains.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty()) continue;
        const QString baseType = row.value(1).toString().trimmed();
        const bool notNull = row.value(2).toInt() != 0;
        const QString def = normDefault(row.value(3).toString());
        const QString chk = normCheck(row.value(4).toString());
        const QString cs = row.value(5).toString().trimmed();
        const QString co = row.value(6).toString().trimmed();
        const QString desc = row.value(7).toString().trimmed();
        const bool strLike = baseType.startsWith(QLatin1String("CHAR"), Qt::CaseInsensitive) ||
                             baseType.startsWith(QLatin1String("VARCHAR"), Qt::CaseInsensitive) ||
                             baseType.startsWith(QLatin1String("BLOB SUB_TYPE TEXT"), Qt::CaseInsensitive);
        QString ddl = QStringLiteral("CREATE DOMAIN %1 AS %2").arg(fbQuote(name), baseType.isEmpty() ? QStringLiteral("VARCHAR(64)") : baseType);
        if (strLike && !cs.isEmpty() && !baseType.contains(QLatin1String("CHARACTER SET"), Qt::CaseInsensitive))
            ddl += QStringLiteral(" CHARACTER SET %1").arg(cs);
        if (!def.isEmpty()) ddl += QStringLiteral(" DEFAULT %1").arg(def);
        if (notNull) ddl += QStringLiteral(" NOT NULL");
        if (!chk.isEmpty()) ddl += QLatin1Char(' ') + chk;
        if (strLike && !co.isEmpty()) ddl += QStringLiteral(" COLLATE %1").arg(co);
        ddl += QLatin1Char(';');
        out << ddl;
        appendComment(comments, QStringLiteral("DOMAIN"), fbQuote(name), desc);
    }
    if (!domains.rows.isEmpty()) out << QString();

    // 3. Exceptions
    const auto excs = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$EXCEPTION_NAME), TRIM(TRAILING FROM RDB$MESSAGE), "
                       "TRIM(TRAILING FROM CAST(SUBSTRING(RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
                       "FROM RDB$EXCEPTIONS WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ORDER BY 1"), cancel);
    for (const auto &row : excs.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty()) continue;
        out << QStringLiteral("CREATE EXCEPTION %1 %2;").arg(fbQuote(name), fbLit(row.value(1).toString().trimmed()));
        appendComment(comments, QStringLiteral("EXCEPTION"), fbQuote(name), row.value(2).toString());
    }
    if (!excs.rows.isEmpty()) out << QString();

    // 4. Sequences / Generators
    const auto seqs = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$GENERATOR_NAME), "
                       "COALESCE(RDB$INITIAL_VALUE, 0), COALESCE(RDB$GENERATOR_INCREMENT, 1) "
                       "FROM RDB$GENERATORS WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ORDER BY 1"), cancel);
    for (const auto &row : seqs.rows) {
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty()) continue;
        const qint64 initVal = row.value(1).toLongLong();
        const qint64 inc = row.value(2).toLongLong();
        QString ddl = QStringLiteral("CREATE SEQUENCE %1").arg(fbQuote(name));
        if (initVal != 0) ddl += QStringLiteral(" START WITH %1").arg(initVal);
        if (inc != 1 && inc != 0) ddl += QStringLiteral(" INCREMENT BY %1").arg(inc);
        ddl += QLatin1Char(';');
        out << ddl;
    }
    if (!seqs.rows.isEmpty()) out << QString();

    // 5. Tables (must precede Views / Indexes / FKs / Triggers; FKs emitted after tables for data export order!)
    reportPhase(task, 0, QStringLiteral("正在导出 Firebird 表结构"));
    const auto tables = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$RELATION_NAME), COALESCE(RDB$RELATION_TYPE, 0), "
                       "TRIM(TRAILING FROM CAST(SUBSTRING(RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
                       "FROM RDB$RELATIONS WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 AND RDB$VIEW_BLR IS NULL "
                       "ORDER BY RDB$RELATION_NAME"), cancel);
    for (const auto &row : tables.rows) {
        const QString tblName = row.value(0).toString().trimmed();
        if (tblName.isEmpty()) continue;
        const int relType = row.value(1).toInt();
        const QString desc = row.value(2).toString().trimmed();
        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = profile.database;
        node.object = node.name = tblName;
        const auto def = readTableDefinition(db, profile, node, cancel, true);
        if (!def.exists) continue;
        const QString qTbl = fbQuote(tblName);
        QStringList body;
        QStringList pkCols;
        for (const auto &col : def.columns) {
            if (col.primaryKey > 0) pkCols << fbQuote(col.name);
            QString line = QStringLiteral("  %1").arg(fbQuote(col.name));
            if (!col.generatedExpression.isEmpty()) {
                line += QStringLiteral(" COMPUTED BY (%1)").arg(col.generatedExpression.trimmed());
            } else {
                line += QLatin1Char(' ') + (col.type.isEmpty() ? QStringLiteral("VARCHAR(64)") : col.type);
                if (col.autoIncrement) {
                    line += QStringLiteral(" GENERATED %1 AS IDENTITY").arg(
                        col.generation.compare(QLatin1String("ALWAYS"), Qt::CaseInsensitive) == 0
                            ? QStringLiteral("ALWAYS") : QStringLiteral("BY DEFAULT"));
                } else if (!col.defaultExpression.trimmed().isEmpty()) {
                    line += QStringLiteral(" DEFAULT %1").arg(normDefault(col.defaultExpression));
                }
                if (!col.nullable || col.primaryKey > 0 || col.autoIncrement)
                    line += QStringLiteral(" NOT NULL");
            }
            body << line;
            appendComment(comments, QStringLiteral("COLUMN"), qTbl + QLatin1Char('.') + fbQuote(col.name), col.comment);
        }
        if (!pkCols.isEmpty()) {
            const QString pkName = def.primaryKeyName.isEmpty() ? QStringLiteral("PK_") + tblName : def.primaryKeyName;
            body << QStringLiteral("  CONSTRAINT %1 PRIMARY KEY (%2)").arg(fbQuote(pkName), pkCols.join(QStringLiteral(", ")));
        }
        for (const auto &obj : def.objects) {
            if (obj.kind == TableObjectKind::Check && !obj.expression.trimmed().isEmpty()) {
                const QString chk = normCheck(obj.expression);
                if (!chk.isEmpty())
                    body << QStringLiteral("  CONSTRAINT %1 %2").arg(fbQuote(obj.name), chk);
            } else if (obj.kind == TableObjectKind::ForeignKey && !obj.columns.isEmpty() && !obj.referenceTable.isEmpty()) {
                QStringList srcCols, refCols;
                for (const auto &c : obj.columns) srcCols << fbQuote(c);
                for (const auto &c : obj.referenceColumns) refCols << fbQuote(c);
                QString fk = QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 FOREIGN KEY (%3) REFERENCES %4")
                                 .arg(qTbl, fbQuote(obj.name), srcCols.join(QStringLiteral(", ")), fbQuote(obj.referenceTable));
                if (!refCols.isEmpty()) fk += QStringLiteral(" (%1)").arg(refCols.join(QStringLiteral(", ")));
                if (!obj.onDelete.isEmpty()) fk += QStringLiteral(" ON DELETE %1").arg(obj.onDelete);
                if (!obj.onUpdate.isEmpty()) fk += QStringLiteral(" ON UPDATE %1").arg(obj.onUpdate);
                fk += QLatin1Char(';');
                deferredFks << fk;
            }
        }
        const bool isGtt = (relType == 4 || relType == 5);
        QString createHdr = isGtt ? QStringLiteral("CREATE GLOBAL TEMPORARY TABLE %1 (\n").arg(qTbl)
                                  : QStringLiteral("CREATE TABLE %1 (\n").arg(qTbl);
        QString createTail = isGtt ? (relType == 4 ? QStringLiteral("\n) ON COMMIT PRESERVE ROWS;")
                                                   : QStringLiteral("\n) ON COMMIT DELETE ROWS;"))
                                   : QStringLiteral("\n);");
        out << (createHdr + body.join(QStringLiteral(",\n")) + createTail);
        appendComment(comments, QStringLiteral("TABLE"), qTbl, desc);
    }
    if (!tables.rows.isEmpty()) out << QString();

    // 6. Views
    const auto views = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$RELATION_NAME), "
                       "RDB$VIEW_SOURCE, RDB$DESCRIPTION "
                       "FROM RDB$RELATIONS WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 AND RDB$VIEW_BLR IS NOT NULL "
                       "ORDER BY RDB$RELATION_ID"), cancel);
    for (const auto &row : views.rows) {
        const QString name = row.value(0).toString().trimmed();
        const QString src = row.value(1).toString().trimmed();
        if (name.isEmpty() || src.isEmpty()) continue;
        out << QStringLiteral("CREATE VIEW %1 AS %2;").arg(fbQuote(name), src);
        appendComment(comments, QStringLiteral("VIEW"), fbQuote(name), row.value(2).toString());
    }
    if (!views.rows.isEmpty()) out << QString();

    // 7. Standalone indexes
    const auto idxs = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM i.RDB$INDEX_NAME), TRIM(TRAILING FROM i.RDB$RELATION_NAME), "
                       "COALESCE(i.RDB$UNIQUE_FLAG, 0), COALESCE(i.RDB$INDEX_TYPE, 0), "
                       "TRIM(TRAILING FROM CAST(SUBSTRING(i.RDB$EXPRESSION_SOURCE FROM 1 FOR 4000) AS VARCHAR(4000))) "
                       "FROM RDB$INDICES i "
                       "LEFT JOIN RDB$RELATION_CONSTRAINTS rc ON rc.RDB$INDEX_NAME = i.RDB$INDEX_NAME "
                       "WHERE COALESCE(i.RDB$SYSTEM_FLAG, 0) = 0 AND rc.RDB$CONSTRAINT_NAME IS NULL "
                       "ORDER BY i.RDB$RELATION_NAME, i.RDB$INDEX_NAME"), cancel);
    for (const auto &row : idxs.rows) {
        const QString idxName = row.value(0).toString().trimmed();
        const QString tblName = row.value(1).toString().trimmed();
        const bool unique = row.value(2).toInt() != 0;
        const bool desc = row.value(3).toInt() == 1;
        const QString expr = row.value(4).toString().trimmed();
        if (idxName.isEmpty() || tblName.isEmpty()) continue;
        QString ddl = QStringLiteral("CREATE ");
        if (unique) ddl += QStringLiteral("UNIQUE ");
        if (desc) ddl += QStringLiteral("DESCENDING ");
        ddl += QStringLiteral("INDEX %1 ON %2 ").arg(fbQuote(idxName), fbQuote(tblName));
        if (!expr.isEmpty()) {
            ddl += QStringLiteral("COMPUTED BY %1;").arg(expr.startsWith(QLatin1Char('(')) ? expr : QStringLiteral("(%1)").arg(expr));
        } else {
            const auto segs = queryRows(db,
                QStringLiteral("SELECT TRIM(TRAILING FROM RDB$FIELD_NAME) FROM RDB$INDEX_SEGMENTS "
                               "WHERE TRIM(TRAILING FROM RDB$INDEX_NAME) = ") + fbLit(idxName) +
                QStringLiteral(" ORDER BY RDB$FIELD_POSITION"), cancel, 64);
            QStringList cols;
            for (const auto &s : segs.rows) cols << fbQuote(s.value(0).toString().trimmed());
            if (cols.isEmpty()) continue;
            ddl += QStringLiteral("(%1);").arg(cols.join(QStringLiteral(", ")));
        }
        out << ddl;
    }
    if (!idxs.rows.isEmpty()) out << QString();

    // 8. Deferred foreign keys (must appear AFTER CREATE TABLE so data dump inserts precede FK enforcement)
    if (!deferredFks.isEmpty()) {
        out << QStringLiteral("-- Foreign keys");
        out.append(deferredFks);
        out << QString();
    }

    // 9. Compound PSQL objects (Procedures, Functions, Packages, Triggers)
    reportPhase(task, 0, QStringLiteral("正在导出 Firebird 过程、函数、包与触发器"));
    const auto procs = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$PROCEDURE_NAME), RDB$PROCEDURE_SOURCE "
                       "FROM RDB$PROCEDURES WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 AND RDB$PACKAGE_NAME IS NULL "
                       "ORDER BY 1"), cancel);
    for (const auto &row : procs.rows) {
        const QString name = row.value(0).toString().trimmed();
        const QString src = row.value(1).toString().trimmed();
        if (name.isEmpty() || src.isEmpty()) continue;
        compound << QStringLiteral("CREATE OR ALTER PROCEDURE %1 AS\n%2^").arg(fbQuote(name), src);
    }

    const auto funcs = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$FUNCTION_NAME), RDB$FUNCTION_SOURCE "
                       "FROM RDB$FUNCTIONS WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 AND RDB$PACKAGE_NAME IS NULL "
                       "ORDER BY 1"), cancel);
    for (const auto &row : funcs.rows) {
        const QString name = row.value(0).toString().trimmed();
        const QString src = row.value(1).toString().trimmed();
        if (name.isEmpty() || src.isEmpty()) continue;
        compound << QStringLiteral("CREATE OR ALTER FUNCTION %1 RETURNS VARCHAR(4000) AS\n%2^").arg(fbQuote(name), src);
    }

    const auto pkgs = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$PACKAGE_NAME), "
                       "RDB$PACKAGE_HEADER_SOURCE, RDB$PACKAGE_BODY_SOURCE "
                       "FROM RDB$PACKAGES WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ORDER BY 1"), cancel);
    for (const auto &row : pkgs.rows) {
        const QString name = row.value(0).toString().trimmed();
        const QString hdr = row.value(1).toString().trimmed();
        const QString body = row.value(2).toString().trimmed();
        if (!hdr.isEmpty())
            compound << QStringLiteral("CREATE OR ALTER PACKAGE %1 AS\n%2^").arg(fbQuote(name), hdr);
        if (!body.isEmpty())
            compound << QStringLiteral("RECREATE PACKAGE BODY %1 AS\n%2^").arg(fbQuote(name), body);
    }

    const auto trgs = queryRows(db,
        QStringLiteral("SELECT TRIM(TRAILING FROM RDB$TRIGGER_NAME), TRIM(TRAILING FROM RDB$RELATION_NAME), "
                       "COALESCE(RDB$TRIGGER_TYPE, 1), COALESCE(RDB$TRIGGER_SEQUENCE, 0), "
                       "COALESCE(RDB$TRIGGER_INACTIVE, 0), RDB$TRIGGER_SOURCE "
                       "FROM RDB$TRIGGERS WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 ORDER BY 1"), cancel);
    for (const auto &row : trgs.rows) {
        const QString name = row.value(0).toString().trimmed();
        const QString rel = row.value(1).toString().trimmed();
        const int type = row.value(2).toInt();
        const int pos = row.value(3).toInt();
        const bool inactive = row.value(4).toInt() != 0;
        const QString src = row.value(5).toString().trimmed();
        if (name.isEmpty() || src.isEmpty()) continue;
        const QString forClause = rel.isEmpty() ? QString{} : QStringLiteral("FOR %1 ").arg(fbQuote(rel));
        compound << QStringLiteral("CREATE OR ALTER TRIGGER %1 %2%3 %4 POSITION %5\n%6^")
                        .arg(fbQuote(name), forClause, inactive ? QStringLiteral("INACTIVE") : QStringLiteral("ACTIVE"),
                             triggerTypeClause(type), QString::number(pos), src);
    }

    if (!compound.isEmpty()) {
        out << QStringLiteral("SET TERM ^ ;");
        out.append(compound);
        out << QStringLiteral("SET TERM ; ^\n");
    }

    // 10. Comments
    if (!comments.isEmpty()) {
        out << QStringLiteral("-- Comments");
        out.append(comments);
        out << QString();
    }

    return out.join(QLatin1Char('\n')).toUtf8();
}

} // namespace quesail
