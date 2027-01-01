// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/pgwire_export.hpp"

#include "postgres_catalog_version.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"
#include "quesail/table_design.hpp"

#include <QDir>
#include <QFileInfo>
#include <QIODevice>
#include <QSet>
#include <QTemporaryFile>
#include <stdexcept>

namespace quesail {
namespace {

constexpr qint64 kMaxPureSqlBytes = 256LL * 1024 * 1024;
constexpr int kDataPageRows = 500;

[[noreturn]] void failPure(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QString sqlLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString pgQuoteIdent(const QString& ident, DatabaseKind driver) {
    return quoteIdentifier(ident, usesPostgresCompatibleSql(driver) ? driver : DatabaseKind::PostgreSQL);
}

QString pgQualified(const QString& schema, const QString& object, DatabaseKind driver) {
    return schema.isEmpty() ? pgQuoteIdent(object, driver)
                            : pgQuoteIdent(schema, driver) + QLatin1Char('.') + pgQuoteIdent(object, driver);
}

void writeChunk(QIODevice& out, qint64& written, const QByteArray& bytes, const TaskContext& task) {
    if (task.cancel && task.cancel->load())
        failPure(trText(QStringLiteral("转储已停止。")));
    if (bytes.isEmpty())
        return;
    if (written + qint64(bytes.size()) > kMaxPureSqlBytes)
        failPure(trText(QStringLiteral("导出超过 256 MiB，请按 Schema 分批处理。")));
    if (out.write(bytes) != bytes.size())
        failPure(out.errorString());
    written += qint64(bytes.size());
    if (task.report)
        task.report({written, 0, TaskUnit::Bytes, trText(QStringLiteral("正在生成内置纯 SQL 转储"))});
}

QueryResult queryRows(Database& db, const QString& sql, const TaskContext& task,
                      int maxRows = 4000, bool allowError = false) {
    if (task.cancel && task.cancel->load())
        failPure(trText(QStringLiteral("转储已停止。")));
    const QueryLimits limits{maxRows, 16 * 1024 * 1024, 1048576};
    const auto res = db.execute(sql, limits, task.cancel);
    if (res.cancelled || (task.cancel && task.cancel->load()))
        failPure(trText(QStringLiteral("转储已停止。")));
    if (!res.error.isEmpty() && !allowError)
        failPure(res.error);
    return res;
}

bool isSystemSchemaName(const QString& name) {
    const QString lower = name.trimmed().toLower();
    if (lower.isEmpty())
        return true;
    if (lower.startsWith(QLatin1String("pg_toast")) || lower.startsWith(QLatin1String("pg_temp_")))
        return true;
    static const QSet<QString> kSysSchemas = {
        QStringLiteral("pg_catalog"), QStringLiteral("information_schema"),
        QStringLiteral("cstore"), QStringLiteral("pkg_service"),
        QStringLiteral("dbe_perf"), QStringLiteral("snapshot"),
        QStringLiteral("blockchain"), QStringLiteral("dbe_pldeveloper"),
        QStringLiteral("dbe_pldebugger"), QStringLiteral("db4ai"),
        QStringLiteral("sqladvisor"), QStringLiteral("pg_aoseg"),
        QStringLiteral("gp_toolkit"),
    };
    return kSysSchemas.contains(lower);
}

QStringList queryTablePkColumns(Database& db, const QString& schema, const QString& table,
                                const TaskContext& task) {
    QStringList pks;
    const QString sql = QStringLiteral(
        "SELECT a.attname FROM pg_catalog.pg_index i "
        "JOIN pg_catalog.pg_class c ON c.oid=i.indrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid AND a.attnum=ANY(i.indkey) "
        "WHERE n.nspname=%1 AND c.relname=%2 AND i.indisprimary ORDER BY a.attnum")
        .arg(sqlLit(schema), sqlLit(table));
    const auto res = queryRows(db, sql, task, 64, true);
    if (!res.error.isEmpty())
        return pks;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const QString col = res.rows.at(i).value(0).toString().trimmed();
        if (!col.isEmpty() && !pks.contains(col))
            pks.append(col);
    }
    return pks;
}

QString queryTableCommentsSql(Database& db, const ConnectionProfile& profile,
                              const QString& schema, const QString& table,
                              const TaskContext& task) {
    QString tableComment;
    const QString tblSql = QStringLiteral(
        "SELECT pg_catalog.obj_description(c.oid, 'pg_class') "
        "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname=%1 AND c.relname=%2")
        .arg(sqlLit(schema), sqlLit(table));
    const auto tblRes = queryRows(db, tblSql, task, 4, true);
    if (tblRes.error.isEmpty() && !tblRes.rows.isEmpty())
        tableComment = tblRes.rows.at(0).value(0).toString();

    QVector<QPair<QString, QString>> colComments;
    const QString colSql = QStringLiteral(
        "SELECT a.attname, pg_catalog.col_description(c.oid, a.attnum) "
        "FROM pg_catalog.pg_attribute a "
        "JOIN pg_catalog.pg_class c ON c.oid=a.attrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname=%1 AND c.relname=%2 AND a.attnum>0 AND NOT a.attisdropped "
        "AND pg_catalog.col_description(c.oid, a.attnum) IS NOT NULL ORDER BY a.attnum")
        .arg(sqlLit(schema), sqlLit(table));
    const auto colRes = queryRows(db, colSql, task, 2000, true);
    if (colRes.error.isEmpty()) {
        for (int i = 0; i < int(colRes.rows.size()); ++i) {
            const QString cName = colRes.rows.at(i).value(0).toString();
            const QString cDesc = colRes.rows.at(i).value(1).toString();
            if (!cName.isEmpty() && !cDesc.isEmpty())
                colComments.append(qMakePair(cName, cDesc));
        }
    }
    const QStringList stmts = buildTableCommentDdlStatements(
        profile.driver, schema, table, tableComment, colComments, true);
    return stmts.isEmpty() ? QString{} : stmts.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QStringList queryTableTriggersSql(Database& db, const QString& schema, const QString& table,
                                  const TaskContext& task) {
    QStringList triggers;
    const QString sql = QStringLiteral(
        "SELECT pg_catalog.pg_get_triggerdef(t.oid) "
        "FROM pg_catalog.pg_trigger t "
        "JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE NOT t.tgisinternal AND n.nspname=%1 AND c.relname=%2 ORDER BY t.tgname")
        .arg(sqlLit(schema), sqlLit(table));
    const auto res = queryRows(db, sql, task, 500, true);
    if (!res.error.isEmpty())
        return triggers;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const QString def = normalizePgGetTabledefDdl(res.rows.at(i).value(0).toString());
        if (!def.isEmpty())
            triggers.append(def);
    }
    return triggers;
}

QString buildCatalogFallbackTableDdl(Database& db, const ConnectionProfile& profile,
                                     const QString& schema, const QString& table,
                                     const TaskContext& task, bool deferForeignKeys,
                                     QStringList& deferredForeignKeys) {
    const QString colSql = QStringLiteral(
        "SELECT a.attname, pg_catalog.format_type(a.atttypid, a.atttypmod), a.attnotnull::int, "
        "pg_catalog.pg_get_expr(ad.adbin, ad.adrelid) "
        "FROM pg_catalog.pg_attribute a "
        "JOIN pg_catalog.pg_class c ON c.oid=a.attrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "LEFT JOIN pg_catalog.pg_attrdef ad ON ad.adrelid=a.attrelid AND ad.adnum=a.attnum "
        "WHERE n.nspname=%1 AND c.relname=%2 AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum")
        .arg(sqlLit(schema), sqlLit(table));
    const auto cols = queryRows(db, colSql, task, 2000, true);
    if (!cols.error.isEmpty() || cols.rows.isEmpty())
        return {};

    QStringList lines;
    for (int i = 0; i < int(cols.rows.size()); ++i) {
        const auto& r = cols.rows.at(i);
        QString line = QStringLiteral("    ") + pgQuoteIdent(r.value(0).toString(), profile.driver) +
                       QLatin1Char(' ') + r.value(1).toString();
        const QString defExpr = r.value(3).toString().trimmed();
        if (!defExpr.isEmpty())
            line += QStringLiteral(" DEFAULT ") + defExpr;
        if (r.value(2).toInt() != 0)
            line += QStringLiteral(" NOT NULL");
        lines.append(line);
    }

    QStringList postDdl;
    const QString conSql = QStringLiteral(
        "SELECT con.conname, con.contype::text, pg_catalog.pg_get_constraintdef(con.oid, true) "
        "FROM pg_catalog.pg_constraint con "
        "JOIN pg_catalog.pg_class c ON c.oid=con.conrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname=%1 AND c.relname=%2 AND con.contype IN ('p','u','c','f') "
        "ORDER BY con.contype, con.conname")
        .arg(sqlLit(schema), sqlLit(table));
    const auto cons = queryRows(db, conSql, task, 500, true);
    if (cons.error.isEmpty()) {
        for (int i = 0; i < int(cons.rows.size()); ++i) {
            const auto& r = cons.rows.at(i);
            const QString cName = r.value(0).toString();
            const QString cType = r.value(1).toString();
            const QString cDef = r.value(2).toString().trimmed();
            if (cName.isEmpty() || cDef.isEmpty())
                continue;
            const QString clause = QStringLiteral("CONSTRAINT ") +
                                   pgQuoteIdent(cName, profile.driver) + QLatin1Char(' ') + cDef;
            if (cType == QLatin1String("f") && deferForeignKeys) {
                deferredForeignKeys.append(QStringLiteral("ALTER TABLE ") +
                                           pgQualified(schema, table, profile.driver) +
                                           QStringLiteral(" ADD ") + clause + QLatin1Char(';'));
            } else {
                lines.append(QStringLiteral("    ") + clause);
            }
        }
    }

    const QString idxSql = QStringLiteral(
        "SELECT indexdef FROM pg_catalog.pg_indexes "
        "WHERE schemaname=%1 AND tablename=%2 ORDER BY indexname")
        .arg(sqlLit(schema), sqlLit(table));
    const auto idxs = queryRows(db, idxSql, task, 500, true);
    if (idxs.error.isEmpty()) {
        for (int i = 0; i < int(idxs.rows.size()); ++i) {
            const QString idxDef = normalizePgGetTabledefDdl(idxs.rows.at(i).value(0).toString());
            if (!idxDef.isEmpty())
                postDdl.append(idxDef);
        }
    }

    QString out = QStringLiteral("CREATE TABLE ") + pgQualified(schema, table, profile.driver) +
                  QStringLiteral(" (\n") + lines.join(QStringLiteral(",\n")) + QStringLiteral("\n);\n");
    if (!postDdl.isEmpty())
        out += postDdl.join(QLatin1Char('\n')) + QLatin1Char('\n');
    return out;
}

QString emitSingleTableDdl(Database& db, const ConnectionProfile& profile,
                           const QString& schema, const QString& table,
                           const TaskContext& task, bool deferForeignKeys,
                           QStringList& deferredForeignKeys, QStringList& deferredTriggers,
                           bool& hasIdentityOut) {
    hasIdentityOut = false;
    QString ddl;
    const bool preferTabledef = usesGaussCatalog(profile.driver) || profile.driver == DatabaseKind::Vastbase;
    if (preferTabledef) {
        const QStringList candidates = {
            pgQualified(schema, table, profile.driver),
            schema + QLatin1Char('.') + table,
        };
        for (int i = 0; i < int(candidates.size()); ++i) {
            try {
                const auto res = queryRows(db, QStringLiteral("SELECT pg_catalog.pg_get_tabledef(%1)")
                                                   .arg(sqlLit(candidates.at(i))), task, 1, true);
                if (res.error.isEmpty() && !res.rows.isEmpty()) {
                    const QString normalized = normalizePgGetTabledefDdl(res.rows.at(0).value(0).toString());
                    if (!normalized.isEmpty()) {
                        ddl = normalized + QLatin1Char('\n');
                        break;
                    }
                }
            } catch (...) {
            }
        }
    }

    if (ddl.isEmpty()) {
        try {
            CatalogNode tableNode;
            tableNode.kind = QStringLiteral("table");
            tableNode.database = profile.database;
            tableNode.schema = schema;
            tableNode.object = tableNode.name = table;
            const TableDefinition def = readTableDefinition(db, profile, tableNode, task.cancel, true);
            if (!def.columns.isEmpty()) {
                for (int i = 0; i < int(def.columns.size()); ++i) {
                    if (def.columns.at(i).autoIncrement)
                        hasIdentityOut = true;
                }
                QString createSql = normalizePgGetTabledefDdl(createTableSql(profile, def));
                if (!createSql.isEmpty()) {
                    ddl = createSql + QLatin1Char('\n');
                    const TableDefinition empty;
                    const QStringList extras = tableObjectCreates(profile, empty, def);
                    for (int i = 0; i < int(extras.size()); ++i) {
                        const QString stmt = normalizePgGetTabledefDdl(extras.at(i));
                        if (stmt.isEmpty())
                            continue;
                        if (deferForeignKeys && stmt.contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive))
                            deferredForeignKeys.append(stmt);
                        else
                            ddl += stmt + QLatin1Char('\n');
                    }
                }
            }
        } catch (...) {
        }
    }

    if (ddl.isEmpty())
        ddl = buildCatalogFallbackTableDdl(db, profile, schema, table, task,
                                           deferForeignKeys, deferredForeignKeys);
    if (ddl.isEmpty())
        return QStringLiteral("-- Skipped unreadable table ") + pgQualified(schema, table, profile.driver) + QLatin1Char('\n');

    if (!ddl.contains(QStringLiteral("COMMENT ON "), Qt::CaseInsensitive))
        ddl += queryTableCommentsSql(db, profile, schema, table, task);

    const QStringList trgs = queryTableTriggersSql(db, schema, table, task);
    for (int i = 0; i < int(trgs.size()); ++i)
        deferredTriggers.append(trgs.at(i));
    return ddl;
}

void emitSchemaNonTableObjects(Database& db, const ConnectionProfile& profile,
                               const QString& schema, QIODevice& out, qint64& written,
                               const TaskContext& task) {
    const auto version = design::postgresCatalogVersion(db.serverVersion());

    // Extensions
    try {
        const auto exts = queryRows(db,
            QStringLiteral("SELECT e.extname FROM pg_catalog.pg_extension e "
                           "JOIN pg_catalog.pg_namespace n ON n.oid=e.extnamespace "
                           "WHERE n.nspname=%1 AND e.extname<>'plpgsql' ORDER BY e.extname")
                .arg(sqlLit(schema)), task, 500, true);
        if (exts.error.isEmpty()) {
            for (int i = 0; i < int(exts.rows.size()); ++i) {
                const QString eName = exts.rows.at(i).value(0).toString();
                if (!eName.isEmpty()) {
                    writeChunk(out, written,
                        (QStringLiteral("CREATE EXTENSION IF NOT EXISTS ") + pgQuoteIdent(eName, profile.driver) +
                         QStringLiteral(" WITH SCHEMA ") + pgQuoteIdent(schema, profile.driver) +
                         QStringLiteral(";\n")).toUtf8(), task);
                }
            }
        }
    } catch (...) {
    }

    // Sequences (compatible with openGauss / PG 9.2+ without requiring pg_sequences)
    try {
        const auto seqs = queryRows(db,
            QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c "
                           "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                           "WHERE n.nspname=%1 AND c.relkind='S' ORDER BY c.relname")
                .arg(sqlLit(schema)), task, 1000, true);
        if (seqs.error.isEmpty()) {
            for (int i = 0; i < int(seqs.rows.size()); ++i) {
                const QString seqName = seqs.rows.at(i).value(0).toString();
                if (seqName.isEmpty())
                    continue;
                writeChunk(out, written,
                    (QStringLiteral("CREATE SEQUENCE IF NOT EXISTS ") +
                     pgQualified(schema, seqName, profile.driver) + QStringLiteral(";\n")).toUtf8(), task);
            }
        }
    } catch (...) {
    }

    // Views & Materialized Views
    try {
        const auto views = queryRows(db,
            QStringLiteral("SELECT c.relname, c.relkind::text, pg_catalog.pg_get_viewdef(c.oid, true) "
                           "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                           "WHERE n.nspname=%1 AND c.relkind IN ('v','m') ORDER BY c.relkind DESC, c.relname")
                .arg(sqlLit(schema)), task, 2000, true);
        if (views.error.isEmpty()) {
            for (int i = 0; i < int(views.rows.size()); ++i) {
                const auto& r = views.rows.at(i);
                const QString vName = r.value(0).toString();
                const bool mat = (r.value(1).toString() == QLatin1String("m"));
                QString def = normalizePgGetTabledefDdl(r.value(2).toString());
                if (vName.isEmpty() || def.isEmpty())
                    continue;
                const QString stmt = (mat ? QStringLiteral("CREATE MATERIALIZED VIEW ") : QStringLiteral("CREATE OR REPLACE VIEW ")) +
                                     pgQualified(schema, vName, profile.driver) + QStringLiteral(" AS\n") + def + QLatin1Char('\n');
                writeChunk(out, written, stmt.toUtf8(), task);
            }
        }
    } catch (...) {
    }

    // Functions & Procedures
    try {
        const QString pkgFilter = usesGaussCatalog(profile.driver) ? QStringLiteral(" AND p.propackageid=0") : QString{};
        const QString kindFilter = (!version.isNull() && version < QVersionNumber(11)) || usesGaussCatalog(profile.driver)
            ? QStringLiteral("NOT p.proisagg")
            : QStringLiteral("p.prokind IN ('f','p','w')");
        const auto funcs = queryRows(db,
            QStringLiteral("SELECT p.oid FROM pg_catalog.pg_proc p "
                           "JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                           "WHERE n.nspname=%1 AND %2%3 ORDER BY p.proname, p.oid")
                .arg(sqlLit(schema), kindFilter, pkgFilter), task, 2000, true);
        if (funcs.error.isEmpty()) {
            for (int i = 0; i < int(funcs.rows.size()); ++i) {
                const QString oid = funcs.rows.at(i).value(0).toString().trimmed();
                if (oid.isEmpty())
                    continue;
                try {
                    const auto defRes = queryRows(db,
                        QStringLiteral("SELECT pg_catalog.pg_get_functiondef(%1)").arg(oid), task, 1, true);
                    if (defRes.error.isEmpty() && !defRes.rows.isEmpty()) {
                        const QString def = normalizePgGetTabledefDdl(defRes.rows.at(0).value(0).toString());
                        if (!def.isEmpty())
                            writeChunk(out, written, (def + QStringLiteral("\n\n")).toUtf8(), task);
                    }
                } catch (...) {
                }
            }
        }
    } catch (...) {
    }
}

void emitTableData(Database& db, const ConnectionProfile& profile,
                   const QString& schema, const QString& table, bool hasIdentity,
                   QIODevice& out, qint64& written, const TaskContext& task) {
    const QStringList pks = queryTablePkColumns(db, schema, table, task);
    QString orderBy;
    if (!pks.isEmpty()) {
        QStringList quoted;
        for (int i = 0; i < int(pks.size()); ++i)
            quoted.append(pgQuoteIdent(pks.at(i), profile.driver));
        orderBy = QStringLiteral(" ORDER BY ") + quoted.join(QStringLiteral(", "));
    }
    const QString qualified = pgQualified(schema, table, profile.driver);
    for (qint64 offset = 0;; offset += kDataPageRows) {
        const QString sql = QStringLiteral("SELECT * FROM %1%2 LIMIT %3 OFFSET %4")
                                .arg(qualified, orderBy)
                                .arg(kDataPageRows)
                                .arg(offset);
        const auto page = queryRows(db, sql, task, kDataPageRows, false);
        if (page.rows.isEmpty())
            break;
        const QByteArray inserts = exportInsertRows(
            page, profile.driver, schema, table, task.cancel, hasIdentity);
        writeChunk(out, written, inserts, task);
        if (int(page.rows.size()) < kDataPageRows)
            break;
    }
    writeChunk(out, written, QByteArray("\n"), task);
}

} // namespace

QString normalizePgGetTabledefDdl(const QString& rawDdl) {
    QString s = rawDdl;
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    s = s.trimmed();
    if (s.isEmpty())
        return {};
    if (!s.endsWith(QLatin1Char(';')))
        s.append(QLatin1Char(';'));
    return s;
}

QString buildPgwirePureSqlHeader(DatabaseKind driver, const CatalogNode& scope, bool withData,
                                 const QString& fallbackReason) {
    QString scopeLabel;
    if (scope.kind == QLatin1String("table"))
        scopeLabel = (scope.schema.isEmpty() ? QStringLiteral("public") : scope.schema) + QLatin1Char('.') + scope.object;
    else if (scope.kind == QLatin1String("schema"))
        scopeLabel = scope.schema.isEmpty() ? scope.name : scope.schema;
    else
        scopeLabel = scope.database.isEmpty() ? scope.name : scope.database;

    QString out = QStringLiteral("-- Quesail %1 pure-SQL logical export (%2 · %3)\n")
                      .arg(databaseKindName(driver),
                           scopeLabel,
                           withData ? QStringLiteral("structure + data") : QStringLiteral("structure"));
    if (!fallbackReason.trimmed().isEmpty())
        out += QStringLiteral("-- Fallback: %1\n").arg(fallbackReason.trimmed());
    out += QStringLiteral("SET client_encoding = 'UTF8';\nSET standard_conforming_strings = on;\n\n");
    return out;
}

bool shouldFallbackToPgwirePureSql(const ConnectionProfile& profile, const QString& cliExecutable,
                                   const QString& configuredEnvVarValue, QString* reasonOut) {
    if (!configuredEnvVarValue.trimmed().isEmpty())
        return false;
    if (profile.ssh.enabled || profile.http.enabled || !profile.ssl.serverName.isEmpty() ||
        !profile.ssl.tlsVersions.isEmpty() || !profile.ssl.ciphers.isEmpty() ||
        !profile.advanced.initialSql.isEmpty()) {
        if (reasonOut)
            *reasonOut = trText(QStringLiteral("当前连接使用了 SSH 隧道、自定义 TLS 或初始化 SQL，已自动切换为内置纯 SQL 转储"));
        return true;
    }
    if (cliExecutable.trimmed().isEmpty()) {
        if (reasonOut)
            *reasonOut = trText(QStringLiteral("未检测到本地导出客户端，已自动切换为内置纯 SQL 转储"));
        return true;
    }
    return false;
}

QString exportPgwirePureSql(Database& db, const ConnectionProfile& profile, const CatalogNode& scope,
                            QIODevice& out, const TaskContext& task, bool withData,
                            const QString& fallbackReason) {
    try {
        qint64 written = 0;
        writeChunk(out, written, buildPgwirePureSqlHeader(profile.driver, scope, withData, fallbackReason).toUtf8(), task);

        QStringList schemas;
        QVector<QPair<QString, QString>> tables;
        if (scope.kind == QLatin1String("table")) {
            const QString sch = scope.schema.trimmed().isEmpty() ? QStringLiteral("public") : scope.schema.trimmed();
            const QString tbl = scope.object.trimmed().isEmpty() ? scope.name.trimmed() : scope.object.trimmed();
            if (tbl.isEmpty())
                failPure(trText(QStringLiteral("请选择有效的表对象。")));
            tables.append(qMakePair(sch, tbl));
        } else if (scope.kind == QLatin1String("schema")) {
            const QString sch = scope.schema.trimmed().isEmpty() ? scope.name.trimmed() : scope.schema.trimmed();
            if (sch.isEmpty())
                failPure(trText(QStringLiteral("请选择有效的 Schema。")));
            schemas.append(sch);
        } else {
            const auto nsRes = queryRows(db,
                QStringLiteral("SELECT nspname FROM pg_catalog.pg_namespace ORDER BY nspname"), task, 2000, false);
            for (int i = 0; i < int(nsRes.rows.size()); ++i) {
                const QString nsp = nsRes.rows.at(i).value(0).toString().trimmed();
                if (!isSystemSchemaName(nsp))
                    schemas.append(nsp);
            }
            for (int i = 0; i < int(schemas.size()); ++i) {
                if (schemas.at(i).compare(QLatin1String("public"), Qt::CaseInsensitive) != 0) {
                    writeChunk(out, written,
                        (QStringLiteral("CREATE SCHEMA IF NOT EXISTS ") +
                         pgQuoteIdent(schemas.at(i), profile.driver) + QStringLiteral(";\n")).toUtf8(), task);
                }
            }
            if (!schemas.isEmpty())
                writeChunk(out, written, QByteArray("\n"), task);
        }

        const bool deferFks = (scope.kind != QLatin1String("table"));
        QStringList deferredFks;
        QStringList deferredTriggers;

        for (int i = 0; i < int(schemas.size()); ++i) {
            const QString& sch = schemas.at(i);
            const auto tblRes = queryRows(db,
                QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c "
                               "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                               "WHERE n.nspname=%1 AND c.relkind IN ('r','p') ORDER BY c.relname")
                    .arg(sqlLit(sch)), task, 5000, false);
            for (int j = 0; j < int(tblRes.rows.size()); ++j) {
                const QString tbl = tblRes.rows.at(j).value(0).toString().trimmed();
                if (!tbl.isEmpty())
                    tables.append(qMakePair(sch, tbl));
            }
        }

        for (int i = 0; i < int(tables.size()); ++i) {
            const QString& sch = tables.at(i).first;
            const QString& tbl = tables.at(i).second;
            bool hasIdentity = false;
            const QString ddl = emitSingleTableDdl(db, profile, sch, tbl, task,
                                                   deferFks, deferredFks, deferredTriggers, hasIdentity);
            writeChunk(out, written, (ddl + QLatin1Char('\n')).toUtf8(), task);
            if (withData)
                emitTableData(db, profile, sch, tbl, hasIdentity, out, written, task);
        }

        for (int i = 0; i < int(schemas.size()); ++i)
            emitSchemaNonTableObjects(db, profile, schemas.at(i), out, written, task);

        for (int i = 0; i < int(deferredFks.size()); ++i)
            writeChunk(out, written, (deferredFks.at(i) + QLatin1Char('\n')).toUtf8(), task);
        for (int i = 0; i < int(deferredTriggers.size()); ++i)
            writeChunk(out, written, (deferredTriggers.at(i) + QLatin1Char('\n')).toUtf8(), task);
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}

QString exportPgwirePureSqlToFile(const ConnectionProfile& profile, const CatalogNode& scope,
                                  const QString& destination, const TaskContext& task, bool withData,
                                  const QString& fallbackReason) {
    try {
        if (destination.isEmpty() || QFileInfo::exists(destination))
            failPure(trText(QStringLiteral("请选择尚未存在的输出文件。")));
        auto target = scopeDatabase(profile, scope);
        auto db = connectDatabase(target);
        if (!db)
            failPure(trText(QStringLiteral("无法连接到目标数据库。")));
        QTemporaryFile file(QFileInfo(destination).absolutePath() + QStringLiteral("/.quesail-pgwire-pure-XXXXXX"));
        if (!file.open())
            failPure(file.errorString());
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const QString err = exportPgwirePureSql(*db, target, scope, file, task, withData, fallbackReason);
        if (!err.isEmpty())
            return err;
        if (!file.flush())
            failPure(file.errorString());
        file.close();
        if (task.cancel && task.cancel->load())
            failPure(trText(QStringLiteral("转储已停止。")));
        if (!file.rename(destination))
            failPure(file.errorString());
        file.setAutoRemove(false);
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}

} // namespace quesail
