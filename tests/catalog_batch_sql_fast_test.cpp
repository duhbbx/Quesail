// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/object_management.hpp"

#include <QBuffer>
#include <QStringList>
#include <QTest>
#include <QVariant>
#include <functional>

using namespace quesail;

namespace {

QueryResult makeResult(const QStringList& columns, const QVector<QVector<QVariant>>& rows) {
    QueryResult res;
    res.columns = columns;
    res.rows = rows;
    return res;
}

TaskContext makeTask() {
    TaskContext ctx;
    ctx.cancel = cancellation();
    return ctx;
}

CatalogNode makeNode(DatabaseKind kind, const QString& schema, const QString& object,
                     const QString& objKind = QStringLiteral("table"), const QString& db = {}) {
    CatalogNode node;
    node.kind = objKind;
    node.database = db;
    node.schema = schema;
    node.object = object;
    node.name = object;
    Q_UNUSED(kind);
    return node;
}

ConnectionProfile makeProfile(DatabaseKind kind) {
    ConnectionProfile p;
    p.driver = kind;
    p.name = QStringLiteral("batch-test");
    return p;
}

struct MockBatchDb final : Database {
    QString version;
    QStringList queries;
    QStringList metadataTables;
    std::function<QueryResult(const QString&)> handler;

    QString serverVersion() override { return version; }
    QStringList tables() override { return {}; }
    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        queries.append(sql);
        if (handler)
            return handler(sql);
        return {};
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>&,
                             QueryLimits limits, const Cancellation& cancel) override {
        return execute(sql, limits, cancel);
    }
    QueryResult jdbcMetadata(JdbcMetadata kind, const QString&, const QString& table,
                             QueryLimits, const Cancellation&) override {
        if (kind == JdbcMetadata::Columns && !table.isEmpty())
            metadataTables.append(table);
        return {};
    }
};

QString runBatch(Database& db,
                 const ConnectionProfile& profile,
                 const QVector<CatalogNode>& nodes,
                 std::optional<StatementTemplate> statement = std::nullopt) {
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    const TaskContext task = makeTask();
    writeCatalogBatchSql(db, profile, nodes, statement, buffer, task, 4 * 1024 * 1024);
    return QString::fromUtf8(buffer.data());
}

} // namespace

class CatalogBatchSqlFastTest final : public QObject {
    Q_OBJECT
private slots:
    void damengBatchTableDdlUsesThreeQueries() {
        MockBatchDb db;
        QVector<CatalogNode> nodes;
        for (int i = 0; i < 20; ++i)
            nodes.append(makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"),
                                  QStringLiteral("T_%1").arg(i)));

        db.handler = [&](const QString& sql) {
            if (sql.contains(QStringLiteral("SYS.DBMS_METADATA.GET_DDL('TABLE'"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < 20; ++i) {
                    const QString name = QStringLiteral("T_%1").arg(i);
                    rows.append({name, QStringLiteral("CREATE TABLE \"SYSDBA\".\"%1\" (\"ID\" INT);").arg(name)});
                }
                return makeResult(QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("DDL")}, rows);
            }
            if (sql.contains(QStringLiteral("SYS.ALL_TAB_COMMENTS"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < 20; ++i) {
                    const QString name = QStringLiteral("T_%1").arg(i);
                    rows.append({name, QStringLiteral("表注释_%1").arg(i)});
                }
                return makeResult(QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("COMMENTS")}, rows);
            }
            if (sql.contains(QStringLiteral("SYS.VSYSCOLUMNCOMMENTS"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < 20; ++i) {
                    const QString name = QStringLiteral("T_%1").arg(i);
                    rows.append({name, QStringLiteral("ID"), QStringLiteral("主键_%1").arg(i)});
                }
                return makeResult(QStringList{QStringLiteral("TVNAME"), QStringLiteral("COLNAME"), QStringLiteral("COMMENT$")}, rows);
            }
            return makeResult(QStringList{}, {});
        };

        const QString out = runBatch(db, makeProfile(DatabaseKind::Dameng), nodes);
        QCOMPARE(int(db.queries.size()), 3);
        QVERIFY(out.contains(QStringLiteral("COMMENT ON TABLE \"SYSDBA\".\"T_0\" IS '表注释_0';")));
        QVERIFY(out.contains(QStringLiteral("COMMENT ON COLUMN \"SYSDBA\".\"T_19\".\"ID\" IS '主键_19';")));
        QVERIFY(!out.contains(QStringLiteral(";;")));
    }

    void damengVSysColumnCommentsFallsBackToAllColComments() {
        MockBatchDb db;
        const QVector<CatalogNode> nodes{
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("USERS")),
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("ORDERS")),
        };

        db.handler = [&](const QString& sql) {
            if (sql.contains(QStringLiteral("SYS.DBMS_METADATA.GET_DDL('TABLE'"))) {
                return makeResult(QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("DDL")}, {
                    {QStringLiteral("USERS"), QStringLiteral("CREATE TABLE \"SYSDBA\".\"USERS\" (\"ID\" INT)")},
                    {QStringLiteral("ORDERS"), QStringLiteral("CREATE TABLE \"SYSDBA\".\"ORDERS\" (\"ID\" INT)")},
                });
            }
            if (sql.contains(QStringLiteral("SYS.ALL_TAB_COMMENTS"))) {
                return makeResult(QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("COMMENTS")}, {
                    {QStringLiteral("USERS"), QStringLiteral("用户")},
                });
            }
            if (sql.contains(QStringLiteral("SYS.VSYSCOLUMNCOMMENTS"))) {
                QueryResult err;
                err.error = QStringLiteral("VSYSCOLUMNCOMMENTS denied");
                return err;
            }
            if (sql.contains(QStringLiteral("SYS.ALL_COL_COMMENTS"))) {
                return makeResult(QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("COLUMN_NAME"), QStringLiteral("COMMENTS")}, {
                    {QStringLiteral("ORDERS"), QStringLiteral("ID"), QStringLiteral("订单ID")},
                });
            }
            return makeResult(QStringList{}, {});
        };

        const QString out = runBatch(db, makeProfile(DatabaseKind::Dameng), nodes);
        QCOMPARE(int(db.queries.size()), 4);
        QVERIFY(out.contains(QStringLiteral("COMMENT ON TABLE \"SYSDBA\".\"USERS\" IS '用户';")));
        QVERIFY(out.contains(QStringLiteral("COMMENT ON COLUMN \"SYSDBA\".\"ORDERS\".\"ID\" IS '订单ID';")));
        QVERIFY(!out.contains(QStringLiteral(";;")));
    }

    void damengBatchTemplatesSelectAndInsertIdentityExclusion() {
        const QVector<CatalogNode> nodes{
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("USERS")),
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("ORDERS")),
        };

        auto handler = [](const QString& sql) {
            if (sql.contains(QStringLiteral("SYS.ALL_TAB_COLUMNS"))) {
                return makeResult(
                    QStringList{QStringLiteral("T"), QStringLiteral("C"), QStringLiteral("DT"), QStringLiteral("N"),
                                QStringLiteral("DEF"), QStringLiteral("P"), QStringLiteral("S"), QStringLiteral("CL"),
                                QStringLiteral("CU"), QStringLiteral("PK")},
                    {
                        {QStringLiteral("USERS"), QStringLiteral("ID"), QStringLiteral("NUMBER"), QStringLiteral("N"), QVariant(), 10, 0, 0, QStringLiteral("B"), 1},
                        {QStringLiteral("USERS"), QStringLiteral("NAME"), QStringLiteral("VARCHAR2"), QStringLiteral("Y"), QVariant(), QVariant(), QVariant(), 64, QStringLiteral("C"), 0},
                        {QStringLiteral("ORDERS"), QStringLiteral("ID"), QStringLiteral("INT"), QStringLiteral("N"), QVariant(), QVariant(), QVariant(), 0, QStringLiteral("B"), 1},
                        {QStringLiteral("ORDERS"), QStringLiteral("AMOUNT"), QStringLiteral("NUMBER"), QStringLiteral("Y"), QVariant(), 12, 2, 0, QStringLiteral("B"), 0},
                    });
            }
            if (sql.contains(QStringLiteral("BITAND(c.INFO2, 1) = 1"))) {
                return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("C")}, {
                    {QStringLiteral("USERS"), QStringLiteral("ID")},
                });
            }
            return makeResult(QStringList{}, {});
        };

        MockBatchDb selectDb;
        selectDb.handler = handler;
        const QString selectSql = runBatch(selectDb, makeProfile(DatabaseKind::Dameng), nodes, StatementTemplate::Select);
        QCOMPARE(int(selectDb.queries.size()), 1);
        QVERIFY(selectSql.contains(QStringLiteral("SELECT")));
        QVERIFY(selectSql.contains(QStringLiteral("\"ID\"")));
        QVERIFY(selectSql.contains(QStringLiteral("\"NAME\"")));

        MockBatchDb insertDb;
        insertDb.handler = handler;
        const QString insertSql = runBatch(insertDb, makeProfile(DatabaseKind::Dameng), nodes, StatementTemplate::Insert);
        QCOMPARE(int(insertDb.queries.size()), 2);
        const QStringList blocks = insertSql.split(QStringLiteral("\n\n"), Qt::SkipEmptyParts);
        QCOMPARE(int(blocks.size()), 2);
        QVERIFY(!blocks.at(0).contains(QStringLiteral("\"ID\"")));
        QVERIFY(blocks.at(0).contains(QStringLiteral("\"NAME\"")));
        QVERIFY(blocks.at(1).contains(QStringLiteral("\"ID\"")));
        QVERIFY(blocks.at(1).contains(QStringLiteral("\"AMOUNT\"")));

        MockBatchDb updateDb;
        updateDb.handler = handler;
        const QString updateSql = runBatch(updateDb, makeProfile(DatabaseKind::Dameng), nodes, StatementTemplate::Update);
        QCOMPARE(int(updateDb.queries.size()), 2);
        QVERIFY(updateSql.contains(QStringLiteral("UPDATE \"SYSDBA\".\"USERS\"")));
        QVERIFY(updateSql.contains(QStringLiteral("\"NAME\" = NULL")));

        MockBatchDb deleteDb;
        deleteDb.handler = handler;
        const QString deleteSql = runBatch(deleteDb, makeProfile(DatabaseKind::Dameng), nodes, StatementTemplate::Delete);
        QCOMPARE(int(deleteDb.queries.size()), 2);
        QVERIFY(deleteSql.contains(QStringLiteral("DELETE FROM \"SYSDBA\".\"ORDERS\"")));
    }

    void damengBatchViewAndSequenceDdlUseOneQuery() {
        MockBatchDb viewDb;
        viewDb.handler = [](const QString& sql) {
            if (sql.contains(QStringLiteral("SYS.ALL_VIEWS"))) {
                return makeResult(QStringList{QStringLiteral("N"), QStringLiteral("D")}, {
                    {QStringLiteral("V1"), QStringLiteral("CREATE VIEW \"SYSDBA\".\"V1\" AS SELECT 1 AS A")},
                    {QStringLiteral("V2"), QStringLiteral("CREATE VIEW \"SYSDBA\".\"V2\" AS SELECT 2 AS B")},
                });
            }
            return makeResult(QStringList{}, {});
        };
        const QVector<CatalogNode> viewNodes{
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("V1"), QStringLiteral("view")),
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("V2"), QStringLiteral("view")),
        };
        const QString viewOut = runBatch(viewDb, makeProfile(DatabaseKind::Dameng), viewNodes);
        QCOMPARE(int(viewDb.queries.size()), 1);
        QVERIFY(viewOut.contains(QStringLiteral("CREATE VIEW \"SYSDBA\".\"V1\"")));
        QVERIFY(viewOut.contains(QStringLiteral("CREATE VIEW \"SYSDBA\".\"V2\"")));

        MockBatchDb seqDb;
        seqDb.handler = [](const QString& sql) {
            if (sql.contains(QStringLiteral("SYS.ALL_SEQUENCES"))) {
                return makeResult(QStringList{QStringLiteral("N"), QStringLiteral("D")}, {
                    {QStringLiteral("S1"), QStringLiteral("CREATE SEQUENCE \"SYSDBA\".\"S1\" START WITH 1")},
                    {QStringLiteral("S2"), QStringLiteral("CREATE SEQUENCE \"SYSDBA\".\"S2\" START WITH 10")},
                });
            }
            return makeResult(QStringList{}, {});
        };
        const QVector<CatalogNode> seqNodes{
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("S1"), QStringLiteral("sequence")),
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("S2"), QStringLiteral("sequence")),
        };
        const QString seqOut = runBatch(seqDb, makeProfile(DatabaseKind::Dameng), seqNodes);
        QCOMPARE(int(seqDb.queries.size()), 1);
        QVERIFY(seqOut.contains(QStringLiteral("CREATE SEQUENCE \"SYSDBA\".\"S1\"")));
        QVERIFY(seqOut.contains(QStringLiteral("CREATE SEQUENCE \"SYSDBA\".\"S2\"")));
    }

    void oracleAndOceanBaseOracleBatchDdlAndTemplates() {
        for (DatabaseKind kind : {DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle}) {
            MockBatchDb ddlDb;
            ddlDb.handler = [](const QString& sql) {
                if (sql.contains(QStringLiteral("GET_DDL('TABLE'"))) {
                    return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("D")}, {
                        {QStringLiteral("EMP"), QStringLiteral("CREATE TABLE \"APP\".\"EMP\" (\"ID\" NUMBER);")},
                        {QStringLiteral("DEPT"), QStringLiteral("CREATE TABLE \"APP\".\"DEPT\" (\"ID\" NUMBER)")},
                    });
                }
                if (sql.contains(QStringLiteral("GET_DDL('INDEX'"))) {
                    return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("D")}, {
                        {QStringLiteral("EMP"), QStringLiteral("CREATE INDEX \"APP\".\"IDX_EMP\" ON \"APP\".\"EMP\" (\"ID\")")},
                    });
                }
                if (sql.contains(QStringLiteral("all_tab_comments"))) {
                    return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("C")}, {
                        {QStringLiteral("EMP"), QStringLiteral("员工表")},
                    });
                }
                if (sql.contains(QStringLiteral("all_col_comments"))) {
                    return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("C"), QStringLiteral("M")}, {
                        {QStringLiteral("EMP"), QStringLiteral("ID"), QStringLiteral("工号")},
                    });
                }
                return makeResult(QStringList{}, {});
            };
            const QVector<CatalogNode> nodes{
                makeNode(kind, QStringLiteral("APP"), QStringLiteral("EMP")),
                makeNode(kind, QStringLiteral("APP"), QStringLiteral("DEPT")),
            };
            const QString ddl = runBatch(ddlDb, makeProfile(kind), nodes);
            QCOMPARE(int(ddlDb.queries.size()), 4);
            QVERIFY(ddl.contains(QStringLiteral("CREATE INDEX \"APP\".\"IDX_EMP\"")));
            QVERIFY(ddl.contains(QStringLiteral("COMMENT ON TABLE \"APP\".\"EMP\" IS '员工表';")));
            QVERIFY(ddl.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"EMP\".\"ID\" IS '工号';")));
            QVERIFY(!ddl.contains(QStringLiteral(";;")));

            MockBatchDb tplDb;
            tplDb.handler = [](const QString& sql) {
                if (sql.contains(QStringLiteral("all_tab_cols"))) {
                    return makeResult(
                        QStringList{QStringLiteral("T"), QStringLiteral("C"), QStringLiteral("DT"), QStringLiteral("N"),
                                    QStringLiteral("DEF"), QStringLiteral("P"), QStringLiteral("S"), QStringLiteral("CL"),
                                    QStringLiteral("CU"), QStringLiteral("PK"), QStringLiteral("VC")},
                        {
                            {QStringLiteral("EMP"), QStringLiteral("ID"), QStringLiteral("NUMBER"), QStringLiteral("N"), QVariant(), 10, 0, 0, QStringLiteral("B"), 1, QStringLiteral("NO")},
                            {QStringLiteral("EMP"), QStringLiteral("NAME"), QStringLiteral("VARCHAR2"), QStringLiteral("Y"), QVariant(), QVariant(), QVariant(), 50, QStringLiteral("C"), 0, QStringLiteral("NO")},
                            {QStringLiteral("DEPT"), QStringLiteral("ID"), QStringLiteral("NUMBER"), QStringLiteral("N"), QVariant(), 10, 0, 0, QStringLiteral("B"), 1, QStringLiteral("NO")},
                        });
                }
                return makeResult(QStringList{}, {});
            };
            const QString tpl = runBatch(tplDb, makeProfile(kind), nodes, StatementTemplate::Select);
            QCOMPARE(int(tplDb.queries.size()), 1);
            QVERIFY(tpl.contains(QStringLiteral("FROM \"APP\".\"EMP\";")));
            QVERIFY(tpl.contains(QStringLiteral("FROM \"APP\".\"DEPT\";")));
        }
    }

    void mysqlBatchDdlAndTemplates() {
        const QVector<CatalogNode> nodes{
            makeNode(DatabaseKind::MySQL, {}, QStringLiteral("users"), QStringLiteral("table"), QStringLiteral("app")),
            makeNode(DatabaseKind::MySQL, {}, QStringLiteral("orders"), QStringLiteral("table"), QStringLiteral("app")),
        };

        MockBatchDb ddlDb;
        ddlDb.handler = [](const QString& sql) -> QueryResult {
            if (!sql.startsWith(QStringLiteral("SHOW CREATE TABLE ")) ||
                sql.contains(QStringLiteral("statistics"), Qt::CaseInsensitive) ||
                sql.contains(QStringLiteral("triggers"), Qt::CaseInsensitive) ||
                sql.contains(QStringLiteral("table_constraints"), Qt::CaseInsensitive)) {
                QueryResult err;
                err.error = QStringLiteral("unexpected_mysql_query: ") + sql;
                return err;
            }
            const QString tbl = sql.contains(QStringLiteral("users")) ? QStringLiteral("users") : QStringLiteral("orders");
            return makeResult(QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")}, {
                {tbl, QStringLiteral("CREATE TABLE `%1` (`id` int PRIMARY KEY)").arg(tbl)},
            });
        };
        const QString ddl = runBatch(ddlDb, makeProfile(DatabaseKind::MySQL), nodes);
        QCOMPARE(int(ddlDb.queries.size()), 2);
        QVERIFY(ddl.contains(QStringLiteral("CREATE TABLE `users`")));
        QVERIFY(ddl.contains(QStringLiteral("CREATE TABLE `orders`")));

        MockBatchDb tplDb;
        tplDb.handler = [](const QString& sql) {
            if (sql.contains(QStringLiteral("information_schema.columns"))) {
                return makeResult(
                    QStringList{QStringLiteral("T"), QStringLiteral("C"), QStringLiteral("CT"), QStringLiteral("N"),
                                QStringLiteral("D"), QStringLiteral("K"), QStringLiteral("E"), QStringLiteral("CO"),
                                QStringLiteral("CM"), QStringLiteral("GE")},
                    {
                        {QStringLiteral("users"), QStringLiteral("id"), QStringLiteral("int"), QStringLiteral("NO"), QVariant(), QStringLiteral("PRI"), QStringLiteral("auto_increment"), QVariant(), QString{}, QString{}},
                        {QStringLiteral("users"), QStringLiteral("email"), QStringLiteral("varchar(100)"), QStringLiteral("YES"), QVariant(), QString{}, QString{}, QVariant(), QString{}, QString{}},
                        {QStringLiteral("users"), QStringLiteral("upper_email"), QStringLiteral("varchar(100)"), QStringLiteral("YES"), QVariant(), QString{}, QStringLiteral("VIRTUAL GENERATED"), QVariant(), QString{}, QStringLiteral("upper(email)")},
                        {QStringLiteral("orders"), QStringLiteral("id"), QStringLiteral("int"), QStringLiteral("NO"), QVariant(), QStringLiteral("PRI"), QString{}, QVariant(), QString{}, QString{}},
                        {QStringLiteral("orders"), QStringLiteral("total"), QStringLiteral("decimal(10,2)"), QStringLiteral("YES"), QVariant(), QString{}, QString{}, QVariant(), QString{}, QString{}},
                    });
            }
            return makeResult(QStringList{}, {});
        };
        const QString insertSql = runBatch(tplDb, makeProfile(DatabaseKind::MySQL), nodes, StatementTemplate::Insert);
        QCOMPARE(int(tplDb.queries.size()), 1);
        const QStringList parts = insertSql.split(QStringLiteral("\n\n"), Qt::SkipEmptyParts);
        QCOMPARE(int(parts.size()), 2);
        QVERIFY(!parts.at(0).contains(QStringLiteral("`id`")));
        QVERIFY(!parts.at(0).contains(QStringLiteral("`upper_email`")));
        QVERIFY(parts.at(0).contains(QStringLiteral("`email`")));
        QVERIFY(parts.at(1).contains(QStringLiteral("`total`")));
    }

    void postgresBatchDdlSkipsPartitionedAndTemplatesUseOneQuery() {
        const QVector<CatalogNode> nodes{
            makeNode(DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("users")),
            makeNode(DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("events")),
        };

        MockBatchDb ddlDb;
        ddlDb.version = QStringLiteral("PostgreSQL 16.2");
        ddlDb.handler = [](const QString& sql) {
            if (sql.contains(QStringLiteral("relname='events'")) || sql.contains(QStringLiteral("relname=E'events'"))) {
                QueryResult err;
                err.error = QStringLiteral("fallback_hit_for_events");
                return err;
            }
            if (sql.contains(QStringLiteral("FROM pg_catalog.pg_class c"))) {
                return makeResult(QStringList{QStringLiteral("relname"), QStringLiteral("desc"), QStringLiteral("ts"), QStringLiteral("relkind")}, {
                    {QStringLiteral("users"), QStringLiteral("用户表"), QString{}, QStringLiteral("r")},
                    {QStringLiteral("events"), QStringLiteral("分区表"), QString{}, QStringLiteral("p")},
                });
            }
            if (sql.contains(QStringLiteral("FROM pg_catalog.pg_attribute a"))) {
                return makeResult(
                    QStringList{QStringLiteral("t"), QStringLiteral("a"), QStringLiteral("ty"), QStringLiteral("nn"),
                                QStringLiteral("def"), QStringLiteral("pk"), QStringLiteral("id"), QStringLiteral("gen"),
                                QStringLiteral("desc")},
                    {
                        {QStringLiteral("users"), QStringLiteral("id"), QStringLiteral("bigint"), 1, QString{}, 1, QStringLiteral("d"), QString{}, QStringLiteral("主键")},
                        {QStringLiteral("users"), QStringLiteral("email"), QStringLiteral("text"), 0, QString{}, 0, QString{}, QString{}, QString{}},
                    });
            }
            if (sql.contains(QStringLiteral("FROM pg_catalog.pg_index i"))) {
                return makeResult(QStringList{QStringLiteral("t"), QStringLiteral("n"), QStringLiteral("def"), QStringLiteral("desc")}, {
                    {QStringLiteral("users"), QStringLiteral("idx_users_email"), QStringLiteral("CREATE INDEX idx_users_email ON public.users USING btree (email)"), QStringLiteral("邮箱索引")},
                });
            }
            if (sql.contains(QStringLiteral("FROM pg_catalog.pg_constraint c "))) {
                return makeResult(QStringList{QStringLiteral("t"), QStringLiteral("n"), QStringLiteral("ty"), QStringLiteral("def")}, {
                    {QStringLiteral("users"), QStringLiteral("users_pkey"), QStringLiteral("p"), QStringLiteral("PRIMARY KEY (id)")},
                    {QStringLiteral("users"), QStringLiteral("users_email_uk"), QStringLiteral("u"), QStringLiteral("UNIQUE (email)")},
                });
            }
            return makeResult(QStringList{}, {});
        };

        // Partitioned table 'events' must fall back instead of being answered by fast path.
        bool eventsFellBack = false;
        try {
            runBatch(ddlDb, makeProfile(DatabaseKind::PostgreSQL), nodes);
        } catch (const std::runtime_error& e) {
            eventsFellBack = QString::fromUtf8(e.what()).contains(QStringLiteral("fallback_hit_for_events"));
        }
        QVERIFY(eventsFellBack);

        // Regular table alone executes exactly 4 batched queries.
        MockBatchDb regularDb;
        regularDb.version = QStringLiteral("PostgreSQL 16.2");
        regularDb.handler = ddlDb.handler;
        const QString out = runBatch(regularDb, makeProfile(DatabaseKind::PostgreSQL), {nodes.at(0)});
        QCOMPARE(int(regularDb.queries.size()), 4);
        QVERIFY(out.contains(QStringLiteral("CREATE TABLE \"public\".\"users\"")));
        QVERIFY(out.contains(QStringLiteral("COMMENT ON TABLE \"public\".\"users\" IS E'用户表';")));
        QVERIFY(out.contains(QStringLiteral("COMMENT ON COLUMN \"public\".\"users\".\"id\" IS E'主键';")));
        QVERIFY(out.contains(QStringLiteral("ALTER TABLE \"public\".\"users\" ADD CONSTRAINT \"users_email_uk\" UNIQUE (email);")));
        QVERIFY(out.contains(QStringLiteral("CREATE INDEX idx_users_email ON public.users USING btree (email);")));
        QVERIFY(out.contains(QStringLiteral("COMMENT ON INDEX \"public\".\"idx_users_email\" IS E'邮箱索引';")));

        MockBatchDb tplDb;
        tplDb.version = QStringLiteral("PostgreSQL 16.2");
        tplDb.handler = [](const QString& sql) {
            if (sql.contains(QStringLiteral("FROM pg_catalog.pg_attribute a"))) {
                return makeResult(
                    QStringList{QStringLiteral("t"), QStringLiteral("a"), QStringLiteral("ty"), QStringLiteral("nn"),
                                QStringLiteral("def"), QStringLiteral("pk"), QStringLiteral("id"), QStringLiteral("gen")},
                    {
                        {QStringLiteral("users"), QStringLiteral("id"), QStringLiteral("bigint"), 1, QString{}, 1, QStringLiteral("d"), QString{}},
                        {QStringLiteral("users"), QStringLiteral("email"), QStringLiteral("text"), 0, QString{}, 0, QString{}, QString{}},
                        {QStringLiteral("events"), QStringLiteral("id"), QStringLiteral("bigint"), 1, QString{}, 1, QString{}, QString{}},
                    });
            }
            return makeResult(QStringList{}, {});
        };
        const QString tplOut = runBatch(tplDb, makeProfile(DatabaseKind::PostgreSQL), nodes, StatementTemplate::Select);
        QCOMPARE(int(tplDb.queries.size()), 1);
        QVERIFY(tplOut.contains(QStringLiteral("FROM \"public\".\"users\";")));
        QVERIFY(tplOut.contains(QStringLiteral("FROM \"public\".\"events\";")));
    }

    void damengPartialMissingTableFallsBackOnlyForMissingTable() {
        MockBatchDb db;
        const QVector<CatalogNode> nodes{
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("T1")),
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("T2")),
            makeNode(DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("T3")),
        };

        int fallbackCalls = 0;
        db.handler = [&](const QString& sql) {
            if (sql.contains(QStringLiteral("IN (")) && sql.contains(QStringLiteral("GET_DDL('TABLE'"))) {
                return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("D")}, {
                    {QStringLiteral("T1"), QStringLiteral("CREATE TABLE \"SYSDBA\".\"T1\" (\"ID\" INT)")},
                    {QStringLiteral("T3"), QStringLiteral("CREATE TABLE \"SYSDBA\".\"T3\" (\"ID\" INT)")},
                });
            }
            if (sql.contains(QStringLiteral("SYS.ALL_TAB_COMMENTS")) ||
                sql.contains(QStringLiteral("SYS.VSYSCOLUMNCOMMENTS"))) {
                return makeResult(QStringList{}, {});
            }
            if (sql.contains(QStringLiteral("T2"))) {
                ++fallbackCalls;
                QueryResult err;
                err.error = QStringLiteral("single_fallback_T2");
                return err;
            }
            return makeResult(QStringList{}, {});
        };

        bool hitFallback = false;
        try {
            runBatch(db, makeProfile(DatabaseKind::Dameng), nodes);
        } catch (const std::runtime_error&) {
            hitFallback = true;
        }
        QVERIFY(hitFallback);
        // Only T2 (missing from batch GET_DDL) should hit per-object fallback.
        QVERIFY(db.metadataTables.contains(QStringLiteral("T2")));
        QVERIFY(!db.metadataTables.contains(QStringLiteral("T1")));
        QVERIFY(!db.metadataTables.contains(QStringLiteral("T3")));
        for (const QString& q : db.queries) {
            if (!q.contains(QStringLiteral("IN (")))
                QVERIFY(!q.contains(QStringLiteral("'T1'")));
        }
    }
};

QTEST_MAIN(CatalogBatchSqlFastTest)
#include "catalog_batch_sql_fast_test.moc"
