// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "postgres_extended_ddl.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <stdexcept>

namespace quesail {
namespace {

using K = DatabaseKind;

QString pgCatalogSchema(K k) {
    if (k == K::Kingbase) return QStringLiteral("sys_catalog");
    if (k == K::UxDb) return QStringLiteral("ux_catalog");
    return QStringLiteral("pg_catalog");
}

QString sqlLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    value.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    return QStringLiteral("E'") + value + QLatin1Char('\'');
}

QString plainSqlString(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString qualifiedName(K k, const QString &schema, const QString &name) {
    if (schema.isEmpty())
        return quoteIdentifier(name, k);
    return quoteIdentifier(schema, k) + QLatin1Char('.') + quoteIdentifier(name, k);
}

QString scopeOrFallback(const ConnectionProfile &p, const CatalogNode &n) {
    return n.schema.isEmpty() ? (n.database.isEmpty() ? p.database : n.database) : n.schema;
}

QueryResult runBounded(Database &db, const QString &sql, const Cancellation &cancel, int rows = 500) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    auto res = db.execute(sql, {rows, 4 * 1024 * 1024, 32768}, cancel);
    if (res.cancelled)
        throw std::runtime_error("操作已停止");
    return res;
}

QString redactConnInfoPassword(QString connInfo) {
    static const QRegularExpression pwdRx(
        QStringLiteral(R"((\bpassword\s*=\s*)(?:'(?:[^'\\]|\\.)*'|\S+))"),
        QRegularExpression::CaseInsensitiveOption);
    connInfo.replace(pwdRx, QStringLiteral(R"(\1***)"));
    return connInfo;
}

bool pgBool(const QVariant &v) {
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    const QString s = v.toString().trimmed().toLower();
    return s == QStringLiteral("t") || s == QStringLiteral("true") || s == QStringLiteral("1");
}

QString formatFdwOptions(const QVector<QPair<QString, QString>> &opts, const QString &indent) {
    QStringList parts;
    for (const auto &kv : opts)
        parts << indent + kv.first + QLatin1Char(' ') + plainSqlString(kv.second);
    return parts.join(QStringLiteral(",\n"));
}

QString quotePgSchemaQualified(K d, const QString &dottedOrName) {
    const int dot = dottedOrName.indexOf(QLatin1Char('.'));
    if (dot > 0 && dot + 1 < dottedOrName.size())
        return quoteIdentifier(dottedOrName.left(dot), d) + QLatin1Char('.') +
               quoteIdentifier(dottedOrName.mid(dot + 1), d);
    return quoteIdentifier(dottedOrName, d);
}

void appendPgComment(QStringList &stmts, const QString &objectClause, const QString &comment) {
    if (!comment.isEmpty())
        stmts << QStringLiteral("COMMENT ON %1 IS %2;").arg(objectClause, plainSqlString(comment));
}

} // namespace

bool populatePgExtendedObjectDetails(Database &db, const ConnectionProfile &profile,
                                     const CatalogNode &node, const Cancellation &cancel,
                                     CatalogObjectDetails &details) {
    const auto d = profile.driver;
    const auto k = node.kind;
    const auto name = node.object.isEmpty() ? node.name : node.object;
    const auto qName = quoteIdentifier(name, d);
    const auto cat = pgCatalogSchema(d);
    const auto schema = scopeOrFallback(profile, node);
    const auto qualified = qualifiedName(d, schema, name);
    const auto schemaLit = sqlLit(schema);
    const auto nameLit = sqlLit(name);
    auto addProp = [&](const QString &label, const QString &val) {
        if (!val.isEmpty())
            details.properties << QPair<QString, QString>{label, val.left(4096)};
    };
    auto setSynthesized = [&](const QStringList &stmts) {
        if (stmts.isEmpty())
            return false;
        details.sql = stmts.join(QStringLiteral("\n\n"));
        addProp(QStringLiteral("SQL 来源"), QStringLiteral("根据系统目录生成的参考 DDL"));
        return true;
    };

    try {
        if (k == "domain") {
            const auto res = runBounded(db,
                "SELECT t.oid::text, " + cat + ".format_type(t.typbasetype, t.typtypmod), "
                "t.typnotnull, COALESCE(" + cat + ".pg_get_expr(t.typdefaultbin, 0), t.typdefault, ''), "
                "CASE WHEN t.typcollation <> 0 AND t.typcollation <> COALESCE(bt.typcollation, 0) "
                "THEN cn.nspname || '.' || co.collname ELSE '' END, "
                + cat + ".pg_get_userbyid(t.typowner), COALESCE(" + cat + ".obj_description(t.oid, 'pg_type'), '') "
                "FROM " + cat + ".pg_type t JOIN " + cat + ".pg_namespace n ON n.oid=t.typnamespace "
                "LEFT JOIN " + cat + ".pg_type bt ON bt.oid=t.typbasetype "
                "LEFT JOIN " + cat + ".pg_collation co ON co.oid=t.typcollation "
                "LEFT JOIN " + cat + ".pg_namespace cn ON cn.oid=co.collnamespace "
                "WHERE n.nspname=" + schemaLit + " AND t.typname=" + nameLit + " AND t.typtype='d'",
                cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (res.rows.isEmpty()) return false;
            const auto &r = res.rows.front();
            const QString oid = r.value(0).toString();
            const QString baseType = r.value(1).toString();
            const bool notNull = pgBool(r.value(2));
            const QString defExpr = r.value(3).toString();
            const QString collation = r.value(4).toString();
            const QString owner = r.value(5).toString();
            const QString comment = r.value(6).toString();
            addProp(QStringLiteral("基础类型"), baseType);
            addProp(QStringLiteral("默认值"), defExpr);
            addProp(QStringLiteral("允许为空"), notNull ? QStringLiteral("否") : QStringLiteral("是"));
            addProp(QStringLiteral("排序规则"), collation);
            addProp(QStringLiteral("所有者"), owner);
            addProp(QStringLiteral("注释"), comment);
            QStringList clauses;
            clauses << QStringLiteral("CREATE DOMAIN %1 AS %2").arg(qualified, baseType);
            if (!collation.isEmpty())
                clauses << QStringLiteral("  COLLATE %1").arg(quotePgSchemaQualified(d, collation));
            if (!defExpr.isEmpty())
                clauses << QStringLiteral("  DEFAULT %1").arg(defExpr);
            if (notNull)
                clauses << QStringLiteral("  NOT NULL");
            const auto cons = runBounded(db,
                "SELECT conname, " + cat + ".pg_get_constraintdef(oid, true) FROM " + cat +
                ".pg_constraint WHERE contypid=" + oid + "::oid ORDER BY conname", cancel, 200);
            if (cons.error.isEmpty()) {
                for (const auto &c : cons.rows) {
                    const QString cName = c.value(0).toString();
                    const QString cDef = c.value(1).toString();
                    if (!cDef.isEmpty())
                        clauses << QStringLiteral("  CONSTRAINT %1 %2").arg(quoteIdentifier(cName, d), cDef);
                }
            }
            QStringList stmts{clauses.join(QLatin1Char('\n')) + QLatin1Char(';')};
            appendPgComment(stmts, QStringLiteral("DOMAIN %1").arg(qualified), comment);
            return setSynthesized(stmts);
        }

        if (k == "type") {
            const auto res = runBounded(db,
                "SELECT t.oid::text, t.typtype::text, t.typrelid::text, "
                + cat + ".pg_get_userbyid(t.typowner), COALESCE(" + cat + ".obj_description(t.oid, 'pg_type'), '') "
                "FROM " + cat + ".pg_type t JOIN " + cat + ".pg_namespace n ON n.oid=t.typnamespace "
                "WHERE n.nspname=" + schemaLit + " AND t.typname=" + nameLit,
                cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (res.rows.isEmpty()) return false;
            const auto &r = res.rows.front();
            const QString oid = r.value(0).toString();
            const QString typType = r.value(1).toString();
            const QString relId = r.value(2).toString();
            const QString owner = r.value(3).toString();
            const QString comment = r.value(4).toString();
            addProp(QStringLiteral("所有者"), owner);
            addProp(QStringLiteral("注释"), comment);
            QStringList stmts;
            if (typType == QStringLiteral("e")) {
                addProp(QStringLiteral("类型分类"), QStringLiteral("枚举"));
                const auto vals = runBounded(db,
                    "SELECT enumlabel FROM " + cat + ".pg_enum WHERE enumtypid=" + oid +
                    "::oid ORDER BY enumsortorder", cancel, 500);
                QStringList items;
                if (vals.error.isEmpty()) {
                    for (const auto &v : vals.rows)
                        items << QStringLiteral("  ") + plainSqlString(v.value(0).toString());
                }
                stmts << (items.isEmpty()
                    ? QStringLiteral("CREATE TYPE %1 AS ENUM ();").arg(qualified)
                    : QStringLiteral("CREATE TYPE %1 AS ENUM (\n%2\n);").arg(qualified, items.join(QStringLiteral(",\n"))));
            } else if (typType == QStringLiteral("c")) {
                addProp(QStringLiteral("类型分类"), QStringLiteral("复合类型"));
                const auto cols = runBounded(db,
                    "SELECT attname, " + cat + ".format_type(atttypid, atttypmod) FROM " + cat +
                    ".pg_attribute WHERE attrelid=" + relId + "::oid AND attnum > 0 AND NOT attisdropped ORDER BY attnum",
                    cancel, 500);
                QStringList items;
                if (cols.error.isEmpty()) {
                    for (const auto &c : cols.rows)
                        items << QStringLiteral("  %1 %2").arg(quoteIdentifier(c.value(0).toString(), d), c.value(1).toString());
                }
                stmts << (items.isEmpty()
                    ? QStringLiteral("CREATE TYPE %1 AS ();").arg(qualified)
                    : QStringLiteral("CREATE TYPE %1 AS (\n%2\n);").arg(qualified, items.join(QStringLiteral(",\n"))));
            } else if (typType == QStringLiteral("r")) {
                addProp(QStringLiteral("类型分类"), QStringLiteral("范围"));
                const auto rng = runBounded(db,
                    "SELECT " + cat + ".format_type(rngsubtype, NULL), "
                    "CASE WHEN rngcanonical <> 0 THEN rngcanonical::regproc::text ELSE '' END, "
                    "CASE WHEN rngsubdiff <> 0 THEN rngsubdiff::regproc::text ELSE '' END "
                    "FROM " + cat + ".pg_range WHERE rngtypid=" + oid + "::oid", cancel, 2);
                if (rng.error.isEmpty() && !rng.rows.isEmpty()) {
                    const auto &rr = rng.rows.front();
                    QStringList opts{QStringLiteral("  SUBTYPE = %1").arg(rr.value(0).toString())};
                    if (!rr.value(1).toString().isEmpty() && rr.value(1).toString() != QStringLiteral("-"))
                        opts << QStringLiteral("  CANONICAL = %1").arg(rr.value(1).toString());
                    if (!rr.value(2).toString().isEmpty() && rr.value(2).toString() != QStringLiteral("-"))
                        opts << QStringLiteral("  SUBTYPE_DIFF = %1").arg(rr.value(2).toString());
                    stmts << QStringLiteral("CREATE TYPE %1 AS RANGE (\n%2\n);").arg(qualified, opts.join(QStringLiteral(",\n")));
                } else {
                    stmts << quesail::trText(QStringLiteral("-- %1（范围类型）")).arg(qualified);
                }
            } else {
                addProp(QStringLiteral("类型分类"), typType == QStringLiteral("m") ? QStringLiteral("多范围") : typType);
                stmts << QStringLiteral("-- CREATE TYPE %1;").arg(qualified);
            }
            appendPgComment(stmts, QStringLiteral("TYPE %1").arg(qualified), comment);
            return setSynthesized(stmts);
        }

        if (k == "foreignTable") {
            const auto res = runBounded(db,
                "SELECT c.oid::text, COALESCE(s.srvname, ''), " + cat + ".pg_get_userbyid(c.relowner), "
                "COALESCE(" + cat + ".obj_description(c.oid, 'pg_class'), '') "
                "FROM " + cat + ".pg_class c JOIN " + cat + ".pg_namespace n ON n.oid=c.relnamespace "
                "LEFT JOIN " + cat + ".pg_foreign_table ft ON ft.ftrelid=c.oid "
                "LEFT JOIN " + cat + ".pg_foreign_server s ON s.oid=ft.ftserver "
                "WHERE n.nspname=" + schemaLit + " AND c.relname=" + nameLit + " AND c.relkind='f'",
                cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (res.rows.isEmpty()) return false;
            const auto &r = res.rows.front();
            const QString oid = r.value(0).toString();
            const QString server = r.value(1).toString();
            const QString owner = r.value(2).toString();
            const QString comment = r.value(3).toString();
            addProp(QStringLiteral("外部服务器"), server);
            addProp(QStringLiteral("所有者"), owner);
            addProp(QStringLiteral("注释"), comment);

            const auto cols = runBounded(db,
                "SELECT a.attnum, a.attname, " + cat + ".format_type(a.atttypid, a.atttypmod), a.attnotnull, "
                "COALESCE(" + cat + ".pg_get_expr(ad.adbin, ad.adrelid), '') "
                "FROM " + cat + ".pg_attribute a "
                "LEFT JOIN " + cat + ".pg_attrdef ad ON ad.adrelid=a.attrelid AND ad.adnum=a.attnum "
                "WHERE a.attrelid=" + oid + "::oid AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum",
                cancel, 500);
            QHash<int, QVector<QPair<QString, QString>>> colOpts;
            try {
                const auto coRes = runBounded(db,
                    "SELECT a.attnum, o.option_name, o.option_value FROM " + cat + ".pg_attribute a, "
                    + cat + ".pg_options_to_table(a.attfdwoptions) o "
                    "WHERE a.attrelid=" + oid + "::oid AND a.attnum > 0 AND NOT a.attisdropped ORDER BY a.attnum, o.option_name",
                    cancel, 500);
                if (coRes.error.isEmpty()) {
                    for (const auto &o : coRes.rows)
                        colOpts[o.value(0).toInt()] << QPair<QString, QString>{o.value(1).toString(), o.value(2).toString()};
                }
            } catch (const std::exception &) {}

            QStringList items;
            if (cols.error.isEmpty()) {
                for (const auto &c : cols.rows) {
                    const int attNum = c.value(0).toInt();
                    QString line = QStringLiteral("  %1 %2").arg(quoteIdentifier(c.value(1).toString(), d), c.value(2).toString());
                    const QString defExpr = c.value(4).toString();
                    if (!defExpr.isEmpty())
                        line += QStringLiteral(" DEFAULT %1").arg(defExpr);
                    if (pgBool(c.value(3)))
                        line += QStringLiteral(" NOT NULL");
                    if (colOpts.contains(attNum) && !colOpts.value(attNum).isEmpty()) {
                        QStringList optParts;
                        for (const auto &kv : colOpts.value(attNum))
                            optParts << kv.first + QLatin1Char(' ') + plainSqlString(kv.second);
                        line += QStringLiteral(" OPTIONS (%1)").arg(optParts.join(QStringLiteral(", ")));
                    }
                    items << line;
                }
            }
            const auto cons = runBounded(db,
                "SELECT conname, " + cat + ".pg_get_constraintdef(oid, true) FROM " + cat +
                ".pg_constraint WHERE conrelid=" + oid + "::oid ORDER BY conname", cancel, 200);
            if (cons.error.isEmpty()) {
                for (const auto &c : cons.rows)
                    items << QStringLiteral("  CONSTRAINT %1 %2").arg(quoteIdentifier(c.value(0).toString(), d), c.value(1).toString());
            }
            QVector<QPair<QString, QString>> tblOpts;
            try {
                const auto toRes = runBounded(db,
                    "SELECT o.option_name, o.option_value FROM " + cat + ".pg_foreign_table ft, "
                    + cat + ".pg_options_to_table(ft.ftoptions) o WHERE ft.ftrelid=" + oid + "::oid ORDER BY o.option_name",
                    cancel, 200);
                if (toRes.error.isEmpty()) {
                    for (const auto &o : toRes.rows)
                        tblOpts << QPair<QString, QString>{o.value(0).toString(), o.value(1).toString()};
                }
            } catch (const std::exception &) {}

            QString ddl = items.isEmpty()
                ? QStringLiteral("CREATE FOREIGN TABLE %1 ()").arg(qualified)
                : QStringLiteral("CREATE FOREIGN TABLE %1 (\n%2\n)").arg(qualified, items.join(QStringLiteral(",\n")));
            if (!server.isEmpty())
                ddl += QStringLiteral("\nSERVER %1").arg(quoteIdentifier(server, d));
            if (!tblOpts.isEmpty())
                ddl += QStringLiteral("\nOPTIONS (\n%1\n)").arg(formatFdwOptions(tblOpts, QStringLiteral("  ")));
            ddl += QLatin1Char(';');
            QStringList stmts{ddl};
            appendPgComment(stmts, QStringLiteral("FOREIGN TABLE %1").arg(qualified), comment);
            return setSynthesized(stmts);
        }

        if (k == "collation") {
            QJsonObject obj;
            QString owner, comment, encoding;
            const auto res = runBounded(db,
                "SELECT " + cat + ".pg_get_userbyid(co.collowner), COALESCE(" + cat + ".obj_description(co.oid, 'pg_collation'), ''), "
                + cat + ".pg_encoding_to_char(co.collencoding), " + cat + ".to_jsonb(co)::text "
                "FROM " + cat + ".pg_collation co JOIN " + cat + ".pg_namespace n ON n.oid=co.collnamespace "
                "WHERE n.nspname=" + schemaLit + " AND co.collname=" + nameLit,
                cancel, 2);
            if (res.error.isEmpty() && !res.rows.isEmpty()) {
                const auto &r = res.rows.front();
                owner = r.value(0).toString();
                comment = r.value(1).toString();
                encoding = r.value(2).toString();
                obj = QJsonDocument::fromJson(r.value(3).toString().toUtf8()).object();
            } else {
                const auto fb = runBounded(db,
                    "SELECT co.collprovider::text, COALESCE(co.collcollate, ''), COALESCE(co.collctype, ''), "
                    + cat + ".pg_get_userbyid(co.collowner), COALESCE(" + cat + ".obj_description(co.oid, 'pg_collation'), '') "
                    "FROM " + cat + ".pg_collation co JOIN " + cat + ".pg_namespace n ON n.oid=co.collnamespace "
                    "WHERE n.nspname=" + schemaLit + " AND co.collname=" + nameLit,
                    cancel, 2);
                if (!fb.error.isEmpty()) { details.warning = fb.error; return false; }
                if (fb.rows.isEmpty()) return false;
                const auto &r = fb.rows.front();
                obj["collprovider"] = r.value(0).toString();
                obj["collcollate"] = r.value(1).toString();
                obj["collctype"] = r.value(2).toString();
                owner = r.value(3).toString();
                comment = r.value(4).toString();
            }
            const QString provCode = obj.value(QStringLiteral("collprovider")).toString();
            const QString provider = provCode == QStringLiteral("c") ? QStringLiteral("libc")
                                   : provCode == QStringLiteral("i") ? QStringLiteral("icu")
                                   : provCode == QStringLiteral("b") ? QStringLiteral("builtin")
                                   : provCode == QStringLiteral("d") ? QStringLiteral("default") : provCode;
            const QString locale = !obj.value(QStringLiteral("colllocale")).toString().isEmpty()
                                       ? obj.value(QStringLiteral("colllocale")).toString()
                                       : obj.value(QStringLiteral("colliculocale")).toString();
            const QString lcCollate = obj.value(QStringLiteral("collcollate")).toString();
            const QString lcCtype = obj.value(QStringLiteral("collctype")).toString();
            const QString rules = obj.value(QStringLiteral("collicurules")).toString();
            const QString version = obj.value(QStringLiteral("collversion")).toString();
            const bool hasDet = obj.contains(QStringLiteral("collisdeterministic"));
            const bool det = !hasDet || obj.value(QStringLiteral("collisdeterministic")).toBool(true);

            addProp(QStringLiteral("提供程序"), provider);
            addProp(QStringLiteral("区域设置"), locale);
            addProp(QStringLiteral("LC_COLLATE"), lcCollate);
            addProp(QStringLiteral("LC_CTYPE"), lcCtype);
            addProp(QStringLiteral("编码"), encoding);
            addProp(QStringLiteral("版本"), version);
            if (hasDet) addProp(QStringLiteral("确定性"), det ? QStringLiteral("是") : QStringLiteral("否"));
            addProp(QStringLiteral("所有者"), owner);
            addProp(QStringLiteral("注释"), comment);

            QStringList opts;
            if (!provider.isEmpty() && provider != QStringLiteral("default"))
                opts << QStringLiteral("  PROVIDER = %1").arg(provider);
            if (!locale.isEmpty()) {
                opts << QStringLiteral("  LOCALE = %1").arg(plainSqlString(locale));
            } else if (!lcCollate.isEmpty() && lcCollate == lcCtype) {
                opts << QStringLiteral("  LOCALE = %1").arg(plainSqlString(lcCollate));
            } else {
                if (!lcCollate.isEmpty()) opts << QStringLiteral("  LC_COLLATE = %1").arg(plainSqlString(lcCollate));
                if (!lcCtype.isEmpty()) opts << QStringLiteral("  LC_CTYPE = %1").arg(plainSqlString(lcCtype));
            }
            if (hasDet && !det)
                opts << QStringLiteral("  DETERMINISTIC = false");
            if (!rules.isEmpty())
                opts << QStringLiteral("  RULES = %1").arg(plainSqlString(rules));
            QStringList stmts{QStringLiteral("CREATE COLLATION %1 (\n%2\n);").arg(qualified, opts.join(QStringLiteral(",\n")))};
            appendPgComment(stmts, QStringLiteral("COLLATION %1").arg(qualified), comment);
            return setSynthesized(stmts);
        }

        if (k == "extension") {
            const auto res = runBounded(db,
                "SELECT n.nspname, e.extversion, e.extrelocatable, " + cat + ".pg_get_userbyid(e.extowner), "
                "COALESCE(" + cat + ".obj_description(e.oid, 'pg_extension'), '') "
                "FROM " + cat + ".pg_extension e JOIN " + cat + ".pg_namespace n ON n.oid=e.extnamespace "
                "WHERE e.extname=" + nameLit, cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (res.rows.isEmpty()) return false;
            const auto &r = res.rows.front();
            const QString extSchema = r.value(0).toString();
            const QString version = r.value(1).toString();
            const bool relocatable = pgBool(r.value(2));
            const QString owner = r.value(3).toString();
            const QString comment = r.value(4).toString();
            addProp(QStringLiteral("安装 Schema"), extSchema);
            addProp(QStringLiteral("版本"), version);
            addProp(QStringLiteral("可重定位"), relocatable ? QStringLiteral("是") : QStringLiteral("否"));
            addProp(QStringLiteral("所有者"), owner);
            addProp(QStringLiteral("注释"), comment);
            QString ddl = QStringLiteral("CREATE EXTENSION IF NOT EXISTS %1").arg(qName);
            if (!extSchema.isEmpty()) ddl += QStringLiteral("\n  WITH SCHEMA %1").arg(quoteIdentifier(extSchema, d));
            if (!version.isEmpty()) ddl += QStringLiteral("\n  VERSION %1").arg(plainSqlString(version));
            ddl += QLatin1Char(';');
            QStringList stmts{ddl};
            appendPgComment(stmts, QStringLiteral("EXTENSION %1").arg(qName), comment);
            return setSynthesized(stmts);
        }

        if (k == "publication") {
            const auto res = runBounded(db,
                "SELECT p.puballtables, p.pubinsert, p.pubupdate, p.pubdelete, "
                + cat + ".pg_get_userbyid(p.pubowner), COALESCE(" + cat + ".obj_description(p.oid, 'pg_publication'), ''), "
                "COALESCE(" + cat + ".to_jsonb(p)->>'pubtruncate', '') "
                "FROM " + cat + ".pg_publication p WHERE p.pubname=" + nameLit, cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (res.rows.isEmpty()) return false;
            const auto &r = res.rows.front();
            const bool allTables = pgBool(r.value(0));
            const QString owner = r.value(4).toString();
            const QString comment = r.value(5).toString();
            QStringList publish;
            if (pgBool(r.value(1))) publish << QStringLiteral("insert");
            if (pgBool(r.value(2))) publish << QStringLiteral("update");
            if (pgBool(r.value(3))) publish << QStringLiteral("delete");
            if (pgBool(r.value(6))) publish << QStringLiteral("truncate");
            addProp(QStringLiteral("范围"), allTables ? QStringLiteral("ALL TABLES") : QStringLiteral("SELECTED TABLES"));
            addProp(QStringLiteral("发布操作"), publish.join(QStringLiteral(", ")));
            addProp(QStringLiteral("所有者"), owner);
            addProp(QStringLiteral("注释"), comment);
            QString ddl = QStringLiteral("CREATE PUBLICATION %1").arg(qName);
            if (allTables) {
                ddl += QStringLiteral("\n  FOR ALL TABLES");
            } else {
                const auto tbls = runBounded(db,
                    "SELECT schemaname, tablename FROM " + cat + ".pg_publication_tables WHERE pubname=" + nameLit +
                    " ORDER BY schemaname, tablename", cancel, 500);
                QStringList tList;
                if (tbls.error.isEmpty()) {
                    for (const auto &t : tbls.rows)
                        tList << qualifiedName(d, t.value(0).toString(), t.value(1).toString());
                }
                if (!tList.isEmpty())
                    ddl += QStringLiteral("\n  FOR TABLE %1").arg(tList.join(QStringLiteral(", ")));
            }
            if (!publish.isEmpty())
                ddl += QStringLiteral("\n  WITH (publish = %1)").arg(plainSqlString(publish.join(QStringLiteral(", "))));
            ddl += QLatin1Char(';');
            QStringList stmts{ddl};
            appendPgComment(stmts, QStringLiteral("PUBLICATION %1").arg(qName), comment);
            return setSynthesized(stmts);
        }

        if (k == "subscription") {
            const auto res = runBounded(db,
                "SELECT s.subenabled, COALESCE(s.subslotname, ''), array_to_string(s.subpublications, ', '), "
                + cat + ".pg_get_userbyid(s.subowner), COALESCE(" + cat + ".to_jsonb(s)->>'subconninfo', '') "
                "FROM " + cat + ".pg_subscription s WHERE s.subname=" + nameLit, cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (res.rows.isEmpty()) return false;
            const auto &r = res.rows.front();
            const bool enabled = pgBool(r.value(0));
            const QString slotName = r.value(1).toString();
            const QString pubs = r.value(2).toString();
            const QString owner = r.value(3).toString();
            const QString connInfo = redactConnInfoPassword(r.value(4).toString());
            addProp(QStringLiteral("状态"), enabled ? QStringLiteral("启用") : QStringLiteral("停用"));
            addProp(QStringLiteral("复制槽"), slotName);
            addProp(QStringLiteral("订阅发布"), pubs);
            addProp(QStringLiteral("所有者"), owner);
            QStringList opts{QStringLiteral("enabled = %1").arg(enabled ? QStringLiteral("true") : QStringLiteral("false"))};
            if (!slotName.isEmpty())
                opts << QStringLiteral("slot_name = %1").arg(plainSqlString(slotName));
            QStringList pubQuoted;
            for (const auto &p : pubs.split(QStringLiteral(", "), Qt::SkipEmptyParts))
                pubQuoted << quoteIdentifier(p.trimmed(), d);
            QString ddl = QStringLiteral("CREATE SUBSCRIPTION %1\n  CONNECTION %2\n  PUBLICATION %3\n  WITH (%4);")
                .arg(qName, plainSqlString(connInfo),
                     pubQuoted.isEmpty() ? QStringLiteral("publication_name") : pubQuoted.join(QStringLiteral(", ")),
                     opts.join(QStringLiteral(", ")));
            return setSynthesized({ddl});
        }

        if (k == "eventTrigger") {
            const auto res = runBounded(db,
                "SELECT e.evtevent, e.evtenabled::text, COALESCE(array_to_string(e.evttags, E'\\x1f'), ''), "
                "COALESCE(pn.nspname, ''), COALESCE(p.proname, ''), "
                + cat + ".pg_get_userbyid(e.evtowner), COALESCE(" + cat + ".obj_description(e.oid, 'pg_event_trigger'), '') "
                "FROM " + cat + ".pg_event_trigger e LEFT JOIN " + cat + ".pg_proc p ON p.oid=e.evtfoid "
                "LEFT JOIN " + cat + ".pg_namespace pn ON pn.oid=p.pronamespace "
                "WHERE e.evtname=" + nameLit, cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (res.rows.isEmpty()) return false;
            const auto &r = res.rows.front();
            const QString event = r.value(0).toString();
            const QString enabled = r.value(1).toString();
            const QString rawTags = r.value(2).toString();
            const QString fnSchema = r.value(3).toString();
            const QString fnName = r.value(4).toString();
            const QString owner = r.value(5).toString();
            const QString comment = r.value(6).toString();
            addProp(QStringLiteral("事件"), event);
            addProp(QStringLiteral("状态"), enabled == QStringLiteral("D") ? QStringLiteral("禁用") : QStringLiteral("启用"));
            addProp(QStringLiteral("所有者"), owner);
            addProp(QStringLiteral("注释"), comment);
            QString ddl = QStringLiteral("CREATE EVENT TRIGGER %1\n  ON %2").arg(qName, event);
            if (!rawTags.isEmpty()) {
                QStringList tags;
                for (const auto &t : rawTags.split(QChar(0x1f), Qt::SkipEmptyParts))
                    tags << plainSqlString(t);
                if (!tags.isEmpty())
                    ddl += QStringLiteral("\n  WHEN TAG IN (%1)").arg(tags.join(QStringLiteral(", ")));
            }
            if (!fnName.isEmpty())
                ddl += QStringLiteral("\n  EXECUTE FUNCTION %1();").arg(qualifiedName(d, fnSchema, fnName));
            else
                ddl += QLatin1Char(';');
            QStringList stmts{ddl};
            if (enabled == QStringLiteral("D"))
                stmts << QStringLiteral("ALTER EVENT TRIGGER %1 DISABLE;").arg(qName);
            appendPgComment(stmts, QStringLiteral("EVENT TRIGGER %1").arg(qName), comment);
            return setSynthesized(stmts);
        }

        if (k == "rule") {
            const auto tbl = node.tableProperties.value(QStringLiteral("table")).toString();
            QString sql = "SELECT " + cat + ".pg_get_ruledef(r.oid, true) AS definition FROM " + cat +
                          ".pg_rewrite r JOIN " + cat + ".pg_class c ON c.oid=r.ev_class JOIN " + cat +
                          ".pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=" + schemaLit +
                          " AND r.rulename=" + nameLit;
            if (!tbl.isEmpty())
                sql += " AND c.relname=" + sqlLit(tbl);
            const auto res = runBounded(db, sql, cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (!res.rows.isEmpty()) {
                details.sql = res.rows.front().value(0).toString();
                return !details.sql.isEmpty();
            }
        }

        if (k == "dynamicTable") {
            const auto res = runBounded(db,
                "SELECT pg_catalog.pg_get_viewdef(" + sqlLit(qualified) + "::regclass, true) AS definition",
                cancel, 2);
            if (!res.error.isEmpty()) { details.warning = res.error; return false; }
            if (!res.rows.isEmpty()) {
                details.sql = res.rows.front().value(0).toString();
                return !details.sql.isEmpty();
            }
        }
    } catch (const std::exception &e) {
        details.warning = QString::fromUtf8(e.what());
    }
    return false;
}

} // namespace quesail
