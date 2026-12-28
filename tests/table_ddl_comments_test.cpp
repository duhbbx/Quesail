// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/object_management.hpp"
#include "quesail/oscar.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_ddl_comments.hpp"
#include "quesail/table_design.hpp"

#include <QTest>
#include <QVariant>
#include <stdexcept>

using namespace quesail;

namespace {

QueryResult makeResult(const QStringList& columns, const QVector<QVector<QVariant>>& rows) {
    QueryResult res;
    res.columns = columns;
    res.rows = rows;
    return res;
}

TableDefinition makeSampleTable(DatabaseKind kind) {
    TableDefinition td;
    td.exists = true;
    td.detailsLoaded = true;
    td.node.kind = QStringLiteral("table");
    td.node.database = isMySqlFamily(kind) || kind == DatabaseKind::SQLite ? QStringLiteral("app") : QStringLiteral("app");
    td.node.schema = (isMySqlFamily(kind) || kind == DatabaseKind::SQLite || kind == DatabaseKind::Firebird)
                         ? QString{}
                         : QStringLiteral("APP");
    td.node.object = QStringLiteral("users");
    td.node.name = QStringLiteral("users");
    td.comment = QStringLiteral("用户'表");

    TableColumn id;
    id.name = id.originalName = QStringLiteral("id");
    id.type = QStringLiteral("INTEGER");
    id.nullable = false;
    id.primaryKey = 1;
    id.comment = QStringLiteral("主键编号");

    TableColumn name;
    name.name = name.originalName = QStringLiteral("name");
    name.type = QStringLiteral("VARCHAR(64)");
    name.nullable = true;
    name.comment = QStringLiteral("用户'名称\\说明");

    td.columns = {id, name};
    return td;
}

struct MockOscarDb final : Database {
    bool failVSysDescription = false;
    bool failAllComments = false;
    QString schemaName = QStringLiteral("APP");
    QString tableName = QStringLiteral("USERS");

    QString serverVersion() override { return QStringLiteral("7.0.8"); }
    QStringList tables() override { return {}; }

    QueryResult jdbcMetadata(JdbcMetadata kind, const QString&, const QString&,
                             QueryLimits, const Cancellation&) override {
        if (kind == JdbcMetadata::Columns) {
            return makeResult(
                QStringList{QStringLiteral("TABLE_SCHEM"), QStringLiteral("TABLE_NAME"),
                            QStringLiteral("COLUMN_NAME"), QStringLiteral("TYPE_NAME"),
                            QStringLiteral("DATA_TYPE"), QStringLiteral("COLUMN_SIZE"),
                            QStringLiteral("DECIMAL_DIGITS"), QStringLiteral("NULLABLE"),
                            QStringLiteral("COLUMN_DEF"), QStringLiteral("REMARKS"),
                            QStringLiteral("IS_AUTOINCREMENT"), QStringLiteral("IS_GENERATEDCOLUMN")},
                {
                    {schemaName, tableName, QStringLiteral("ID"), QStringLiteral("INTEGER"), 4, 10, 0, 0, QVariant(), QString{}, QStringLiteral("NO"), QStringLiteral("NO")},
                    {schemaName, tableName, QStringLiteral("NAME"), QStringLiteral("VARCHAR"), 12, 64, 0, 1, QVariant(), QString{}, QStringLiteral("NO"), QStringLiteral("NO")},
                });
        }
        if (kind == JdbcMetadata::PrimaryKeys) {
            return makeResult(
                QStringList{QStringLiteral("TABLE_SCHEM"), QStringLiteral("TABLE_NAME"),
                            QStringLiteral("COLUMN_NAME"), QStringLiteral("KEY_SEQ"),
                            QStringLiteral("PK_NAME")},
                {{schemaName, tableName, QStringLiteral("ID"), 1, QStringLiteral("PK_USERS")}});
        }
        return {};
    }

    QueryResult executeBound(const QString& sql, const QVector<QVariant>&,
                             QueryLimits, const Cancellation&) override {
        if (sql.contains(QStringLiteral("FROM INFO_SCHEM.V_SYS_CLASS C")) &&
            sql.contains(QStringLiteral("RELKIND='r'"))) {
            return makeResult({QStringLiteral("DB"), QStringLiteral("OID"), QStringLiteral("RELSID")},
                              {{QStringLiteral("OSRDB"), 12345, 1}});
        }
        if (sql.contains(QStringLiteral("FROM INFO_SCHEM.V_SYS_MVIEWS"))) {
            return {};
        }
        if (sql.contains(QStringLiteral("INFO_SCHEM.V_SYS_DESCRIPTION"))) {
            if (failVSysDescription) {
                QueryResult err;
                err.error = QStringLiteral("V_SYS_DESCRIPTION unavailable");
                return err;
            }
            if (sql.contains(QStringLiteral("OBJSUBID=0"))) {
                return makeResult({QStringLiteral("DESCRIPTION")}, {{QStringLiteral("用户'主表")}});
            }
            return makeResult({QStringLiteral("ATTNAME"), QStringLiteral("DESCRIPTION")},
                              {{QStringLiteral("ID"), QStringLiteral("用户ID")},
                               {QStringLiteral("NAME"), QStringLiteral("用户'姓名")}});
        }
        if (sql.contains(QStringLiteral("ALL_TAB_COMMENTS"))) {
            if (failAllComments) {
                QueryResult err;
                err.error = QStringLiteral("ALL_TAB_COMMENTS denied");
                return err;
            }
            return makeResult({QStringLiteral("COMMENTS")}, {{QStringLiteral("字典表注释")}});
        }
        if (sql.contains(QStringLiteral("ALL_COL_COMMENTS"))) {
            if (failAllComments) {
                QueryResult err;
                err.error = QStringLiteral("ALL_COL_COMMENTS denied");
                return err;
            }
            return makeResult({QStringLiteral("COLUMN_NAME"), QStringLiteral("COMMENTS")},
                              {{QStringLiteral("ID"), QStringLiteral("字典ID注释")},
                               {QStringLiteral("NAME"), QStringLiteral("字典名称注释")}});
        }
        return {};
    }

    QueryResult execute(const QString&, QueryLimits, const Cancellation&) override {
        return {};
    }
};

struct MockOracleCommentsDb final : Database {
    QString serverVersion() override { return QStringLiteral("4.2.1"); }
    QStringList tables() override { return {}; }
    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        if (sql.contains(QStringLiteral("FROM all_tab_comments"))) {
            return makeResult({QStringLiteral("COMMENTS")}, {{QStringLiteral("账单'表")}});
        }
        if (sql.contains(QStringLiteral("FROM all_col_comments"))) {
            return makeResult({QStringLiteral("COLUMN_NAME"), QStringLiteral("COMMENTS")},
                              {{QStringLiteral("ID"), QStringLiteral("流水号")},
                               {QStringLiteral("AMOUNT"), QStringLiteral("金额'元")}});
        }
        return {};
    }
};

struct MockVerifiedCommentsDb final : Database {
    DatabaseKind kind = DatabaseKind::XuguDb;
    QString serverVersion() override { return QStringLiteral("1.0"); }
    QStringList tables() override { return {}; }

    QueryResult jdbcMetadata(JdbcMetadata meta, const QString&, const QString&,
                             QueryLimits, const Cancellation&) override {
        if (meta == JdbcMetadata::Columns) {
            return makeResult(
                QStringList{QStringLiteral("TABLE_SCHEM"), QStringLiteral("TABLE_NAME"),
                            QStringLiteral("COLUMN_NAME"), QStringLiteral("TYPE_NAME"),
                            QStringLiteral("DATA_TYPE"), QStringLiteral("COLUMN_SIZE"),
                            QStringLiteral("DECIMAL_DIGITS"), QStringLiteral("NULLABLE"),
                            QStringLiteral("COLUMN_DEF"), QStringLiteral("REMARKS"),
                            QStringLiteral("IS_AUTOINCREMENT"), QStringLiteral("IS_GENERATEDCOLUMN")},
                {{QStringLiteral("APP"), QStringLiteral("T1"), QStringLiteral("C1"),
                  QStringLiteral("INTEGER"), 4, 10, 0, 1, QVariant(), QString{},
                  QStringLiteral("NO"), QStringLiteral("NO")}});
        }
        return {};
    }

    QueryResult executeBound(const QString& sql, const QVector<QVariant>&,
                             QueryLimits, const Cancellation&) override {
        if (kind == DatabaseKind::XuguDb) {
            if (sql.contains(QStringLiteral("FROM ALL_TABLES t")) && sql.contains(QStringLiteral("TABLE_ID"))) {
                return makeResult({QStringLiteral("DB"), QStringLiteral("D"), QStringLiteral("S"),
                                   QStringLiteral("T"), QStringLiteral("CT")},
                                  {{QStringLiteral("SYSTEM"), 1, 2, 3, QStringLiteral("2026-01-01")}});
            }
            if (sql.contains(QStringLiteral("SELECT t.COMMENTS FROM ALL_TABLES t"))) {
                return makeResult({QStringLiteral("COMMENTS")}, {{QStringLiteral("虚谷表注释")}});
            }
            if (sql.contains(QStringLiteral("SELECT c.COL_NAME, c.COMMENTS FROM ALL_COLUMNS c"))) {
                return makeResult({QStringLiteral("COL_NAME"), QStringLiteral("COMMENTS")},
                                  {{QStringLiteral("C1"), QStringLiteral("虚谷列注释")}});
            }
        }
        if (kind == DatabaseKind::SunDb) {
            if (sql.contains(QStringLiteral("ALL_TAB_COMMENTS"))) {
                return makeResult({QStringLiteral("COMMENTS")}, {{QStringLiteral("SunDB表注释")}});
            }
            if (sql.contains(QStringLiteral("ALL_COL_COMMENTS"))) {
                return makeResult({QStringLiteral("COLUMN_NAME"), QStringLiteral("COMMENTS")},
                                  {{QStringLiteral("C1"), QStringLiteral("SunDB列注释")}});
            }
        }
        if (kind == DatabaseKind::Redshift) {
            if (sql.contains(QStringLiteral("obj_description"))) {
                return makeResult({QStringLiteral("DESC")}, {{QStringLiteral("Redshift表注释")}});
            }
            if (sql.contains(QStringLiteral("col_description"))) {
                return makeResult({QStringLiteral("ATTNAME"), QStringLiteral("DESC")},
                                  {{QStringLiteral("C1"), QStringLiteral("Redshift列注释")}});
            }
        }
        return {};
    }

    QueryResult execute(const QString&, QueryLimits, const Cancellation&) override {
        return {};
    }
};

struct MockDamengRawDdlDb final : Database {
    DatabaseKind kind = DatabaseKind::Dameng;
    QString serverVersion() override { return QStringLiteral("8.1"); }
    QStringList tables() override { return {}; }

    QueryResult jdbcMetadata(JdbcMetadata meta, const QString&, const QString&,
                             QueryLimits, const Cancellation&) override {
        if (meta == JdbcMetadata::Columns) {
            return makeResult(
                QStringList{QStringLiteral("TABLE_SCHEM"), QStringLiteral("TABLE_NAME"),
                            QStringLiteral("COLUMN_NAME"), QStringLiteral("TYPE_NAME"),
                            QStringLiteral("DATA_TYPE"), QStringLiteral("COLUMN_SIZE"),
                            QStringLiteral("DECIMAL_DIGITS"), QStringLiteral("NULLABLE"),
                            QStringLiteral("COLUMN_DEF"), QStringLiteral("REMARKS"),
                            QStringLiteral("IS_AUTOINCREMENT"), QStringLiteral("IS_GENERATEDCOLUMN")},
                {{QStringLiteral("APP"), QStringLiteral("ORDERS"), QStringLiteral("ID"),
                  QStringLiteral("INT"), 4, 10, 0, 0, QVariant(), QStringLiteral("订单主键"),
                  QStringLiteral("NO"), QStringLiteral("NO")}});
        }
        if (meta == JdbcMetadata::PrimaryKeys) {
            return makeResult(
                QStringList{QStringLiteral("TABLE_SCHEM"), QStringLiteral("TABLE_NAME"),
                            QStringLiteral("COLUMN_NAME"), QStringLiteral("KEY_SEQ"),
                            QStringLiteral("PK_NAME")},
                {{QStringLiteral("APP"), QStringLiteral("ORDERS"), QStringLiteral("ID"),
                  1, QStringLiteral("PK_ORDERS")}});
        }
        return {};
    }

    QueryResult executeBound(const QString&, const QVector<QVariant>&,
                             QueryLimits, const Cancellation&) override {
        return {};
    }

    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        if (sql.contains(QStringLiteral("DBMS_METADATA.GET_DDL('TABLE'"))) {
            return makeResult({QStringLiteral("DDL")},
                              {{QStringLiteral("CREATE TABLE \"APP\".\"ORDERS\" (\"ID\" INT PRIMARY KEY);")}});
        }
        if (sql.contains(QStringLiteral("ALL_TABLES"))) {
            if (kind == DatabaseKind::YashanDb)
                return makeResult({QStringLiteral("TS"), QStringLiteral("PART"), QStringLiteral("TYPE")},
                                  {{QStringLiteral("USERS"), QStringLiteral("NO"), QStringLiteral("HEAP")}});
            return makeResult({QStringLiteral("TS"), QStringLiteral("PART")},
                              {{QStringLiteral("MAIN"), QStringLiteral("NO")}});
        }
        if (sql.contains(QStringLiteral("ALL_TAB_COMMENTS")) || sql.contains(QStringLiteral("all_tab_comments"))) {
            return makeResult({QStringLiteral("COMMENTS")}, {{QStringLiteral("订单主表")}});
        }
        if (sql.contains(QStringLiteral("VSYSCOLUMNCOMMENTS"))) {
            return makeResult({QStringLiteral("COLNAME"), QStringLiteral("COMMENT$")},
                              {{QStringLiteral("ID"), QStringLiteral("订单主键")}});
        }
        if (sql.contains(QStringLiteral("all_col_comments"))) {
            return makeResult({QStringLiteral("COLUMN_NAME"), QStringLiteral("COMMENTS")},
                              {{QStringLiteral("ID"), QStringLiteral("订单主键")}});
        }
        return {};
    }
};

} // namespace

class TableDdlCommentsTest final : public QObject {
    Q_OBJECT

private slots:
    void oscarNativeCommentsAndDdlEndToEnd() {
        MockOscarDb db;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oscar;
        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.schema = QStringLiteral("APP");
        node.object = node.name = QStringLiteral("USERS");

        QVERIFY(supportsTableAction(DatabaseKind::Oscar, TableAction::ExportSql));
        QVERIFY(supportsStandaloneCommentOnDdl(DatabaseKind::Oscar));

        const TableDefinition def = readTableDefinition(db, profile, node, cancellation(), true);
        QCOMPARE(def.comment, QStringLiteral("用户'主表"));
        QCOMPARE(def.columns.size(), 2);
        QCOMPARE(def.columns.at(0).comment, QStringLiteral("用户ID"));
        QCOMPARE(def.columns.at(1).comment, QStringLiteral("用户'姓名"));

        const CatalogObjectDetails details = readCatalogObjectDetails(db, profile, node, cancellation());
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QVERIFY(details.sql.contains(QStringLiteral("CREATE TABLE \"APP\".\"USERS\"")));
        QVERIFY(details.sql.contains(QStringLiteral("COMMENT ON TABLE \"APP\".\"USERS\" IS '用户''主表';")));
        QVERIFY(details.sql.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"ID\" IS '用户ID';")));
        QVERIFY(details.sql.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"NAME\" IS '用户''姓名';")));
        QVERIFY(!details.sql.contains(QStringLiteral(";;")));

        const QString ddl = readCatalogDdl(db, profile, node, CatalogDdl::Create, cancellation());
        QVERIFY(ddl.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"ID\" IS '用户ID';")));
        QVERIFY(ddl.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"NAME\" IS '用户''姓名';")));
        QVERIFY(!ddl.contains(QStringLiteral(";;")));

        // Table designer edits on Oscar should emit COMMENT ON TABLE / COMMENT ON COLUMN
        TableDefinition after = def;
        after.comment = QStringLiteral("新表注释");
        after.columns[1].comment = QStringLiteral("新姓名注释");
        const QStringList alterSql = tableChangeSql(profile, def, after);
        QVERIFY(alterSql.contains(QStringLiteral("COMMENT ON TABLE \"APP\".\"USERS\" IS '新表注释'")));
        QVERIFY(alterSql.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"NAME\" IS '新姓名注释'")));

        // New table creation on Oscar should also emit COMMENT ON TABLE / COMMENT ON COLUMN
        TableDefinition created = def;
        created.exists = false;
        for (auto& col : created.columns)
            col.originalName.clear();
        const QStringList createSql = tableChangeSql(profile, {}, created);
        QVERIFY(createSql.contains(QStringLiteral("COMMENT ON TABLE \"APP\".\"USERS\" IS '用户''主表'")));
        QVERIFY(createSql.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"NAME\" IS '用户''姓名'")));
    }

    void oscarDictionaryFallbackComments() {
        MockOscarDb db;
        db.failVSysDescription = true;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oscar;
        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.schema = QStringLiteral("APP");
        node.object = node.name = QStringLiteral("USERS");

        const TableDefinition def = readTableDefinition(db, profile, node, cancellation(), true);
        QCOMPARE(def.comment, QStringLiteral("字典表注释"));
        QCOMPARE(def.columns.at(0).comment, QStringLiteral("字典ID注释"));
        QCOMPARE(def.columns.at(1).comment, QStringLiteral("字典名称注释"));

        const CatalogObjectDetails details = readCatalogObjectDetails(db, profile, node, cancellation());
        QVERIFY(details.sql.contains(QStringLiteral("COMMENT ON TABLE \"APP\".\"USERS\" IS '字典表注释';")));
        QVERIFY(details.sql.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"ID\" IS '字典ID注释';")));
        QVERIFY(details.sql.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"USERS\".\"NAME\" IS '字典名称注释';")));
    }

    void verifiedJdbcCommentEnrichmentMatrix() {
        for (const auto kind : {DatabaseKind::XuguDb, DatabaseKind::SunDb, DatabaseKind::Redshift}) {
            MockVerifiedCommentsDb db;
            db.kind = kind;
            ConnectionProfile profile;
            profile.driver = kind;
            CatalogNode node;
            node.kind = QStringLiteral("table");
            node.schema = QStringLiteral("APP");
            node.object = node.name = QStringLiteral("T1");

            const TableDefinition def = readTableDefinition(db, profile, node, cancellation(), true);
            QVERIFY2(!def.comment.isEmpty(), qPrintable(databaseKindName(kind)));
            QVERIFY2(!def.columns.at(0).comment.isEmpty(), qPrintable(databaseKindName(kind)));
            QVERIFY(supportsTableAction(kind, TableAction::ExportSql));
        }
    }

    void relationalMatrixComposeAndDeduplicate() {
        const QList<DatabaseKind> standaloneKinds = {
            DatabaseKind::Oscar, DatabaseKind::SunDb, DatabaseKind::XuguDb,
            DatabaseKind::Redshift, DatabaseKind::GBase8s,
            DatabaseKind::PostgreSQL, DatabaseKind::Kingbase, DatabaseKind::UxDb,
            DatabaseKind::OpenGauss, DatabaseKind::MogDb, DatabaseKind::GaussDb,
            DatabaseKind::Vastbase, DatabaseKind::GBase8c, DatabaseKind::HighGo,
            DatabaseKind::IvorySql, DatabaseKind::PolarDbPostgres, DatabaseKind::TimescaleDb,
            DatabaseKind::YugabyteDb, DatabaseKind::Cloudberry, DatabaseKind::OpenTenBase,
            DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle, DatabaseKind::Dameng, DatabaseKind::YashanDb,
            DatabaseKind::Db2, DatabaseKind::Firebird, DatabaseKind::DuckDb, DatabaseKind::SapHana,
            DatabaseKind::H2, DatabaseKind::H2Legacy, DatabaseKind::HsqlDb,
        };
        for (const auto kind : standaloneKinds) {
            ConnectionProfile p;
            p.driver = kind;
            const TableDefinition td = makeSampleTable(kind);
            QVERIFY2(supportsStandaloneCommentOnDdl(kind), qPrintable(databaseKindName(kind)));
            const QString ddl = composeTableStructureDdl(p, td);
            QVERIFY2(ddl.contains(QStringLiteral("CREATE TABLE")), qPrintable(databaseKindName(kind)));
            QVERIFY2(ddl.contains(QStringLiteral("COMMENT ON TABLE")), qPrintable(databaseKindName(kind) + ": " + ddl));
            QVERIFY2(ddl.contains(QStringLiteral("COMMENT ON COLUMN")), qPrintable(databaseKindName(kind) + ": " + ddl));
            QVERIFY2(!ddl.contains(QStringLiteral(";;")), qPrintable(databaseKindName(kind) + ": " + ddl));
            if (usesNativePostgres(kind)) {
                QVERIFY2(ddl.contains(QStringLiteral("E'用户''名称\\\\说明'")),
                         qPrintable(databaseKindName(kind) + ": " + ddl));
            }
            // Deduplication check: feeding the composed DDL back must not duplicate COMMENT ON statements.
            const QString dedup = appendMissingTableCommentDdl(ddl, p, td);
            QCOMPARE(dedup.count(QStringLiteral("COMMENT ON TABLE")), 1);
            QCOMPARE(dedup.count(QStringLiteral("COMMENT ON COLUMN")), 2);
        }

        // SQL Server uses extended properties
        {
            ConnectionProfile ms;
            ms.driver = DatabaseKind::SQLServer;
            const TableDefinition td = makeSampleTable(DatabaseKind::SQLServer);
            QVERIFY(!supportsStandaloneCommentOnDdl(DatabaseKind::SQLServer));
            const QString ddl = composeTableStructureDdl(ms, td);
            QVERIFY(ddl.contains(QStringLiteral("EXEC sys.sp_addextendedproperty @name=N'MS_Description'")));
            QVERIFY(ddl.contains(QStringLiteral("@level2type=N'COLUMN', @level2name=N'id'")));
            QVERIFY(ddl.contains(QStringLiteral("@level2type=N'COLUMN', @level2name=N'name'")));
            QVERIFY(!ddl.contains(QStringLiteral("COMMENT ON ")));
            const QString dedup = appendMissingTableCommentDdl(ddl, ms, td);
            QCOMPARE(dedup.count(QStringLiteral("sp_addextendedproperty")), 3);
        }

        // Engines using inline COMMENT or without COMMENT ON support must not emit COMMENT ON
        const QList<DatabaseKind> nonStandaloneKinds = {
            DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB, DatabaseKind::OceanBase,
            DatabaseKind::SQLite, DatabaseKind::Derby, DatabaseKind::Doltgres,
        };
        for (const auto kind : nonStandaloneKinds) {
            ConnectionProfile p;
            p.driver = kind;
            const TableDefinition td = makeSampleTable(kind);
            QVERIFY2(!supportsStandaloneCommentOnDdl(kind), qPrintable(databaseKindName(kind)));
            const QString ddl = composeTableStructureDdl(p, td);
            QVERIFY2(!ddl.contains(QStringLiteral("COMMENT ON TABLE")), qPrintable(databaseKindName(kind)));
            QVERIFY2(!ddl.contains(QStringLiteral("COMMENT ON COLUMN")), qPrintable(databaseKindName(kind)));
        }
    }

    void oceanBaseOracleAndDamengAndYashanAppendComments() {
        // OceanBase Oracle ExportSql comment helper
        {
            MockOracleCommentsDb db;
            ConnectionProfile profile;
            profile.driver = DatabaseKind::OceanBaseOracle;
            CatalogNode node;
            node.kind = QStringLiteral("table");
            node.schema = QStringLiteral("FIN");
            node.object = node.name = QStringLiteral("LEDGER");
            QStringList statements{QStringLiteral("CREATE TABLE \"FIN\".\"LEDGER\" (\"ID\" NUMBER)")};
            appendOracleTableCommentStatements(db, profile, node, statements, cancellation());
            QVERIFY(statements.contains(QStringLiteral("COMMENT ON TABLE \"FIN\".\"LEDGER\" IS '账单''表'")));
            QVERIFY(statements.contains(QStringLiteral("COMMENT ON COLUMN \"FIN\".\"LEDGER\".\"ID\" IS '流水号'")));
            QVERIFY(statements.contains(QStringLiteral("COMMENT ON COLUMN \"FIN\".\"LEDGER\".\"AMOUNT\" IS '金额''元'")));
        }

        // Dameng & YashanDb when native rawSql is returned (without COMMENT ON)
        for (const auto kind : {DatabaseKind::Dameng, DatabaseKind::YashanDb}) {
            MockDamengRawDdlDb db;
            db.kind = kind;
            ConnectionProfile profile;
            profile.driver = kind;
            CatalogNode node;
            node.kind = QStringLiteral("table");
            node.schema = QStringLiteral("APP");
            node.object = node.name = QStringLiteral("ORDERS");
            const CatalogObjectDetails details = readCatalogObjectDetails(db, profile, node, cancellation());
            QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
            QVERIFY2(details.sql.contains(QStringLiteral("COMMENT ON TABLE \"APP\".\"ORDERS\" IS '订单主表';")),
                     qPrintable(details.sql));
            QVERIFY2(details.sql.contains(QStringLiteral("COMMENT ON COLUMN \"APP\".\"ORDERS\".\"ID\" IS '订单主键';")),
                     qPrintable(details.sql));
            QVERIFY2(!details.sql.contains(QStringLiteral(";;")), qPrintable(details.sql));
        }
    }
};

QTEST_MAIN(TableDdlCommentsTest)
#include "table_ddl_comments_test.moc"
