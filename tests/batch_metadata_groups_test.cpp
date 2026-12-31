// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "batch_compile_fast.hpp"
#include "database_clone_internal.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/database.hpp"
#include "quesail/er_model.hpp"
#include "quesail/object_management.hpp"

#include <QBuffer>
#include <QStringList>
#include <QTest>
#include <QVariant>
#include <functional>
#include <stdexcept>

using namespace quesail;

namespace {

QueryResult makeRes(const QStringList &cols, const QVector<QVector<QVariant>> &rows) {
    QueryResult r;
    r.columns = cols;
    r.rows = rows;
    return r;
}

TaskContext makeTask() {
    TaskContext t;
    t.cancel = cancellation();
    return t;
}

CatalogNode makeObj(const QString &kind, const QString &schema, const QString &name, const QString &db = {}) {
    CatalogNode n;
    n.kind = kind;
    n.database = db;
    n.schema = schema;
    n.object = n.name = name;
    return n;
}

ConnectionProfile makeProf(DatabaseKind kind, const QString &db = {}) {
    ConnectionProfile p;
    p.driver = kind;
    p.database = db;
    p.name = QStringLiteral("groups-test");
    return p;
}

struct MockDb final : Database {
    QString version;
    QStringList queries;
    int metadataCalls = 0;
    std::function<QueryResult(const QString &)> handler;

    QString serverVersion() override { return version; }
    QStringList tables() override { return {}; }
    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        queries.push_back(sql);
        return handler ? handler(sql) : QueryResult{};
    }
    QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                             QueryLimits lim, const Cancellation &cancel) override {
        return execute(sql, lim, cancel);
    }
    QueryResult jdbcMetadata(JdbcMetadata, const QString &, const QString &,
                             QueryLimits, const Cancellation &) override {
        ++metadataCalls;
        return {};
    }
};

QString runBatchSql(Database &db, const ConnectionProfile &p, const QVector<CatalogNode> &nodes,
                    std::optional<StatementTemplate> st = std::nullopt) {
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    writeCatalogBatchSql(db, p, nodes, st, buf, makeTask(), 4 * 1024 * 1024);
    return QString::fromUtf8(buf.data());
}

} // namespace

class BatchMetadataGroupsTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlServerBatchTableDdlTemplatesAndObjects() {
        const QVector<CatalogNode> tbls = {
            makeObj(QStringLiteral("table"), QStringLiteral("dbo"), QStringLiteral("Users")),
            makeObj(QStringLiteral("table"), QStringLiteral("dbo"), QStringLiteral("Orders")),
        };

        MockDb ddlDb;
        ddlDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("FROM sys.tables t")) && sql.contains(QStringLiteral("ep.minor_id = 0"))) {
                return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("c")}, {
                    {QStringLiteral("Users"), QStringLiteral("用户")},
                    {QStringLiteral("Orders"), QString{}},
                });
            }
            if (sql.contains(QStringLiteral("sys.computed_columns"))) {
                return makeRes(QStringList{QStringLiteral("t")}, {
                    {QStringLiteral("Users"), QStringLiteral("ID"), QStringLiteral("int"), false, QString{}, 4, 10, 0, true, false, 1, QStringLiteral("主键"), QString{}, false, QStringLiteral("PK_Users")},
                    {QStringLiteral("Users"), QStringLiteral("Name"), QStringLiteral("nvarchar"), true, QString{}, 100, 0, 0, false, false, 0, QString{}, QString{}, false, QString{}},
                    {QStringLiteral("Orders"), QStringLiteral("ID"), QStringLiteral("int"), false, QString{}, 4, 10, 0, false, false, 1, QString{}, QString{}, false, QStringLiteral("PK_Orders")},
                });
            }
            return makeRes(QStringList{}, {});
        };
        const QString ddl = runBatchSql(ddlDb, makeProf(DatabaseKind::SQLServer), tbls);
        QCOMPARE(int(ddlDb.queries.size()), 4);
        QVERIFY(ddl.contains(QStringLiteral("CREATE TABLE [dbo].[Users]")));
        QVERIFY(ddl.contains(QStringLiteral("CREATE TABLE [dbo].[Orders]")));

        MockDb tplDb;
        tplDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("sys.system_type_id")) || sql.contains(QStringLiteral("c.system_type_id"))) {
                return makeRes(QStringList{QStringLiteral("t")}, {
                    {QStringLiteral("Users"), QStringLiteral("ID"), QStringLiteral("int"), false, QString{}, 4, 10, 0, true, false, 1, 56},
                    {QStringLiteral("Users"), QStringLiteral("Name"), QStringLiteral("nvarchar"), true, QString{}, 100, 0, 0, false, false, 0, 231},
                    {QStringLiteral("Orders"), QStringLiteral("ID"), QStringLiteral("int"), false, QString{}, 4, 10, 0, false, false, 1, 56},
                });
            }
            return makeRes(QStringList{}, {});
        };
        const QString ins = runBatchSql(tplDb, makeProf(DatabaseKind::SQLServer), tbls, StatementTemplate::Insert);
        QCOMPARE(int(tplDb.queries.size()), 1);
        QVERIFY(ins.contains(QStringLiteral("[Name]")));
        QVERIFY(ins.contains(QStringLiteral("INSERT INTO [dbo].[Orders]")));

        MockDb objDb;
        objDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("sys.sql_modules"))) {
                return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("d")}, {
                    {QStringLiteral("V1"), QStringLiteral("CREATE VIEW dbo.V1 AS SELECT 1 AS A")},
                    {QStringLiteral("V2"), QStringLiteral("CREATE VIEW dbo.V2 AS SELECT 2 AS B")},
                });
            }
            return makeRes(QStringList{}, {});
        };
        const QString vOut = runBatchSql(objDb, makeProf(DatabaseKind::SQLServer), {
            makeObj(QStringLiteral("view"), QStringLiteral("dbo"), QStringLiteral("V1")),
            makeObj(QStringLiteral("view"), QStringLiteral("dbo"), QStringLiteral("V2")),
        });
        QCOMPARE(int(objDb.queries.size()), 1);
        QVERIFY(vOut.contains(QStringLiteral("CREATE VIEW dbo.V1")));
    }

    void clickHouseAndDuckDbBatchSql() {
        MockDb chDb;
        chDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("FROM system.tables"))) {
                return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("d")}, {
                    {QStringLiteral("t1"), QStringLiteral("CREATE TABLE app.t1 (id UInt64) ENGINE = MergeTree ORDER BY id")},
                    {QStringLiteral("t2"), QStringLiteral("CREATE TABLE app.t2 (id UInt64) ENGINE = MergeTree ORDER BY id")},
                });
            }
            if (sql.contains(QStringLiteral("FROM system.columns"))) {
                return makeRes(QStringList{QStringLiteral("t")}, {
                    {QStringLiteral("t1"), QStringLiteral("id"), QStringLiteral("UInt64"), QString{}},
                    {QStringLiteral("t2"), QStringLiteral("id"), QStringLiteral("UInt64"), QString{}},
                });
            }
            return makeRes(QStringList{}, {});
        };
        const QVector<CatalogNode> chNodes = {
            makeObj(QStringLiteral("table"), {}, QStringLiteral("t1"), QStringLiteral("app")),
            makeObj(QStringLiteral("table"), {}, QStringLiteral("t2"), QStringLiteral("app")),
        };
        const QString chDdl = runBatchSql(chDb, makeProf(DatabaseKind::ClickHouse, QStringLiteral("app")), chNodes);
        QCOMPARE(int(chDb.queries.size()), 1);
        QVERIFY(chDdl.contains(QStringLiteral("CREATE TABLE app.t1")));

        chDb.queries.clear();
        const QString chSel = runBatchSql(chDb, makeProf(DatabaseKind::ClickHouse, QStringLiteral("app")), chNodes, StatementTemplate::Select);
        QCOMPARE(int(chDb.queries.size()), 1);
        QVERIFY(chSel.contains(QStringLiteral("SELECT")));

        MockDb duckDb;
        duckDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("duckdb_tables()"))) {
                return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("s")}, {
                    {QStringLiteral("a"), QStringLiteral("CREATE TABLE a (id INT)")},
                    {QStringLiteral("b"), QStringLiteral("CREATE TABLE b (id INT)")},
                });
            }
            return makeRes(QStringList{}, {});
        };
        const QString dkDdl = runBatchSql(duckDb, makeProf(DatabaseKind::DuckDb), {
            makeObj(QStringLiteral("table"), QStringLiteral("main"), QStringLiteral("a")),
            makeObj(QStringLiteral("table"), QStringLiteral("main"), QStringLiteral("b")),
        });
        QCOMPARE(int(duckDb.queries.size()), 1);
        QVERIFY(dkDdl.contains(QStringLiteral("CREATE TABLE a")));
    }

    void pgViewFunctionTriggerAndOracleMysqlNonTableBatchDdl() {
        MockDb pgViewDb;
        pgViewDb.handler = [](const QString &) {
            return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("d")}, {
                {QStringLiteral("v1"), QStringLiteral("SELECT 1")},
                {QStringLiteral("v2"), QStringLiteral("SELECT 2")},
            });
        };
        const QString pv = runBatchSql(pgViewDb, makeProf(DatabaseKind::PostgreSQL), {
            makeObj(QStringLiteral("view"), QStringLiteral("public"), QStringLiteral("v1")),
            makeObj(QStringLiteral("view"), QStringLiteral("public"), QStringLiteral("v2")),
        });
        QCOMPARE(int(pgViewDb.queries.size()), 1);
        QVERIFY(pv.contains(QStringLiteral("CREATE OR REPLACE VIEW \"public\".\"v1\" AS")));

        // Overloaded PG function must fall back instead of colliding.
        MockDb pgFnDb;
        pgFnDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("pg_get_functiondef"))) {
                return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("d")}, {
                    {QStringLiteral("dup_fn"), QStringLiteral("CREATE FUNCTION dup_fn(int) RETURNS int AS $$ SELECT 1 $$ LANGUAGE sql")},
                    {QStringLiteral("dup_fn"), QStringLiteral("CREATE FUNCTION dup_fn(text) RETURNS int AS $$ SELECT 2 $$ LANGUAGE sql")},
                    {QStringLiteral("uniq_fn"), QStringLiteral("CREATE FUNCTION uniq_fn() RETURNS int AS $$ SELECT 3 $$ LANGUAGE sql")},
                });
            }
            QueryResult err;
            err.error = QStringLiteral("fallback_dup_fn");
            return err;
        };
        bool hitFallback = false;
        try {
            runBatchSql(pgFnDb, makeProf(DatabaseKind::PostgreSQL), {
                makeObj(QStringLiteral("function"), QStringLiteral("public"), QStringLiteral("dup_fn")),
                makeObj(QStringLiteral("function"), QStringLiteral("public"), QStringLiteral("uniq_fn")),
            });
        } catch (const std::runtime_error &) {
            hitFallback = true;
        }
        QVERIFY(hitFallback);

        MockDb oraDb;
        oraDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("DBMS_METADATA.GET_DDL('FUNCTION'"))) {
                return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("d")}, {
                    {QStringLiteral("F1"), QStringLiteral("CREATE FUNCTION F1 RETURN INT AS BEGIN RETURN 1; END;")},
                    {QStringLiteral("F2"), QStringLiteral("CREATE FUNCTION F2 RETURN INT AS BEGIN RETURN 2; END;")},
                });
            }
            return makeRes(QStringList{}, {});
        };
        const QString ofOut = runBatchSql(oraDb, makeProf(DatabaseKind::Oracle), {
            makeObj(QStringLiteral("function"), QStringLiteral("APP"), QStringLiteral("F1")),
            makeObj(QStringLiteral("function"), QStringLiteral("APP"), QStringLiteral("F2")),
        });
        QCOMPARE(int(oraDb.queries.size()), 1);
        QVERIFY(ofOut.contains(QStringLiteral("CREATE FUNCTION F1")));

        MockDb myDb;
        myDb.handler = [](const QString &) {
            return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("d")}, {
                {QStringLiteral("v1"), QStringLiteral("select 1")},
                {QStringLiteral("v2"), QStringLiteral("select 2")},
            });
        };
        const QString mvOut = runBatchSql(myDb, makeProf(DatabaseKind::MySQL, QStringLiteral("shop")), {
            makeObj(QStringLiteral("view"), {}, QStringLiteral("v1"), QStringLiteral("shop")),
            makeObj(QStringLiteral("view"), {}, QStringLiteral("v2"), QStringLiteral("shop")),
        });
        QCOMPARE(int(myDb.queries.size()), 1);
        QVERIFY(mvOut.contains(QStringLiteral("CREATE OR REPLACE VIEW `shop`.`v1` AS select 1")));
    }

    void extendedErReverseBatchAndPrefetchedDataCompare() {
        for (DatabaseKind kind : {DatabaseKind::ClickHouse, DatabaseKind::DuckDb, DatabaseKind::Doris,
                                  DatabaseKind::YashanDb, DatabaseKind::Db2, DatabaseKind::SapHana, DatabaseKind::Firebird}) {
            MockDb db;
            db.handler = [&](const QString &sql) {
                if (sql.contains(QStringLiteral("IN ($names)")) || sql.contains(QStringLiteral("ORDER BY"))) {
                    if (sql.contains(QStringLiteral("system.tables")) || sql.contains(QStringLiteral("duckdb_tables()")) ||
                        sql.contains(QStringLiteral("information_schema.tables")) || sql.contains(QStringLiteral("SYS.ALL_OBJECTS")) ||
                        sql.contains(QStringLiteral("SYSCAT.TABLES")) || sql.contains(QStringLiteral("SYS.TABLES")) ||
                        sql.contains(QStringLiteral("RDB$RELATIONS"))) {
                        return makeRes(QStringList{QStringLiteral("N"), QStringLiteral("V"), QStringLiteral("B"), QStringLiteral("C")}, {
                            {QStringLiteral("T1"), 0, QString{}, QString{}},
                            {QStringLiteral("T2"), 0, QString{}, QString{}},
                        });
                    }
                    if (sql.contains(QStringLiteral("system.columns")) || sql.contains(QStringLiteral("duckdb_columns()")) ||
                        sql.contains(QStringLiteral("information_schema.columns")) || sql.contains(QStringLiteral("SYS.ALL_TAB_COLUMNS")) ||
                        sql.contains(QStringLiteral("SYSCAT.COLUMNS")) || sql.contains(QStringLiteral("SYS.TABLE_COLUMNS")) ||
                        sql.contains(QStringLiteral("RDB$RELATION_FIELDS"))) {
                        return makeRes(QStringList{QStringLiteral("T")}, {
                            {QStringLiteral("T1"), QStringLiteral("ID"), QStringLiteral("INT"), 0, QString{}, 1, QString{}, QString{}, 0, QString{}, QString{}, QString{}},
                            {QStringLiteral("T2"), QStringLiteral("ID"), QStringLiteral("INT"), 0, QString{}, 1, QString{}, QString{}, 0, QString{}, QString{}, QString{}},
                        });
                    }
                }
                return makeRes(QStringList{}, {});
            };
            er::ImportOptions opts;
            opts.schema = (kind == DatabaseKind::Firebird) ? QString{} : (kind == DatabaseKind::DuckDb ? QStringLiteral("main") : QStringLiteral("APP"));
            opts.includeViews = false;
            const auto res = er::reverse(db, makeProf(kind, QStringLiteral("APP")), opts, cancellation());
            QCOMPARE(db.metadataCalls, 0);
            QCOMPARE(int(res.project.entities.size()), 2);
        }

        // Prefetched TableDefinition skips readTableDefinition in compareTableDataWithConnections.
        TableDefinition pref;
        pref.node = makeObj(QStringLiteral("table"), QStringLiteral("public"), QStringLiteral("users"));
        TableColumn id;
        id.name = id.originalName = QStringLiteral("id");
        id.type = QStringLiteral("int");
        id.primaryKey = 1;
        pref.columns.push_back(id);

        MockDb srcDb, dstDb;
        srcDb.handler = [](const QString &) { return makeRes(QStringList{QStringLiteral("id")}, {{1}}); };
        dstDb.handler = [](const QString &) { return makeRes(QStringList{QStringLiteral("id")}, {{1}}); };
        const auto cmp = compareTableDataWithConnections(
            srcDb, makeProf(DatabaseKind::PostgreSQL), pref.node,
            dstDb, makeProf(DatabaseKind::PostgreSQL), pref.node,
            {}, cancellation(), nullptr, false, &pref, &pref);
        QVERIFY(!cmp.cancelled);
        for (const QString &q : srcDb.queries)
            QVERIFY(!q.contains(QStringLiteral("pg_attribute")));
        for (const QString &q : dstDb.queries)
            QVERIFY(!q.contains(QStringLiteral("pg_attribute")));
    }

    void sqlServerCloneAndBatchCompileFastPath() {
        // 1. SQL Server clone: 10 tables -> 1 table list + 2 batched queries = 3 queries total.
        MockDb ssDb;
        ssDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("FROM sys.tables t JOIN sys.schemas s"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < 10; ++i)
                    rows.push_back({QStringLiteral("T_%1").arg(i), 50 + i});
                return makeRes(QStringList{QStringLiteral("n"), QStringLiteral("r")}, rows);
            }
            if (sql.contains(QStringLiteral("FROM sys.columns c")) && sql.contains(QStringLiteral("IN ("))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < 10; ++i)
                    rows.push_back({QStringLiteral("T_%1").arg(i), QStringLiteral("ID"), QStringLiteral("int"), 4, 10, 0, false, i == 0, QString{}});
                return makeRes(QStringList{QStringLiteral("t")}, rows);
            }
            return makeRes(QStringList{}, {});
        };
        DatabaseCloneRequest req;
        req.source = makeProf(DatabaseKind::SQLServer);
        req.target = req.source;
        req.sourceSchema = QStringLiteral("dbo");
        req.targetSchema = QStringLiteral("dbo_copy");
        req.scope.includeTypes = false;
        req.scope.includeSequences = false;
        req.scope.includeViews = false;
        req.scope.includeRoutines = false;
        req.scope.includeTriggers = false;
        const auto bundle = clone_internal::inspectSourceBundle(ssDb, req, cancellation());
        QCOMPARE(int(bundle.tables.size()), 10);
        QVERIFY(bundle.tables[0].hasIdentityColumn);
        // 1 partition query + 1 table list + 2 batched queries (columns + foreign keys) = 4
        QCOMPARE(int(ssDb.queries.size()), 4);

        // 2. Batch compile fast path: 10 Oracle objects (incl. PACKAGE) -> 1 spec pre-compile + 10 ALTER + 2 batch queries = 13 queries total.
        MockDb cmpDb;
        cmpDb.handler = [](const QString &sql) {
            if (sql.contains(QStringLiteral("FROM all_objects"))) {
                QVector<QVector<QVariant>> rows;
                rows.push_back({QStringLiteral("PACKAGE"), QStringLiteral("PKG_A"), QStringLiteral("VALID")});
                rows.push_back({QStringLiteral("PACKAGE BODY"), QStringLiteral("PKG_A"), QStringLiteral("INVALID")});
                for (int i = 0; i < 9; ++i)
                    rows.push_back({QStringLiteral("PROCEDURE"), QStringLiteral("PR_%1").arg(i), QStringLiteral("VALID")});
                return makeRes(QStringList{QStringLiteral("t"), QStringLiteral("n"), QStringLiteral("s")}, rows);
            }
            if (sql.contains(QStringLiteral("FROM all_errors"))) {
                return makeRes(QStringList{QStringLiteral("t"), QStringLiteral("n"), QStringLiteral("l"), QStringLiteral("c"), QStringLiteral("m")}, {
                    {QStringLiteral("PACKAGE BODY"), QStringLiteral("PKG_A"), 12, 3, QStringLiteral("PLS-00103: error")},
                });
            }
            return makeRes(QStringList{}, {});
        };
        QVector<BatchCompileItemResult> items;
        QVector<int> idxs;
        {
            BatchCompileItemResult it;
            it.node = makeObj(QStringLiteral("package"), QStringLiteral("APP"), QStringLiteral("PKG_A"));
            items.push_back(it);
            idxs.push_back(0);
        }
        for (int i = 0; i < 9; ++i) {
            BatchCompileItemResult it;
            it.node = makeObj(QStringLiteral("procedure"), QStringLiteral("APP"), QStringLiteral("PR_%1").arg(i));
            items.push_back(it);
            idxs.push_back(i + 1);
        }
        bool cancelled = false;
        compileNativeOracleBatchPass(cmpDb, makeProf(DatabaseKind::Oracle), items, idxs, cancellation(), {}, 10, false, cancelled);
        QVERIFY(!cancelled);
        QCOMPARE(int(cmpDb.queries.size()), 13);
        QCOMPARE(items[0].statusAfter, QStringLiteral("BODY_INVALID"));
        QVERIFY(items[0].diagnostics.contains(QStringLiteral("PLS-00103")));
        QCOMPARE(items[1].statusAfter, QStringLiteral("VALID"));
        QVERIFY(items[1].succeeded);
    }
};

QTEST_MAIN(BatchMetadataGroupsTest)
#include "batch_metadata_groups_test.moc"
