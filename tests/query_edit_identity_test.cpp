// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/object_management.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/source_design.hpp"
#include "query_edit_identity_helpers.hpp"

#include <QTest>
#include <functional>

using namespace quesail;

namespace {

Cancellation makeCancel() {
    return std::make_shared<std::atomic_bool>(false);
}

QueryResult makeRows(const QVector<QVector<QVariant>> &rows) {
    QueryResult out;
    out.rows = rows;
    return out;
}

class MockDatabase final : public Database {
public:
    QString version = QStringLiteral("16.4");
    QStringList statements;
    QVector<QVector<QVariant>> boundArgs;
    std::function<QueryResult(const QString &, const QVector<QVariant> &)> handler;

    QStringList tables() override { return {}; }
    QString serverVersion() override { return version; }

    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    QueryResult executeBound(const QString &sql, const QVector<QVariant> &args, QueryLimits,
                             const Cancellation &) override {
        statements << sql;
        boundArgs << args;
        if (handler)
            return handler(sql, args);
        QueryResult err;
        err.error = QStringLiteral("Unhandled SQL: ") + sql;
        return err;
    }
};

CatalogNode tableNode(const QString &db = QStringLiteral("sample"),
                      const QString &schema = QStringLiteral("public"),
                      const QString &name = QStringLiteral("items")) {
    CatalogNode node;
    node.kind = QStringLiteral("table");
    node.database = db;
    node.schema = schema;
    node.name = node.object = name;
    return node;
}

} // namespace

class QueryEditIdentityTest final : public QObject {
    Q_OBJECT

private slots:
    void gaussCatalogAvoidsCorrelatedUnnestAndSupportsPartitionedTables() {
        const QVector<DatabaseKind> drivers = {
            DatabaseKind::OpenGauss, DatabaseKind::GaussDb, DatabaseKind::MogDb,
            DatabaseKind::Vastbase,  DatabaseKind::GBase8c,
        };
        for (const auto driver : drivers) {
            MockDatabase db;
            db.version = QStringLiteral("PostgreSQL 9.2.4 (openGauss 5.0.0)");
            QString partType = QStringLiteral("n");
            QString filenode = QStringLiteral("110");
            db.handler = [&](const QString &sql, const QVector<QVariant> &) -> QueryResult {
                if (sql.contains(QStringLiteral("FROM pg_catalog.unnest("), Qt::CaseInsensitive) ||
                    sql.contains(QStringLiteral("CROSS JOIN unnest("), Qt::CaseInsensitive)) {
                    QueryResult err;
                    err.error = QStringLiteral("ERROR: function in FROM cannot refer to other relations");
                    return err;
                }
                if (sql.startsWith(QStringLiteral("SELECT d.oid::text,n.oid::text,c.oid::text"))) {
                    return makeRows({{QStringLiteral("42"), QStringLiteral("2200"), QStringLiteral("86"),
                                      filenode, QStringLiteral("87"), partType}});
                }
                QueryResult err;
                err.error = QStringLiteral("Unexpected SQL: ") + sql;
                return err;
            };

            const auto cancel = makeCancel();
            const auto node = tableNode();
            // Regular row-store table
            QCOMPARE(queryEditTableIdentity(db, node, cancel, driver), QStringLiteral("42/2200/86/110/87"));
            const QString sql = db.statements.constLast();
            QVERIFY(!sql.contains(QStringLiteral("FROM pg_catalog.unnest("), Qt::CaseInsensitive));
            QVERIFY(sql.contains(QStringLiteral("pg_catalog.array_to_string(c.reloptions, ',')")));
            QVERIFY(sql.contains(QStringLiteral(", 'none')")));
            QVERIFY(sql.contains(QStringLiteral("c.parttype IN ('n','p','s')")));
            QVERIFY(sql.contains(QStringLiteral("COALESCE(pg_catalog.pg_relation_filenode(c.oid),0)::text")));
            if (usesPostgresJdbcBindings(driver)) {
                QVERIFY(sql.contains(QStringLiteral("d.datname=? AND n.nspname=? AND c.relname=?")));
            } else {
                QVERIFY(sql.contains(QStringLiteral("d.datname=$1 AND n.nspname=$2 AND c.relname=$3")));
            }

            // Partitioned row-store tables (parttype 'p' and 's') may report filenode 0
            filenode = QStringLiteral("0");
            partType = QStringLiteral("p");
            QCOMPARE(queryEditTableIdentity(db, node, cancel, driver), QStringLiteral("42/2200/86/0/87"));
            partType = QStringLiteral("s");
            QCOMPARE(queryEditTableIdentity(db, node, cancel, driver), QStringLiteral("42/2200/86/0/87"));

            // Non-partitioned table with filenode 0 must be rejected
            partType = QStringLiteral("n");
            QVERIFY(queryEditTableIdentity(db, node, cancel, driver).isEmpty());

            // Missing scope or system catalog must be rejected
            QVERIFY(queryEditTableIdentity(db, tableNode(QString{}, QStringLiteral("public"), QStringLiteral("items")), cancel, driver).isEmpty());
            QVERIFY(queryEditTableIdentity(db, tableNode(QStringLiteral("sample"), QString{}, QStringLiteral("items")), cancel, driver).isEmpty());
            QVERIFY(queryEditTableIdentity(db, tableNode(QStringLiteral("sample"), QStringLiteral("public"), QString{}), cancel, driver).isEmpty());
            QVERIFY(queryEditTableIdentity(db, tableNode(QStringLiteral("sample"), QStringLiteral("pg_catalog"), QStringLiteral("pg_class")), cancel, driver).isEmpty());
        }
    }

    void legacyPostgresDerivedDialectsFallbackWithoutRelIsPartition() {
        const QVector<DatabaseKind> drivers = {
            DatabaseKind::Kingbase, DatabaseKind::UxDb,       DatabaseKind::HighGo,
            DatabaseKind::OpenTenBase, DatabaseKind::Cloudberry,
        };
        const auto cancel = makeCancel();
        const auto node = tableNode();

        for (const auto driver : drivers) {
            // 1. Numeric PG 9.x version skips relispartition on the first query
            {
                MockDatabase db;
                db.version = QStringLiteral("PostgreSQL 9.6.24");
                db.handler = [&](const QString &sql, const QVector<QVariant> &) -> QueryResult {
                    if (sql.contains(QStringLiteral("relispartition"), Qt::CaseInsensitive)) {
                        QueryResult err;
                        err.error = QStringLiteral("ERROR: column c.relispartition does not exist");
                        return err;
                    }
                    return makeRows({{QStringLiteral("42"), QStringLiteral("2200"), QStringLiteral("86"),
                                      QStringLiteral("110"), QStringLiteral("87")}});
                };
                QCOMPARE(queryEditTableIdentity(db, node, cancel, driver), QStringLiteral("42/2200/86/110/87"));
                QCOMPARE(db.statements.size(), 1);
                QVERIFY(!db.statements.front().contains(QStringLiteral("relispartition")));
                if (driver == DatabaseKind::Kingbase)
                    QVERIFY(db.statements.front().contains(QStringLiteral("sys_catalog.sys_class")));
                if (driver == DatabaseKind::UxDb)
                    QVERIFY(db.statements.front().contains(QStringLiteral("ux_catalog.ux_class")));
                if (driver == DatabaseKind::Cloudberry)
                    QVERIFY(db.statements.front().contains(QStringLiteral("pg_catalog.pg_am")));
            }

            // 2. Non-numeric legacy version falls back cleanly on missing relispartition error
            {
                MockDatabase db;
                db.version = QStringLiteral("KingbaseES V008R003");
                db.handler = [&](const QString &sql, const QVector<QVariant> &) -> QueryResult {
                    if (sql.contains(QStringLiteral("relispartition"), Qt::CaseInsensitive)) {
                        QueryResult err;
                        err.error = QStringLiteral("ERROR: column c.relispartition does not exist");
                        return err;
                    }
                    return makeRows({{QStringLiteral("42"), QStringLiteral("2200"), QStringLiteral("86"),
                                      QStringLiteral("110"), QStringLiteral("87")}});
                };
                QCOMPARE(queryEditTableIdentity(db, node, cancel, driver), QStringLiteral("42/2200/86/110/87"));
                QCOMPARE(db.statements.size(), 2);
                QVERIFY(db.statements.at(0).contains(QStringLiteral("AND NOT c.relispartition")));
                QVERIFY(!db.statements.at(1).contains(QStringLiteral("relispartition")));
            }

            // 3. PG >= 10 includes relispartition and succeeds in one round-trip
            {
                MockDatabase db;
                db.version = QStringLiteral("14.9");
                db.handler = [&](const QString &, const QVector<QVariant> &) -> QueryResult {
                    return makeRows({{QStringLiteral("42"), QStringLiteral("2200"), QStringLiteral("86"),
                                      QStringLiteral("110"), QStringLiteral("87")}});
                };
                QCOMPARE(queryEditTableIdentity(db, node, cancel, driver), QStringLiteral("42/2200/86/110/87"));
                QCOMPARE(db.statements.size(), 1);
                QVERIFY(db.statements.front().contains(QStringLiteral("AND NOT c.relispartition")));
            }
        }
    }

    void db2SupportsRangePartitionedTablesAndTrimmedSchema() {
        const auto cancel = makeCancel();
        const auto node = tableNode(QStringLiteral("SAMPLE"), QStringLiteral("APP"), QStringLiteral("ORDERS"));

        for (const int tbspaceId : {2, 0}) {
            MockDatabase db;
            db.handler = [&](const QString &sql, const QVector<QVariant> &args) -> QueryResult {
                if (!sql.contains(QStringLiteral("RTRIM(TABSCHEMA)=?")) ||
                    !sql.contains(QStringLiteral("COALESCE(TBSPACEID,0)"))) {
                    QueryResult err;
                    err.error = QStringLiteral("Unexpected DB2 SQL: ") + sql;
                    return err;
                }
                if (args != QVector<QVariant>{QStringLiteral("APP"), QStringLiteral("ORDERS")}) {
                    QueryResult err;
                    err.error = QStringLiteral("Unexpected DB2 args");
                    return err;
                }
                return makeRows({{QStringLiteral("SAMPLE  "), 12, tbspaceId,
                                  QStringLiteral("2026-01-01-00.00.00.000000")}});
            };
            QCOMPARE(queryEditTableIdentity(db, node, cancel, DatabaseKind::Db2),
                     QStringLiteral("SAMPLE/12/%1/2026-01-01-00.00.00.000000").arg(tbspaceId));
        }
    }

    void openGaussViewDefinitionAvoidsCrossJoinUnnest() {
        MockDatabase db;
        db.version = QStringLiteral("PostgreSQL 9.2.4 (openGauss 5.0.0)");
        db.handler = [&](const QString &sql, const QVector<QVariant> &) -> QueryResult {
            if (sql.contains(QStringLiteral("CROSS JOIN unnest("), Qt::CaseInsensitive) ||
                sql.contains(QStringLiteral("FROM pg_catalog.unnest("), Qt::CaseInsensitive)) {
                QueryResult err;
                err.error = QStringLiteral("ERROR: function in FROM cannot refer to other relations");
                return err;
            }
            if (sql.contains(QStringLiteral("pg_get_viewdef"), Qt::CaseInsensitive))
                return makeRows({{QStringLiteral("SELECT 1 AS v")}});
            if (sql.contains(QStringLiteral("array_to_string(c.reloptions"), Qt::CaseInsensitive))
                return makeRows({{QStringLiteral("security_barrier=true\ncheck_option=local")}});
            if (sql.contains(QStringLiteral("attname"), Qt::CaseInsensitive))
                return makeRows({{QStringLiteral("v")}});
            QueryResult err;
            err.error = QStringLiteral("Unexpected view SQL: ") + sql;
            return err;
        };

        ConnectionProfile profile;
        profile.driver = DatabaseKind::OpenGauss;
        profile.database = QStringLiteral("sample");
        CatalogNode view;
        view.kind = QStringLiteral("view");
        view.database = QStringLiteral("sample");
        view.schema = QStringLiteral("public");
        view.name = view.object = QStringLiteral("v_items");

        const auto def = readSourceDefinition(db, profile, view, makeCancel());
        QVERIFY(def.sql.contains(QStringLiteral("WITH (security_barrier=true, check_option=local)")));
        QVERIFY(def.sql.contains(QStringLiteral("SELECT 1 AS v")));
    }

    void identityDiagnosticPropagatesServerErrorsWithoutAlteringNormalMismatch() {
        const auto cancel = makeCancel();
        const auto node = tableNode();
        const QString base = QStringLiteral("无法确认当前表的目录身份");

        // 1. Server SQL error on openGauss is preserved in diagnostic and formatted cleanly.
        {
            MockDatabase db;
            db.version = QStringLiteral("PostgreSQL 9.2.4 (openGauss 5.0.0)");
            db.handler = [](const QString &, const QVector<QVariant> &) -> QueryResult {
                QueryResult err;
                err.error = QStringLiteral("ERROR: permission denied for relation pg_class");
                return err;
            };
            QString diag;
            QVERIFY(queryEditTableIdentity(db, node, cancel, DatabaseKind::OpenGauss, &diag).isEmpty());
            QCOMPARE(diag, QStringLiteral("ERROR: permission denied for relation pg_class"));
            QCOMPARE(query_edit_identity_detail::appendIdentityDiagnostic(base, diag),
                     QStringLiteral("无法确认当前表的目录身份 (ERROR: permission denied for relation pg_class)"));
        }

        // 2. Normal 0-row mismatch leaves diagnostic empty and base message unchanged.
        {
            MockDatabase db;
            db.handler = [](const QString &, const QVector<QVariant> &) -> QueryResult {
                return makeRows({});
            };
            QString diag = QStringLiteral("stale");
            QVERIFY(queryEditTableIdentity(db, node, cancel, DatabaseKind::OpenGauss, &diag).isEmpty());
            QVERIFY(diag.isEmpty());
            QCOMPARE(query_edit_identity_detail::appendIdentityDiagnostic(base, diag), base);
        }

        // 3. Truncated response surfaces explicit diagnostic message.
        {
            MockDatabase db;
            db.handler = [](const QString &, const QVector<QVariant> &) -> QueryResult {
                QueryResult res = makeRows({{QStringLiteral("42"), QStringLiteral("2200"),
                                             QStringLiteral("86"), QStringLiteral("110"),
                                             QStringLiteral("87"), QStringLiteral("n")}});
                res.truncated = true;
                return res;
            };
            QString diag;
            QVERIFY(queryEditTableIdentity(db, node, cancel, DatabaseKind::OpenGauss, &diag).isEmpty());
            QCOMPARE(diag, QStringLiteral("catalog identity query truncated"));
        }

        // 4. Legacy relispartition fallback: clears error when retry succeeds, captures retry error if retry fails.
        {
            MockDatabase db;
            db.version = QStringLiteral("KingbaseES V008R003");
            db.handler = [](const QString &sql, const QVector<QVariant> &) -> QueryResult {
                if (sql.contains(QStringLiteral("relispartition"), Qt::CaseInsensitive)) {
                    QueryResult err;
                    err.error = QStringLiteral("ERROR: column c.relispartition does not exist");
                    return err;
                }
                return makeRows({{QStringLiteral("42"), QStringLiteral("2200"),
                                  QStringLiteral("86"), QStringLiteral("110"),
                                  QStringLiteral("87")}});
            };
            QString diag;
            QCOMPARE(queryEditTableIdentity(db, node, cancel, DatabaseKind::Kingbase, &diag),
                     QStringLiteral("42/2200/86/110/87"));
            QVERIFY(diag.isEmpty());

            db.handler = [](const QString &sql, const QVector<QVariant> &) -> QueryResult {
                QueryResult err;
                err.error = sql.contains(QStringLiteral("relispartition"), Qt::CaseInsensitive)
                    ? QStringLiteral("ERROR: column c.relispartition does not exist")
                    : QStringLiteral("ERROR: permission denied for schema sys_catalog");
                return err;
            };
            QVERIFY(queryEditTableIdentity(db, node, cancel, DatabaseKind::Kingbase, &diag).isEmpty());
            QCOMPARE(diag, QStringLiteral("ERROR: permission denied for schema sys_catalog"));
        }

        // 5. DB2 SQL error is also propagated.
        {
            MockDatabase db;
            db.handler = [](const QString &, const QVector<QVariant> &) -> QueryResult {
                QueryResult err;
                err.error = QStringLiteral("SQL0551N user does not have privilege");
                return err;
            };
            QString diag;
            QVERIFY(queryEditTableIdentity(db, tableNode(QStringLiteral("SAMPLE"), QStringLiteral("APP"), QStringLiteral("T")),
                                           cancel, DatabaseKind::Db2, &diag).isEmpty());
            QCOMPARE(diag, QStringLiteral("SQL0551N user does not have privilege"));
        }
    }

    void kingbaseAndUxDbRoutineDetailsUseRenamedCatalogAfterDriverFolding() {
        const auto cancel = makeCancel();
        for (const auto driver : {DatabaseKind::Kingbase, DatabaseKind::UxDb}) {
            const QString expectedProc = driver == DatabaseKind::Kingbase
                ? QStringLiteral("sys_catalog.sys_proc")
                : QStringLiteral("ux_catalog.ux_proc");
            MockDatabase db;
            db.handler = [&](const QString &sql, const QVector<QVariant> &) -> QueryResult {
                if (sql.contains(QStringLiteral("pg_catalog.pg_proc"), Qt::CaseInsensitive)) {
                    QueryResult err;
                    err.error = QStringLiteral("ERROR: relation pg_catalog.pg_proc does not exist");
                    return err;
                }
                if (sql.contains(expectedProc)) {
                    QueryResult out = makeRows({{QStringLiteral("owner"), QStringLiteral("plpgsql"),
                                                 QStringLiteral("sample fn")}});
                    out.columns = QStringList{QStringLiteral("所有者"), QStringLiteral("语言"), QStringLiteral("注释")};
                    return out;
                }
                QueryResult err;
                err.error = QStringLiteral("stop after metadata check");
                return err;
            };

            ConnectionProfile profile;
            profile.driver = driver;
            profile.database = QStringLiteral("sample");
            CatalogNode routine;
            routine.kind = QStringLiteral("function");
            routine.database = QStringLiteral("sample");
            routine.schema = QStringLiteral("public");
            routine.name = routine.object = QStringLiteral("fn_demo");
            routine.key = QStringLiteral("12345");

            const auto details = readCatalogObjectDetails(db, profile, routine, cancel);
            QVERIFY(!db.statements.isEmpty());
            QVERIFY2(db.statements.front().contains(expectedProc),
                     qPrintable(db.statements.front()));
            QVERIFY(!db.statements.front().contains(QStringLiteral("pg_catalog.pg_proc")));
            QVERIFY(!details.properties.isEmpty());
        }
    }
};

QTEST_MAIN(QueryEditIdentityTest)
#include "query_edit_identity_test.moc"
