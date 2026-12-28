// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_internal.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QSet>

namespace quesail::clone_internal {
namespace {

QueryLimits partMetaLimits() {
    return QueryLimits{8192, 16LL * 1024 * 1024, 1024 * 1024};
}

QueryLimits partExecLimits() {
    return QueryLimits{64, 4LL * 1024 * 1024, 1024 * 1024};
}

QString cellText(const QueryResult &res, int row, int col) {
    if (row < 0 || row >= int(res.rows.size()))
        return {};
    if (col < 0 || col >= int(res.rows[row].size()))
        return {};
    return res.rows[row][col].toString();
}

bool cellBool(const QueryResult &res, int row, int col) {
    if (row < 0 || row >= int(res.rows.size()))
        return false;
    if (col < 0 || col >= int(res.rows[row].size()))
        return false;
    return res.rows[row][col].toBool();
}

bool isSqlServerStringType(const QString &typeName) {
    const QString u = typeName.trimmed().toUpper();
    return u.contains(QLatin1String("CHAR")) ||
           u.contains(QLatin1String("DATE")) ||
           u.contains(QLatin1String("TIME")) ||
           u == QLatin1String("UNIQUEIDENTIFIER");
}

QString formatSqlServerBoundaryValue(const QVariant &v, const QString &typeName) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("NULL");
    const QString s = v.toString();
    if (isSqlServerStringType(typeName))
        return QStringLiteral("N'%1'").arg(escapeSqlLiteral(s));
    return s;
}

} // namespace

QString buildPostgresPartitionBySuffix(Database &db,
                                       const QString &schema,
                                       const QString &tableName,
                                       const Cancellation &cancel) {
    try {
        const auto res = db.execute(
            QStringLiteral("SELECT pg_catalog.pg_get_partkeydef(c.oid) "
                           "FROM pg_catalog.pg_class c "
                           "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                           "WHERE n.nspname = '%1' AND c.relname = '%2' AND c.relkind = 'p'")
                .arg(escapeSqlLiteral(schema), escapeSqlLiteral(tableName)),
            partMetaLimits(), cancel);
        if (res.cancelled || !res.error.isEmpty() || res.rows.isEmpty())
            return {};
        const QString def = cellText(res, 0, 0).trimmed();
        if (def.isEmpty())
            return {};
        return QStringLiteral(" PARTITION BY ") + def;
    } catch (...) {
        return {};
    }
}

QStringList collectPostgresChildPartitionDdls(Database &db,
                                              DatabaseKind kind,
                                              const QString &srcSchema,
                                              const QString &parentTable,
                                              const Cancellation &cancel) {
    QStringList out;
    try {
        const QString sql = QStringLiteral(
            "WITH RECURSIVE parts AS ("
            "  SELECT c.oid, n.nspname, c.relname, ''::text AS parent_schema, ''::text AS parent_name, 0 AS depth "
            "  FROM pg_catalog.pg_class c "
            "  JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "  WHERE n.nspname = '%1' AND c.relname = '%2' AND c.relkind = 'p' "
            "  UNION ALL "
            "  SELECT ch.oid, cn.nspname, ch.relname, p.nspname, p.relname, p.depth + 1 "
            "  FROM parts p "
            "  JOIN pg_catalog.pg_inherits inh ON inh.inhparent = p.oid "
            "  JOIN pg_catalog.pg_class ch ON ch.oid = inh.inhrelid "
            "  JOIN pg_catalog.pg_namespace cn ON cn.oid = ch.relnamespace"
            ") "
            "SELECT p.nspname, p.relname, p.parent_schema, p.parent_name, "
            "       pg_catalog.pg_get_expr(c.relpartbound, c.oid), "
            "       CASE WHEN c.relkind = 'p' THEN pg_catalog.pg_get_partkeydef(c.oid) ELSE '' END "
            "FROM parts p "
            "JOIN pg_catalog.pg_class c ON c.oid = p.oid "
            "WHERE p.depth > 0 "
            "ORDER BY p.depth, p.nspname, p.relname")
            .arg(escapeSqlLiteral(srcSchema), escapeSqlLiteral(parentTable));
        const auto res = db.execute(sql, partMetaLimits(), cancel);
        if (res.cancelled || !res.error.isEmpty())
            return out;
        out.reserve(int(res.rows.size()));
        for (int i = 0; i < int(res.rows.size()); ++i) {
            const QString chSchema = cellText(res, i, 0).trimmed();
            const QString chName = cellText(res, i, 1).trimmed();
            const QString paSchema = cellText(res, i, 2).trimmed();
            const QString paName = cellText(res, i, 3).trimmed();
            const QString boundExpr = cellText(res, i, 4).trimmed();
            const QString subPartKey = cellText(res, i, 5).trimmed();
            if (chName.isEmpty() || paName.isEmpty() || boundExpr.isEmpty())
                continue;
            QString ddl = QStringLiteral("CREATE TABLE %1 PARTITION OF %2 %3")
                              .arg(qualifyObject(chSchema, chName, kind),
                                   qualifyObject(paSchema, paName, kind),
                                   boundExpr);
            if (!subPartKey.isEmpty())
                ddl += QStringLiteral(" PARTITION BY ") + subPartKey;
            out.push_back(ddl);
        }
    } catch (...) {
    }
    return out;
}

QString rewritePostgresPartitionChildDdl(const QString &ddl,
                                         DatabaseKind kind,
                                         const QString &srcSchema,
                                         const QString &dstSchema,
                                         const QString &oldParent,
                                         const QString &newParent,
                                         bool ifNotExists) {
    QString out = ddl.trimmed();
    if (out.isEmpty())
        return out;

    if (!srcSchema.trimmed().isEmpty() && !dstSchema.trimmed().isEmpty() &&
        srcSchema.compare(dstSchema, Qt::CaseInsensitive) != 0) {
        out = rewriteObjectDdlScope(out, kind, srcSchema, dstSchema, false);
    }

    const QString oldP = oldParent.trimmed();
    const QString newP = newParent.trimmed();
    if (!oldP.isEmpty() && !newP.isEmpty() && oldP.compare(newP, Qt::CaseInsensitive) != 0) {
        const QString effSchema = dstSchema.trimmed().isEmpty() ? srcSchema.trimmed() : dstSchema.trimmed();
        const QString qOldParent = quoteIdent(oldP, kind);
        const QString qNewParent = quoteIdent(newP, kind);

        // Rewrite parent reference after PARTITION OF (both qualified and unqualified forms).
        if (!effSchema.isEmpty()) {
            const QString qOldQual = qualifyObject(effSchema, oldP, kind);
            const QString qNewQual = qualifyObject(effSchema, newP, kind);
            out.replace(qOldQual, qNewQual);
        }
        const QRegularExpression partOfRe(
            QStringLiteral("(\\bPARTITION\\s+OF\\s+(?:[^\\s.]+\\.)?)%1\\b")
                .arg(QRegularExpression::escape(qOldParent)),
            QRegularExpression::CaseInsensitiveOption);
        out.replace(partOfRe, QStringLiteral("\\1%1").arg(qNewParent));

        // Disambiguate child partition table name when cloning with a table rename so
        // same-schema clones never collide with the original child partition names.
        const QRegularExpression childHeaderRe(
            QStringLiteral("^(CREATE\\s+TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?(?:[^\\s.]+\\.)?)\"([^\"]+)\""),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = childHeaderRe.match(out);
        if (m.hasMatch()) {
            const QString childName = m.captured(2);
            QString renamedChild;
            if (childName.startsWith(oldP + QLatin1Char('_'), Qt::CaseInsensitive)) {
                renamedChild = newP + childName.mid(int(oldP.size()));
            } else {
                renamedChild = newP + QLatin1Char('_') + childName;
            }
            out.replace(m.capturedStart(0), m.capturedLength(0),
                        m.captured(1) + quoteIdent(renamedChild, kind));
        }
    }

    if (ifNotExists) {
        const QRegularExpression createRe(
            QStringLiteral("^(\\s*CREATE\\s+TABLE\\s+)(?!IF\\s+NOT\\s+EXISTS\\b)"),
            QRegularExpression::CaseInsensitiveOption);
        out.replace(createRe, QStringLiteral("\\1IF NOT EXISTS "));
    }
    return out;
}

void collectSqlServerPartitionObjects(Database &db,
                                      const QString &srcSchema,
                                      CloneSourceBundle &bundle,
                                      const Cancellation &cancel) {
    try {
        // Find partition schemes referenced by tables in the source schema.
        const auto refRes = db.execute(
            QStringLiteral(
                "SELECT DISTINCT ps.name AS scheme_name, pf.name AS func_name, "
                "       pf.boundary_value_on_right, "
                "       t.name AS type_name, pp.max_length, pp.precision, pp.scale, "
                "       pf.function_id, ps.data_space_id "
                "FROM sys.tables tb "
                "JOIN sys.schemas s ON s.schema_id = tb.schema_id "
                "JOIN sys.indexes i ON i.object_id = tb.object_id AND i.index_id IN (0, 1) "
                "JOIN sys.partition_schemes ps ON ps.data_space_id = i.data_space_id "
                "JOIN sys.partition_functions pf ON pf.function_id = ps.function_id "
                "JOIN sys.partition_parameters pp ON pp.function_id = pf.function_id "
                "JOIN sys.types t ON t.user_type_id = pp.user_type_id "
                "WHERE s.name = N'%1' AND tb.is_ms_shipped = 0 "
                "ORDER BY pf.name, ps.name")
                .arg(escapeSqlLiteral(srcSchema)),
            partMetaLimits(), cancel);
        if (refRes.cancelled || !refRes.error.isEmpty() || refRes.rows.isEmpty())
            return;

        QSet<QString> emittedFuncs;
        QSet<QString> emittedSchemes;
        for (int i = 0; i < int(refRes.rows.size()); ++i) {
            throwIfCancelled(cancel);
            const QString schemeName = cellText(refRes, i, 0).trimmed();
            const QString funcName = cellText(refRes, i, 1).trimmed();
            const bool rangeRight = cellBool(refRes, i, 2);
            const QString typeName = cellText(refRes, i, 3).trimmed();
            const int funcId = refRes.rows[i].value(7).toInt();
            const int schemeId = refRes.rows[i].value(8).toInt();
            if (funcName.isEmpty() || schemeName.isEmpty())
                continue;

            if (!emittedFuncs.contains(funcName.toLower())) {
                emittedFuncs.insert(funcName.toLower());
                const auto valRes = db.execute(
                    QStringLiteral("SELECT value FROM sys.partition_range_values "
                                   "WHERE function_id = %1 ORDER BY boundary_id")
                        .arg(funcId),
                    partMetaLimits(), cancel);
                QStringList vals;
                for (int r = 0; r < int(valRes.rows.size()); ++r)
                    vals.push_back(formatSqlServerBoundaryValue(valRes.rows[r].value(0), typeName));

                CloneObjectDdl obj;
                obj.kind = DatabaseCloneObjectKind::Type;
                obj.name = funcName;
                obj.ddl = QStringLiteral("CREATE PARTITION FUNCTION %1(%2) AS RANGE %3 FOR VALUES (%4)")
                              .arg(quoteIdent(funcName, DatabaseKind::SQLServer),
                                   typeName,
                                   rangeRight ? QStringLiteral("RIGHT") : QStringLiteral("LEFT"),
                                   vals.join(QStringLiteral(", ")));
                bundle.preTableDdls.push_back(obj);
            }

            if (!emittedSchemes.contains(schemeName.toLower())) {
                emittedSchemes.insert(schemeName.toLower());
                const auto fgRes = db.execute(
                    QStringLiteral("SELECT ds.name FROM sys.destination_data_spaces dds "
                                   "JOIN sys.data_spaces ds ON ds.data_space_id = dds.data_space_id "
                                   "WHERE dds.partition_scheme_id = %1 ORDER BY dds.destination_id")
                        .arg(schemeId),
                    partMetaLimits(), cancel);
                QStringList fgs;
                for (int r = 0; r < int(fgRes.rows.size()); ++r) {
                    const QString fg = cellText(fgRes, r, 0).trimmed();
                    if (!fg.isEmpty())
                        fgs.push_back(quoteIdent(fg, DatabaseKind::SQLServer));
                }
                if (!fgs.isEmpty()) {
                    CloneObjectDdl obj;
                    obj.kind = DatabaseCloneObjectKind::Type;
                    obj.name = schemeName;
                    obj.ddl = QStringLiteral("CREATE PARTITION SCHEME %1 AS PARTITION %2 TO (%3)")
                                  .arg(quoteIdent(schemeName, DatabaseKind::SQLServer),
                                       quoteIdent(funcName, DatabaseKind::SQLServer),
                                       fgs.join(QStringLiteral(", ")));
                    bundle.preTableDdls.push_back(obj);
                }
            }
        }
    } catch (...) {
    }
}

void executeClonePreTableDdls(Database &targetDb,
                              const DatabaseCloneRequest &request,
                              const QVector<CloneObjectDdl> &preTableDdls,
                              DatabaseCloneReport &report,
                              const Cancellation &cancel) {
    for (const auto &item : preTableDdls) {
        throwIfCancelled(cancel);
        QElapsedTimer t;
        t.start();
        try {
            targetDb.execute(item.ddl, partExecLimits(), cancel);
            recordItem(report, DatabaseCloneObjectKind::Type, item.name,
                       DatabaseCloneItemStatus::Succeeded, 0, t.elapsed());
        } catch (const std::exception &e) {
            const QString msg = formatErrorMessage(e);
            if (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge &&
                (msg.contains(QLatin1String("already exists"), Qt::CaseInsensitive) ||
                 msg.contains(QLatin1String("already an object named"), Qt::CaseInsensitive))) {
                recordItem(report, DatabaseCloneObjectKind::Type, item.name,
                           DatabaseCloneItemStatus::Skipped, 0, t.elapsed(),
                           trText(QStringLiteral("分区对象已存在")));
            } else {
                recordItem(report, DatabaseCloneObjectKind::Type, item.name,
                           DatabaseCloneItemStatus::Warning, 0, t.elapsed(), msg, item.ddl);
            }
        }
    }
}

void executeClonePostCreatePartitions(Database &targetDb,
                                      DatabaseKind kind,
                                      const DatabaseCloneRequest &request,
                                      const QString &srcSchema,
                                      const QString &dstSchema,
                                      const QString &srcTable,
                                      const QString &dstTable,
                                      const QStringList &childDdls,
                                      DatabaseCloneReport &report,
                                      const Cancellation &cancel) {
    const bool ifNotExists = (request.conflictPolicy == DatabaseCloneConflictPolicy::Merge);
    for (const QString &rawChild : childDdls) {
        throwIfCancelled(cancel);
        const QString ddl = rewritePostgresPartitionChildDdl(
            rawChild, kind, srcSchema, dstSchema, srcTable, dstTable, ifNotExists);
        QElapsedTimer t;
        t.start();
        try {
            targetDb.execute(ddl, partExecLimits(), cancel);
        } catch (const std::exception &e) {
            const QString msg = formatErrorMessage(e);
            if (ifNotExists && msg.contains(QLatin1String("already exists"), Qt::CaseInsensitive))
                continue;
            recordItem(report, DatabaseCloneObjectKind::Table, dstTable,
                       request.options.continueOnError ? DatabaseCloneItemStatus::Warning : DatabaseCloneItemStatus::Failed,
                       0, t.elapsed(),
                       trText(QStringLiteral("创建子分区失败：%1")).arg(msg), ddl);
            if (!request.options.continueOnError)
                throw;
        }
    }
}

} // namespace quesail::clone_internal
