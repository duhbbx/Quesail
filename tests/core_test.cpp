#include "sqlite_fixture.hpp"
#include "../src/drivers/sqlserver_results.hpp"
#include "quesail/bulk_tables.hpp"
#include "quesail/background_tasks.hpp"
#include <QtTest>
#include <algorithm>
#include <QTemporaryDir>
#include <QSettings>
#include <QFile>
#include <QBuffer>
#include <QScopeGuard>
#include <QProcess>
#include <QTimer>
#include <QUuid>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include "quesail/catalog.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/er_model.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/connection_archive.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/query_service.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/auto_updater.hpp"
#include "quesail/version.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/statement_cursor.hpp"
#include "quesail/table_design.hpp"
#include "quesail/data_edit.hpp"
#include "../src/core/data_edit_policy.hpp"
#include "quesail/result_export.hpp"
#include "quesail/source_design.hpp"
#include "quesail/source_preview.hpp"
#include "quesail/query_context.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/mysql_trigger_design.hpp"
#include "quesail/scheduled_jobs.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/statement_templates.hpp"
#include "quesail/script_document.hpp"
#include "quesail/sql_file_task.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/credentials.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/local_store.hpp"
#include "quesail/memory_diagnostics.hpp"
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
class TriggerMetadataFixture final : public quesail::Database {
public:
    QVector<quesail::QueryResult> responses;
    QStringList statements;
    quesail::QueryResult execute(const QString& sql,quesail::QueryLimits,const quesail::Cancellation&) override {
        statements<<sql;
        if(responses.isEmpty())throw std::runtime_error("Unexpected metadata request");
        return responses.takeFirst();
    }
    QStringList tables()override{return {};}
    QString serverVersion()override{return "Owned metadata fixture";}
};
class CoreTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    quesail::ConnectionProfile profile_;
private slots:
    void filePreflightRespectsTaskLimits() {
        using namespace quesail;
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QFile file(tmp.filePath("bulk.sql"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray row("INSERT INTO log_entries(id, msg) VALUES (1, 'semi;colon');\n");
        const QByteArray block = row.repeated(1000);
        for (int i = 0; i < 160; ++i)
            QCOMPARE(file.write(block), qint64(block.size()));
        file.write("/* late directive */ SOURCE tail.sql;\n");
        file.close();
        const auto summary = inspectSqlFilePreflight(file.fileName(), DatabaseKind::MySQL, 2);
        QVERIFY2(summary.error.isEmpty(), qPrintable(summary.error));
        QCOMPARE(summary.statementCount, 160001);
        QVERIFY(summary.hasWriteOrDdl);
        QVERIFY(summary.hasClientDirectives);
        QCOMPARE(summary.previewStatements.size(), 2);
        QCOMPARE(summary.previewStatements.last(), QString::fromLatin1(row.trimmed().chopped(1)));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QByteArray("SELECT 'DELETE;';\n").repeated(500));
        file.close();
        const auto readOnly = inspectSqlFilePreflight(file.fileName(), DatabaseKind::MySQL, 0);
        QVERIFY2(readOnly.error.isEmpty(), qPrintable(readOnly.error));
        QCOMPARE(readOnly.statementCount, 500);
        QVERIFY(!readOnly.hasWriteOrDdl && !readOnly.hasClientDirectives);
        QVERIFY(readOnly.previewStatements.isEmpty());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        file.write("SELECT 'unfinished");
        file.close();
        QVERIFY(!inspectSqlFilePreflight(file.fileName(), DatabaseKind::MySQL).error.isEmpty());
    }

    void filePreflightMatchesCopyValidation() {
        using namespace quesail;
        QTemporaryDir tmp;
        QFile file(tmp.filePath("transfer.sql"));
        for (const auto &sql : {QByteArray("COPY events (stdin) FROM 'input.csv'"),
                                QByteArray("COPY (SELECT * FROM stdout) TO 'output.csv'"),
                                QByteArray("COPY events TO 'stdout'"),
                                QByteArray("COPY events (id) FROM /* marker */ STDIN"),
                                QByteArray("COPY (SELECT 'x') TO stdout")}) {
            const bool stream = sql.endsWith("STDIN") || sql.endsWith("stdout");
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QCOMPARE(file.write(sql), qint64(sql.size()));
            file.close();
            const auto summary = inspectSqlFilePreflight(file.fileName(), DatabaseKind::PostgreSQL);
            QVERIFY2(summary.error.isEmpty(), qPrintable(summary.error));
            QCOMPARE(summary.hasClientDirectives, stream);
            const auto validate = [&] {
                validateSqlFileStatement(sql.toStdString(), quesail::sql::Dialect::PostgreSQL, false);
            };
            if (stream) {
                QVERIFY_EXCEPTION_THROWN(validate(), std::runtime_error);
            } else {
                validate();
            }
        }
    }

    void dependencyReferencesFollowRelationsNotCtes() {
        using namespace quesail;
        const auto references = extractCatalogDependencyReferences(
            "CREATE VIEW v AS WITH recent AS (SELECT * FROM app.orders o JOIN customers c "
            "ON c.id=o.customer_id) SELECT * FROM recent UNION ALL SELECT * FROM archive.orders",
            DatabaseKind::PostgreSQL, "public");
        QStringList names;
        for (const auto& reference : references)
            names << (reference.schema.isEmpty() ? reference.object
                                                  : reference.schema + "." + reference.object);
        QCOMPARE(names, QStringList({"app.orders", "public.customers", "archive.orders"}));
        const auto trigger = extractCatalogDependencyReferences(
            "CREATE TRIGGER audit_orders AFTER INSERT ON orders FOR EACH ROW "
            "BEGIN INSERT INTO audit_log(id) VALUES (NEW.id); END",
            DatabaseKind::SQLite, "main");
        names.clear();
        for (const auto& reference : trigger)
            names << (reference.schema.isEmpty() ? reference.object
                                                  : reference.schema + "." + reference.object);
        QCOMPARE(names, QStringList({"main.orders", "main.audit_log"}));
    }

    void dependencyReferencesHandleDialectQuotesAndBodies() {
        using namespace quesail;
        const auto namesFor = [](const QVector<CatalogDependencyReference>& references) {
            QStringList names;
            for (const auto& reference : references) {
                auto name = reference.object;
                if (!reference.schema.isEmpty()) name = reference.schema + "." + name;
                if (!reference.database.isEmpty()) name = reference.database + "." + name;
                names << name;
            }
            return names;
        };
        QCOMPARE(namesFor(extractCatalogDependencyReferences(
                     "CREATE ALGORITHM=UNDEFINED VIEW `app`.`v` AS SELECT * FROM `app`.`orders` "
                     "JOIN customers c ON c.id=orders.customer_id",
                     DatabaseKind::MySQL, "app")),
                 QStringList({"app.orders", "app.customers"}));
        QCOMPARE(namesFor(extractCatalogDependencyReferences(
                     "CREATE VIEW [dbo].[v] AS SELECT * FROM [sales].[orders] o "
                     "JOIN dbo.customers c ON c.id=o.customer_id",
                     DatabaseKind::SQLServer, "dbo")),
                 QStringList({"sales.orders", "dbo.customers"}));
        QCOMPARE(namesFor(extractCatalogDependencyReferences(
                     "CREATE OR REPLACE TRIGGER \"APP\".\"trg\" AFTER INSERT ON \"APP\".\"ORDERS\" "
                     "FOR EACH ROW BEGIN INSERT INTO AUDIT_LOG(id) VALUES (1); END;",
                     DatabaseKind::Oracle, "APP")),
                 QStringList({"APP.ORDERS", "APP.AUDIT_LOG"}));
        QCOMPARE(namesFor(extractCatalogDependencyReferences(
                     "CREATE FUNCTION f() RETURNS void AS $$ BEGIN PERFORM * FROM public.orders; "
                     "INSERT INTO audit_log(id) VALUES (1); END $$ LANGUAGE plpgsql",
                     DatabaseKind::PostgreSQL, "public")),
                 QStringList({"public.orders", "public.audit_log"}));
        QCOMPARE(namesFor(extractCatalogDependencyReferences(
                     "CREATE VIEW `proj.ds.v` AS SELECT * FROM `proj.ds.orders`",
                     DatabaseKind::BigQuery, "ds")),
                 QStringList({"proj.ds.orders"}));
        QCOMPARE(namesFor(extractCatalogDependencyReferences(
                     "CREATE TABLE child(id INT REFERENCES parent(id) ON DELETE CASCADE "
                     "ON UPDATE CASCADE)", DatabaseKind::SQLite, "main")),
                 QStringList({"main.parent"}));
    }

    void sqliteDependencyCatalogUsesDefinitions() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = directory.filePath("dependencies.db");
        QFile placeholder(profile.database);
        QVERIFY(placeholder.open(QIODevice::WriteOnly));
        placeholder.close();
        auto database = connectDatabase(profile);
        const auto run = [&](const char* sql) {
            const auto result = database->execute(sql, {}, cancellation());
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        };
        const auto definition = [&](const char* sql) {
            const auto result = database->executeDefinition(sql, {}, cancellation());
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        };
        run("CREATE TABLE customers(id INTEGER PRIMARY KEY)");
        run("CREATE TABLE orders(id INTEGER PRIMARY KEY, customer_id INTEGER REFERENCES customers(id))");
        run("CREATE TABLE audit_log(id INTEGER)");
        run("CREATE VIEW order_view AS SELECT o.id,c.id AS cid FROM orders o "
            "JOIN customers c ON c.id=o.customer_id");
        run("CREATE VIEW nested_view AS SELECT * FROM order_view");
        definition("CREATE TRIGGER order_trigger AFTER INSERT ON orders BEGIN "
                   "INSERT INTO audit_log(id) VALUES (NEW.id); END");
        CatalogNode node;
        node.kind = "table";
        node.object = node.name = "orders";
        const auto direct = readCatalogDependencies(*database, profile, node, false, cancellation());
        QVERIFY2(direct.error.isEmpty(), qPrintable(direct.error));
        const auto hasEdge = [](const CatalogDependencyResult& result, const QString& from,
                                const QString& to) {
            for (const auto& edge : result.edges)
                if (edge.dependent.object == from && edge.referenced.object == to) return true;
            return false;
        };
        QVERIFY(hasEdge(direct, "orders", "customers"));
        QVERIFY(hasEdge(direct, "order_view", "orders"));
        QVERIFY(hasEdge(direct, "order_trigger", "orders"));
        QVERIFY(!hasEdge(direct, "nested_view", "order_view"));
        const auto complete = readCatalogDependencies(*database, profile, node, true, cancellation());
        QVERIFY2(complete.error.isEmpty(), qPrintable(complete.error));
        QVERIFY(hasEdge(complete, "order_view", "customers"));
        QVERIFY(hasEdge(complete, "nested_view", "order_view"));
        QVERIFY(hasEdge(complete, "order_trigger", "audit_log"));
        QVERIFY(supportsObjectDependencies(DatabaseKind::SQLite, "view"));
        QVERIFY(supportsDependencyGraph(DatabaseKind::SQLite));
        QVERIFY(nodeActions(node, true, DatabaseKind::SQLite).contains(NodeAction::ViewDependencies));
        QVERIFY(nodeActions(node, true, DatabaseKind::SQLite).contains(NodeAction::ViewDependents));
    }

    void customJdbcTableDesignerUsesVerifiedDialect() {
        using namespace quesail;
        for (const auto driver : {DatabaseKind::CustomJdbc,DatabaseKind::JdbcX}) {
            ConnectionProfile profile;
            profile.driver=driver;
            for (const auto dialect : {DatabaseKind::PostgreSQL,DatabaseKind::H2,DatabaseKind::HsqlDb}) {
                const bool pg=dialect==DatabaseKind::PostgreSQL;
                const bool hyper=dialect==DatabaseKind::HsqlDb;
                TableDefinition before;
                before.exists=before.detailsLoaded=true;
                before.node.kind="table";
                before.node.detail="TABLE";
                before.node.schema="tenant A";
                before.node.database="main";
                before.node.object="order.items";
                before.node.tableProperties["jdbcTableDesignProduct"]=pg ? "PostgreSQL" : hyper ? "HSQL Database Engine" : "H2";
                before.node.tableProperties["jdbcTableDesignVersion"]=pg ? "16.3" : hyper ? "2.7.4" : "2.5.252 (2026-03-03)";
                QCOMPARE(genericJdbcTableDesignDialect(before.node),dialect);
                QVERIFY(nodeActions(before.node,true,driver).contains(NodeAction::AlterTable));
                TableColumn field;
                field.name=field.originalName="old\"name";
                field.type="INTEGER";
                before.columns={field};

                const auto alter=QString("ALTER TABLE ")+(pg?"ONLY ":"")+"\"tenant A\".\"order.items\"";
                const auto column=alter+" ALTER COLUMN \"old\"\"name\"";
                QCOMPARE(tableChangeSql(profile,before,before),QStringList{});
                auto after=before;
                after.columns[0].name="next";
                QCOMPARE(tableChangeSql(profile,before,after),QStringList{
                    pg ? alter+" RENAME COLUMN \"old\"\"name\" TO \"next\"" : column+" RENAME TO \"next\""});
                after=before;
                after.columns[0].defaultExpression="42";
                QCOMPARE(tableChangeSql(profile,before,after),QStringList{column+(hyper?" SET DEFAULT 42":" SET DEFAULT (42)")});
                QCOMPARE(tableChangeSql(profile,after,before),QStringList{column+" DROP DEFAULT"});
                after.columns[0].nullable=false;
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableChangeSql(profile,before,after));
                after.columns[0].defaultExpression.clear();
                QCOMPARE(tableChangeSql(profile,before,after),QStringList{column+" SET NOT NULL"});
                QCOMPARE(tableChangeSql(profile,after,before),QStringList{column+(pg?" DROP NOT NULL":" SET NULL")});

                auto added=field;
                added.name="new field";
                added.originalName.clear();
                added.type="VARCHAR(20)";
                after=before;
                after.columns<<added;
                QCOMPARE(tableChangeSql(profile,before,after),QStringList{alter+" ADD COLUMN \"new field\" VARCHAR(20) NULL"});
                after.columns[1].type="VARCHAR(20) AFTER old";
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableChangeSql(profile,before,after));
                after.columns[1].type=added.type;
                after.columns[1].defaultExpression="1; DROP TABLE doomed";
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableChangeSql(profile,before,after));
                after=before;
                after.node.database="different";
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableChangeSql(profile,before,after));
                after=before;
                after.columns.clear();
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableChangeSql(profile,before,after));
                before.columns[0].primaryKey=1;
                after=before;
                after.columns[0].name="new key";
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableChangeSql(profile,before,after));

                before.node.tableProperties["jdbcTableDesignProduct"]="Unknown JDBC";
                QCOMPARE(genericJdbcTableDesignDialect(before.node),DatabaseKind::Unknown);
                QVERIFY(!nodeActions(before.node,true,driver).contains(NodeAction::AlterTable));
            }
        }
    }

    void highGoCompatibilitySchemasAreSystemObjects() {
        using namespace quesail;
        using K = DatabaseKind;
        for (const auto &name : QStringList{"dbms_alert", "dbms_assert", "dbms_output", "dbms_pipe",
                "dbms_random", "dbms_utility", "mysql", "oracle", "oracle_catalog", "plunit", "plvchr",
                "plvdate", "plvlex", "plvstr", "plvsubst", "utl_file", "wmsys"}) {
            QVERIFY2(isSystemCatalogNode(K::HighGo, {"schema", name, "business", name}), qPrintable(name));
            QVERIFY2(isSystemCatalogNode(K::HighGo, {"function", "fixture", "business", name, "fixture"}),
                     qPrintable(name));
            QVERIFY2(!isSystemCatalogNode(K::PostgreSQL, {"schema", name, "business", name}), qPrintable(name));
        }
        for (const auto &name : QStringList{"public", "business", "dbms_application", "oracle_app", "MYSQL"})
            QVERIFY2(!isSystemCatalogNode(K::HighGo, {"schema", name, "business", name}), qPrintable(name));
        QVERIFY(isSystemCatalogNode(K::HighGo, {"schema", "pg_catalog", "business", "pg_catalog"}));
        QVERIFY(isSystemCatalogNode(K::HighGo, {"schema", "hg_audit", "business", "hg_audit"}));
    }

    void oceanBaseNamespaceVisibilityAndDeletionAreIndependent() {
        using namespace quesail;
        using K = DatabaseKind;
        ConnectionProfile profile;
        profile.driver = K::OceanBase;
        for (const auto& name : QStringList{"LBACSYS", "ORAAUDITOR", "sys_external_tbs", "ocs"}) {
            CatalogNode database;
            database.kind = "database";
            database.name = database.database = name;
            QVERIFY(isSystemCatalogNode(K::OceanBase, database));
            QVERIFY(nodeActions(database, true, K::OceanBase).contains(NodeAction::DropNamespace));
            QCOMPARE(dropNamespaceSql(profile, NamespaceKind::Database, name),
                     QString("DROP DATABASE `%1`;").arg(name));
        }
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile, NamespaceKind::Database, "oceanbase"), std::exception);
        for (const auto& name : QStringList{"SYS", "lbacsys", "oraauditor"}) {
            CatalogNode schema;
            schema.kind = "schema";
            schema.name = schema.schema = name;
            QVERIFY(isSystemCatalogNode(K::OceanBaseOracle, schema));
            QVERIFY(!nodeActions(schema, true, K::OceanBaseOracle).contains(NodeAction::DropCascade));
        }
        CatalogNode custom;
        custom.kind = "database";
        custom.name = custom.database = "ocs_business";
        QVERIFY(!isSystemCatalogNode(K::OceanBase, custom));
        QVERIFY(!isSystemCatalogNode(K::MySQL, {"database", "LBACSYS", "LBACSYS"}));
    }

    void relationalSystemDatabasesAndSchemasAreFiltered() {
        using namespace quesail;
        using K = DatabaseKind;

        const auto verifySystemDb = [](K kind, const QStringList& names) {
            for (const auto& name : names)
                QVERIFY2(isSystemCatalogNode(kind, {"database", name, name}),
                         qPrintable(databaseKindKey(kind) + ":" + name));
        };
        const auto verifyUserDb = [](K kind, const QStringList& names) {
            for (const auto& name : names)
                QVERIFY2(!isSystemCatalogNode(kind, {"database", name, name}),
                         qPrintable(databaseKindKey(kind) + ":" + name));
        };
        const auto verifySystemSchema = [](K kind, const QStringList& names, const QString& db = {}) {
            for (const auto& name : names)
                QVERIFY2(isSystemCatalogNode(kind, {"schema", name, db, name}),
                         qPrintable(databaseKindKey(kind) + ":" + name));
        };
        const auto verifyUserSchema = [](K kind, const QStringList& names, const QString& db = {}) {
            for (const auto& name : names)
                QVERIFY2(!isSystemCatalogNode(kind, {"schema", name, db, name}),
                         qPrintable(databaseKindKey(kind) + ":" + name));
        };

        verifySystemDb(K::OpenGauss, {"template0", "template1"});
        verifySystemSchema(K::OpenGauss,
            {"db4ai", "snapshot", "sys", "sqladvisor", "blockchain", "dbe_perf", "gs_package", "cstore", "pkg_service"},
            "app_db");
        verifyUserSchema(K::OpenGauss, {"public", "app_schema"}, "app_db");

        verifySystemSchema(K::GaussDb, {"cstore", "pkg_service"}, "app_db");

        verifySystemDb(K::SQLServer, {"master", "model", "msdb", "tempdb"});
        verifySystemSchema(K::SQLServer,
            {"sys", "INFORMATION_SCHEMA", "guest", "db_owner", "db_accessadmin", "db_securityadmin",
             "db_ddladmin", "db_backupoperator", "db_datareader", "db_datawriter",
             "db_denydatareader", "db_denydatawriter"},
            "sales");
        verifyUserDb(K::SQLServer, {"sales"});
        verifyUserSchema(K::SQLServer, {"dbo", "sales"}, "sales");

        verifySystemDb(K::SingleStore, {"information_schema", "memsql", "cluster", "performance_schema"});
        verifyUserDb(K::SingleStore, {"app_db"});

        verifySystemDb(K::Hologres, {"template0", "template1"});
        verifyUserDb(K::Hologres, {"postgres", "app_db"});
        verifySystemSchema(K::Hologres,
            {"pg_catalog", "information_schema", "pg_toast", "pg_temp_1", "hologres",
             "hologres_statistic", "hologres_streaming_mv", "hg_recyclebin"},
            "app_db");
        verifyUserSchema(K::Hologres, {"public", "analytics"}, "app_db");

        verifySystemDb(K::YugabyteDb, {"system_platform"});
        verifyUserDb(K::YugabyteDb, {"yugabyte"});

        verifySystemDb(K::CockroachDb, {"system"});
        verifyUserDb(K::CockroachDb, {"defaultdb"});
        verifySystemSchema(K::CockroachDb, {"crdb_internal", "pg_extension"}, "defaultdb");

        verifySystemDb(K::Kingbase, {"template0", "template1", "security"});
        verifyUserDb(K::Kingbase, {"kingbase"});
        verifySystemSchema(K::Kingbase,
            {"sys_catalog", "sysaudit", "sysmac", "xlog_record_read", "src_restrict"},
            "kingbase");
        verifyUserSchema(K::Kingbase, {"public"}, "kingbase");

        verifySystemDb(K::UxDb, {"template0", "template1"});

        verifySystemDb(K::OceanBase, {"__public"});
        verifySystemSchema(K::OceanBaseOracle, {"__public"});
        verifySystemDb(K::PolarDbMySql, {"__recycle_bin__"});
        verifySystemDb(K::PolarDbX, {"__recycle_bin__"});
        verifySystemDb(K::TdSql, {"tdsqlsys"});

        verifySystemSchema(K::Oracle,
            {"SYSBACKUP", "SYSDG", "SYSKM", "SYSRAC", "DBSFWUSER", "SI_INFORMTN_SCHEMA", "VECSYS"});
        verifySystemSchema(K::YashanDb, {"SYSBACKUP"});
        verifySystemSchema(K::Db2, {"NULLID", "SQLJ", "SYSIBMINTERNAL"});
        verifySystemSchema(K::XuguDb, {"SYSSSO", "SYSAUDITOR"}, "SYSTEM");

        verifyUserDb(K::PostgreSQL, {"postgres"});
        verifyUserSchema(K::PostgreSQL, {"public"}, "postgres");
        verifyUserSchema(K::H2, {"PUBLIC"});
        verifyUserSchema(K::HsqlDb, {"PUBLIC"});
        verifyUserDb(K::SQLite, {"main"});
        verifyUserSchema(K::DuckDb, {"main"}, "memory");
        verifyUserSchema(K::Derby, {"APP"});
        verifyUserDb(K::Iris, {"USER"});

        verifyUserDb(K::XuguDb, {"SYSTEM"});
        verifyUserSchema(K::XuguDb, {"SYSDBA"}, "SYSTEM");
        QVERIFY(!isSystemCatalogNode(K::XuguDb, {"table", "ORDERS", "SYSTEM", "SYSDBA", "ORDERS"}));
    }

    void dangerousSqlRecognizesAllRelationalDriversAndCommandEngines() {
        using namespace quesail;
        using K = DatabaseKind;
        QuerySafetyPolicy policy;
        for (const auto kind : {K::SQLite, K::MySQL, K::MariaDB, K::PostgreSQL, K::Oracle,
                K::OceanBase, K::OceanBaseOracle, K::SQLServer, K::TiDB, K::Dameng, K::H2,
                K::Kingbase, K::UxDb, K::PolarDbMySql, K::PolarDbPostgres, K::GaussDb,
                K::Db2, K::DuckDb, K::ClickHouse, K::OpenGauss, K::Doris,
                K::StarRocks, K::CockroachDb, K::YugabyteDb}) {
            auto findings = inspectQuerySafety(kind,
                "SELECT 'UPDATE t SET n=1';\nTRUNCATE TABLE t;\nDELETE FROM t;\nUPDATE t SET n=1 WHERE (1 = 1 OR n = 0);", policy);
            QCOMPARE(findings.size(), 3);
            QCOMPARE(findings[0].index, 1);
            QCOMPARE(findings[0].line, 2);
            QCOMPARE(findings[0].operation, QString("TRUNCATE"));
            QCOMPARE(findings[1].risk, QueryRisk::NoFilter);
            QCOMPARE(findings[2].risk, QueryRisk::AlwaysTrue);
            QCOMPARE(findings[2].line, 4);
            findings = inspectQuerySafety(kind, "DELETE FROM t WHERE id = 7", policy);
            QCOMPARE(findings.size(), 1);
            QCOMPARE(findings.front().impact.status, ImpactStatus::Pending);
        }
        auto findings = inspectQuerySafety(K::MySQL, "SELECT * FROM t FOR UPDATE;", policy);
        QVERIFY(findings.isEmpty());
        const auto replication = inspectQuerySafety(K::MySQL,
            "SELECT 'RESET MASTER';\nRESET /* 提示 */ BINARY LOGS AND GTIDS TO 7;\n"
            "RESET REPLICA ALL FOR CHANNEL 'archive';\nPURGE BINARY LOGS TO 'fixture.000008';\n"
            "RESET PERSIST IF EXISTS sql_mode;", policy);
        QCOMPARE(replication.size(), 3);
        QCOMPARE(replication[0].operation, QString("RESET BINARY LOGS AND GTIDS"));
        QCOMPARE(replication[0].line, 2);
        QCOMPARE(replication[1].target, QString("复制通道 archive"));
        QCOMPARE(replication[2].target, QString("fixture.000008"));
        for (const auto &finding : replication) {
            QCOMPARE(finding.risk, QueryRisk::Destructive);
            QCOMPARE(finding.impact.status, ImpactStatus::Unavailable);
            QVERIFY(requiresQueryConfirmation(finding, policy));
        }
        findings = inspectQuerySafety(K::MySQL, "DELETE FROM t WHERE 1", policy);
        QCOMPARE(findings.front().risk, QueryRisk::AlwaysTrue);
        findings = inspectQuerySafety(K::MySQL,
            "ALTER TABLE samples CHECK PARTITION ALL;\n"
            "ALTER TABLE samples DROP PARTITION p0,p1;\n"
            "ALTER TABLE samples TRUNCATE /* keep */ PARTITION ALL;\n"
            "ALTER TABLE samples TRUNCATE PARTITION `recent`, history;\n"
            "ALTER TABLE samples DISCARD PARTITION p2 TABLESPACE;", policy);
        QCOMPARE(findings.size(), 4);
        QCOMPARE(findings[0].operation, QString("DROP PARTITION"));
        QCOMPARE(findings[0].target, QString("samples (p0,p1)"));
        QCOMPARE(findings[1].target, QString("samples (ALL)"));
        QCOMPARE(findings[2].target, QString("samples (`recent`, history)"));
        QCOMPARE(findings[3].target, QString("samples (p2)"));
        QCOMPARE(findings[0].impact.status, ImpactStatus::Unavailable);
        QCOMPARE(findings[1].impact.status, ImpactStatus::Pending);
        QCOMPARE(findings[1].table, QByteArray("samples"));
        QCOMPARE(findings[2].impact.status, ImpactStatus::Pending);
        QCOMPARE(findings[2].table, QByteArray("samples PARTITION (`recent`, history)"));
        QCOMPARE(findings[3].impact.status, ImpactStatus::Unavailable);
        for (const auto& finding : findings) {
            QCOMPARE(finding.risk, QueryRisk::Destructive);
            QVERIFY(!finding.syntaxError);
        }
        findings = inspectQuerySafety(K::MySQL,
            "UPDATE samples PARTITION (p1) AS selected SET n = 3 WHERE selected.id = 2;", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings[0].target, QString("samples PARTITION (p1)"));
        QCOMPARE(findings[0].table, QByteArray("samples PARTITION (p1) AS selected"));
        QCOMPARE(findings[0].impact.status, ImpactStatus::Pending);
        QVERIFY(!inspectQuerySafety(K::MySQL, "/*! DELETE FROM t */ WHERE id=1", policy).isEmpty());
        findings = inspectQuerySafety(K::Oracle,
            "ALTER TABLE ledger DROP PARTITIONS north_area, south_area; "
            "ALTER TABLE ledger TRUNCATE SUBPARTITION FOR (2025, 1) REUSE STORAGE;", policy);
        QCOMPARE(findings.size(), 2);
        QCOMPARE(findings[0].operation, QString("DROP PARTITIONS"));
        QCOMPARE(findings[0].target, QString("ledger (north_area, south_area)"));
        QCOMPARE(findings[0].risk, QueryRisk::Destructive);
        QCOMPARE(findings[1].operation, QString("TRUNCATE SUBPARTITION"));
        QCOMPARE(findings[1].target, QString("ledger (FOR (2025, 1))"));
        QCOMPARE(findings[1].risk, QueryRisk::Destructive);
        findings = inspectQuerySafety(K::Oracle,
            "DROP TABLESPACE app_files INCLUDING CONTENTS AND DATAFILES; "
            "ALTER TABLESPACE temp_files DROP TEMPFILE '/fixture/temp.dbf';", policy);
        QCOMPARE(findings.size(), 2);
        QCOMPARE(findings[0].operation, QString("DROP TABLESPACE"));
        QCOMPARE(findings[0].target, QString("app_files"));
        QCOMPARE(findings[1].operation, QString("DROP TEMPFILE"));
        QCOMPARE(findings[1].target, QString("temp_files · /fixture/temp.dbf"));
        for (const auto& finding : findings) {
            QCOMPARE(finding.risk, QueryRisk::Destructive);
            QCOMPARE(finding.impact.status, ImpactStatus::Unavailable);
        }
        findings = inspectQuerySafety(K::Oracle,
            "UPDATE orders@reports.example SET amount = 0; DROP DATABASE LINK reports.example;", policy);
        QCOMPARE(findings.size(), 2);
        QCOMPARE(findings[0].target, QString("orders@reports.example"));
        QCOMPARE(findings[0].risk, QueryRisk::NoFilter);
        QCOMPARE(findings[0].impact.status, ImpactStatus::Unavailable);
        QCOMPARE(findings[1].target, QString("REPORTS.EXAMPLE"));
        QCOMPARE(findings[1].risk, QueryRisk::Destructive);
        const auto generic = inspectQueryParameters(K::PostgreSQL,
            "EXPLAIN (GENERIC_PLAN) SELECT $1::integer;", {}, {});
        QVERIFY(generic.parameters.isEmpty());
        const auto custom = inspectQueryParameters(K::PostgreSQL,
            "EXPLAIN (GENERIC_PLAN OFF) SELECT $1::integer;", {}, {});
        QCOMPARE(custom.parameters.size(), 1);
        const auto fingerprint = inspectQueryParameters(K::CockroachDb,
            "EXPLAIN (FINGERPRINT) SELECT * FROM t WHERE id = $1;", {}, {});
        QVERIFY(fingerprint.parameters.isEmpty());
        const auto cockroachPlan = inspectQueryParameters(K::CockroachDb,
            "EXPLAIN SELECT * FROM t WHERE id = $1;", {}, {});
        QCOMPARE(cockroachPlan.parameters.size(), 1);
        QVERIFY(inspectQuerySafety(K::YugabyteDb,
            "EXPLAIN (DIST OFF, FORMAT JSON) DELETE FROM t", policy).isEmpty());
        findings = inspectQuerySafety(K::YugabyteDb,
            "EXPLAIN (ANALYZE, DIST, DEBUG) DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("t"));
        for (const auto kind : {K::PostgreSQL, K::Oracle, K::SQLServer}) {
            const auto positioned = inspectQuerySafety(kind,
                "UPDATE ledger SET amount = 3 WHERE CURRENT OF row_cursor;", policy);
            QCOMPARE(positioned.size(), 1);
            QCOMPARE(positioned.front().risk, QueryRisk::None);
            QVERIFY(positioned.front().writeLimit == 1);
            QVERIFY(positioned.front().table.isEmpty());
            QVERIFY(positioned.front().predicate.isEmpty());
        }
        findings = inspectQuerySafety(K::PostgreSQL, "EXPLAIN (ANALYZE OFF) DELETE FROM t", policy);
        QVERIFY(findings.isEmpty());
        findings = inspectQuerySafety(K::PostgreSQL, "EXPLAIN (ANALYZE ON, FORMAT JSON) DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("t"));
        findings = inspectQuerySafety(K::PostgreSQL,
            "EXPLAIN ANALYSE WITH deleted AS (DELETE FROM t RETURNING id) SELECT * FROM deleted", policy);
        QVERIFY(!findings.isEmpty());
        findings = inspectQuerySafety(K::PostgreSQL, "WITH deleted AS (DELETE FROM t RETURNING id) SELECT * FROM deleted", policy);
        QVERIFY(!findings.isEmpty() && findings.front().risk == QueryRisk::Unverified);
        QVERIFY(inspectQuerySafety(K::MySQL, "EXPLAIN FORMAT='JSON' DELETE FROM t", policy).isEmpty());
        findings = inspectQuerySafety(K::MySQL, "DESC ANALYZE FORMAT=TREE DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("t"));
        findings = inspectQuerySafety(K::MySQL, "EXPLAIN ANALYZE FOR SCHEMA archive DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("archive.t"));
        QCOMPARE(findings.front().impact.status, ImpactStatus::Unavailable);
        QVERIFY(inspectQuerySafety(K::Trino,
            "EXPLAIN (TYPE IO, FORMAT JSON) DELETE FROM t", policy).isEmpty());
        findings = inspectQuerySafety(K::Trino,
            "EXPLAIN ANALYZE VERBOSE /* executes */ DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().operation, QString("DELETE"));
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("t"));
        findings = inspectQuerySafety(K::Trino,
            "SELECT 1; EXECUTE /* note */ IMMEDIATE 'DELETE FROM live_table';", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().index, 1);
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("live_table"));
        QCOMPARE(findings.front().impact.status, ImpactStatus::Unavailable);
        QVERIFY(requiresQueryConfirmation(findings.front(), policy));
        QVERIFY(inspectQuerySafety(K::Trino,
            "EXPLAIN (TYPE VALIDATE) EXECUTE IMMEDIATE 'DROP TABLE live_table'", policy).isEmpty());
        findings = inspectQuerySafety(K::Trino,
            "EXPLAIN ANALYZE EXECUTE IMMEDIATE 'UPDATE live_table SET amount = 0 WHERE 1 = 1'", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::AlwaysTrue);
        QVERIFY(inspectQuerySafety(K::H2, "EXPLAIN PLAN FOR DELETE FROM t", policy).isEmpty());
        findings = inspectQuerySafety(K::H2, "EXPLAIN ANALYZE /* execute */ DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("t"));
        QCOMPARE(findings.front().begin, 30);
        findings = inspectQuerySafety(K::H2, "EXPLAIN ANALYZE UPDATE t SET id = 1 WHERE id = 7", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::None);
        QCOMPARE(findings.front().impact.status, ImpactStatus::Pending);
        QVERIFY(inspectQuerySafety(K::CockroachDb, "EXPLAIN (PLAN, VERBOSE) DELETE FROM t", policy).isEmpty());
        findings = inspectQuerySafety(K::CockroachDb, "EXPLAIN (\"analyze\", PLAN) DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().operation, QString("DELETE"));
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QCOMPARE(findings.front().target, QString("t"));
        QVERIFY(inspectQuerySafety(K::TiDB, "EXPLAIN FORMAT='brief' DELETE FROM t", policy).isEmpty());
        findings = inspectQuerySafety(K::TiDB, "DESC ANALYZE FORMAT='tidb_json' DELETE FROM t", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.first().operation, QString("DELETE"));
        QCOMPARE(findings.first().risk, QueryRisk::NoFilter);
        findings = inspectQuerySafety(K::TiDB, "DESCRIBE ANALYZE UPDATE t SET id=1 WHERE id=7", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.first().operation, QString("UPDATE"));
        QCOMPARE(findings.first().impact.status, ImpactStatus::Pending);
        findings = inspectQuerySafety(K::TiDB, "UPDATE t AS OF TIMESTAMP '2026-10-18 14:15:16' SET id=1", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.first().impact.status, ImpactStatus::Unavailable);
        findings = inspectQuerySafety(K::Redis, "# fixture\n  FLUSHDB", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().begin, 12);
        QCOMPARE(findings.front().matchCommand, QString("DBSIZE"));
        findings = inspectQuerySafety(K::MongoDb, R"({"delete":"items","deletes":[{"q":{},"limit":0}]})", policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::NoFilter);
        QVERIFY(findings.front().matchCommand.startsWith("{\"count\":\"items\""));
    }

    void queryImpactReadsOwnedRowsAndRebindsOnlyWhereValues() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        QVERIFY(db->execute("CREATE TABLE owned_impact(id INTEGER PRIMARY KEY, state TEXT)", {}, token).error.isEmpty());
        QVERIFY(db->execute("INSERT INTO owned_impact VALUES (1,'active'),(2,'active'),(3,'active')", {}, token).error.isEmpty());
        QuerySafetyPolicy policy;
        const QString sql = "UPDATE owned_impact SET state = :replacement WHERE ((id >= :lower) AND (state = :filter));";
        const auto bindings = bindQueryParameters(inspectQueryParameters(DatabaseKind::SQLite, sql, {}, {}),
                                                  {QString("changed"), 1, QString("active")});
        auto findings = inspectQuerySafety(profile.driver, sql, policy);
        QCOMPARE(findings.size(), 1);
        QCOMPARE(findings.front().risk, QueryRisk::None);
        QCOMPARE(findings.front().impact.status, ImpactStatus::Pending);
        measureQueryImpact(profile, {}, policy, bindings, findings, token);
        const auto full = findings.front().impact;
        QCOMPARE(full.status, ImpactStatus::Measured);
        QCOMPARE(full.matched, 3);
        QCOMPARE(full.total, 3);
        QVERIFY(requiresQueryConfirmation(findings.front(), policy));
        const auto rows = db->execute("SELECT COUNT(*) FROM owned_impact WHERE state='active'", {}, token).rows;
        QCOMPARE(rows.front().front().toInt(), 3);

        findings = inspectQuerySafety(profile.driver, "DELETE FROM owned_impact WHERE id = 2", policy);
        measureQueryImpact(profile, {}, policy, {}, findings, token);
        QCOMPARE(findings.front().impact.matched, 1);
        QCOMPARE(findings.front().impact.total, 3);
        QVERIFY(!requiresQueryConfirmation(findings.front(), policy));
        policy.rowThreshold = 2;
        findings = inspectQuerySafety(profile.driver, "DELETE FROM owned_impact WHERE id >= 1", policy);
        measureQueryImpact(profile, {}, policy, {}, findings, token);
        QCOMPARE(findings.front().impact.matched, 2);
        QVERIFY(findings.front().impact.atLeast);
        QVERIFY(requiresQueryConfirmation(findings.front(), policy));

        findings = inspectQuerySafety(profile.driver, "DELETE FROM absent_table WHERE id >= 1", policy);
        measureQueryImpact(profile, {}, policy, {}, findings, token);
        QCOMPARE(findings.front().impact.status, ImpactStatus::Unavailable);
        QVERIFY(!requiresQueryConfirmation(findings.front(), policy));
        policy.confirmUnmeasured = true;
        QVERIFY(requiresQueryConfirmation(findings.front(), policy));
        policy.enabled = false;
        QVERIFY(inspectQuerySafety(profile.driver, sql, policy).isEmpty());
    }

    void objectActionsAreGatedByObjectAndDialect() {
        using namespace quesail;
        const auto pg = DatabaseKind::PostgreSQL;
        const auto oracle = DatabaseKind::Oracle;
        QVERIFY(nodeActions("schema", true, pg).contains(NodeAction::NewSourceList));
        QVERIFY(nodeActions("schema", true, pg).contains(NodeAction::DropCascade));
        QVERIFY(nodeActions("materializedViews", true, pg).contains(NodeAction::NewSource));
        QVERIFY(nodeActions("trigger", true, oracle).contains(NodeAction::CompileObject));
        QVERIFY(nodeActions("procedure", true, oracle).contains(NodeAction::ObjectProperties));
        QVERIFY(!nodeActions("procedure", true, oracle).contains(NodeAction::DropCascade));
        QVERIFY(!nodeActions("procedure", true, DatabaseKind::MySQL).contains(NodeAction::CompileObject));
        QVERIFY(!nodeActions("table", true, DatabaseKind::SQLite).contains(NodeAction::DropCascade));
    }

    void batchObjectSqlAndDropsRespectScopeAndRollback() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.database=quesail::test::sqliteFixture(directory.path());
        auto db=connectDatabase(profile);
        const auto token=cancellation();
        QVERIFY(db->execute("CREATE TABLE batch_a(id INTEGER PRIMARY KEY)",{},token).error.isEmpty());
        QVERIFY(db->execute("CREATE TABLE batch_b(id INTEGER PRIMARY KEY)",{},token).error.isEmpty());
        CatalogNode a{"table","batch_a",profile.database,"main","batch_a"};
        CatalogNode b{"table","batch_b",profile.database,"main","batch_b"};
        CatalogNode column{"column","id",profile.database,"main","batch_a"};
        const auto renamed=changeCatalogObject(profile,column,CatalogObjectChange::Rename,token,"entry_id");
        QVERIFY2(renamed.applied,qPrintable(renamed.error));
        QBuffer singleOut; QVERIFY(singleOut.open(QIODevice::WriteOnly)); writeCatalogBatchSql(profile,{a},{},singleOut,{token,{}});
        QVERIFY(singleOut.data().contains("CREATE TABLE") && !singleOut.data().contains("batch_b"));
        QVERIFY_EXCEPTION_THROWN(catalogBatchDropSql(profile,{a},false),std::runtime_error);
        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        writeCatalogBatchSql(profile,{a,b},StatementTemplate::Select,output,{token,{}});
        QVERIFY(output.data().contains("entry_id") && output.data().contains("batch_b"));
        QBuffer exported;
        QVERIFY(exported.open(QIODevice::WriteOnly));
        writeCatalogBatchSql(profile,{a,b},{},exported,{token,{}});
        QVERIFY(exported.data().contains("CREATE TABLE batch") || exported.data().contains("CREATE TABLE \"batch"));
        auto missing=b;
        missing.object=missing.name="absent_owned_batch";
        const auto partial=dropCatalogBatch(profile,{a,missing},false,{token,{}});
        QVERIFY(partial.rolledBack);
        QVERIFY(partial.removed.isEmpty());
        QVERIFY(!partial.error.isEmpty());
        QCOMPARE(db->execute("SELECT name FROM sqlite_schema WHERE name='batch_a'",{},token).rows.size(),1);
        auto foreign=b;
        foreign.schema="other";
        QVERIFY_EXCEPTION_THROWN(catalogBatchDropSql(profile,{a,foreign},false),std::runtime_error);
        const auto removed=dropCatalogBatch(profile,{a,b},false,{token,{}});
        QVERIFY2(removed.error.isEmpty(),qPrintable(removed.error));
        QCOMPARE(removed.removed.size(),2);
        QVERIFY(db->execute("SELECT name FROM sqlite_schema WHERE name IN ('batch_a','batch_b')",{},token).rows.isEmpty());
    }

    void duckDbPrefixAliasContexts() {
        using namespace quesail;
        namespace sc = sql::compiler;
        constexpr auto pg = sc::Dialect::PostgreSQL;
        sc::FormatOptions options;
        options.language.extension = sc::SqlExtension::DuckDb;
        const std::string sql = "select 日期 :date(ordered_at), subtotal:amount * 2 from sales order by subtotal";
        sc::FormatStyle style;
        style.alignAliases = true;
        const auto pretty = sc::formatSql(pg, sql, style, options);
        QVERIFY(pretty.ok() && pretty.syntaxSupported);
        QVERIFY(pretty.sql.find("日期: date(ordered_at)") != std::string::npos);
        QVERIFY(pretty.sql.find("subtotal: amount * 2") != std::string::npos);
        QVERIFY(sc::formatSql(pg, pretty.sql, style, options).sql == pretty.sql);
        QVERIFY(!sc::formatSql(pg, sql, style, {}).syntaxSupported);
        const auto text = QString::fromStdString(pretty.sql);
        QVERIFY(inspectQueryParameters(DatabaseKind::DuckDb, text, {}, {}).parameters.isEmpty());
        const auto mixed = inspectQueryParameters(DatabaseKind::DuckDb,
            "SELECT label:coalesce(name, $1), id::integer FROM sales", {}, {});
        QCOMPARE(int(mixed.parameters.size()), 1);
        QCOMPARE(int(mixed.parameters.front().locations.size()), 1);

        sc::MemoryCatalog catalog;
        catalog.tables.push_back({"app", "main", "sales", {{"amount", sc::ValueType::Integer}}});
        sc::CompletionOptions completion;
        completion.language.extension = sc::SqlExtension::DuckDb;
        const auto suggest = [&](std::string marked) {
            const auto pos = marked.find('|');
            marked.erase(pos, 1);
            return sc::completeSql(pg, marked, pos, &catalog, {"app", "main", pg}, completion);
        };
        QVERIFY(suggest("SELECT sub|total: amount FROM sales").suppressed);
        QVERIFY(suggest("SELECT * FROM ord|ers: sales").suppressed);
        const auto relationSql = "select a.amount from a:sales join b : sales on a.amount=b.amount";
        const auto relations = sc::formatSql(pg, relationSql, style, options);
        QVERIFY(relations.syntaxSupported && relations.ok());
        QVERIFY(relations.sql.find("FROM a: sales") != std::string::npos);
        QVERIFY(relations.sql.find("JOIN b: sales") != std::string::npos);
        QVERIFY(sc::formatSql(pg, relations.sql, style, options).sql == relations.sql);
        QVERIFY(!sc::formatSql(pg, relationSql, style, {}).syntaxSupported);
        QVERIFY(inspectQueryParameters(DatabaseKind::DuckDb, relationSql, {}, {}).parameters.isEmpty());
        for (const auto *example : {"SELECT 总计: s.am| FROM s: sales",
                                    "FROM s:sales SELECT s.am|",
                                    "SELECT * FROM s:sales JOIN t:sales ON s.amount=t.am|",
                                    "SELECT b.am| FROM b: (SELECT amount FROM sales)"}) {
            const auto candidate = suggest(example);
            QVERIFY(candidate.parsedScope);
            QVERIFY(std::any_of(candidate.items.begin(), candidate.items.end(),
                                [](const auto &entry) { return entry.label == "amount"; }));
        }
        const auto source = suggest("SELECT * FROM 订单:sa|les");
        const auto table = std::find_if(source.items.begin(), source.items.end(),
            [](const auto &entry) { return entry.label == "sales"; });
        QVERIFY(table != source.items.end());
        QCOMPARE(table->replacement.begin, std::string("SELECT * FROM 订单:").size());
        QCOMPARE(table->replacement.end, std::string("SELECT * FROM 订单:sales").size());
        const auto field = suggest("SELECT 总价: s.am| FROM sales s");
        const auto item = std::find_if(field.items.begin(), field.items.end(),
            [](const auto &entry) { return entry.label == "amount"; });
        QVERIFY(item != field.items.end());
        QCOMPARE(item->replacement.begin, std::string("SELECT 总价: s.").size());
        QCOMPARE(item->replacement.end, std::string("SELECT 总价: s.am").size());
        for (const auto *example : {"SELECT subtotal: amount FROM sales ORDER BY sub|",
                                    "WITH bill AS (SELECT subtotal: amount FROM sales) SELECT b.sub| FROM bill b"}) {
            const auto output = suggest(example);
            QVERIFY(std::any_of(output.items.begin(), output.items.end(),
                                [](const auto &entry) { return entry.label == "subtotal"; }));
        }
    }
    void parameterRewritingPreservesDialectLiteralsAndLinks() {
        using namespace quesail;
        using K = DatabaseKind;
        for (const auto driver : {K::PostgreSQL, K::Oracle, K::Dameng}) {
            const QString marker = driver == K::PostgreSQL ? "$1" : ":id";
            const QString text = "SELECT to_char(created, 'YYYY-MM-DD HH24:MI:SS') FROM logs "
                                 "WHERE note=':unknown' AND id=" + marker;
            const auto plan = inspectQueryParameters(driver, text, {}, {});
            QCOMPARE(plan.parameters.size(), 1);
            const auto statements = bindQueryParameters(plan, {23});
            QCOMPARE(statements.size(), 1);
            QVERIFY(statements.front().sql.contains("'YYYY-MM-DD HH24:MI:SS'"));
            QVERIFY(statements.front().sql.contains("note=':unknown'"));
            QCOMPARE(statements.front().values.size(), 1);
        }
        const QString link = R"(SELECT d.id FROM "Sales"."Orders"@"Remote" d JOIN logs@archive a )"
                             "ON a.id=d.id WHERE d.note=q'[a@b :value]' /* :ignored */";
        const QString trigger =
            "CREATE OR REPLACE TRIGGER audit_change BEFORE UPDATE ON orders FOR EACH ROW "
            "BEGIN :NEW.status := :OLD.status; END;\n/";
        for (const auto driver : {K::Oracle, K::OceanBaseOracle}) {
            QVERIFY(inspectQueryParameters(driver, link, {}, {}).parameters.isEmpty());
            QVERIFY(inspectQueryParameters(driver, trigger, {}, {}).parameters.isEmpty());
        }
        const auto plan = inspectQueryParameters(K::Oracle, link + " AND d.id=:id", {}, {});
        QCOMPARE(plan.parameters.size(), 1);
        const auto bound = bindQueryParameters(plan, {91});
        QCOMPARE(bound.size(), 1);
        QVERIFY(bound[0].sql.startsWith(link));
        QCOMPARE(bound[0].values.size(), 1);
        const QString update =
            "UPDATE notes SET title='{{literal}}', body='${tag} {data} ?' "
            "WHERE id={{request.id}} /* {{ignored}} */;";
        auto mysql = inspectQueryParameters(K::MySQL, update, {}, {});
        QCOMPARE(mysql.parameters.size(), 1);
        const auto native = nativeQueryParameterSql(K::MySQL, update, mysql);
        QCOMPARE(native, QString(update).replace("{{request.id}}", "?"));
        QCOMPARE(bindQueryParameters(mysql, {1}).front().values.size(), 1);
    }

    void queryParametersRespectDialectAndSourceRanges() {
        using namespace quesail;
        using Type = QueryParameterType;
        auto plan = inspectQueryParameters(DatabaseKind::PostgreSQL,
            R"(SELECT $4::integer, $4, '$5', $$ $6 $$, '{"a":1}'::jsonb ? 'a';)" "\n"
            "PREPARE p AS SELECT $1::int;\nSELECT CAST($8 AS numeric) /* $6 */", {}, {});
        QCOMPARE(plan.parameters.size(), 2);
        QCOMPARE(plan.statements.size(), 2);
        QCOMPARE(plan.statements[1].index, 2);
        QCOMPARE(plan.parameters[0].type, Type::Integer);
        QCOMPARE(plan.parameters[1].type, Type::ExactNumber);
        QCOMPARE(plan.parameters[0].locations.size(), 2);
        QCOMPARE(plan.parameters[1].locations[0].line, 3);
        QVERIFY(plan.statements[0].sql.contains("SELECT $1::integer, $1"));
        QVERIFY(plan.statements[0].sql.contains("jsonb ? 'a'"));
        QCOMPARE(plan.statements[0].parameters.size(), 1);

        plan = inspectQueryParameters(DatabaseKind::SQLite,
            "SELECT :label, ?1, ?47, ?, ?48, '[?]', @label, $var::suffix(text);"
            " SELECT :label", {}, {});
        QCOMPARE(plan.parameters.size(), 5);
        QCOMPARE(plan.parameters[0].locations.size(), 3);
        QCOMPARE(plan.parameters[2].locations.size(), 2);
        QCOMPARE(plan.statements[0].parameters, QVector<int>({0, 0, 1, 2, 2, 3, 4}));

        plan = inspectQueryParameters(DatabaseKind::MySQL,
            "SELECT @session, @@version, '?', CAST(? AS SIGNED); -- ?\nSELECT 2", {}, {});
        QCOMPARE(plan.parameters.size(), 1);
        QCOMPARE(plan.parameters[0].type, Type::Integer);

        plan = inspectQueryParameters(DatabaseKind::MariaDB,
            "SELECT GROUP_CONCAT(label ORDER BY label LIMIT ? OFFSET ?) FROM entries", {}, {});
        QCOMPARE(plan.parameters.size(), 2);
        QCOMPARE(plan.parameters[0].type, Type::Integer);
        QCOMPARE(plan.parameters[1].type, Type::Integer);
        QCOMPARE(plan.statements[0].parameters, QVector<int>({0, 1}));

        plan = inspectQueryParameters(DatabaseKind::Oracle,
            "SELECT q'[ :ignored ]', CAST(:value AS DATE), :VALUE FROM dual;\n"
            "CREATE TRIGGER sample BEFORE INSERT ON t FOR EACH ROW BEGIN :NEW.id := 1; END;\n/", {}, {});
        QCOMPARE(plan.parameters.size(), 1);
        QCOMPARE(plan.parameters[0].locations.size(), 2);
        QCOMPARE(plan.parameters[0].type, Type::Timestamp);

        plan = inspectQueryParameters(DatabaseKind::SQLServer,
            "SELECT @variable, CAST(? AS bigint), [?], N'?'; -- ?", {}, {});
        QCOMPARE(plan.parameters.size(), 1);
        QCOMPARE(plan.parameters[0].type, Type::Integer);

        QVERIFY(!parseQueryParameterValue(Type::Integer, "1.2", false));
        QVERIFY(!parseQueryParameterValue(Type::Date, "2025-02-29", false));
        const auto empty = parseQueryParameterValue(Type::Text, {}, false);
        QVERIFY(empty && !empty->isNull());
        const auto missing = parseQueryParameterValue(Type::Unknown, {}, true);
        QVERIFY(missing && missing->isNull());
        QCOMPARE(parseQueryParameterValue(Type::ExactNumber, "123456789.0123456789", false)->toString(),
                 QString("123456789.0123456789"));
    }

    void queryParametersUseCachedColumnsAndBindInBatch() {
        using namespace quesail;
        auto metadata = std::make_shared<MetadataSnapshot>();
        metadata->driver = DatabaseKind::SQLite;
        metadata->schema = "main";
        metadata->searchPath = QStringList{"main"};
        metadata->verified = true;
        metadata->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        metadata->tablesComplete = metadata->columnsComplete = true;
        MetadataObject object;
        object.name = object.key = "bindings_demo";
        object.kind = "table";
        object.schema = "main";
        object.columns = {{"id", "INTEGER", {}, 1}, {"label", "TEXT", {}, 2}};
        metadata->objects << object;
        prepareMetadataTypeFacts(*metadata);
        const QString sql =
            "CREATE TABLE bindings_demo(id INTEGER, label TEXT); "
            "INSERT INTO bindings_demo(id,label) VALUES(:id,:value); "
            "SELECT id,label,?9 AS empty_value FROM bindings_demo WHERE id=:id;";
        const auto plan = inspectQueryParameters(DatabaseKind::SQLite, sql, {}, "main", metadata);
        QCOMPARE(plan.parameters.size(), 3);
        QCOMPARE(plan.parameters[0].type, QueryParameterType::Integer);
        QCOMPARE(plan.parameters[1].type, QueryParameterType::Text);
        QTemporaryDir directory;
        ConnectionProfile p;
        p.database = quesail::test::sqliteFixture(directory.path());
        QueryExecutionOptions options;
        options.sessionId = "bind-test";
        const QString label = "O'Reilly; 中文";
        options.bindings = bindQueryParameters(plan, {qlonglong(19), label, QVariant{}});
        QueryService service;
        QSignalSpy finished(&service, &QueryService::completed);
        QVERIFY(service.run(p, sql, {}, options));
        QVERIFY(finished.wait(5000));
        const auto result = qvariant_cast<QueryOutcome>(finished.takeFirst().front());
        QVERIFY2(result.result.error.isEmpty(), qPrintable(result.result.error));
        QCOMPARE(result.executedStatements, 3);
        QCOMPARE(result.result.rows.size(), 1);
        QCOMPARE(result.result.rows[0][0].toInt(), 19);
        QCOMPARE(result.result.rows[0][1].toString(), label);
        QVERIFY(result.result.rows[0][2].isNull());
        QVERIFY(!result.statements.join(' ').contains(label));
    }

    void extendedDialectAndDocumentSyntax() {
        namespace sc = quesail::sql::compiler;
        sc::LanguageOptions clickhouse;
        clickhouse.extension = sc::SqlExtension::ClickHouse;
        const auto click = sc::compile(sc::Dialect::MySQL, "SELECT id FROM events PREWHERE id > 1 WHERE id < 10", clickhouse);
        QVERIFY(click->syntaxValid);
        QVERIFY(click->model.queries.front().prewhere);
        QVERIFY(!sc::compile(sc::Dialect::MySQL, "SELECT id FROM events PREWHERE id > 1")->syntaxValid);
        sc::LanguageOptions duckdb;
        duckdb.extension = sc::SqlExtension::DuckDb;
        const auto duck = sc::compile(sc::Dialect::PostgreSQL,
            "SELECT row_number() OVER (ORDER BY id) AS rn FROM events QUALIFY rn = 1", duckdb);
        QVERIFY(duck->syntaxValid);
        QVERIFY(duck->model.queries.front().qualify);
        const auto command = quesail::parseDocumentCommand(quesail::mongoCatalogCommand("find", "orders\"2026"));
        QCOMPARE(command.name, "find");
        QVERIFY2(command.error.isEmpty(), qPrintable(command.error));
        QCOMPARE(command.options.value("find").toString(), "orders\"2026");
        QVERIFY(!quesail::parseDocumentCommand(R"({"find":"orders","filter":[]})").error.isEmpty());
        const auto drop = quesail::parseDocumentCommand(quesail::mongoCommandDraft("dropIndexes","a\"b","x\\y"));
        QVERIFY(drop.error.isEmpty());
        QCOMPARE(drop.name,"dropIndexes");
        QCOMPARE(drop.options.value("dropIndexes").toString(),"a\"b");
        QCOMPARE(drop.options.value("index").toString(),"x\\y");
    }

    void extendedPlanPreservesTreeAndFragments() {
        using namespace quesail;
        QueryResult cockroach;
        cockroach.columns = QStringList{"info"};
        cockroach.rows = {{"distribution: local"}, {"vectorized: true"}, {"• limit"}, {"│ count: 1"},
                          {"└── • hash join"}, {"    ├── • scan"}, {"    │     table: ledger@ledger_pkey"},
                          {"    │     estimated row count: 1,250 (missing stats)"},
                          {"    │     filter: note = 'a•│b'"},
                          {"    └── • scan"}, {"          table: history@"}, {"          actual row count: 6"},
                          {"index recommendations: 1"}};
        const auto tree = decodeEstimatedPlan(DatabaseKind::CockroachDb,cockroach);
        QVERIFY2(tree.complete,qPrintable(tree.warning));
        QCOMPARE(tree.roots.size(),1);
        QCOMPARE(tree.nodes[0].children.size(),1);
        QCOMPARE(tree.nodes[1].children.size(),2);
        QCOMPARE(tree.nodes[0].properties.value("count"),"1");
        QCOMPARE(tree.nodes[0].properties.value("distribution"),"local");
        QCOMPARE(tree.nodes[0].properties.value("index recommendations"),"1");
        QCOMPARE(tree.nodes[2].object, QString("ledger"));
        QCOMPARE(tree.nodes[2].index, QString("ledger_pkey"));
        QCOMPARE(tree.nodes[2].rows.value_or(-1), 1250.);
        QCOMPARE(tree.nodes[2].properties.value("filter"), QString("note = 'a•│b'"));
        QVERIFY(!tree.nodes[3].rows);
        QCOMPARE(tree.nodes[3].properties.value("actual row count"), QString("6"));
        QueryResult doris;
        doris.columns = QStringList{"Explain String"};
        doris.rows = {{"PLAN FRAGMENT 0\n  1:VAGGREGATE\n  0:VOlapScanNode"}};
        const auto fragment = decodeEstimatedPlan(DatabaseKind::Doris,doris);
        QVERIFY2(fragment.complete,qPrintable(fragment.warning));
        QCOMPARE(fragment.nodes[0].children.size(),2);
        QVERIFY(fragment.raw.contains("0:VOlapScanNode"));
        doris.cellTruncated = true;
        QVERIFY(!decodeEstimatedPlan(DatabaseKind::Doris,doris).complete);
    }

    void compilerUsesVerifiedNativeProductVersion() {
        using namespace quesail;
        namespace sc = quesail::sql::compiler;
        constexpr auto kind = DatabaseKind::CockroachDb;
        const QString raw = "CockroachDB CCL v26.1.0 (aarch64-unknown-linux-gnu)";
        const auto configured = compilerServerVersions(kind, DatabaseVersion::Auto, DatabaseVersion::Auto, raw);
        QVERIFY(configured.nativeProductVersion == sc::parseEngineVersion("26.1.0"));
        QCOMPARE(detectVersion(kind, raw), DatabaseVersion::Cockroach26);
        QVERIFY(!compilerProductVersion(kind, "13.0.0"));
        constexpr auto yb = DatabaseKind::YugabyteDb;
        const QString ybRaw = "PostgreSQL 15.12-YB-2026.1.3.0-b0 on aarch64-unknown-linux-gnu";
        const auto ybConfig = compilerServerVersions(yb, DatabaseVersion::Auto, DatabaseVersion::Auto, ybRaw);
        QVERIFY(ybConfig.nativeProductVersion == sc::parseEngineVersion("2026.1.3.0"));
        QCOMPARE(detectVersion(yb, ybRaw), DatabaseVersion::YugabyteCalendar);
        QCOMPARE(detectVersion(yb, "2024.2.1.0"), DatabaseVersion::YugabyteCalendar);
        QCOMPARE(detectVersion(yb, "YB 2.20.1"), DatabaseVersion::Yugabyte2);
        QVERIFY(!compilerProductVersion(yb, "15.12"));
        QVERIFY(!compilerProductVersion(yb, "YB 2x20.1"));
        const auto ybLegacy = compilerServerVersions(yb, DatabaseVersion::Yugabyte2, DatabaseVersion::Auto, ybRaw);
        QVERIFY(ybLegacy.nativeProductVersion == sc::parseEngineVersion("2"));
        const auto explicitFamily = compilerServerVersions(kind, DatabaseVersion::Cockroach25, DatabaseVersion::Cockroach26, raw);
        QVERIFY(explicitFamily.nativeProductVersion == sc::parseEngineVersion("25"));
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "app";
        snapshot->serverVersion = raw;
        snapshot->verified = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        prepareMetadataTypeFacts(*snapshot);
        QVERIFY(snapshot->compilerVersion && snapshot->compilerVersion->release == configured.nativeProductVersion);
        QVERIFY(compilerVersionsWithMetadata({}, kind, "app", snapshot).nativeProductVersion ==
                configured.nativeProductVersion);
        QVERIFY(!compilerVersionsWithMetadata({}, kind, "another", snapshot).nativeProductVersion);
        QVERIFY(compilerVersionsWithMetadata(explicitFamily, kind, "app", snapshot).nativeProductVersion ==
                explicitFamily.nativeProductVersion);
        snapshot->invalidated = true;
        QVERIFY(!compilerVersionsWithMetadata({}, kind, "app", snapshot).nativeProductVersion);

        constexpr auto h2 = DatabaseKind::H2;
        auto oldH2 = compilerServerVersions(h2, DatabaseVersion::Auto, DatabaseVersion::Unknown, "1.4.197 (2018-03-18)");
        QVERIFY(oldH2.nativeProductVersion == sc::parseEngineVersion("1.4.197"));
        snapshot->driver = h2;
        snapshot->serverVersion = "2.3.232 (2024-08-11)";
        snapshot->invalidated = false;
        prepareMetadataTypeFacts(*snapshot);
        QVERIFY(compilerVersionsWithMetadata({}, h2, "app", snapshot).nativeProductVersion ==
                sc::parseEngineVersion("2.3.232"));
        constexpr auto trino = DatabaseKind::Trino;
        snapshot->driver = trino;
        snapshot->serverVersion = "417";
        prepareMetadataTypeFacts(*snapshot);
        QVERIFY(compilerVersionsWithMetadata({}, trino, "app", snapshot).nativeProductVersion ==
                sc::parseEngineVersion("417"));

        const std::pair<DatabaseKind, const char *> nativeVersions[] = {
            {DatabaseKind::Derby, "10.10.2.0"}, {DatabaseKind::Exasol, "8.8.0"}};
        for (const auto &[driver, version] : nativeVersions) {
            snapshot->driver = driver;
            snapshot->serverVersion = QString::fromLatin1(version) + " (test build)";
            prepareMetadataTypeFacts(*snapshot);
            const auto actual = sc::parseEngineVersion(version);
            QVERIFY(compilerServerVersions(driver, DatabaseVersion::Auto, DatabaseVersion::Unknown,
                                            snapshot->serverVersion).nativeProductVersion == actual);
            QVERIFY(compilerVersionsWithMetadata({}, driver, "app", snapshot).nativeProductVersion == actual);
        }
    }

    void cockroachNativePlanDoesNotExecuteSql() {
        using namespace quesail;
        const auto endpoint = qEnvironmentVariableIntValue("QUESAIL_TEST_COCKROACH_PORT");
        if (!endpoint) QSKIP("Set the isolated CockroachDB fixture port to run this integration test");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::CockroachDb;
        profile.host = "127.0.0.1";
        profile.port = endpoint;
        profile.user = "root";
        profile.database = "defaultdb";
        profile.credentialSource = CredentialSource::Passwordless;
        profile.tls = false;
        auto database = connectDatabase(profile);
        const auto cancel = cancellation();
        const auto table = "quesail_plan_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
        struct DropFixture {
            Database &database;
            QString table;
            ~DropFixture() {
                try { database.execute("DROP TABLE IF EXISTS " + table, {}, cancellation()); } catch (...) {}
            }
        } drop{*database, table};
        const auto exec = [&](const QString &sql) { return database->execute(sql, {}, cancel); };
        auto result = exec("CREATE TABLE " + table + " (id INTEGER PRIMARY KEY, old_value INTEGER)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        result = exec("INSERT INTO " + table + " VALUES (1, 9)");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        const auto stamp = exec("SELECT cluster_logical_timestamp()::STRING");
        QVERIFY2(stamp.error.isEmpty() && stamp.rows.size() == 1, qPrintable(stamp.error));
        result = exec("ALTER TABLE " + table + " RENAME COLUMN old_value TO new_value");
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        PlanRequestTrace trace;
        const auto plan = [&](const QString &sql) {
            const auto response = readQueryPlan(profile, sql, {}, cancel, {}, "public", &trace);
            return decodeEstimatedPlan(profile.driver, response);
        };
        const auto historical = plan("SELECT old_value FROM " + table + " AS OF SYSTEM TIME " +
                                     stamp.rows.front().front().toString());
        QVERIFY2(historical.complete, qPrintable(historical.warning));
        QVERIFY(trace.received && trace.commands.front().startsWith("EXPLAIN (PLAN, VERBOSE) SELECT"));
        const auto upsert = plan("UPSERT INTO " + table + " VALUES (1, 100) RETURNING NOTHING");
        QVERIFY2(upsert.complete, qPrintable(upsert.warning));
        QVERIFY(trace.received && trace.commands.front().startsWith("EXPLAIN (PLAN, VERBOSE) UPSERT"));
        const auto unchanged = exec("SELECT new_value FROM " + table + " WHERE id = 1");
        QVERIFY2(unchanged.error.isEmpty() && unchanged.rows.size() == 1, qPrintable(unchanged.error));
        QCOMPARE(unchanged.rows.front().front().toInt(), 9);
    }

    void extendedDriverFixture_data() {
        QTest::addColumn<int>("kindValue");
        QTest::addColumn<QString>("environment");
        using quesail::DatabaseKind;
        QTest::newRow("duckdb") << int(DatabaseKind::DuckDb) << QString("QUESAIL_TEST_DUCKDB_FILE");
        QTest::newRow("clickhouse") << int(DatabaseKind::ClickHouse) << QString("QUESAIL_TEST_CLICKHOUSE_PORT");
        QTest::newRow("mongodb") << int(DatabaseKind::MongoDb) << QString("QUESAIL_TEST_MONGODB_PORT");
        QTest::newRow("cockroachdb") << int(DatabaseKind::CockroachDb) << QString("QUESAIL_TEST_COCKROACH_PORT");
        QTest::newRow("yugabytedb") << int(DatabaseKind::YugabyteDb) << QString("QUESAIL_TEST_YUGABYTE_PORT");
        QTest::newRow("doris") << int(DatabaseKind::Doris) << QString("QUESAIL_TEST_DORIS_PORT");
        QTest::newRow("starrocks") << int(DatabaseKind::StarRocks) << QString("QUESAIL_TEST_STARROCKS_PORT");
        QTest::newRow("opengauss") << int(DatabaseKind::OpenGauss) << QString("QUESAIL_TEST_OPENGAUSS_PORT");
    }

    void extendedDriverFixture() {
        using namespace quesail;
        QFETCH(int, kindValue);
        QFETCH(QString, environment);
        const auto endpoint = qEnvironmentVariable(environment.toLatin1().constData());
        if (endpoint.isEmpty()) QSKIP("Set the isolated fixture endpoint to run this integration test");
        ConnectionProfile profile;
        profile.driver = static_cast<DatabaseKind>(kindValue);
        profile.id = "extended-fixture";
        profile.host = "127.0.0.1";
        profile.port = endpoint.toInt();
        profile.credentialSource = CredentialSource::Passwordless;
        profile.tls = false;
        profile.advanced.readTimeout = 10;
        const bool mongo = profile.driver == DatabaseKind::MongoDb;
        const bool analytical = isAnalyticalMySql(profile.driver);
        const bool openGauss = profile.driver == DatabaseKind::OpenGauss;
        if (!mongo) profile.user = profile.driver == DatabaseKind::ClickHouse ? "default" : "root";
        if (profile.driver == DatabaseKind::DuckDb) profile.database = endpoint;
        else if (mongo || analytical) profile.database = "quesail_fixture";
        else if (profile.driver == DatabaseKind::YugabyteDb) profile.database = profile.user = "yugabyte";
        else if (openGauss) {
            profile.database = "postgres";
            profile.user = qEnvironmentVariable("QUESAIL_TEST_OPENGAUSS_USER");
            profile.password = qEnvironmentVariable("QUESAIL_TEST_OPENGAUSS_PASSWORD");
            profile.jdbcDriverJar = qEnvironmentVariable("QUESAIL_TEST_OPENGAUSS_JAR");
            profile.credentialSource = CredentialSource::Prompt;
            profile.secretsLoaded = true;
        }
        else profile.database = profile.driver == DatabaseKind::CockroachDb ? "defaultdb" : "default";
        if (analytical) {
            auto root = profile;
            root.database.clear();
            try {
                auto db = connectDatabase(root);
                const auto created = db->execute("CREATE DATABASE IF NOT EXISTS quesail_fixture", {}, cancellation());
                QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            } catch (const std::exception& error) {
                QFAIL(error.what());
            }
        }
        QueryService service;
        QSignalSpy tested(&service, &QueryService::connectionTestCompleted);
        QVERIFY(service.testConnection(profile, "fixture"));
        QVERIFY(tested.wait(10000));
        const auto test = tested.takeFirst().at(1).value<QueryOutcome>();
        QVERIFY2(test.result.error.isEmpty(), qPrintable(test.result.error));
        QVERIFY(!test.serverVersion.isEmpty());
        try {
            auto db = connectDatabase(profile);
            const auto token = cancellation();
            if (mongo) {
                const auto inserted = db->execute(R"({"insert":"quesail_check","documents":[{"n":1},{"n":2}]})", {}, token);
                QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
                QCOMPARE(inserted.affectedRows, 2);
                const auto duplicateId = QUuid::createUuid().toString(QUuid::Id128);
                const auto duplicate = db->execute(QString(
                    "{\"insert\":\"quesail_unique\",\"documents\":[{\"_id\":\"%1\"},{\"_id\":\"%1\"}]}")
                    .arg(duplicateId), {}, token);
                QVERIFY(!duplicate.error.isEmpty());
                QCOMPARE(duplicate.affectedRows, 1);
                CatalogNode database;
                database.kind = "database";
                database.database = profile.database;
                const auto collection = loadCatalog(*db, profile, database, token);
                QVERIFY2(collection.error.isEmpty(), qPrintable(collection.error));
                QVERIFY(std::any_of(collection.nodes.begin(),collection.nodes.end(),
                    [](const auto& node) { return node.kind == "mongoCollection" && node.name == "quesail_check"; }));
                const auto docs = db->execute(R"({"find":"quesail_check","batchSize":1,"limit":2})", {}, token);
                QVERIFY2(docs.error.isEmpty(), qPrintable(docs.error));
                QCOMPARE(docs.rows.size(), 2);
                database.kind = "mongoCollection";
                database.object = "quesail_check";
                const auto indexes = loadCatalog(*db, profile, database, token);
                QVERIFY2(indexes.error.isEmpty(), qPrintable(indexes.error));
                QCOMPARE(indexes.nodes.first().name, "_id_");
                QVERIFY(nodeActions(database.kind, true, profile.driver).contains(NodeAction::Preview));
                const auto collectionInfo = db->execute(definitionSql(profile,database), {}, token);
                QVERIFY2(collectionInfo.error.isEmpty(), qPrintable(collectionInfo.error));
                QCOMPARE(collectionInfo.rows.size(), 1);
                QVERIFY(collectionInfo.rows.first().first().toString().contains("quesail_check"));
            } else {
                const auto row = db->execute("SELECT 42 AS n", {}, token);
                QVERIFY2(row.error.isEmpty(), qPrintable(row.error));
                QCOMPARE(row.rows.at(0).at(0).toInt(), 42);
                const bool clickhouse = profile.driver == DatabaseKind::ClickHouse;
                const bool distributed = isDistributedPostgres(profile.driver);
                const QString tableName = distributed ? "quesail_metadata_check" : "quesail_check";
                QString create = "CREATE TABLE IF NOT EXISTS " + tableName +
                    (distributed ? " (id INTEGER PRIMARY KEY)" : " (id INTEGER)");
                if (clickhouse) create += " ENGINE = Memory";
                if (analytical) create += R"( DUPLICATE KEY(id) DISTRIBUTED BY HASH(id) BUCKETS 1 PROPERTIES ("replication_num"="1"))";
                const auto created = db->execute(create, {}, token);
                QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
                if (profile.driver == DatabaseKind::YugabyteDb) {
                    const auto seeded = db->execute("INSERT INTO " + tableName +
                        " VALUES (7) ON CONFLICT DO NOTHING", {}, token);
                    QVERIFY2(seeded.error.isEmpty(), qPrintable(seeded.error));
                    PlanRequestTrace trace;
                    const auto planRows = readQueryPlan(profile,
                        "DELETE FROM " + tableName + " WHERE id = 7", {}, token, {}, "public", &trace);
                    const auto plan = decodeEstimatedPlan(profile.driver, planRows);
                    QVERIFY2(plan.complete, qPrintable(plan.warning));
                    QCOMPARE(plan.nodes.front().operation, QString("ModifyTable"));
                    QVERIFY(trace.received && trace.commands.front().contains("ANALYZE FALSE"));
                    const auto unchanged = db->execute("SELECT id FROM " + tableName + " WHERE id = 7", {}, token);
                    QVERIFY2(unchanged.error.isEmpty() && unchanged.rows.size() == 1, qPrintable(unchanged.error));
                    QCOMPARE(unchanged.rows.front().front().toInt(), 7);
                    QVERIFY(compilerProductVersion(profile.driver, test.serverVersion));
                }
                CatalogNode scope;
                scope.database = profile.database;
                scope.schema = profile.driver == DatabaseKind::DuckDb ? "main" : "public";
                if (openGauss) {
                    const auto current = db->execute("SELECT CURRENT_SCHEMA", {}, token);
                    QVERIFY2(current.error.isEmpty(), qPrintable(current.error));
                    scope.schema = current.rows.value(0).value(0).toString();
                    QVERIFY(!scope.schema.isEmpty());
                }
                scope.kind = "tables";
                const auto tables = loadCatalog(*db, profile, scope, token);
                QVERIFY2(tables.error.isEmpty(), qPrintable(tables.error));
                const auto table = std::find_if(tables.nodes.begin(), tables.nodes.end(),
                    [&](const auto& node) { return node.name == tableName; });
                QVERIFY(table != tables.nodes.end());
                const auto actions = nodeActions(table->kind, true, profile.driver);
                QVERIFY(actions.contains(NodeAction::Preview));
                QVERIFY(actions.contains(NodeAction::Definition));
                const auto preview = db->execute(previewSql(profile,*table), {}, token);
                QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
                const auto definition = db->execute(definitionSql(profile,*table), {}, token);
                QVERIFY2(definition.error.isEmpty(), qPrintable(definition.error));
                QVERIFY(!definition.rows.isEmpty());
                if (profile.driver == DatabaseKind::DuckDb)
                    QVERIFY(definition.rows.first().first().toString().startsWith("CREATE TABLE"));
                auto columns = *table;
                columns.kind = "columns";
                const auto fields = loadCatalog(*db, profile, columns, token);
                QVERIFY2(fields.error.isEmpty(), qPrintable(fields.error));
                QVERIFY(!fields.nodes.isEmpty());
                QCOMPARE(fields.nodes.first().name, "id");
                auto indexFolder = *table;
                indexFolder.kind = "indexes";
                if (!clickhouse && !analytical && !distributed) {
                    const auto index = db->execute("CREATE INDEX IF NOT EXISTS quesail_idx ON " +
                        tableQualifiedName(profile,*table) + " (id)", {}, token);
                    QVERIFY2(index.error.isEmpty(), qPrintable(index.error));
                }
                const auto indexes = loadCatalog(*db, profile, indexFolder, token);
                QVERIFY2(indexes.error.isEmpty(), qPrintable(indexes.error));
                if (!clickhouse && !analytical) {
                    const auto index = std::find_if(indexes.nodes.cbegin(), indexes.nodes.cend(),
                        [&](const auto& node) { return node.name == (distributed ? tableName + "_pkey" : QString("quesail_idx")); });
                    QVERIFY(index != indexes.nodes.cend());
                    const auto indexDdl = db->execute(definitionSql(profile,*index), {}, token);
                    QVERIFY2(indexDdl.error.isEmpty(), qPrintable(indexDdl.error));
                    QVERIFY(!indexDdl.rows.isEmpty());
                }
                if (supportsNamespace(profile.driver, NamespaceKind::Schema)) {
                    NamespaceDraft draft;
                    draft.kind = NamespaceKind::Schema;
                    draft.name = "quesail_namespace_check";
                    const auto namespaceResult = createNamespace(profile, draft, token);
                    QVERIFY2(namespaceResult.applied, qPrintable(namespaceResult.error));
                    const auto removed = dropNamespace(profile, draft.kind, draft.name, token);
                    QVERIFY2(removed.applied, qPrintable(removed.error));
                } else if (clickhouse || analytical) {
                    NamespaceDraft draft;
                    draft.kind = NamespaceKind::Database;
                    draft.name = "quesail_namespace_check";
                    const auto namespaceResult = createNamespace(profile,draft,token);
                    QVERIFY2(namespaceResult.applied,qPrintable(namespaceResult.error));
                    CatalogNode database;
                    database.kind = "database";
                    database.database = draft.name;
                    const auto properties = db->execute(definitionSql(profile,database),{},token);
                    QVERIFY2(properties.error.isEmpty(),qPrintable(properties.error));
                    QCOMPARE(properties.rows.size(),1);
                    const auto removed = dropNamespace(profile,draft.kind,draft.name,token);
                    QVERIFY2(removed.applied,qPrintable(removed.error));
                }
                if (distributed) {
                    auto constraintsFolder = *table;
                    constraintsFolder.kind = "constraints";
                    const auto constraints = loadCatalog(*db,profile,constraintsFolder,token);
                    QVERIFY2(constraints.error.isEmpty(),qPrintable(constraints.error));
                    QVERIFY(!constraints.nodes.isEmpty());
                    const auto constraint = db->execute(definitionSql(profile,constraints.nodes.first()),{},token);
                    QVERIFY2(constraint.error.isEmpty(),qPrintable(constraint.error));
                    QVERIFY(!constraint.rows.isEmpty());
                    const auto setup = db->execute("CREATE TABLE IF NOT EXISTS quesail_edit_check (id INTEGER PRIMARY KEY, n INTEGER)", {}, token);
                    QVERIFY2(setup.error.isEmpty(), qPrintable(setup.error));
                    QVERIFY(db->execute("INSERT INTO quesail_edit_check VALUES (1, 2) ON CONFLICT (id) DO UPDATE SET n=2", {}, token).error.isEmpty());
                    DataPageRequest request;
                    request.node = *table;
                    request.node.object = request.node.name = "quesail_edit_check";
                    const auto page = readDataPage(profile,request,token);
                    QVERIFY2(page.error.isEmpty() && page.editable, qPrintable(page.error + page.readOnlyReason));
                    DataRowChange edit;
                    edit.state = DataRowState::Modified;
                    edit.values = edit.original = page.result.rows.first();
                    edit.values[1] = 9;
                    edit.touched.insert(1);
                    const auto saved = commitDataChanges(profile,page.schema,{edit},token);
                    QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));
                    QCOMPARE(saved.updated,1);
                    const auto stale = commitDataChanges(profile,page.schema,{edit},token);
                    QVERIFY(!stale.error.isEmpty());
                    QVERIFY(stale.rolledBack);
                    QVERIFY(db->execute("DROP TABLE quesail_edit_check", {}, token).error.isEmpty());
                }
            }
            const auto catalog = loadCatalog(*db, profile, {}, token);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            QVERIFY(!catalog.nodes.isEmpty());
            QSignalSpy completed(&service, &QueryService::completed);
            QVERIFY(service.run(profile, mongo ? mongoCatalogCommand("find", "quesail_check") : "SELECT 42 AS n", {}));
            QVERIFY(completed.wait(10000));
            const auto outcome = completed.takeFirst().at(0).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
            QVERIFY(!outcome.result.rows.isEmpty());
            QueryExecutionOptions options;
            options.explain = true;
            QVERIFY(service.run(profile, mongo ? mongoCatalogCommand("find", "quesail_check") :
                "SELECT 42 AS n", {}, options));
            QVERIFY(completed.wait(10000));
            const auto explained = completed.takeFirst().at(0).value<QueryOutcome>();
            QVERIFY2(explained.result.error.isEmpty(), qPrintable(explained.result.error));
            QVERIFY(explained.estimatedPlan.request.issued && explained.estimatedPlan.request.received);
            QVERIFY2(explained.estimatedPlan.complete, qPrintable(explained.estimatedPlan.warning +
                "\n" + QString::fromUtf8(explained.estimatedPlan.raw).left(1200)));
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void driverReleaseAssetsRequireExactVersionPlatformAndDigest() {
        using namespace quesail;
        const auto jar = driverDownload(DriverPackage::H2);
        QCOMPARE(jar.url.host(), "repo.maven.apache.org");
        QCOMPARE(jar.sha256.size(), 32);
        const auto oracleJar = driverDownload(DriverPackage::Oracle);
        QCOMPARE(oracleJar.asset, QString("ojdbc11-23.26.4.0.0.jar"));
        QCOMPARE(oracleJar.url.host(), "repo.maven.apache.org");
        QCOMPARE(oracleJar.sha256.size(), 32);
        const auto sqlServerJar = driverDownload(DriverPackage::SqlServer);
        QCOMPARE(sqlServerJar.asset, QString("mssql-jdbc-13.6.3.jre11.jar"));
        QCOMPARE(sqlServerJar.url.host(), "repo.maven.apache.org");
        QCOMPARE(sqlServerJar.sha256.size(), 32);
        const auto archive = driverDownload(DriverPackage::Java);
        if (archive.asset.isEmpty()) return;
        const auto tag = QStringLiteral("v") + quesail::versionString();
        const auto url = "https://github.com/duhbbx/Quesail/releases/download/" + tag + '/' + archive.asset;
        const auto parse = [&](QString assetUrl, QString digest, qint64 bytes, bool draft = false) {
            const auto item = QJsonObject{{"name",archive.asset},{"state","uploaded"},{"size",double(bytes)},
                                          {"digest",digest},{"browser_download_url",assetUrl}};
            const auto release = QJsonObject{{"tag_name",tag},{"draft",draft},{"assets",QJsonArray{item}}};
            return githubDriverAsset(archive, QJsonDocument(release).toJson(QJsonDocument::Compact));
        };
        const auto hash = "sha256:" + QString(64, '1');
        const auto found = parse(url, hash, 1024);
        QCOMPARE(found.url, QUrl(url));
        QCOMPARE(found.maxBytes, 1024);
        QCOMPARE(found.sha256.size(), 32);
        QVERIFY(parse("https://example.org/package", hash, 1024).url.isEmpty());
        QVERIFY(parse(url, "unchecked", 1024).url.isEmpty());
        QVERIFY(parse(url, hash, archive.maxBytes + 1).url.isEmpty());
        QVERIFY(parse(url, hash, 1024, true).url.isEmpty());
        QVERIFY(quesail::versionString().startsWith(quesail::coreVersionString()));
        QVERIFY(QRegularExpression(QStringLiteral("^[0-9]+\\.[0-9]+\\.[0-9]+$"))
                    .match(quesail::coreVersionString()).hasMatch());
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.60.32"), QStringLiteral("0.61.0-dev")) < 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.61.0-dev"), QStringLiteral("0.61.0")) < 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.61.0-beta.1"), QStringLiteral("0.61.0-beta.2")) < 0);
        QVERIFY(quesail::compareSemVer(QStringLiteral("0.61.0-beta.1"), QStringLiteral("0.61.0")) < 0);

        for (const auto pkg : {
                 DriverPackage::OceanBaseOracle, DriverPackage::Firebird, DriverPackage::Ignite3,
                 DriverPackage::IoTDb, DriverPackage::PostgreSql, DriverPackage::YashanDb, DriverPackage::GBase8s,
                 DriverPackage::XuguDb, DriverPackage::H2Legacy, DriverPackage::HsqlDb,
                 DriverPackage::Derby, DriverPackage::Informix, DriverPackage::DatabricksSql,
                 DriverPackage::SapHana, DriverPackage::Teradata, DriverPackage::Vertica,
                 DriverPackage::Exasol, DriverPackage::Snowflake, DriverPackage::Redshift,
                 DriverPackage::Kyuubi, DriverPackage::Dremio, DriverPackage::Phoenix,
                 DriverPackage::Kylin,
             }) {
            const auto spec = driverDownload(pkg);
            QVERIFY2(!spec.asset.isEmpty(), qPrintable(driverPackageKey(pkg)));
            QCOMPARE(spec.url.host(), QStringLiteral("repo.maven.apache.org"));
            QCOMPARE(spec.sha256.size(), 32);
            QVERIFY(!spec.archive);
        }
        {
            const auto pg = driverDownload(DriverPackage::PostgreSql);
            QCOMPARE(pg.asset, QStringLiteral("postgresql-42.7.5.jar"));
            QCOMPARE(pg.sha256.size(), 32);
            QVERIFY(!pg.archive);
            QVERIFY(quesail::hasNativeDriverCompiled(DatabaseKind::SQLite));
            if (quesail::hasNativeDriverCompiled(DatabaseKind::PostgreSQL)) {
                QVERIFY(!quesail::managedPackageForDriver(DatabaseKind::PostgreSQL).has_value());
            } else {
                QCOMPARE(quesail::managedPackageForDriver(DatabaseKind::PostgreSQL),
                         std::optional<DriverPackage>(DriverPackage::PostgreSql));
            }
        }
        {
            const auto impala = driverDownload(DriverPackage::Impala);
            QCOMPARE(impala.asset, QStringLiteral("ImpalaJDBC42-2.6.26.1031.jar"));
            QCOMPARE(impala.url.host(), QStringLiteral("repository.cloudera.com"));
            QCOMPARE(impala.sha256.size(), 32);
            QVERIFY(!impala.archive);
        }
        for (const auto workerPkg : {
                 DriverPackage::MongoWorker, DriverPackage::CassandraWorker,
                 DriverPackage::KafkaWorker, DriverPackage::ZooKeeperWorker,
                 DriverPackage::DuckDbWorker, DriverPackage::NebulaWorker, DriverPackage::ServiceBusWorker,
             }) {
            const auto spec = driverDownload(workerPkg);
            if (!packagePlatform().isEmpty() && packagePlatform() != QStringLiteral("windows7-x86_64")) {
                QVERIFY(spec.archive);
                QVERIFY(spec.asset.contains(QStringLiteral("-Worker-")));
            }
        }

        // Custom Maven mirror rewrites host while keeping exact digest and asset name.
        QTemporaryDir settingsDir;
        QVERIFY(settingsDir.isValid());
        const auto savedOrg = QCoreApplication::organizationName();
        const auto savedFormat = QSettings::defaultFormat();
        const auto restoreSettings = qScopeGuard([&] {
            QCoreApplication::setOrganizationName(savedOrg);
            QSettings::setDefaultFormat(savedFormat);
        });
        QCoreApplication::setOrganizationName(QStringLiteral("Quesail-DriverPackages-Core-Test"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        const auto savedMirror = customMavenMirrorUrl();
        const auto restoreMirror = qScopeGuard([&] { saveCustomMavenMirrorUrl(savedMirror); });
        QString mirrorErr;
        QVERIFY(!saveCustomMavenMirrorUrl(QStringLiteral("ftp://example.org/repo"), &mirrorErr));
        QVERIFY(saveCustomMavenMirrorUrl(QStringLiteral("https://maven.aliyun.com/repository/public"), &mirrorErr));
        const auto mirrored = driverDownload(DriverPackage::YashanDb);
        QCOMPARE(mirrored.url.host(), QStringLiteral("maven.aliyun.com"));
        QCOMPARE(mirrored.sha256, driverDownload(DriverPackage::YashanDb).sha256);
        QCOMPARE(driverDownload(DriverPackage::Impala).url.host(), QStringLiteral("repository.cloudera.com"));
        QVERIFY(saveCustomMavenMirrorUrl(QString{}));

        // Vendor JAR import stores atomically under components/vendor-jdbc/<kind>/ and replaces prior JAR.
        const bool wasTestMode = QStandardPaths::isTestModeEnabled();
        const auto restoreTestMode = qScopeGuard([&] { QStandardPaths::setTestModeEnabled(wasTestMode); });
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        QDir().rmpath(QDir(driverPackagesDirectory()).filePath(QStringLiteral("vendor-jdbc/oscar")));
        const QString badJar = tempDir.filePath(QStringLiteral("bad.jar"));
        {
            QFile f(badJar);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("NOTZIP");
        }
        QString importErr;
        QVERIFY(!installLocalJdbcJar(DatabaseKind::Oscar, badJar, &importErr));

        const QString jarOne = tempDir.filePath(QStringLiteral("oscar-1.0.jar"));
        const QString jarTwo = tempDir.filePath(QStringLiteral("oscar-2.0.jar"));
        for (const auto &p : {jarOne, jarTwo}) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("PK\x03\x04dummy");
        }
        QVERIFY(installLocalJdbcJar(DatabaseKind::Oscar, jarOne, &importErr));
        QVERIFY(customManagedJdbcJar(DatabaseKind::Oscar).endsWith(QStringLiteral("oscar-1.0.jar")));
        QVERIFY(installLocalJdbcJar(DatabaseKind::Oscar, jarTwo, &importErr));
        QVERIFY(customManagedJdbcJar(DatabaseKind::Oscar).endsWith(QStringLiteral("oscar-2.0.jar")));

        // None of the 14 extended drivers may claim to be compiled-out / unavailable in the registry.
        const auto registry = driverRegistry();
        for (const auto kind : {
                 DatabaseKind::MongoDb, DatabaseKind::DocumentDb, DatabaseKind::ClickHouse,
                 DatabaseKind::Tdengine, DatabaseKind::Nats, DatabaseKind::OceanBaseOracle,
                 DatabaseKind::Firebird, DatabaseKind::Ignite3, DatabaseKind::IoTDb,
                 DatabaseKind::Cassandra, DatabaseKind::ScyllaDb, DatabaseKind::Kafka,
                 DatabaseKind::ZooKeeper, DatabaseKind::DuckDb,
             }) {
            const auto it = std::find_if(registry.cbegin(), registry.cend(),
                                         [kind](const DriverInfo &d) { return d.id == kind; });
            QVERIFY(it != registry.cend());
            QVERIFY2(it->status != QStringLiteral("此构建未包含适配器"),
                     qPrintable(it->name + QLatin1String(": ") + it->status));
        }
    }

    void redisCommandsAndNativeFixture() {
        using namespace quesail;
        const auto binary = QByteArray::fromHex("00ff0a22205c");
        const auto command = parseRedisCommand("SET key " + quoteRedisArgument(binary));
        QVERIFY2(command.error.isEmpty(), qPrintable(command.error));
        QCOMPARE(command.arguments.at(2), binary);
        QVERIFY(!parseRedisCommand("GET").error.isEmpty());
        QVERIFY(!parseRedisCommand("GET \"unterminated").error.isEmpty());
        QVERIFY(parseRedisCommand("# test comment").arguments.isEmpty());
        const auto port = qEnvironmentVariableIntValue("QUESAIL_REDIS_TEST_PORT");
        if (!port) return;
        try {
            ConnectionProfile profile;
            profile.driver = DatabaseKind::Redis;
            profile.tls = false;
            profile.id = "redis-fixture";
            profile.host = "127.0.0.1";
            profile.port = port;
            profile.database = "2";
            profile.credentialSource = CredentialSource::Passwordless;
            auto db = connectDatabase(profile);
            const auto token = cancellation();
            QVERIFY(versionBelongsTo(detectVersion(profile.driver, db->serverVersion()), profile.driver));
            const auto key = QByteArray("key ") + binary;
            const auto turnedOn = db->execute("SET " + quoteRedisArgument(key) + " hello", {}, token);
            QVERIFY2(turnedOn.error.isEmpty(), qPrintable(turnedOn.error));
            CatalogNode folder;
            folder.kind = "redisKeys";
            const auto keys = loadCatalog(*db, profile, folder, token);
            QCOMPARE(keys.nodes.size(), 1);
            QCOMPARE(QByteArray::fromBase64(keys.nodes.first().key.toLatin1()), key);
            const auto preview = db->redisPreview(key, {}, token);
            QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
            QCOMPARE(preview.rows.first().last().toString(), "hello");
            QVERIFY(db->execute("HGET " + quoteRedisArgument(key) + " field", {}, token).error.contains("WRONGTYPE"));
            QueryService service;
            QSignalSpy completed(&service, &QueryService::completed);
            QVERIFY(service.run(profile, "PING\nGET " + quoteRedisArgument(key), {}));
            QVERIFY(completed.wait(5000));
            const auto outcome = completed.takeFirst().at(0).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
            QCOMPARE(outcome.results.size(), 2);
            QCOMPARE(outcome.results.first().rows.first().last().toString(), "PONG");
            const QuerySafetyPolicy policy;
            auto reset = inspectQuerySafety(DatabaseKind::Redis, "FLUSHDB", policy);
            QCOMPARE(reset.size(), 1);
            measureQueryImpact(profile, {}, policy, {}, reset, token);
            QCOMPARE(reset.front().impact.status, ImpactStatus::Measured);
            QCOMPARE(reset.front().impact.matched, 1);
            QVERIFY(requiresQueryConfirmation(reset.front(), policy));
            auto all = inspectQuerySafety(DatabaseKind::Redis, "FLUSHALL", policy);
            measureQueryImpact(profile, {}, policy, {}, all, token);
            QCOMPARE(all.front().impact.status, ImpactStatus::Measured);
            QCOMPARE(all.front().impact.matched, 1);
            QCOMPARE(db->execute("GET " + quoteRedisArgument(key), {}, token).rows.front().back().toString(), "hello");
            auto second=profile;second.database="5";auto other=connectDatabase(second);
            QVERIFY(other->execute("SET owned_search hello",{},token).error.isEmpty());
            DatabaseSearchRequest search{{},"hello",DatabaseSearchScope::Data};
            const auto found=searchDatabaseObjects(profile,{},search,{},true,token);
            QSet<QString> databases;for(const auto& hit:found.hits)databases.insert(hit.node.database);
            QVERIFY(databases.contains("2"));QVERIFY(databases.contains("5"));
            search.scope=DatabaseSearchScope::ObjectNames;search.text="owned_search";
            const auto names=searchDatabaseObjects(profile,"5",search,{},true,token);
            QCOMPARE(names.hits.size(),1);QCOMPARE(names.hits.front().node.database,QString("5"));
            search.scope = DatabaseSearchScope::Data;
            search.mode = DatabaseSearchMode::Regex;
            search.text = "^h[eE]l{2}o$";
            const auto values = searchDatabaseObjects(profile, "5", search, {}, true, token);
            QCOMPARE(values.hits.size(), 1);
            QCOMPARE(values.hits.front().node.name, QString("owned_search"));
            for (const auto& command : {"RPUSH owned_list fixture_payload", "HSET owned_hash field fixture_payload",
                                        "SADD owned_set fixture_payload", "ZADD owned_zset 5 fixture_payload"})
                QVERIFY(other->execute(command, {}, token).error.isEmpty());
            search.text = "^fixture_.*$";
            const auto collections = searchDatabaseObjects(profile, "5", search, {}, true, token);
            QSet<QString> matchedKeys;
            for (const auto& hit : collections.hits) matchedKeys.insert(hit.node.name);
            QCOMPARE(matchedKeys, QSet<QString>({"owned_list", "owned_hash", "owned_set", "owned_zset"}));
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void bulkTablesClearCyclesAndDropOnlyAfterRechecking() {
        using namespace quesail;
        QTemporaryDir temp;
        ConnectionProfile profile;
        profile.id="owned-bulk-tables";
        profile.database=temp.filePath("bulk.sqlite");
        {QFile file(profile.database); QVERIFY(file.open(QIODevice::WriteOnly));}
        const auto token=cancellation();
        auto db=connectDatabase(profile);
        for (const auto& sql:QStringList{
            "CREATE TABLE alpha(id INTEGER PRIMARY KEY, beta_id INT REFERENCES beta(id) ON DELETE RESTRICT)",
            "CREATE TABLE beta(id INTEGER PRIMARY KEY, alpha_id INT REFERENCES alpha(id))",
            "INSERT INTO alpha VALUES(1,NULL)",
            "INSERT INTO beta VALUES(1,1)",
            "UPDATE alpha SET beta_id=1",
            "CREATE VIEW keep_view AS SELECT 1 AS id"})
            QVERIFY2(db->execute(sql,{},token).error.isEmpty(),qPrintable(sql));
        CatalogNode scope;
        scope.kind="database";
        scope.database=scope.schema="main";
        const auto before=inspectBulkTables(profile,scope,token);
        QCOMPARE(before.tables.size(),2);
        QCOMPARE(before.references.size(),2);

        CatalogNode one=before.tables.front();
        const auto single=planBulkTables(profile,inspectBulkTables(profile,one,token),BulkTableAction::DeleteRows);
        QVERIFY(!single.blockers.isEmpty());
        QVERIFY(single.blockers.join(' ').contains("beta"));
        const auto clear=planBulkTables(profile,before,BulkTableAction::DeleteRows);
        QVERIFY2(clear.blockers.isEmpty(),qPrintable(clear.blockers.join('\n')));
        QVERIFY(clear.statements.contains("PRAGMA defer_foreign_keys=ON"));

        QVERIFY(db->execute("CREATE TABLE changed_target(id INT)",{},token).error.isEmpty());
        const auto changed=executeBulkTablePlan(profile,scope,clear,{token,{}});
        QVERIFY(changed.error.contains("已变化"));
        QCOMPARE(db->execute("SELECT COUNT(*) FROM alpha",{},token).rows[0][0].toInt(),1);
        QVERIFY(db->execute("DROP TABLE changed_target",{},token).error.isEmpty());

        const auto cleared=executeBulkTablePlan(profile,scope,clear,{token,{}});
        QVERIFY2(cleared.error.isEmpty(),qPrintable(cleared.error));
        QCOMPARE(cleared.completed.size(),2);
        QCOMPARE(db->execute("SELECT COUNT(*) FROM alpha",{},token).rows[0][0].toInt(),0);
        QCOMPARE(db->execute("SELECT COUNT(*) FROM beta",{},token).rows[0][0].toInt(),0);
        const auto invalid=db->execute("INSERT INTO alpha VALUES(2,999)",{},token);
        QVERIFY(!invalid.error.isEmpty());
        const auto drop=planBulkTables(profile,inspectBulkTables(profile,scope,token),BulkTableAction::Drop);
        const auto dropped=executeBulkTablePlan(profile,scope,drop,{token,{}});
        QVERIFY2(dropped.error.isEmpty(),qPrintable(dropped.error));
        QCOMPARE(dropped.completed.size(),2);
        QCOMPARE(db->execute("SELECT id FROM keep_view",{},token).rows[0][0].toInt(),1);
        QVERIFY(inspectBulkTables(profile,scope,token).tables.isEmpty());
    }

    void databaseSearchMatchesLiteralTextAndCountsEachRecordOnce() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.name = "owned";
        profile.database = directory.filePath("owned.sqlite");
        const auto cancel = cancellation();
        {
            NamespaceDraft draft;
            draft.filePath = profile.database;
            QVERIFY(createNamespace(profile, draft, cancel).applied);
            auto db = connectDatabase(profile);
            const auto setup = db->execute("CREATE TABLE owned(a TEXT, b TEXT, hidden BLOB)", {}, cancel);
            QVERIFY2(setup.error.isEmpty(), qPrintable(setup.error));
            const auto inserted = db->execute(
                "INSERT INTO owned VALUES ('100%_test', '100%_test', NULL), ('no match', 'other', X'313030255F'), "
                "('100AAAtest', NULL, NULL)", {}, cancel);
            QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
        }
        DatabaseSearchRequest request;
        request.text = "%_";
        request.scope = DatabaseSearchScope::Data;
        auto result = searchDatabase(profile, request, cancel);
        QCOMPARE(result.scanned, 1);
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(result.hits.front().node.object, QString("owned"));
        QCOMPARE(result.hits.front().matches, 1);
        QVERIFY(!result.hits.front().previewSql.isEmpty());
        request.scope = DatabaseSearchScope::ObjectNames;
        request.mode = DatabaseSearchMode::Exact;
        request.text = "owned";
        result = searchDatabase(profile, request, cancel);
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(result.hits.front().matches, 1);
        const auto dictionary = loadDatabaseDictionary(profile, {}, cancel);
        QVERIFY(databaseDictionaryHtml(dictionary, cancel).contains("BLOB"));
        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::SQLite, false));
        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::PostgreSQL, true));
    }

    void damengErReverseUsesCatalogInsteadOfSqliteGlob() {
        using namespace quesail;
        class DamengErDatabase final : public Database {
        public:
            QStringList executedSql;
            QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
                return executeBound(sql, {}, limits, cancel);
            }
            QueryResult executeBound(const QString &sql, const QVector<QVariant> &, QueryLimits,
                                     const Cancellation &) override {
                executedSql << sql;
                QueryResult res;
                if (sql.contains("SF_GET_SCHEMA_NAME_BY_ID", Qt::CaseInsensitive)) {
                    res.rows = {{"test"}};
                } else if (sql.contains("all_objects", Qt::CaseInsensitive) && sql.contains("'TABLE'")) {
                    res.rows = sql.contains("IN ('TABLE','VIEW')") ? QVector<QVector<QVariant>>{{"orders", 0, QVariant{}, "订单表"}, {"orders_v", 1, QVariant{}, "订单视图"}} : QVector<QVector<QVariant>>{{"orders", 0, QVariant{}, "订单表"}};
                } else if (sql.contains("all_objects", Qt::CaseInsensitive) && sql.contains("'VIEW'")) {
                    res.rows = {{"orders_v", 1, QVariant{}, "订单视图"}};
                } else if (sql.contains("DBMS_METADATA.GET_DDL", Qt::CaseInsensitive)) {
                    res.rows = {{"CREATE TABLE \"test\".\"orders\" (\"id\" INT);"}};
                } else if (sql.contains("SYS.ALL_TABLES", Qt::CaseInsensitive)) {
                    res.rows = {{"MAIN", "NO"}};
                } else if (sql.contains("SYS.ALL_TAB_COMMENTS", Qt::CaseInsensitive)) {
                    res.rows = {{"订单表"}};
                } else if (sql.contains("SYS.VSYSCOLUMNCOMMENTS", Qt::CaseInsensitive)) {
                    res.rows = {{"id", "主键"}, {"title", "标题"}};
                } else if (sql.contains("SYS.ALL_TAB_COLUMNS", Qt::CaseInsensitive)) {
                    res.rows = sql.contains("IN (", Qt::CaseInsensitive) ? QVector<QVector<QVariant>>{{"orders", "id", "INTEGER", 0, QVariant{}, 1, "", "", 0, "主键", "", "PK_ORDERS"}, {"orders", "title", "VARCHAR(64)", 1, QVariant{}, QVariant{}, "", "", 0, "标题", "", ""}, {"orders_v", "id", "INTEGER", 0, QVariant{}, QVariant{}, "", "", 0, "", "", ""}} : QVector<QVector<QVariant>>{{"title", "VARCHAR", "B", 64, 64, "标题"}};
                }
                return res;
            }
            QueryResult jdbcMetadata(JdbcMetadata kind, const QString &, const QString &table,
                                     QueryLimits, const Cancellation &) override {
                QueryResult res;
                if (kind == JdbcMetadata::Columns) {
                    res.columns = {"COLUMN_NAME", "TYPE_NAME", "DATA_TYPE", "NULLABLE"};
                    res.rows = table == "orders_v"
                        ? QVector<QVector<QVariant>>{{"id", "INTEGER", 4, 0}}
                        : QVector<QVector<QVariant>>{{"id", "INTEGER", 4, 0}, {"title", "VARCHAR", 12, 1}};
                } else if (kind == JdbcMetadata::PrimaryKeys) {
                    res.columns = {"COLUMN_NAME", "KEY_SEQ", "PK_NAME"};
                    if (table == "orders")
                        res.rows = {{"id", 1, "PK_ORDERS"}};
                }
                return res;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "8.1.3.162"; }
        };

        DamengErDatabase db;
        ConnectionProfile profile;
        profile.id = "dm-er-test";
        profile.name = "skylerx-dm8";
        profile.driver = DatabaseKind::Dameng;
        const auto cancel = cancellation();

        er::ImportOptions scoped;
        scoped.schema = "test";
        scoped.includeViews = true;
        const auto imported = er::reverse(db, profile, scoped, cancel).project;
        QCOMPARE(imported.schema, QString("test"));
        QCOMPARE(imported.entities.size(), 2);
        QCOMPARE(imported.entities[0].table.node.object, QString("orders"));
        QCOMPARE(imported.entities[0].table.comment, QString("订单表"));
        QCOMPARE(imported.entities[0].table.columns.size(), 2);
        QCOMPARE(imported.entities[1].table.node.object, QString("orders_v"));

        for (const QString &sql : std::as_const(db.executedSql)) {
            QVERIFY2(!sql.contains("GLOB", Qt::CaseInsensitive), qPrintable(sql));
            QVERIFY2(!sql.contains("sqlite_schema", Qt::CaseInsensitive), qPrintable(sql));
        }

        db.executedSql.clear();
        er::ImportOptions implicit;
        implicit.includeViews = false;
        const auto implicitImported = er::reverse(db, profile, implicit, cancel).project;
        QCOMPARE(implicitImported.schema, QString("test"));
        QCOMPARE(implicitImported.entities.size(), 1);
        QVERIFY(std::any_of(db.executedSql.cbegin(), db.executedSql.cend(), [](const QString &s) {
            return s.contains("SF_GET_SCHEMA_NAME_BY_ID", Qt::CaseInsensitive);
        }));
        for (const QString &sql : std::as_const(db.executedSql)) {
            QVERIFY2(!sql.contains("GLOB", Qt::CaseInsensitive), qPrintable(sql));
            QVERIFY2(!sql.contains("sqlite_schema", Qt::CaseInsensitive), qPrintable(sql));
        }
    }

    void mongoSearchCoversDatabasesNestedFieldsAndLiteralValues() {
        using namespace quesail;
        const auto port=qEnvironmentVariableIntValue("QUESAIL_SEARCH_TEST_MONGODB_PORT");
        if(!port||!availableDrivers().contains(DatabaseKind::MongoDb))QSKIP("Set QUESAIL_SEARCH_TEST_MONGODB_PORT for a disposable MongoDB fixture");
        ConnectionProfile profile;profile.id="owned-mongo-search";profile.driver=DatabaseKind::MongoDb;
        profile.host="127.0.0.1";profile.port=port;profile.tls=false;profile.credentialSource=CredentialSource::Passwordless;
        const auto token=cancellation();
        for(const auto& database:{QString("owned_search_first"),QString("owned_search_second")}) {
            auto target=profile;target.database=database;auto db=connectDatabase(target);
            const auto result=db->execute("{\"insert\":\"items\",\"documents\":[{\"nested\":{\"special_field\":\"literal%_needle\"}},{\"value\":\"other\"}]}",{},token);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
        }
        DatabaseSearchRequest request{{},"%_needle",DatabaseSearchScope::Data};
        auto result=searchDatabaseObjects(profile,{},request,{},true,token);
        QCOMPARE(result.hits.size(),2);for(const auto& hit:result.hits){QCOMPARE(hit.matches,1);QVERIFY(!hit.previewSql.isEmpty());}
        request.scope=DatabaseSearchScope::ObjectNames;request.text="special_field";
        result=searchDatabaseObjects(profile,"owned_search_second",request,{},true,token);
        QCOMPARE(result.hits.size(),1);QCOMPARE(result.hits.front().node.database,QString("owned_search_second"));
    }

    void databaseSearchFindsStoredCodeAndIgnoresRelationDefinitions() {
        using namespace quesail;
        QTemporaryDir temp;
        ConnectionProfile profile; profile.id="owned-all-search"; profile.name="Owned";
        profile.database=temp.filePath("fixture.sqlite");
        { QFile file(profile.database); QVERIFY(file.open(QIODevice::WriteOnly)); }
        const auto token=cancellation(); auto db=connectDatabase(profile);
        for (const auto& sql : QStringList{
            "CREATE TABLE items(id INTEGER, special_field TEXT, other TEXT)",
            "INSERT INTO items VALUES(1,'100%_needle','100%_needle'),(2,'100AAneedle',NULL)",
            "CREATE VIEW item_view AS SELECT 'trigger_marker' AS marker",
            "CREATE TRIGGER item_trigger AFTER INSERT ON items BEGIN SELECT 'trigger_marker'; END"})
            QVERIFY2(db->executeDefinition(sql,{},token).error.isEmpty(),qPrintable(sql));
        DatabaseSearchRequest request; QCOMPARE(request.scope,DatabaseSearchScopes(DatabaseSearchScope::All));
        request.text="%_needle";
        auto result=searchDatabaseObjects(profile,{},request,temp.filePath("cache.sqlite"),true,token);
        auto item=std::find_if(result.hits.cbegin(),result.hits.cend(),[](const auto& hit){return hit.node.object=="items";});
        QVERIFY(item!=result.hits.cend()); QCOMPARE(item->matches,1); QVERIFY(item->matchedIn.contains("数据"));
        QVERIFY2(db->execute(item->previewSql,{},token).error.isEmpty(),qPrintable(item->previewSql));
        request.text="special_field";
        result=searchDatabase(profile,request,token);
        item=std::find_if(result.hits.cbegin(),result.hits.cend(),[](const auto& hit){return hit.node.object=="items";});
        QVERIFY(item != result.hits.cend());
        QCOMPARE(item->matchedIn, QString("名称 / 字段"));
        QCOMPARE(item->matches, 1);
        request.scope=DatabaseSearchScope::ObjectDefinitions; request.text="trigger_marker";
        result=searchDatabaseObjects(profile,{},request,temp.filePath("cache.sqlite"),false,token);
        QCOMPARE(result.hits.size(),1); QCOMPARE(result.hits.front().node.kind,QString("trigger"));
        request.scope=DatabaseSearchScope::Data;
        result = searchDatabase(profile, request, token);
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(result.hits.front().node.kind, QString("view"));
        QCOMPARE(result.hits.front().matchedIn, QString("数据"));
        request.scope=DatabaseSearchScope::ObjectNames;
        request.mode=DatabaseSearchMode::Regex;
        request.text="^item_(view|trigger)$";
        result=searchDatabase(profile,request,token);
        QCOMPARE(result.hits.size(),2);
        for (const auto& hit : result.hits)
            QCOMPARE(hit.nameHighlights, SearchHighlightRanges({{0, int(hit.node.name.size())}}));
        request.text="(?=view$)";
        result=searchDatabase(profile,request,token);
        QCOMPARE(result.hits.size(),1);
        QCOMPARE(result.hits.front().node.name,QString("item_view"));

        // Case-sensitive vs case-insensitive search across match modes and SQL data.
        request.scope = DatabaseSearchScope::ObjectNames;
        request.mode = DatabaseSearchMode::Contains;
        request.text = "ITEMS";
        request.caseSensitive = false;
        QCOMPARE(searchDatabase(profile, request, token).hits.size(), 1);
        request.caseSensitive = true;
        QCOMPARE(searchDatabase(profile, request, token).hits.size(), 0);
        for (const auto mode : {DatabaseSearchMode::StartsWith, DatabaseSearchMode::Exact,
                                DatabaseSearchMode::WholeWord, DatabaseSearchMode::Regex}) {
            request.mode = mode;
            request.text = mode == DatabaseSearchMode::Exact ? "ITEM_VIEW"
                : mode == DatabaseSearchMode::WholeWord ? "ITEM_VIEW"
                : mode == DatabaseSearchMode::Regex ? "^ITEM_VIEW$"
                : "ITEM_V";
            request.caseSensitive = false;
            QVERIFY(!searchDatabase(profile, request, token).hits.isEmpty());
            request.caseSensitive = true;
            QVERIFY(searchDatabase(profile, request, token).hits.isEmpty());
        }
        request.scope = DatabaseSearchScope::Data;
        request.mode = DatabaseSearchMode::Contains;
        request.text = "NEEDLE";
        request.caseSensitive = false;
        QVERIFY(!searchDatabase(profile, request, token).hits.isEmpty());
        request.caseSensitive = true;
        QVERIFY(searchDatabase(profile, request, token).hits.isEmpty());

        // Empty search query lists objects in selected scope/kinds without error or scope flags.
        DatabaseSearchRequest listAllRequest;
        listAllRequest.scope = {};
        listAllRequest.text = "";
        listAllRequest.objectKinds = {"table", "trigger"};
        const auto listedObjects = searchDatabase(profile, listAllRequest, token);
        QVERIFY(listedObjects.hits.size() >= 2);
        QVERIFY(std::any_of(listedObjects.hits.cbegin(), listedObjects.hits.cend(),
                            [](const auto& h) { return h.node.object == "items" && h.node.kind == "table"; }));
        QVERIFY(std::any_of(listedObjects.hits.cbegin(), listedObjects.hits.cend(),
                            [](const auto& h) { return h.node.object == "item_trigger" && h.node.kind == "trigger"; }));
        listAllRequest.objectKinds = {"column"};
        listAllRequest.separateFields = true;
        const auto listedColumns = searchDatabase(profile, listAllRequest, token);
        QVERIFY(listedColumns.hits.size() >= 3);
        QVERIFY(std::any_of(listedColumns.hits.cbegin(), listedColumns.hits.cend(),
                            [](const auto& h) { return h.node.kind == "column" && h.node.name == "special_field"; }));

        QVERIFY2(db->executeDefinition(
                     "CREATE TRIGGER trg_comment AFTER INSERT ON items BEGIN -- audit inserts\nSELECT NEW.id; END",
                     {}, token).error.isEmpty(),
                 "create commented trigger");
        CatalogNode triggersFolder;
        triggersFolder.kind = QStringLiteral("triggers");
        triggersFolder.database = profile.database;
        triggersFolder.schema = QStringLiteral("main");
        const auto loadedTriggers = loadCatalog(*db, profile, triggersFolder, token);
        QVERIFY2(loadedTriggers.error.isEmpty(), qPrintable(loadedTriggers.error));
        const auto commentTrg = std::find_if(loadedTriggers.nodes.cbegin(), loadedTriggers.nodes.cend(),
                                             [](const auto& n) { return n.name == QStringLiteral("trg_comment"); });
        QVERIFY(commentTrg != loadedTriggers.nodes.cend());
        QCOMPARE(commentTrg->tableProperties.value(QStringLiteral("triggerTable")).toString(), QStringLiteral("items"));
        QCOMPARE(commentTrg->tableProperties.value(QStringLiteral("triggerAction")).toString(), QStringLiteral("AFTER INSERT"));
        QCOMPARE(commentTrg->tableProperties.value(QStringLiteral("triggerStatus")).toString(), QStringLiteral("已启用"));
        QVERIFY(commentTrg->comment.isEmpty());

        request.mode = DatabaseSearchMode::Regex;
        request.text="[";
        QVERIFY(!databaseSearchRegexError(request.text).isEmpty());
        QVERIFY_EXCEPTION_THROWN(searchDatabase(profile,request,token), std::exception);
        token->store(true);
        QVERIFY(searchDatabaseObjects(profile,{},request,{},true,token).hits.isEmpty());
    }

    void databaseSearchFindsCachedOraclePackageHeaderAndBody() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "owned-package-search";
        profile.driver = DatabaseKind::Oracle;
        profile.user = "FIXTURE";
        profile.database = "fixture";
        MetadataSnapshot snapshot;
        snapshot.driver = profile.driver;
        snapshot.profileId = profile.id;
        snapshot.identity = metadataIdentity(profile);
        snapshot.database = profile.database;
        snapshot.schema = profile.user;
        snapshot.key = metadataKey(profile, profile.database, profile.user) + "-search";
        snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot.tablesComplete = snapshot.routinesComplete = snapshot.columnsComplete = true;
        snapshot.definitionsRead = snapshot.definitionsComplete = true;
        MetadataObject package;
        package.key = "fixture_package";
        package.kind = "package";
        package.name = "fixture_package";
        package.database = profile.database;
        package.schema = profile.user;
        package.definition = "PACKAGE fixture_package AS PROCEDURE header_marker; END;\n"
                             "PACKAGE BODY fixture_package AS PROCEDURE body_marker AS BEGIN NULL; END; END;";
        snapshot.objects.append(package);
        auto index = package;
        index.key = index.name = "fixture_index";
        index.kind = "index";
        index.definition = "CREATE INDEX fixture_index ON fixture_table(body_marker)";
        snapshot.objects.append(index);
        const auto path = directory.filePath("metadata.sqlite");
        MetadataStore(path).replace(snapshot);

        for (const auto& marker : {QString("header_marker"), QString("body_marker")}) {
            const DatabaseSearchRequest request{profile.user, marker, DatabaseSearchScope::ObjectDefinitions};
            const auto result = searchDatabaseObjects(profile, {}, request, path, false, cancellation());
            QCOMPARE(result.cachedScopes, 1);
            QCOMPARE(result.hits.size(), 1);
            QCOMPARE(result.hits.front().node.kind, QString("package"));
            QVERIFY(result.hits.front().matchPreview.text.contains(marker));
        }
    }

    void databaseSearchStreamsWholeWordMatchesForSelectedObjects() {
        using namespace quesail;
        QTemporaryDir temporary;
        ConnectionProfile profile;
        profile.database = temporary.filePath("word-search.sqlite");
        QFile file(profile.database);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        const auto token = cancellation();
        auto database = connectDatabase(profile);
        for (const auto& sql : QStringList{
                "CREATE TABLE items(value TEXT)",
                "INSERT INTO items VALUES('maxGroups.'), ('my_maxGroups'), ('maxGroups2'), ('前maxGroups'), ('(MAXGROUPS)')",
                "CREATE VIEW item_view AS SELECT 'maxGroups' AS value"}) {
            const auto result = database->execute(sql, {}, token);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        DatabaseSearchRequest request{{}, "maxGroups",
            DatabaseSearchScope::ObjectDefinitions | DatabaseSearchScope::Data, DatabaseSearchMode::WholeWord,
            {"table"}};
        QVector<DatabaseSearchHit> streamed;
        auto result = searchDatabaseObjects(profile, {}, request, {}, true, token,
            [&](const DatabaseSearchHit& hit) { streamed << hit; });
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(streamed.size(), 1);
        QCOMPARE(streamed.front().node.object, QString("items"));
        QCOMPARE(streamed.front().matches, 2);
        const auto& excerpt = streamed.front().matchPreview;
        QCOMPARE(excerpt.text, QString("数据 · maxGroups."));
        QCOMPARE(excerpt.highlights.size(), 1);
        const auto [start, length] = excerpt.highlights.front();
        QCOMPARE(excerpt.text.mid(start, length), QString("maxGroups"));

        request.objectKinds = {"view"};
        request.scope = DatabaseSearchScope::ObjectDefinitions | DatabaseSearchScope::ObjectNames;
        result = searchDatabaseObjects(profile, {}, request, {}, true, token);
        QVERIFY(result.hits.isEmpty());
        request.text = "item_view";
        result = searchDatabaseObjects(profile, {}, request, {}, true, token);
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(result.hits.front().node.kind, QString("view"));
        QCOMPARE(result.hits.front().matchedIn, QString("名称 / 字段"));

        request.objectKinds.clear();
        request.text = "value";
        streamed.clear();
        result = searchDatabaseObjects(profile, {}, request, {}, true, token,
            [&](const DatabaseSearchHit& hit) { streamed << hit; token->store(true); });
        QCOMPARE(streamed.size(), 1);
        QCOMPARE(result.hits.size(), 1);
    }

    void duckDbTableDesignerRoundTrip() {
        using namespace quesail;
        if (!availableDrivers().contains(DatabaseKind::DuckDb)) QSKIP("DuckDB not compiled");
        const auto fixture = qEnvironmentVariable("QUESAIL_SEARCH_TEST_DUCKDB_FILE");
        if (fixture.isEmpty()) QSKIP("Set QUESAIL_SEARCH_TEST_DUCKDB_FILE to an empty DuckDB fixture");
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.id = "owned-duckdb-designer";
        profile.tls = false;
        profile.driver = DatabaseKind::DuckDb;
        profile.database = directory.filePath("owned.duckdb");
        QVERIFY(QFile::copy(fixture, profile.database));
        try {
            auto db = connectDatabase(profile);
            const auto cancel = cancellation();
            const auto run = [&](const QString& sql) {
                const auto result = db->execute(sql, {}, cancel);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            run("CREATE SCHEMA owned");
            run("CREATE TABLE owned.owned.parent (id INTEGER PRIMARY KEY)");
            run("INSERT INTO owned.owned.parent VALUES (15)");

            using O = TableObjectKind;
            TableDefinition draft;
            draft.node.kind = "table";
            draft.node.schema = "owned";
            draft.node.object = "fixture";
            draft.comment = "表注释";
            draft.columns = {
                {.name="id", .type="INTEGER", .nullable=false, .primaryKey=1},
                {.name="parent_id", .type="INTEGER"},
                {.name="label", .type="VARCHAR"},
                {.name="qty", .type="INTEGER", .defaultExpression="3", .comment="数量"},
                {.name="double_qty", .type="INTEGER", .generatedExpression="qty * 2", .generation="VIRTUAL"}
            };
            draft.objects = {
                {.kind=O::Index, .name="ix_label", .expression="lower(label)", .method="ART"},
                {.kind=O::Index, .name="uq_label", .expression="label", .unique=true, .constraint=true},
                {.kind=O::ForeignKey, .name="fk_parent", .columns={"parent_id"}, .referenceColumns={"id"},
                 .referenceSchema="owned", .referenceTable="parent"},
                {.kind=O::Check, .name="ck_qty", .expression="qty >= 0"},
            };
            const auto created = applyTableChanges(profile, {}, draft, cancel);
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            QVERIFY2(created.refreshError.isEmpty(), qPrintable(created.refreshError));
            QVERIFY(created.definition.detailsLoaded);
            QCOMPARE(created.definition.columns.at(0).primaryKey, 1);
            QCOMPARE(created.definition.columns.at(3).comment, QString("数量"));
            QVERIFY(!created.definition.columns.at(4).protectedReason.isEmpty());
            QCOMPARE(created.definition.comment, draft.comment);
            QCOMPARE(created.definition.objects.size(), 4);
            run("INSERT INTO owned.owned.fixture (id,parent_id,label) VALUES (1,15,'A')");

            const auto before = created.definition;
            auto changed = before;
            changed.columns[3].defaultExpression = "5";
            changed.columns.append(quesail::TableColumn{.name="note", .type="VARCHAR"});
            changed.comment = "修改后的表";
            for (auto& object : changed.objects)
                if (object.name == "ix_label") object.expression = "upper(label)";
            const auto updated = applyTableChanges(profile, before, changed, cancel);
            QVERIFY2(updated.error.isEmpty(), qPrintable(updated.error));
            QVERIFY2(updated.refreshError.isEmpty(), qPrintable(updated.refreshError));
            QCOMPARE(updated.definition.columns.at(3).defaultExpression, QString("5"));
            QCOMPARE(updated.definition.columns.at(5).name, QString("note"));
            QCOMPARE(updated.definition.comment, changed.comment);
            auto rows = run("SELECT id,qty,double_qty FROM owned.owned.fixture").rows;
            QCOMPARE(rows.front().at(2).toInt(), 6);

            auto invalid = updated.definition;
            for (auto it = invalid.objects.begin(); it != invalid.objects.end(); ++it)
                if (it->kind == O::Check) {
                    invalid.objects.erase(it);
                    break;
                }
            const auto denied = applyTableChanges(profile, updated.definition, invalid, cancel);
            QVERIFY(!denied.error.isEmpty());
            QCOMPARE(denied.appliedStatements, 0);

            run("CREATE TABLE owned.owned.plain (a INT,b VARCHAR)");
            draft.node.object = "plain";
            const auto plain = readTableDefinition(*db, profile, draft.node, cancel);
            auto withKey = plain;
            withKey.columns[0].primaryKey = 1;
            withKey.columns[0].nullable = false;
            withKey.columns[1].name = "new_name";
            const auto modified = applyTableChanges(profile, plain, withKey, cancel);
            QVERIFY2(modified.error.isEmpty(), qPrintable(modified.error));
            QVERIFY2(modified.refreshError.isEmpty(), qPrintable(modified.refreshError));
            QCOMPARE(modified.definition.columns.front().primaryKey, 1);
            QCOMPARE(modified.definition.columns.back().name, QString("new_name"));
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void duckDbSearchCoversSchemasCommentsDefinitionsAndMacros() {
        using namespace quesail;
        if(!availableDrivers().contains(DatabaseKind::DuckDb)) QSKIP("DuckDB not compiled");
        QTemporaryDir temp; const auto token=cancellation();
        ConnectionProfile profile; profile.id="owned-duckdb-search";profile.driver=DatabaseKind::DuckDb;profile.tls=false;
        profile.database=temp.filePath("fixture.duckdb");
        const auto fixture=qEnvironmentVariable("QUESAIL_SEARCH_TEST_DUCKDB_FILE");
        if(fixture.isEmpty())QSKIP("Set QUESAIL_SEARCH_TEST_DUCKDB_FILE to an owned empty DuckDB fixture");
        QVERIFY(QFile::copy(fixture,profile.database));
        {
            auto db=connectDatabase(profile);
            for(const auto& sql:QStringList{"CREATE SCHEMA business", "CREATE TABLE main.items(value VARCHAR)",
                "CREATE TABLE business.items(value VARCHAR)","INSERT INTO main.items VALUES('cross_schema_marker')",
                "INSERT INTO business.items VALUES('cross_schema_marker')", "COMMENT ON TABLE business.items IS 'table_comment_marker'",
                "COMMENT ON COLUMN business.items.value IS 'column_comment_marker'",
                "CREATE MACRO business.owned_macro() AS 'macro_definition_marker'"})
                QVERIFY2(db->execute(sql,{},token).error.isEmpty(),qPrintable(sql));
        }
        DatabaseSearchRequest request{{},"cross_schema_marker"};
        const auto cache=temp.filePath("cache.sqlite");
        auto result=searchDatabaseObjects(profile,{},request,cache,true,token);
        QCOMPARE(result.hits.size(),2);
        request.schema="business";request.scope=DatabaseSearchScope::Comments;request.text="column_comment_marker";
        result=searchDatabaseObjects(profile,{},request,cache,false,token);
        QCOMPARE(result.hits.size(),1);QCOMPARE(result.hits.front().node.schema,QString("business"));
        request.schema="main";
        QVERIFY(searchDatabaseObjects(profile,{},request,cache,false,token).hits.isEmpty());
        request.schema.clear();request.scope=DatabaseSearchScope::ObjectDefinitions;request.text="macro_definition_marker";
        result=searchDatabaseObjects(profile,{},request,cache,false,token);
        QCOMPARE(result.hits.size(),1);QCOMPARE(result.hits.front().node.kind,QString("function"));
    }

    void databaseSearchCommentsPersistAndConnectionScopeCoversCachedDatabases() {
        using namespace quesail;
        QTemporaryDir temp; const auto path=temp.filePath("cache.sqlite");
        const auto token=cancellation();
        for (const auto kind : {DatabaseKind::MySQL,DatabaseKind::PostgreSQL,DatabaseKind::SQLServer,
            DatabaseKind::MariaDB,DatabaseKind::TiDB,DatabaseKind::PolarDbMySql,DatabaseKind::PolarDbPostgres,
            DatabaseKind::Doris,DatabaseKind::StarRocks,DatabaseKind::ClickHouse,DatabaseKind::CockroachDb,
            DatabaseKind::YugabyteDb}) {
            ConnectionProfile profile; profile.id=databaseKindKey(kind); profile.driver=kind; profile.database="first";
            MetadataStore cache(path);
            for (const auto& database : {QString("first"),QString("second")}) {
                MetadataSnapshot snapshot; snapshot.driver=kind; snapshot.profileId=profile.id;
                snapshot.identity=metadataIdentity(profile); snapshot.database=database;
                snapshot.key=metadataKey(profile,database,{})+"-search";
                snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
                snapshot.tablesComplete=snapshot.columnsComplete=snapshot.routinesComplete=true;
                snapshot.definitionsRead=snapshot.definitionsComplete=snapshot.commentsRead=snapshot.commentsComplete=true;
                MetadataObject object; object.key="owned"; object.kind="table"; object.name="items";
                object.schema=isMySqlFamily(kind)||isAnalyticalMySql(kind)||kind==DatabaseKind::ClickHouse?QString{}:QString("business");
                object.database=database; object.comments="billing_marker"; object.definition="CREATE TABLE items(id INT)";
                snapshot.objects<<object; cache.replace(snapshot);
                auto restored=cache.load(snapshot.key); QVERIFY(restored); QVERIFY(restored->commentsRead);
                QCOMPARE(restored->objects.front().comments,object.comments);
            }
            DatabaseSearchRequest request{{},"billing_marker",DatabaseSearchScope::Comments,DatabaseSearchMode::Exact};
            const auto all=searchDatabaseObjects(profile,{},request,path,false,token);
            QCOMPARE(all.hits.size(),2); QCOMPARE(all.cachedScopes,2);
            const auto filtered=searchDatabaseObjects(profile,"second",request,path,false,token);
            QCOMPARE(filtered.hits.size(),1); QCOMPARE(filtered.hits.front().node.database,QString("second"));
            auto separated = request;
            separated.separateFields = true;
            separated.scope |= DatabaseSearchScope::ObjectNames;
            QVERIFY(searchDatabaseObjects(profile, {}, separated, path, false, token).hits.isEmpty());
            separated.text = "items";
            QCOMPARE(searchDatabaseObjects(profile, {}, separated, path, false, token).hits.size(), 2);
            cache.invalidate(profile.id,"second");
            QCOMPARE(searchDatabaseObjects(profile,{},request,path,false,token).hits.size(),1);
        }
        for (const auto kind : {DatabaseKind::SQLite,DatabaseKind::MySQL,DatabaseKind::PostgreSQL,DatabaseKind::Oracle,
            DatabaseKind::OceanBase,DatabaseKind::SQLServer,DatabaseKind::MariaDB,DatabaseKind::TiDB,DatabaseKind::OceanBaseOracle,
            DatabaseKind::Dameng,DatabaseKind::H2,DatabaseKind::Kingbase,DatabaseKind::UxDb,DatabaseKind::Redis,
            DatabaseKind::PolarDbMySql,DatabaseKind::PolarDbPostgres,DatabaseKind::GaussDb,DatabaseKind::Db2,
            DatabaseKind::DuckDb,DatabaseKind::ClickHouse,DatabaseKind::OpenGauss,DatabaseKind::MongoDb,
            DatabaseKind::Doris,DatabaseKind::StarRocks,DatabaseKind::CockroachDb,DatabaseKind::YugabyteDb})
            QVERIFY2(nodeActions("connection",false,kind).contains(NodeAction::SearchDatabase),qPrintable(databaseKindKey(kind)));
    }

    void objectSearchReusesDefinitionsAndHonorsInvalidation() {
        using namespace quesail;
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        ConnectionProfile profile;
        profile.id = "owned-trigger-search";
        profile.database = temp.filePath("fixture.sqlite");
        { QFile file(profile.database); QVERIFY(file.open(QIODevice::WriteOnly)); }
        const auto token = cancellation();
        auto db = connectDatabase(profile);
        QVERIFY(db->execute("CREATE TABLE fixture_table(id INTEGER)", {}, token).error.isEmpty());
        QVERIFY(db->executeDefinition("CREATE TRIGGER fixture_trigger AFTER INSERT ON fixture_table "
                                      "BEGIN SELECT '核心业务标记'; END", {}, token).error.isEmpty());
        const auto path = temp.filePath("metadata.sqlite");
        DatabaseSearchRequest request{{}, "核心业务标记", DatabaseSearchScope::ObjectDefinitions,
                                      DatabaseSearchMode::Contains};
        auto live = searchDatabaseObjects(profile, {}, request, path, true, token);
        QCOMPARE(live.refreshedScopes, 1);
        QCOMPARE(live.hits.size(), 1);
        QCOMPARE(live.hits.front().node.object, QString("fixture_trigger"));
        QVERIFY(live.hits.front().definition.contains("核心业务标记"));

        auto offline = searchDatabaseObjects(profile, {}, request, path, false, token);
        QCOMPARE(offline.cachedScopes, 1);
        QCOMPARE(offline.hits.size(), 1);
        MetadataStore cache(path);
        const auto generation = cache.generation(profile.id);
        auto previous = cache.load(metadataKey(profile, profile.database, {}) + "-search");
        QVERIFY(previous);
        QVERIFY(db->execute("DROP TRIGGER fixture_trigger", {}, token).error.isEmpty());
        cache.invalidate(profile.id, profile.database);
        QVERIFY(cache.generation(profile.id) > generation);
        try {
            cache.replace(*previous, generation);
            QFAIL("Stale definitions were written after invalidation");
        } catch (const std::runtime_error&) {}
        QVERIFY(searchDatabaseObjects(profile, {}, request, path, false, token).hits.isEmpty());
        QVERIFY(searchDatabaseObjects(profile, {}, request, path, true, token).hits.isEmpty());
    }

    void databaseSearchExcludesSystemObjectsAndReusesTheirMetadataWhenEnabled() {
        using namespace quesail;
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto token = cancellation();
        const auto path = temp.filePath("cache.sqlite");
        ConnectionProfile sqlite;
        sqlite.id = "owned-system-search";
        sqlite.database = temp.filePath("fixture.sqlite");
        { QFile file(sqlite.database); QVERIFY(file.open(QIODevice::WriteOnly)); }
        auto db = connectDatabase(sqlite);
        QVERIFY(db->execute("CREATE TABLE sqliteBusiness(id INTEGER PRIMARY KEY AUTOINCREMENT)", {}, token).error.isEmpty());
        DatabaseSearchRequest request{{}, "sqlite", DatabaseSearchScope::ObjectNames, DatabaseSearchMode::StartsWith};
        auto result = searchDatabaseObjects(sqlite, {}, request, path, true, token);
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(result.hits.front().node.name, QString("sqliteBusiness"));
        QCOMPARE(result.refreshedScopes, 1);

        request.excludeSystemObjects = false;
        result = searchDatabaseObjects(sqlite, {}, request, path, true, token);
        QCOMPARE(result.hits.size(), 2);
        QVERIFY(std::any_of(result.hits.cbegin(), result.hits.cend(),
                            [](const auto& hit) { return hit.node.name == "sqlite_sequence"; }));
        QCOMPARE(result.refreshedScopes, 1);
        result = searchDatabaseObjects(sqlite, {}, request, path, false, token);
        QCOMPARE(result.hits.size(), 2);
        QCOMPARE(result.cachedScopes, 1);

        request.excludeSystemObjects = true;
        result = searchDatabaseObjects(sqlite, {}, request, path, false, token);
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(result.cachedScopes, 1);

        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        mysql.id = "owned-mysql-system-search";
        mysql.database = "mysql_business";
        MetadataStore cache(path);
        for (const auto& database : {QString("mysql"), mysql.database}) {
            MetadataSnapshot snapshot;
            snapshot.driver = mysql.driver;
            snapshot.profileId = mysql.id;
            snapshot.identity = metadataIdentity(mysql);
            snapshot.database = database;
            snapshot.key = metadataKey(mysql, database, {}) + "-search";
            snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            snapshot.tablesComplete = snapshot.columnsComplete = snapshot.routinesComplete = true;
            snapshot.definitionsRead = true;
            MetadataObject object;
            object.key = object.name = "owned_record";
            object.database = object.schema = database;
            object.kind = "table";
            snapshot.objects << object;
            cache.replace(snapshot);
        }
        request.text = "owned_record";
        result = searchDatabaseObjects(mysql, {}, request, path, false, token);
        QCOMPARE(result.hits.size(), 1);
        QCOMPARE(result.hits.front().node.database, mysql.database);
        QCOMPARE(result.cachedScopes, 1);
        QVERIFY(searchDatabaseObjects(mysql, "mysql", request, path, false, token).hits.isEmpty());
        request.excludeSystemObjects = false;
        QCOMPARE(searchDatabaseObjects(mysql, "mysql", request, path, false, token).hits.size(), 1);
        QCOMPARE(searchDatabaseObjects(mysql, {}, request, path, false, token).hits.size(), 2);
    }

    void operationTimelineRecordsSlowOperationsAndBoundsHistory() {
        using quesail::TimedOperation;
        const auto before = quesail::operationLogSnapshot();
        quesail::recordOperationTiming(TimedOperation::SqlFormat, 99);
        QCOMPARE(quesail::operationLogSnapshot().revision, before.revision);
        QVERIFY(quesail::operationLogSnapshot(before.revision).text.isEmpty());

        for (int index = 0; index <= quesail::operationLogMaxEntries; ++index)
            quesail::recordOperationTiming(TimedOperation::SqlFormat, 20000 + index);
        const auto snapshot = quesail::operationLogSnapshot(before.revision);
        QCOMPARE(snapshot.revision, before.revision + quesail::operationLogMaxEntries + 1);
        const auto rows = snapshot.text.split('\n');
        QCOMPARE(rows.size(), quesail::operationLogMaxEntries + 2);
        QCOMPARE(rows.front(), QByteArray("time_utc\tthread\toperation\telapsed_ms"));
        QVERIFY(rows.at(1).endsWith("\tui\tsql_format\t20001"));
        QVERIFY(rows.at(quesail::operationLogMaxEntries).endsWith(
            "\tui\tsql_format\t" + QByteArray::number(20000 + quesail::operationLogMaxEntries)));
    }

    void federatedCommandReadsOnlyRegisteredSqliteTables() {try {
        using namespace quesail;
        QTemporaryDir owned;
        QVERIFY(owned.isValid());
        const auto east=owned.filePath("east.sqlite"), west=owned.filePath("west.sqlite");
        const auto create=[&](const QString &path, const QString &sql, const QString &rows) {
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error("cannot create fixture");
            file.close();
            ConnectionProfile connection;
            connection.database=path;
            auto db=connectDatabase(connection);
            const auto cancel=cancellation();
            for (const auto &statement : {sql, rows}) {
                const auto result=db->execute(statement,{},cancel);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            }
        };
        create(east,"CREATE TABLE facts(k INT,active BOOLEAN)",
                    "INSERT INTO facts VALUES(1,1),(2,0),(NULL,1)");
        create(west,"CREATE TABLE facts(k INT,n INT,extra TEXT)",
                    "INSERT INTO facts VALUES(1,2147483648,'x'),(1,2147483648,'y'),(NULL,2,'z')");
        const auto readBytes=[](const QString &path) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error("cannot read fixture");
            return file.readAll();
        };
        const auto before=std::make_pair(readBytes(east),readBytes(west));
        QString command=QCoreApplication::applicationDirPath()+"/quesail-federate";
#ifdef Q_OS_WIN
        command += ".exe";
#endif
        const auto run=[&](const QByteArray &sql, const QString &table) {
            QProcess process;
            process.start(command,{"--sqlite","east="+east,"--sqlite","west="+west,
                                   "--table","east.main.facts","--table",table,"-"});
            if (!process.waitForStarted(15000)) throw std::runtime_error(process.errorString().toStdString());
            process.write(sql);
            process.closeWriteChannel();
            if (!process.waitForFinished(15000) || process.exitStatus()!=QProcess::NormalExit)
                throw std::runtime_error("federated command did not finish");
            return std::make_pair(process.exitCode(),process.readAllStandardOutput());
        };
        const auto selected=run(
            "SELECT a.k,a.active,b.n+1 AS n FROM east.main.facts a FULL JOIN west.main.facts b "
            "ON a.k=b.k ORDER BY 1 NULLS LAST,3;","west.main.facts");
        QCOMPARE(selected.first,0);
        const auto result=QJsonDocument::fromJson(selected.second).object();
        QVERIFY(result["ok"].toBool());
        QCOMPARE(result["columns"],QJsonValue(QJsonArray{"k","active","n"}));
        QCOMPARE(result["rows"],QJsonDocument::fromJson(
            "[[1,true,2147483649],[1,true,2147483649],[2,false,null],[null,null,3],[null,true,null]]").array());
        const auto writes=run("DELETE FROM east.main.facts;","west.main.facts");
        QVERIFY(writes.first!=0 && writes.second.isEmpty());
        const auto unavailable=run("SELECT * FROM west.main.other;","west.main.facts");
        QVERIFY(unavailable.first!=0 && unavailable.second.isEmpty());
        QCOMPARE(readBytes(east),before.first);
        QCOMPARE(readBytes(west),before.second);
    }catch (const std::exception &e) { QFAIL(e.what()); }}
    void localInterpreterMatchesSQLiteRows() {try {
        using namespace quesail;
        using namespace quesail::sql::compiler;
        using namespace quesail::sql::optimizer;
        auto db = connectDatabase(profile_);
        auto token = cancellation();
        for (const auto source : {
                "WITH t(x) AS (VALUES (3),(1),(NULL)) SELECT x,TRUE AS flag FROM t ORDER BY 1;",
                "WITH t(x) AS (VALUES (3),(1),(NULL),(3)) SELECT DISTINCT x FROM t ORDER BY 1 DESC LIMIT 2;",
                "WITH l(x) AS (VALUES (1),(2),(NULL),(NULL)), r(x) AS (VALUES (2),(NULL)) "
                "SELECT x FROM l EXCEPT SELECT x FROM r ORDER BY 1;",
                "SELECT 2147483647+1 AS wide, TRUE OR NULL AS yes, TRUE AND NULL AS unknown;",
                "WITH l(id) AS (VALUES (1),(2),(NULL)), r(id) AS (VALUES (2),(3),(NULL)) "
                "SELECT l.id,r.id FROM l LEFT JOIN r ON l.id=r.id AND r.id>2 ORDER BY 1,2;",
                "SELECT 2 IS TRUE, 2 IS +TRUE, 2=TRUE, 1 IS NULL < 2, "
                "NULL IS DISTINCT FROM FALSE, 0 IS NOT DISTINCT FROM TRUE, 2==2;",
                "SELECT -1 BETWEEN 1 AND NULL, 2 BETWEEN 1 AND NULL, "
                "3 IN (1,NULL), 1 IN (NULL,1), 3 NOT IN (1,NULL);",
                "WITH l(k) AS (VALUES (1),(2),(3),(NULL)), r(k) AS (VALUES (2),(NULL),(2)) "
                "SELECT k,k IN(SELECT k FROM r),k NOT IN(SELECT k FROM r),"
                "NULL NOT IN(SELECT k FROM r WHERE FALSE) FROM l "
                "WHERE EXISTS(SELECT 1 FROM r WHERE k=2) ORDER BY k NULLS LAST;",
                "SELECT (SELECT (SELECT 4)+1), (SELECT 1 WHERE FALSE);",
                "WITH t(n) AS (VALUES (2),(1)) SELECT (SELECT n FROM t ORDER BY n);",
                "WITH t(\"true\") AS (VALUES (7)) SELECT TRUE, 2 IS TRUE, t.column1 FROM t;",
                "SELECT TRUE, 2 IS TRUE, t.column1 FROM (SELECT 7 AS TRUE) t;",
                "SELECT CASE WHEN 2 THEN 5 ELSE 0 END, CASE 1 WHEN TRUE THEN 6 ELSE 0 END;",
                "WITH t(k,n) AS (VALUES (1,8),(1,8),(1,10),(1,NULL),(2,NULL),(NULL,1)) "
                "SELECT k,COUNT(*),COUNT(n),COUNT(DISTINCT n),SUM(n) FILTER (WHERE n>8),MIN(n),MAX(n) "
                "FROM t GROUP BY k HAVING COUNT(*)>=1 ORDER BY 1;",
                "WITH t(k) AS (SELECT 1 WHERE FALSE) SELECT COUNT(*),SUM(k),MIN(k),MAX(k) FROM t;",
                "WITH t(team,id,n) AS (VALUES (1,11,5),(1,10,5),(1,12,2),(2,20,NULL),(2,21,7),(NULL,99,9)) "
                "SELECT team,id,ROW_NUMBER() OVER(PARTITION BY team ORDER BY n DESC NULLS LAST,id) AS pos, "
                "RANK() OVER w AS sparse,DENSE_RANK() OVER w AS dense FROM t "
                "WINDOW w AS(PARTITION BY team ORDER BY n DESC NULLS LAST) ORDER BY team NULLS LAST,pos;",
                "WITH d(k,n) AS (VALUES (1,3),(1,4),(2,7),(3,2),(4,NULL)) "
                "SELECT k,SUM(n) AS total,RANK() OVER(ORDER BY SUM(n) DESC NULLS LAST) AS place "
                "FROM d GROUP BY k HAVING COUNT(*)>0 ORDER BY place,k;",
                "WITH t(i,k,n) AS (VALUES (1,1,5),(2,1,NULL),(3,2,4),(4,3,6),(5,3,2)) "
                "SELECT i,SUM(n) OVER (ORDER BY k),COUNT(*) OVER (ORDER BY i ROWS BETWEEN 1 PRECEDING AND 1 FOLLOWING), "
                "COUNT(n) FILTER (WHERE n>4) OVER (ORDER BY k GROUPS BETWEEN 1 PRECEDING AND CURRENT ROW), "
                "SUM(n) OVER (ORDER BY i ROWS BETWEEN 1 FOLLOWING AND 2 FOLLOWING),COUNT(n) OVER() FROM t ORDER BY i;",
                "WITH t(i,k,n) AS (VALUES (1,1,5),(2,1,7),(3,2,4),(4,NULL,NULL)) SELECT i,"
                "COUNT(*) OVER (ORDER BY k NULLS LAST ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE CURRENT ROW),"
                "SUM(n) OVER (ORDER BY k NULLS LAST ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE GROUP),"
                "SUM(n) OVER (ORDER BY k NULLS LAST ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE TIES),"
                "SUM(n) OVER (ORDER BY k NULLS LAST RANGE UNBOUNDED PRECEDING EXCLUDE GROUP) FROM t ORDER BY i;",
                "WITH t(i,k,n) AS (VALUES (1,NULL,9),(2,-3,2),(3,-2,3),(4,-2,5),(5,0,7),(6,2,11),(7,NULL,13)) "
                "SELECT i,SUM(n) OVER (ORDER BY k NULLS LAST RANGE BETWEEN 1 PRECEDING AND 1 FOLLOWING),"
                "SUM(n) OVER (ORDER BY k DESC NULLS FIRST RANGE BETWEEN 2 PRECEDING AND 0 FOLLOWING EXCLUDE TIES),"
                "SUM(n) OVER (ORDER BY k NULLS FIRST RANGE BETWEEN UNBOUNDED PRECEDING AND 1 PRECEDING) "
                "FROM t ORDER BY i;",
                "WITH t(i,k,n) AS (VALUES (1,1,NULL),(2,1,7),(3,2,4),(4,3,6),(5,3,2)) "
                "SELECT i,NTILE(3) OVER(ORDER BY i),NTILE(9) OVER(PARTITION BY k ORDER BY i),"
                "FIRST_VALUE(n) OVER(ORDER BY i ROWS BETWEEN 1 PRECEDING AND CURRENT ROW EXCLUDE CURRENT ROW),"
                "LAST_VALUE(n) OVER(ORDER BY i ROWS BETWEEN 1 PRECEDING AND 1 FOLLOWING EXCLUDE CURRENT ROW),"
                "NTH_VALUE(n,2) OVER(ORDER BY i RANGE BETWEEN 1 PRECEDING AND 1 FOLLOWING EXCLUDE CURRENT ROW) "
                "FROM t ORDER BY i;",
                "WITH t(i,g,n,fallback) AS (VALUES (1,1,2,101),(2,1,NULL,102),(3,1,7,103),(4,2,9,104)) "
                "SELECT i,LAG(n,1,fallback) OVER w,LEAD(n,2,fallback) OVER w,LAG(n,0) OVER w,LEAD(n) OVER w "
                "FROM t WINDOW w AS (PARTITION BY g ORDER BY i) ORDER BY i;",
                "WITH t(k,n) AS (VALUES (1,5),(1,6),(2,7),(3,NULL)) "
                "SELECT k,SUM(n),SUM(SUM(n)) OVER(ORDER BY k),COUNT(*) FILTER (WHERE SUM(n)>7) OVER() "
                "FROM t GROUP BY k ORDER BY k;"}) {
            const auto compiled = compile(Dialect::SQLite, source);
            QVERIFY2(compiled->ok(),compiled->diagnostics.empty()?"invalid fixture":compiled->diagnostics.front().message.c_str());
            const auto local = interpret(compiled->model);
            QVERIFY2(local.ok(),local.diagnostics.empty()?"local result unavailable":local.diagnostics.front().message.c_str());
            const auto native = db->execute(source, {}, token);
            QVERIFY2(native.error.isEmpty(),qPrintable(native.error));
            QCOMPARE(local.rows.size(),std::size_t(native.rows.size()));
            QCOMPARE(local.columns.size(),std::size_t(native.columns.size()));
            for (std::size_t i = 0; i < local.rows.size(); ++i) {
                for (std::size_t j = 0; j < local.columns.size(); ++j) {
                    const auto &actual = native.rows.at(i).at(j);
                    const auto &expected = local.rows.at(i).at(j);
                    if (const auto integer = std::get_if<std::int64_t>(&expected))
                        QCOMPARE(actual.toLongLong(),qint64(*integer));
                    else QVERIFY(actual.isNull() && std::holds_alternative<std::monostate>(expected));
                }
            }
        }
        const auto created = db->execute("CREATE TABLE bool_scope_owned(\"true\" INT);", {}, token);
        QVERIFY2(created.error.isEmpty(),qPrintable(created.error));
        const auto inserted = db->execute("INSERT INTO bool_scope_owned VALUES (7);", {}, token);
        QVERIFY2(inserted.error.isEmpty(),qPrintable(inserted.error));
        const auto snapshot = collectMetadata(*db, profile_, {}, token);
        const MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));
        const NameResolutionContext names{profile_.database.toStdString(), {}, Dialect::SQLite};
        const auto source = "SELECT TRUE, 2 IS TRUE FROM bool_scope_owned;";
        const auto compiled = compile(Dialect::SQLite, source, {}, &catalog, names);
        QVERIFY(compiled->ok());
        const auto canonical = generateSql(compiled->model, Dialect::SQLite);
        QVERIFY(canonical.ok());
        const auto native = db->execute(source, {}, token);
        const auto roundtrip = db->execute(QString::fromStdString(canonical.sql), {}, token);
        QVERIFY2(native.error.isEmpty(),qPrintable(native.error));
        QVERIFY2(roundtrip.error.isEmpty(),qPrintable(roundtrip.error));
        QCOMPARE(native.rows,roundtrip.rows);
        QCOMPARE(roundtrip.rows.at(0).at(0).toInt(),7);
        QCOMPARE(roundtrip.rows.at(0).at(1).toInt(),0);
        const auto dropped = db->execute("DROP TABLE bool_scope_owned;", {}, token);
        QVERIFY2(dropped.error.isEmpty(),qPrintable(dropped.error));
    }catch(const std::exception &e){QFAIL(e.what());}}
    void productMigrationCopiesActiveWorkspaceAndEncryptedCredentials() {
        using namespace quesail;
        QTemporaryDir owned;
        QVERIFY(owned.isValid());
        const auto previous = owned.filePath(previousProductName().toLower() + ".sqlite");
        const auto current = localStorePath(owned.path());
        LocalStore old(previous);
        old.putDocument("workspace-session", R"({"queries":[{"sql":"SELECT 1"}]})");
        ConnectionProfile profile;
        profile.id = "owned-product-migration";
        profile.driver = DatabaseKind::MySQL;
        profile.host = "127.0.0.1";
        profile.user = "fixture";
        profile.password = "synthetic-credential";
        profile.savePassword = profile.secretsLoaded = true;
        profile.credentialSource = CredentialSource::LocalEncrypted;
        profile.credentialStorePath = previous;
        saveConnectionSecrets(profile, &old);

        QVERIFY(hasLocalWorkspace(owned.path()));
        migrateLocalWorkspace(owned.path());
        {
            LocalStore copied(current);
            QCOMPARE(copied.document("workspace-session"), old.document("workspace-session"));
            QCOMPARE(copied.secret(profile.id), old.secret(profile.id));
            copied.putDocument("product-migration-new-session", "keep");
        }
        profile.credentialStorePath = current;
        profile.secretsLoaded = false;
        profile.password.clear();
        loadConnectionSecrets(profile);
        QCOMPARE(profile.password, QString("synthetic-credential"));
        migrateLocalWorkspace(owned.path());
        LocalStore copied(current);
        QCOMPARE(copied.document("product-migration-new-session").value(), QByteArray("keep"));
    }

    void credentialsAreSessionOnlyAndLegacyFlagsCannotAccessSystemStore(){
        using namespace quesail;QVERIFY(!systemSecretStoreAvailable());ConnectionProfile old;old.id="owned-legacy-secret";old.name="Legacy";old.driver=DatabaseKind::MySQL;old.credentialSource=CredentialSource::SystemStore;old.savePassword=old.ssh.savePassword=old.ssh.savePassphrase=old.http.savePassword=true;
        old.password="owned-runtime-database";old.ssh.password="owned-runtime-ssh";old.ssh.passphrase="owned-runtime-phrase";old.http.password="owned-runtime-http";
        auto runtime=resolveCredentials(old);QCOMPARE(runtime.password,old.password);QCOMPARE(runtime.ssh.password,old.ssh.password);QCOMPARE(runtime.http.password,old.http.password);QVERIFY(!runtime.savePassword && !runtime.ssh.savePassword && !runtime.ssh.savePassphrase && !runtime.http.savePassword);QCOMPARE(runtime.credentialSource,CredentialSource::Prompt);
        ProfileStore store(dir_.filePath("session-only-connections.json"));store.saveWorkspace({{old},{}});auto loaded=store.loadWorkspace().connections;QCOMPARE(loaded.size(),1);QCOMPARE(loaded[0].credentialSource,CredentialSource::Prompt);QVERIFY(loaded[0].password.isEmpty());QVERIFY(!loaded[0].savePassword && !loaded[0].ssh.savePassword && !loaded[0].http.savePassword);
        QFile file(dir_.filePath("session-only-connections.json"));QVERIFY(file.open(QIODevice::ReadOnly));QVERIFY(!file.readAll().contains("owned-runtime-"));
        old.password.clear();QVERIFY_THROWS_EXCEPTION(std::runtime_error,resolveCredentials(old));removeConnectionSecrets(old.id);QVERIFY_THROWS_EXCEPTION(std::runtime_error,loadConnectionSecrets(old));
    }
    void sqliteWorkspaceEncryptsAndAuthenticatesRememberedPasswords(){
        using namespace quesail;QTemporaryDir owned;auto path=localStorePath(owned.path());ProfileStore store(path);ConnectionProfile p;p.id="owned-encrypted";p.name="Owned encryption";p.driver=DatabaseKind::MySQL;p.host="localhost";p.user="owned";p.password="synthetic-only-secret-31";p.savePassword=true;p.credentialSource=CredentialSource::LocalEncrypted;p.secretsLoaded=true;p.credentialStorePath=path;
        store.saveWorkspace({{p},{{"group","Owned group"}}});auto loaded=store.loadWorkspace();QCOMPARE(loaded.connections.size(),1);QCOMPARE(loaded.groups.size(),1);auto restored=loaded.connections.front();QVERIFY(restored.password.isEmpty());auto resolved=resolveCredentials(restored);QCOMPARE(resolved.password,p.password);
        LocalStore db(path);auto document=db.document("connections");QVERIFY(document && !document->contains(p.password.toUtf8()));auto cipher=db.secret(p.id);QVERIFY(cipher && !cipher->contains(p.password.toUtf8()));auto tampered=*cipher;tampered[tampered.size()-1]=char(tampered.back()^1);db.putSecret(p.id,tampered);QVERIFY_THROWS_EXCEPTION(std::runtime_error,resolveCredentials(restored));restored.name="Renamed without loading credentials";store.saveWorkspace({{restored},{}});QCOMPARE(db.secret(p.id).value(),tampered);db.putSecret(p.id,*cipher);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,db.transaction([&]{db.putDocument("rolled-back","x");throw std::runtime_error("owned rollback");}));QVERIFY(!db.document("rolled-back"));
        restored.savePassword=false;restored.credentialSource=CredentialSource::Prompt;store.saveWorkspace({{restored},{}});QVERIFY(!db.secret(p.id));
    }
    void backgroundMetadataDoesNotOccupyForegroundQueryLane(){
        using namespace quesail;QTemporaryDir owned;QueryService service;service.setMetadataCachePath(localStorePath(owned.path()));QSignalSpy synced(&service,&QueryService::metadataCompleted),queried(&service,&QueryService::completed);QVERIFY(service.metadata(profile_,profile_.database,{},"owned-quiet-refresh",true));QVERIFY(!service.busy());QueryExecutionOptions options;options.sessionId="owned-parallel-query";QVERIFY(service.run(profile_,"SELECT 1",{},options));QTRY_COMPARE_WITH_TIMEOUT(queried.count(),1,4000);QTRY_COMPARE_WITH_TIMEOUT(synced.count(),1,4000);auto result=qvariant_cast<MetadataResult>(synced[0][1]);QVERIFY2(result.error.isEmpty(),qPrintable(result.error));QVERIFY(result.snapshot);
    }
    void slowBackgroundMetadataDoesNotQueueCatalogNavigation(){
        using namespace quesail;QTemporaryDir owned;auto lockedProfile=profile_;lockedProfile.id="owned-locked-metadata";lockedProfile.database=owned.filePath("locked.sqlite");{QFile file(lockedProfile.database);QVERIFY(file.open(QIODevice::WriteOnly));}auto lock=connectDatabase(lockedProfile);auto token=cancellation();QVERIFY(lock->execute("CREATE TABLE owned_lock(id INTEGER)",{},token).error.isEmpty());QVERIFY(lock->execute("BEGIN EXCLUSIVE",{},token).error.isEmpty());
        const auto cachePath = localStorePath(owned.path());
        auto fixture = connectDatabase(profile_);
        const auto cached = collectMetadata(*fixture, profile_, {}, token);
        MetadataStore(cachePath).replace(cached);
        QueryService service;service.setMetadataCachePath(cachePath);QSignalSpy synced(&service,&QueryService::metadataCompleted),catalog(&service,&QueryService::catalogCompleted);QVERIFY(service.metadata(lockedProfile,lockedProfile.database,{},"owned-blocked-refresh",true));QTest::qWait(80);QCOMPARE(synced.count(),0);
        service.invalidateMetadata(profile_.id, profile_.database);
        const auto onDisk = MetadataStore(cachePath).load(cached.key);
        QVERIFY(onDisk && !onDisk->invalidated);
        QVERIFY(service.metadata(profile_,profile_.database,{},"owned-independent-disk",false));
        QTRY_COMPARE_WITH_TIMEOUT(synced.count(),1,600);
        QCOMPARE(synced[0][0].toString(),QString("owned-independent-disk"));
        const auto disk = qvariant_cast<MetadataResult>(synced.takeFirst()[1]);
        QVERIFY(disk.error.isEmpty());
        QVERIFY(disk.snapshot && disk.snapshot->invalidated);
        CatalogNode root;root.kind="connection";QVERIFY(service.catalog(profile_,root,"owned-independent-navigation"));QTRY_COMPARE_WITH_TIMEOUT(catalog.count(),1,600);QCOMPARE(synced.count(),0);auto result=qvariant_cast<CatalogResult>(catalog[0][1]);QVERIFY2(result.error.isEmpty(),qPrintable(result.error));QVERIFY(!result.nodes.isEmpty());QVERIFY(lock->execute("ROLLBACK",{},cancellation()).error.isEmpty());QTRY_COMPARE_WITH_TIMEOUT(synced.count(),1,3000);auto metadata=qvariant_cast<MetadataResult>(synced[0][1]);QVERIFY2(metadata.error.isEmpty(),qPrintable(metadata.error));QVERIFY(metadata.snapshot);
    }
    void plannerCatalogStatisticsRoundTripWithoutScanningBusinessTables() {
        using namespace quesail;QTemporaryDir owned;ConnectionProfile p;p.database=quesail::test::sqliteFixture(owned.path());auto db=connectDatabase(p);auto token=cancellation();
        auto before=db->execute("SELECT count(*) FROM orders",{},token).rows[0][0].toInt();
        // Fixture-only ANALYZE: the production collector never runs it.
        auto analyzed=db->execute("ANALYZE orders",{},token);QVERIFY(analyzed.error.isEmpty());auto stats=collectPlannerStatistics(*db,p,{},token);QVERIFY(stats.complete);QVERIFY(!stats.tables.empty());
        auto found=std::find_if(stats.tables.begin(),stats.tables.end(),[](const auto &t){return t.name=="orders";});QVERIFY(found!=stats.tables.end());QCOMPARE(found->rows,100000.);QVERIFY(found->rowBytesAssumed);
        auto snapshot=collectMetadata(*db,p,{},token);QVERIFY(snapshot.statistics);MetadataStore store(owned.filePath("cache.sqlite"));store.replace(snapshot);auto loaded=store.load(snapshot.key);QVERIFY(loaded&&loaded->statistics);QCOMPARE(loaded->statistics->tables.size(),snapshot.statistics->tables.size());QVERIFY(!loaded->verified);
        auto copy=plannerTableFromJson(plannerTableJson(*found));QCOMPARE(copy.name,found->name);QCOMPARE(copy.rows,found->rows);QCOMPARE(copy.source,sql::optimizer::StatisticsSource::ServerCatalog);
        auto indexed = *found;
        indexed.indexes = {{"lookup_hash", {"id"}, false, false, {}}, {"ordered_key", {"id"}, false, true, {}}};
        auto saved = plannerTableJson(indexed);
        QCOMPARE(plannerTableFromJson(saved).indexes.size(), std::size_t(2));
        saved.remove("scalarIndexAccess");
        const auto legacy = plannerTableFromJson(saved);
        QCOMPARE(legacy.rows, found->rows);
        QCOMPARE(legacy.indexes.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(legacy.indexes.front().name), QString("ordered_key"));
        QCOMPARE(db->execute("SELECT count(*) FROM orders",{},token).rows[0][0].toInt(),before);
    }
    void plannerCatalogHistogramsMcvIncludeAndPartitionsRoundTrip() {
        using namespace quesail;
        sql::optimizer::TableStatistics tbl;
        tbl.database = "app";
        tbl.schema = "public";
        tbl.name = "events";
        tbl.rows = 10000;
        tbl.averageRowBytes = 128;
        tbl.source = sql::optimizer::StatisticsSource::ServerCatalog;
        sql::optimizer::ColumnStatistics col;
        col.name = "status";
        col.distinct = 4.0;
        col.nullFraction = 0.01;
        col.averageBytes = 12.0;
        col.mcv = {{"ok", 0.75}, {"err", 0.24}};
        col.histogram = {{0.0, 100.0, 0.5, 2.0}, {100.0, 500.0, 0.5, 2.0}};
        tbl.columns.push_back(col);
        sql::optimizer::IndexStatistics idx;
        idx.name = "idx_events_status_inc";
        idx.columns = {"status"};
        idx.includeColumns = {"payload", "created_at"};
        idx.ordered = true;
        tbl.indexes.push_back(idx);
        sql::optimizer::PartitionStatistics part;
        part.column = "created_at";
        part.totalPartitions = 2;
        part.partitions = {
            {"events_2025", 2025.0, 2026.0, {}},
            {"events_2026", 2026.0, 2027.0, {"2026"}}
        };
        tbl.partitioning = part;

        const QJsonObject saved = plannerTableJson(tbl);
        const auto roundTrip = plannerTableFromJson(saved);
        QCOMPARE(roundTrip.columns.size(), std::size_t(1));
        QCOMPARE(roundTrip.columns[0].mcv.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(roundTrip.columns[0].mcv[0].value), QString("ok"));
        QCOMPARE(roundTrip.columns[0].histogram.size(), std::size_t(2));
        QCOMPARE(roundTrip.columns[0].histogram[1].upper, 500.0);
        QCOMPARE(roundTrip.indexes.size(), std::size_t(1));
        QCOMPARE(roundTrip.indexes[0].includeColumns.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(roundTrip.indexes[0].includeColumns[1]), QString("created_at"));
        QVERIFY(roundTrip.partitioning.has_value());
        QCOMPARE(roundTrip.partitioning->totalPartitions, std::size_t(2));
        QCOMPARE(roundTrip.partitioning->partitions[0].lowerInclusive, std::optional<double>(2025.0));

        // Reject invalid out-of-range MCV frequency
        QJsonObject invalidMcv = saved;
        auto cols = invalidMcv["columns"].toArray();
        auto col0 = cols[0].toObject();
        col0.insert("mcv", QJsonArray{QJsonObject{{"value", "bad"}, {"frequency", 1.5}}});
        cols[0] = col0;
        invalidMcv["columns"] = cols;
        bool threw = false;
        try {
            (void)plannerTableFromJson(invalidMcv);
        } catch (const std::exception &) {
            threw = true;
        }
        QVERIFY(threw);
    }
    void tiDbPartialIndexCatalogAndDesigner() {
        using namespace quesail;
        bool configured = false;
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_TIDB_PARTIAL_PORT", &configured);
        const auto database = qEnvironmentVariable("QUESAIL_TEST_TIDB_PARTIAL_DATABASE");
        if (!configured || database.isEmpty()) QSKIP("Provide an owned TiDB 8.5.7 scratch database with TLS");
        ConnectionProfile profile;
        profile.id = "tidb-partial-index-statistics";
        profile.driver = DatabaseKind::TiDB;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.database = database;
        profile.user = qEnvironmentVariable("QUESAIL_TEST_TIDB_PARTIAL_USER", "root");
        profile.password = qEnvironmentVariable("QUESAIL_TEST_TIDB_PARTIAL_PASSWORD");
        profile.credentialSource = profile.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
        profile.secretsLoaded = !profile.password.isEmpty();
        profile.tls = true;
        const auto db = connectDatabase(profile);
        profile.serverVersion = db->serverVersion();
        const auto cancel = cancellation();
        const auto tableName = "nvd_partial_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
        const auto table = quoteIdentifier(tableName, profile.driver);
        const auto created = db->execute("CREATE TABLE " + table +
            " (id INT PRIMARY KEY, score INT, label VARCHAR(30), INDEX full_score(score), "
            "UNIQUE INDEX partial_label(label) WHERE score > 1 COMMENT 'current scope', "
            "INDEX partial_text(score) WHERE label = 'a\\\\b')", {}, cancel);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        const auto cleanup = qScopeGuard([&] {
            try { db->execute("DROP TABLE " + table, {}, cancellation()); } catch (const std::exception &) {}
        });
        const auto inserted = db->execute("INSERT INTO " + table + " VALUES (1,1,'same'),(2,2,'same'),(3,4,'other')", {}, cancel);
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
        const auto analyzed = db->execute("ANALYZE TABLE " + table, {}, cancel);
        QVERIFY2(analyzed.error.isEmpty(), qPrintable(analyzed.error));
        const auto stats = collectPlannerStatistics(*db, profile, {}, cancel);
        const auto found = std::find_if(stats.tables.begin(), stats.tables.end(),
            [&](const auto &entry) { return QString::fromStdString(entry.name) == tableName; });
        QVERIFY2(found != stats.tables.end(), qPrintable(stats.warning));
        QVERIFY(std::any_of(found->indexes.begin(), found->indexes.end(),
            [](const auto &index) { return index.name == "full_score"; }));
        QVERIFY(std::none_of(found->indexes.begin(), found->indexes.end(),
            [](const auto &index) { return index.name == "partial_label"; }));
        QVERIFY(std::none_of(found->columns.begin(), found->columns.end(),
            [](const auto &column) { return column.name == "label"; }));
        CatalogNode node;
        node.kind = "table";
        node.database = database;
        node.object = tableName;
        auto original = readTableDefinition(*db, profile, node, cancel);
        const auto position = [&](const auto &table) {
            auto it = std::find_if(table.objects.begin(), table.objects.end(),
                                  [](const auto &object) { return object.name == "partial_label"; });
            return static_cast<int>(it - table.objects.begin());
        };
        const auto match = position(original);
        QVERIFY(match < original.objects.size());
        const auto &index = original.objects[match];
        QCOMPARE(index.predicate, QString("`score` > 1"));
        QCOMPARE(index.comment, QString("current scope"));
        QVERIFY(index.unique && index.enabled && index.protectedReason.isEmpty());
        auto edited = original;
        edited.objects[match].enabled = false;
        const auto visibility = tableChangeSql(profile, original, edited);
        QCOMPARE(visibility.size(), 1);
        QVERIFY(visibility.front().endsWith("ALTER INDEX `partial_label` INVISIBLE"));
        const auto disabled = db->execute(visibility.front(), {}, cancel);
        QVERIFY2(disabled.error.isEmpty(), qPrintable(disabled.error));
        edited = original = readTableDefinition(*db, profile, node, cancel);
        QVERIFY(position(original) < original.objects.size());
        QVERIFY(!original.objects[position(original)].enabled);
        edited.objects[position(original)].predicate = "`score` > '2'";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, tableChangeSql(profile, original, edited));
        edited.objects[position(original)].predicate = "`score` >= 1";
        const auto conflict = tableChangeSql(profile, original, edited);
        QCOMPARE(conflict.size(), 4);
        QVERIFY(conflict.front().startsWith("CREATE UNIQUE INDEX `quesail_index_"));
        const auto rejected = applyTableChanges(profile, original, edited, cancel);
        QVERIFY(!rejected.error.isEmpty());
        QCOMPARE(rejected.appliedStatements, 0);
        const auto unchanged = readTableDefinition(*db, profile, node, cancel);
        QVERIFY(position(unchanged) < unchanged.objects.size());
        QCOMPARE(unchanged.objects[position(unchanged)].predicate, QString("`score` > 1"));
        edited.objects[position(original)].predicate = "`score` > 2";
        edited.objects[position(original)].comment = "worker's \\ queue";
        const auto rebuilt = tableChangeSql(profile, original, edited);
        QCOMPARE(rebuilt.size(), 4);
        const auto changedDesign = applyTableChanges(profile, original, edited, cancel);
        QVERIFY2(changedDesign.error.isEmpty(), qPrintable(changedDesign.error));
        QVERIFY2(changedDesign.refreshError.isEmpty(), qPrintable(changedDesign.refreshError));
        QCOMPARE(changedDesign.appliedStatements, 4);
        const auto &result = changedDesign.definition;
        QVERIFY(position(result) < result.objects.size());
        const auto &changed = result.objects[position(result)];
        QCOMPARE(changed.predicate, QString("`score` > 2"));
        QCOMPARE(changed.comment, QString("worker's \\ queue"));
        QVERIFY(changed.unique && !changed.enabled);
        auto textEdit = result;
        auto filter = std::find_if(textEdit.objects.begin(), textEdit.objects.end(),
                                   [](const auto &object) { return object.name == "partial_text"; });
        QVERIFY(filter != textEdit.objects.end());
        QVERIFY2(filter->protectedReason.isEmpty(), qPrintable(filter->protectedReason));
        QVERIFY(filter->predicate.contains("'a\\b'"));
        const auto savedPredicate = filter->predicate;
        filter->comment = "preserve text comparison";
        const auto preserved = applyTableChanges(profile, result, textEdit, cancel);
        QVERIFY2(preserved.error.isEmpty(), qPrintable(preserved.error));
        const auto stored = std::find_if(preserved.definition.objects.begin(), preserved.definition.objects.end(),
                                      [](const auto &object) { return object.name == "partial_text"; });
        QVERIFY(stored != preserved.definition.objects.end());
        QCOMPARE(stored->predicate, savedPredicate);
    }
    void mysqlRoutineMetadataFollowsOwner() {
        using namespace quesail;
        using namespace quesail::sql::compiler;
        const auto snapshot = [](const QString &database, const QString &column) {
            auto data = std::make_shared<MetadataSnapshot>();
            data->profileId = "mysql-owner";
            data->driver = DatabaseKind::MySQL;
            data->database = data->schema = database;
            data->searchPath = {database};
            data->verified = data->tablesComplete = data->columnsComplete = data->routinesComplete = true;
            data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
            MetadataObject table;
            table.database = table.schema = database;
            table.key = table.name = "orders";
            table.kind = "table";
            table.columns = {{column, "INT", {}, 1}};
            data->objects.push_back(table);
            MetadataObject procedure;
            procedure.database = procedure.schema = database;
            procedure.key = procedure.name = database + "_refresh";
            procedure.kind = "procedure";
            procedure.minArgs = procedure.maxArgs = 0;
            data->objects.push_back(procedure);
            return data;
        };
        auto app = snapshot("app", "app_qty");
        auto archive = snapshot("archive", "archive_qty");
        auto unrelated = snapshot("private_db", "secret_qty");
        unrelated->profileId = "unrelated";
        auto stale = snapshot("stale_db", "stale_qty");
        stale->invalidated = true;
        auto wrongIdentity = snapshot("wrong_identity", "secret_qty");
        wrongIdentity->identity = "other-server";
        auto wrongDriver = snapshot("wrong_driver", "secret_qty");
        wrongDriver->driver = DatabaseKind::SQLServer;
        MetadataCatalog catalog(app, {archive, unrelated, stale, wrongIdentity, wrongDriver, archive});
        constexpr auto dialect = Dialect::MySQL;
        const NameResolutionContext local{"app", "app", dialect};
        const NameResolutionContext remote{"archive", "archive", dialect};
        const auto databases = catalog.listObjects(local, CatalogObjectKind::Database, 10);
        QCOMPARE(databases.size(), std::size_t(1));
        QCOMPARE(databases.front().name, std::string("archive"));
        QVERIFY(catalog.listObjects(local, CatalogObjectKind::Database, 0).empty());
        const auto row = catalog.findTable(remote, {"orders"});
        QVERIFY(row && row->columns.front().name == "archive_qty");
        QVERIFY(catalog.tableLookupComplete(remote, {"orders"}));
        const auto original = catalog.findTable(remote, {"app", "orders"});
        QVERIFY(original && original->columns.front().name == "app_qty");
        QVERIFY(catalog.findRoutines(remote, {"archive_refresh"}, true).size() == 1);
        QVERIFY(catalog.findRoutines(remote, {"app", "app_refresh"}, true).size() == 1);
        for (const auto *db : {"private_db", "stale_db", "unavailable"}) {
            const NameResolutionContext unavailable{db, db, dialect};
            QVERIFY(!catalog.findTable(unavailable, {"orders"}));
            QVERIFY(!catalog.tableLookupComplete(unavailable, {"orders"}));
            QVERIFY(catalog.findRoutines(unavailable, {"app_refresh"}, true).empty());
        }

        const std::string header = "CREATE PROCEDURE archive.fetch_orders(IN p_id INT) BEGIN ";
        const auto valid = compileRoutine(dialect, header +
            "SELECT o.archive_qty FROM orders o; SELECT a.app_qty FROM app.orders a; END;", {}, &catalog, local);
        QVERIFY2(valid.ok(), valid.diagnostics.empty() ? "missing procedure body" : valid.diagnostics.front().message.c_str());
        const auto invalid = compileRoutine(dialect, header +
            "SELECT o.app_qty FROM orders o; END;", {}, &catalog, local);
        QVERIFY(std::any_of(invalid.diagnostics.begin(), invalid.diagnostics.end(),
            [](const auto &error) { return error.code == DiagnosticCode::UnknownColumn; }));
        const std::string prefix = "DELIMITER $$\n" + header + "SELECT o.";
        const auto candidates = completeSql(dialect, prefix + " FROM orders o; END$$\nDELIMITER ;",
                                            prefix.size(), &catalog, local);
        const auto contains = [&](const std::string &label) {
            return std::any_of(candidates.items.begin(), candidates.items.end(), [&](const auto &item) {
                return item.kind == CompletionKind::Column && item.label == label;
            });
        };
        QVERIFY(contains("archive_qty"));
        QVERIFY(!contains("app_qty"));

        auto systemDb = snapshot("information_schema", "TABLE_SCHEMA");
        auto &view = systemDb->objects.first();
        view.key = view.name = "TABLES";
        view.kind = "view";
        MetadataCatalog peers(app, {archive, unrelated, stale, wrongIdentity, wrongDriver, systemDb, archive});
        const auto otherDbs = peers.listObjects(remote, CatalogObjectKind::Database, 10);
        QCOMPARE(otherDbs.size(), std::size_t(2));
        QCOMPARE(otherDbs[0].name, std::string("app"));
        QCOMPARE(otherDbs[1].name, std::string("information_schema"));
        QVERIFY(peers.listObjects(remote, CatalogObjectKind::Database, 0).empty());
        const auto insertion = [&](std::string sql, const std::string &label) {
            const auto point = sql.find('|');
            sql.erase(point, 1);
            const auto result = completeSql(dialect, sql, point, &peers, local);
            for (const auto &item : result.items)
                if (item.label == label) return item.insertText;
            return std::string{};
        };
        QCOMPARE(insertion("USE archive; SELECT * FROM inf|", "information_schema"), std::string("information_schema."));
        QCOMPARE(insertion("USE archive; SELECT * FROM inf|.TABLES", "information_schema"), std::string("information_schema"));
        QCOMPARE(insertion("USE archive; SELECT * FROM ap|", "app"), std::string("app."));
        QCOMPARE(insertion("USE archive; USE inf|", "information_schema"), std::string("information_schema"));
        QCOMPARE(insertion("USE archive; SHOW TABLES FROM inf|", "information_schema"), std::string("information_schema"));
        QCOMPARE(insertion("USE archive; SELECT t.| FROM information_schema.TABLES t", "TABLE_SCHEMA"),
                 std::string("TABLE_SCHEMA"));
        QCOMPARE(insertion("USE archive; SELECT o.| FROM orders o", "archive_qty"), std::string("archive_qty"));
        QVERIFY(insertion("USE archive; SELECT o.| FROM orders o", "app_qty").empty());
        // lower_case_table_names also governs the database part of a qualified name.
        for (const bool sensitive : {false, true}) {
            auto primary = snapshot("app", "app_qty");
            auto other = snapshot("ARCHIVE", "archive_qty");
            primary->caseSensitive = other->caseSensitive = sensitive;
            MetadataCatalog mixed(primary, {other, stale, wrongIdentity, unrelated});
            const NameResolutionContext lower{"archive", "archive", dialect};
            QCOMPARE(mixed.listRelations(lower, 10).size(), std::size_t(!sensitive));
            QCOMPARE(mixed.listRoutines(lower, true, 10).size(), std::size_t(!sensitive));
            QCOMPARE(mixed.findTable(local, {"archive", "orders"}).has_value(), !sensitive);
            QCOMPARE(mixed.tableLookupComplete(local, {"archive", "missing"}), !sensitive);
            QCOMPARE(mixed.findRoutines(local, {"archive", "archive_refresh"}, true).size(), std::size_t(!sensitive));
            QVERIFY(mixed.findTable(local, {"ARCHIVE", "orders"}));
            QVERIFY(!mixed.findTable(local, {"STALE_DB", "orders"}));
            QVERIFY(!mixed.findTable(local, {"WRONG_IDENTITY", "orders"}));
            QVERIFY(!mixed.findTable(local, {"PRIVATE_DB", "orders"}));
            const auto read = compile(dialect, "SELECT o.archive_qty FROM ARCHIVE.orders o", {}, &mixed, local);
            QVERIFY(read->ok());
            const auto alias = compile(dialect, "SELECT o.app_qty FROM archive.orders o", {}, &mixed, local);
            QCOMPARE(std::any_of(alias->diagnostics.begin(), alias->diagnostics.end(), [](const auto &issue) {
                return issue.code == DiagnosticCode::UnknownColumn;
            }), !sensitive);
        }
    }

    void informixMetadataIsScopedToTheReferencedDatabase() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      const auto snapshot = [](DatabaseKind kind, const QString &database, const QString &column) {
        auto result = std::make_shared<MetadataSnapshot>();
        result->profileId = "owned-informix";
        result->driver = kind;
        result->database = database;
        result->schema = "finance";
        result->searchPath = {"finance"};
        result->verified = result->tablesComplete = result->columnsComplete = true;
        result->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.key = "ledger";
        table.kind = "table";
        table.database = database;
        table.schema = "finance";
        table.name = "ledger";
        table.columns = {{column, "INTEGER", {}, 1}};
        result->objects.push_back(std::move(table));
        return result;
      };
      for (const auto kind : {DatabaseKind::Informix, DatabaseKind::GBase8s}) {
        auto active = snapshot(kind, "owned", "id");
        auto archive = snapshot(kind, "archive", "old_id");
        auto privateDatabase = snapshot(kind, "private", "secret_id");
        privateDatabase->profileId = "different-connection";
        MetadataCatalog catalog(active, {archive, privateDatabase});
        const NameResolutionContext names{"owned", "finance", Dialect::Informix};
        LanguageOptions options;
        if (kind == DatabaseKind::GBase8s) options.extension = SqlExtension::GBase8s;
        const auto query = compile(Dialect::Informix,
            "SELECT old_id FROM archive:finance.ledger", options, &catalog, names);
        QVERIFY(query->ok());
        const auto &table = query->model.at(0).tables.front();
        QVERIFY(table.definition && table.definition->database == "archive");
        const auto missing = compile(Dialect::Informix,
            "SELECT id FROM archive:finance.ledger", options, &catalog, names);
        QVERIFY(!missing->ok());
        const auto foreign = compile(Dialect::Informix,
            "SELECT secret_id FROM private:finance.ledger", options, &catalog, names);
        QVERIFY(foreign->ok() && !foreign->model.at(0).catalogChecked);
        QVERIFY(!foreign->model.at(0).tables.front().definition);
      }
    }

    void metadataTypesArePreparedOnceAndRebuiltFromDisk() {
      using namespace quesail;using namespace quesail::sql::compiler;
      MetadataSnapshot snapshot;snapshot.key="owned-typed-metadata";snapshot.profileId="owned-types";
      snapshot.driver=DatabaseKind::SQLServer;snapshot.database="owned";snapshot.schema="dbo";
      snapshot.searchPath={"dbo"};snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
      snapshot.verified=snapshot.tablesComplete=snapshot.columnsComplete=true;
      MetadataObject table;table.key="owned-table";table.kind="table";table.database="owned";table.schema="dbo";table.name="typed";
      table.columns={{"amount","decimal",{},1},{"label","nvarchar",{},2},{"id","int",{},3}};snapshot.objects.push_back(table);
      MetadataObject function;
      function.key="owned-typed-function";function.kind="function";function.database="owned";
      function.schema="dbo";function.name="identity_value";function.type="bigint";
      function.minArgs=function.maxArgs=1;function.routineKind=RoutineKind::Scalar;
      snapshot.routinesComplete=true;snapshot.objects.push_back(function);
      prepareMetadataTypeFacts(snapshot);QCOMPARE(snapshot.typeFacts.size(),std::size_t(4));
      const auto &decimal=snapshot.typeFacts.at("decimal");QCOMPARE(decimal.family,TypeFamily::Decimal);QVERIFY(!decimal.precision && !decimal.scale);
      QVERIFY(!snapshot.typeFacts.at("nvarchar").length);
      QCOMPARE(*snapshot.typeFacts.at("int").bits,32);
      const auto published=std::make_shared<const MetadataSnapshot>(snapshot);
      auto archive = std::make_shared<MetadataSnapshot>(snapshot);
      archive->database = "archive";
      archive->objects[0].database = "archive";
      archive->objects[0].name = "archived_invoice";
      archive->objects[1].database = "archive";
      archive->objects[1].name = "archive_identity";
      auto unrelated = std::make_shared<MetadataSnapshot>(*archive);
      unrelated->database = "private";
      unrelated->profileId = "other-connection";
      unrelated->objects[0].database = "private";
      MetadataCatalog catalog(published);
      NameResolutionContext context{"owned","dbo",Dialect::SQLServer};
      MetadataCatalog crossDatabase(published, {archive, unrelated});
      const auto databases = crossDatabase.listObjects(context, CatalogObjectKind::Database, 10);
      QCOMPARE(databases.size(), std::size_t(1));
      QCOMPARE(databases.front().name, std::string("archive"));
      QVERIFY(crossDatabase.findTable(context, {"archive", "dbo", "archived_invoice"}));
      QVERIFY(!crossDatabase.findTable(context, {"archived_invoice"}));
      QVERIFY(!crossDatabase.findTable(context, {"private", "dbo", "archived_invoice"}));
      QVERIFY(crossDatabase.tableLookupComplete(context, {"archive", "dbo", "unknown"}));
      const auto archiveFunction = crossDatabase.findRoutines(context, {"archive", "dbo", "archive_identity"}, false);
      QCOMPARE(archiveFunction.size(), std::size_t(1));
      QCOMPARE(archiveFunction.front().database, std::string("archive"));
      auto cached = std::make_shared<MetadataSnapshot>(*archive);
      cached->verified = false;
      MetadataCatalog unverified(published, {cached});
      QVERIFY(!unverified.findTable(context, {"archive", "dbo", "archived_invoice"}));
      QVERIFY(!unverified.tableLookupComplete(context, {"archive", "dbo", "unknown"}));
      auto crossContext = context;
      crossContext.database = "archive";
      QVERIFY(crossDatabase.findTable(crossContext, {"archived_invoice"}));
      QVERIFY(crossDatabase.findTable(crossContext, {"dbo", "archived_invoice"}));
      QVERIFY(!crossDatabase.findTable(crossContext, {"dbo", "typed"}));
      QVERIFY(crossDatabase.findTable(crossContext, {"owned", "dbo", "typed"}));
      QVERIFY(crossDatabase.tableLookupComplete(crossContext, {"dbo", "unknown"}));
      QVERIFY(!crossDatabase.tableLookupComplete(crossContext, {"private", "dbo", "unknown"}));
      QCOMPARE(crossDatabase.findRoutines(crossContext, {"dbo", "archive_identity"}, false).size(), std::size_t(1));
      QCOMPARE(crossDatabase.findRoutines(crossContext, {"owned", "dbo", "identity_value"}, false).size(), std::size_t(1));
      QVERIFY(!unverified.findTable(crossContext, {"dbo", "archived_invoice"}));
      const auto back = crossDatabase.listObjects(crossContext, CatalogObjectKind::Database, 10);
      QCOMPARE(back.size(), std::size_t(1));
      QCOMPARE(back.front().name, std::string("owned"));
      for (const std::string prefix : {"USE archive; ", "USE archive; PRINT 1;\nGO\n",
                                       "USE [archive]\nIF 1 = 1 PRINT 1;\nGO\n"}) {
        const auto use = prefix + "SELECT a. FROM dbo.archived_invoice a JOIN owned.dbo.typed b ON a.id=b.id";
        const auto fields = completeSql(Dialect::SQLServer, use, use.find("a.") + 2, &crossDatabase, context);
        QVERIFY(std::any_of(fields.items.begin(), fields.items.end(), [](const auto &item) {
          return item.kind == CompletionKind::Column && item.label == "amount";
        }));
      }
      QCOMPARE(unverified.listRelations(crossContext, 10).size(), std::size_t(1));
      const auto first=catalog.findTable(context,{"typed"});
      const auto reused=MetadataCatalog(published).findTable(context,{"typed"});
      QVERIFY(first && reused && first->columns.front().sqlType);
      QCOMPARE(first->columns.front().sqlType.get(),reused->columns.front().sqlType.get());
      auto refreshed=std::make_shared<MetadataSnapshot>(*published);
      refreshed->objects[0].name="typed_renamed";
      MetadataCatalog refreshedCatalog(refreshed);
      QVERIFY(!refreshedCatalog.findTable(context,{"typed"}));
      QVERIFY(refreshedCatalog.findTable(context,{"typed_renamed"}));
      QVERIFY(catalog.findTable(context,{"typed"}));
      auto many=std::make_shared<MetadataSnapshot>(*published);
      for (int i=0;i<48;++i) {
        auto candidate=table;
        candidate.name=QString("unrelated_%1").arg(i);
        many->objects.push_back(candidate);
      }
      auto late=table;
      late.name="late_typed";
      many->objects.push_back(late);
      const auto matches=MetadataCatalog(many).matchingRelations(context,1,
          [](const auto &, const auto &, const auto &name, auto kind) {
            return name == "late_typed" && kind == ObjectKind::Table;
          });
      QCOMPARE(matches.size(),std::size_t(1));
      QCOMPARE(matches.front().name,std::string("late_typed"));
      auto parsed=compile(Dialect::SQLServer,"SELECT amount,label,id FROM typed;",{},&catalog,context);
      QVERIFY2(parsed->ok(),parsed->diagnostics.empty()?"no model":parsed->diagnostics.front().message.c_str());
      const auto &q=parsed->model.front();const auto &type=parsed->model.types.get(q.expressions[q.projections[0].expression].sqlType);
      QCOMPARE(type.family,TypeFamily::Decimal);QVERIFY(!type.precision);QCOMPARE(type.nullability,Nullability::Unknown);
      auto called=compile(Dialect::SQLServer,"SELECT dbo.identity_value(id) FROM typed;",{},&catalog,context);
      QVERIFY2(called->ok(),called->diagnostics.empty()?"no routine model":called->diagnostics.front().message.c_str());
      const auto &call=called->model.front();
      const auto &returned=called->model.types.get(call.expressions[call.projections.front().expression].sqlType);
      QCOMPARE(returned.family,TypeFamily::Integer);QCOMPARE(returned.bits,std::optional<int>(64));
      QTemporaryDir own;MetadataStore store(own.filePath("types.sqlite"));store.replace(snapshot);
      auto loaded=store.load(snapshot.key);QVERIFY(loaded);QVERIFY(!loaded->verified);QCOMPARE(loaded->typeFacts.size(),std::size_t(4));
      QVERIFY(loaded->typeFacts.at("decimal")==decimal);
      QVERIFY(loaded->typeFacts.at("bigint")==snapshot.typeFacts.at("bigint"));
      QVERIFY(MetadataCatalog(loaded).findRoutines(context,{"dbo","identity_value"},false).empty());
      auto cancelled=cancellation();cancelled->store(true);prepareMetadataTypeFacts(snapshot,cancelled);QVERIFY(snapshot.typeFacts.empty());
    }
    void sqlServerResultSetsShareBytesButNotRowLimits() {
        using namespace quesail;
        const QueryLimits budget{2,512,64};
        native::SqlServerResults sets(budget);
        sets.affected(3);
        for (int i=0;i<2;++i) {
            const auto next = sets.nextLimits();
            QVERIFY(next);
            QCOMPARE(next->maxRows,2);
            QCOMPARE(next->maxBytes,qint64(512-228*i));
            native::Collector collector(*next);
            collector.result.columns << "n";
            QVERIFY(collector.add({i}));
            QVERIFY(collector.add({i+1}));
            QVERIFY(!collector.add({i+2}));
            sets.append(std::move(collector.result));
            sets.affected(1);
        }
        QVERIFY(!sets.nextLimits());
        const auto result = sets.take();
        QCOMPARE(result.rows.size(),2);
        QCOMPARE(result.affectedRows,qint64(5));
        QCOMPARE(result.moreResults.size(),1);
        QCOMPARE(result.moreResults.front().rows.size(),2);
        QCOMPARE(result.moreResults.front().rows.back().front().toInt(),2);
        QCOMPARE(result.cachedBytes,qint64(228));
        QCOMPARE(result.moreResults.front().cachedBytes,qint64(228));
        QVERIFY(result.truncated);
        native::SqlServerResults many(budget);
        for (int i=0;i<32;++i) {
            QVERIFY(many.nextLimits());
            many.append({});
        }
        QVERIFY(!many.nextLimits());
        const auto capped = many.take();
        QCOMPARE(capped.moreResults.size(),31);
        QVERIFY(capped.truncated);
    }

    void sqlServerTableFunctionResultMetadataSurvivesCache() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      MetadataSnapshot snapshot;
      snapshot.key = "owned-table-function";
      snapshot.profileId = "owned-sqlserver";
      snapshot.driver = DatabaseKind::SQLServer;
      snapshot.database = "owned";
      snapshot.schema = "dbo";
      snapshot.searchPath = {"dbo"};
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.verified = snapshot.tablesComplete = snapshot.columnsComplete = snapshot.routinesComplete = true;
      MetadataObject routine;
      routine.key = "reports-for-key";
      routine.kind = "function";
      routine.database = "owned";
      routine.schema = "dbo";
      routine.name = "reports_for";
      routine.minArgs = routine.maxArgs = 1;
      routine.routineKind = RoutineKind::TableFunction;
      routine.columns = {{"@id", "int", "IN", 1}};
      routine.resultColumns = {{"total", "decimal(12,2)", {}, 1}, {"title", "nvarchar(80)", {}, 2}};
      snapshot.objects.push_back(routine);
      QTemporaryDir directory;
      MetadataStore cache(directory.filePath("metadata.sqlite"));
      cache.replace(snapshot);
      const auto loaded = cache.load(snapshot.key);
      QVERIFY(loaded);
      QCOMPARE(loaded->objects.front().columns.front().name, QString("@id"));
      QCOMPARE(loaded->objects.front().resultColumns.size(), 2);
      auto verified = std::make_shared<MetadataSnapshot>(*loaded);
      verified->verified = true;
      MetadataCatalog catalog(verified);
      const NameResolutionContext context{"owned", "dbo", Dialect::SQLServer};
      const auto parsed = compile(Dialect::SQLServer,
          "SELECT r.total FROM dbo.reports_for(42) r;", {}, &catalog, context);
      QVERIFY2(parsed->ok(), parsed->diagnostics.empty() ? "no model" : parsed->diagnostics.front().message.c_str());
      const auto &query = parsed->model.front();
      const auto &type = parsed->model.types.get(query.expressions.at(query.projections.front().expression).sqlType);
      QCOMPARE(type.family, TypeFamily::Decimal);
      QCOMPARE(type.precision, std::optional<int>(12));
      QCOMPARE(type.scale, std::optional<int>(2));
      const auto missing = compile(Dialect::SQLServer,
          "SELECT r.typo FROM dbo.reports_for(42) r;", {}, &catalog, context);
      QVERIFY(std::any_of(missing->diagnostics.begin(), missing->diagnostics.end(),
          [](const auto &diagnostic) { return diagnostic.code == DiagnosticCode::UnknownColumn; }));
    }
    void metadataStoreAndSnapshotLifetime(){
        using namespace quesail;auto db=connectDatabase(profile_);auto token=cancellation();auto r=db->execute("CREATE TABLE metadata_owned(Id INTEGER PRIMARY KEY,note TEXT)",{},token);QVERIFY(r.error.isEmpty());
        db->execute("INSERT INTO metadata_owned VALUES(1,'private-row-never-cache')",{},token);
        auto snapshot=collectMetadata(*db,profile_,{},token);QVERIFY(snapshot.tablesComplete);QVERIFY(snapshot.columnsComplete);QVERIFY(snapshot.routinesComplete);QVERIFY(snapshot.usable());
        auto path=dir_.filePath("metadata/cache.sqlite");MetadataStore store(path);store.replace(snapshot);auto loaded=store.load(snapshot.key);QVERIFY(loaded);QCOMPARE(loaded->objects.size(),snapshot.objects.size());QVERIFY(!loaded->verified);QVERIFY(!loaded->usable());
        MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));sql::compiler::NameResolutionContext context{profile_.database.toStdString(),{},sql::compiler::Dialect::SQLite};
        auto found=catalog.findTable(context,{"main","metadata_owned"});QVERIFY(found);QCOMPARE(found->columns.size(),std::size_t(2));
        auto good=sql::compiler::compile(sql::compiler::Dialect::SQLite,"SELECT id,note FROM metadata_owned",{},&catalog,context);QVERIFY2(good->ok(),good->diagnostics.empty()?"missing diagnostic":good->diagnostics[0].message.c_str());
        for(const auto& text:{"SELECT X.id FROM metadata_owned x","WITH q AS(SELECT id FROM metadata_owned) SELECT ID FROM Q","SELECT ID FROM metadata_owned a JOIN metadata_owned b USING(ID)"}){auto checked=sql::compiler::compile(sql::compiler::Dialect::SQLite,text,{},&catalog,context);QVERIFY2(checked->ok(),checked->diagnostics.empty()?"missing diagnostic":checked->diagnostics[0].message.c_str());}
        auto bad=sql::compiler::compile(sql::compiler::Dialect::SQLite,"SELECT absent FROM metadata_owned",{},&catalog,context);QVERIFY(!bad->ok());QCOMPARE(bad->diagnostics[0].code,sql::compiler::DiagnosticCode::UnknownColumn);
        auto invalid=snapshot;invalid.objects.push_back(invalid.objects[0]);QVERIFY_THROWS_EXCEPTION(std::runtime_error,store.replace(invalid));QCOMPARE(store.load(snapshot.key)->objects.size(),snapshot.objects.size());
        store.invalidate(profile_.id,profile_.database);QVERIFY(store.load(snapshot.key)->invalidated);store.replace(snapshot);store.removeProfile(profile_.id);QVERIFY(!store.load(snapshot.key));
        QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));auto bytes=file.readAll();QVERIFY(!bytes.contains("private-row-never-cache"));db->execute("DROP TABLE metadata_owned",{},token);
    }
    void postgresUserTypeMetadataRoundTrips() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      QTemporaryDir storage;
      QVERIFY(storage.isValid());
      MetadataSnapshot snapshot;
      snapshot.key = "postgres-types";
      snapshot.profileId = "fixture";
      snapshot.identity = "fixture-server";
      snapshot.database = "fixture";
      snapshot.driver = DatabaseKind::PostgreSQL;
      snapshot.searchPath = {"app"};
      snapshot.verified = true;
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.objects = {
          {"addr", "type", "fixture", "app", "addr", "postgres-composite",
           {{"Zip Code", "numeric(5,0)", {}, 2}}},
          {"mood", "type", "fixture", "app", "mood", "postgres-enum",
           {{"", {}, {}, 1}, {"Bob's Mood", {}, {}, 2}}},
          {"name-only", "type", "fixture", "app", "legacy"}};
      MetadataStore store(storage.filePath("metadata.sqlite"));
      store.replace(snapshot);
      const auto cached = store.load(snapshot.key);
      QVERIFY(cached && !cached->usable());
      const NameResolutionContext scope{"fixture", "app", Dialect::PostgreSQL};
      const MetadataCatalog offline(cached);
      QCOMPARE(offline.listObjects(scope, CatalogObjectKind::Type, 20).size(), std::size_t(3));
      QVERIFY(!offline.findPostgresType(scope, {"addr"}));
      QVERIFY(compile(Dialect::PostgreSQL, "SELECT 'unknown'::app.mood", {}, &offline, scope)->ok());

      auto refreshed = std::make_shared<MetadataSnapshot>(*cached);
      refreshed->verified = true;
      const MetadataCatalog catalog(refreshed);
      const auto address = catalog.findPostgresType(scope, {"addr"});
      QVERIFY(address && address->postgresType && address->postgresType->composite);
      const auto &column = address->postgresType->composite->columns.front();
      QCOMPARE(column.name, std::string("Zip Code"));
      QVERIFY(column.sqlType);
      QCOMPARE(column.sqlType->precision, std::optional<int>(5));
      const auto mood = catalog.findPostgresType(scope, {"app", "mood"});
      QVERIFY(mood && mood->postgresType && mood->postgresType->enumeration);
      QCOMPARE(mood->postgresType->enumeration->at(0).value, std::string{});
      QCOMPARE(mood->postgresType->enumeration->at(1).value, std::string("Bob's Mood"));
      const auto legacy = catalog.findPostgresType(scope, {"app", "legacy"});
      QVERIFY(legacy && !legacy->postgresType);
      QVERIFY(!catalog.findPostgresType(scope, {"other", "app", "addr"}));
      QVERIFY(compile(Dialect::PostgreSQL,
          "SELECT (ROW(12)::app.addr).\"Zip Code\", ''::app.mood", {}, &catalog, scope)->ok());
      QVERIFY(!compile(Dialect::PostgreSQL,
          "SELECT (ROW(12)::app.addr).typo", {}, &catalog, scope)->ok());
      QVERIFY(!compile(Dialect::PostgreSQL, "SELECT 'bob'::mood", {}, &catalog, scope)->ok());
      const std::string field = "SELECT (ROW(12)::app.addr).";
      const auto completion = completeSql(Dialect::PostgreSQL, field, field.size(), &catalog, scope);
      QVERIFY(std::any_of(completion.items.begin(), completion.items.end(), [](const auto &candidate) {
        return candidate.kind == CompletionKind::Column && candidate.insertText == "\"Zip Code\"";
      }));

      store.invalidate(snapshot.profileId, snapshot.database);
      QVERIFY(!MetadataCatalog(store.load(snapshot.key)).findPostgresType(scope, {"addr"}));
    }
    void postgresUserTypeNativeFixture_data() {
      using quesail::DatabaseKind;
      QTest::addColumn<int>("kind");
      QTest::newRow("postgresql") << int(DatabaseKind::PostgreSQL);
      QTest::newRow("yugabytedb") << int(DatabaseKind::YugabyteDb);
    }
    void postgresUserTypeNativeFixture() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      QFETCH(int, kind);
      const auto driver = static_cast<DatabaseKind>(kind);
      const bool yugabyte = driver == DatabaseKind::YugabyteDb;
      const auto endpoint = qEnvironmentVariable(yugabyte ? "QUESAIL_TEST_YUGABYTE_PORT"
                                                        : "QUESAIL_TEST_POSTGRES_TYPES_PORT");
      if (endpoint.isEmpty()) QSKIP("Set the isolated fixture endpoint to run this integration test");
      ConnectionProfile profile;
      profile.id = "postgres-native-type-fixture";
      profile.driver = driver;
      profile.host = "127.0.0.1";
      profile.port = endpoint.toInt();
      profile.user = yugabyte ? QString("yugabyte") : qEnvironmentVariable("QUESAIL_TEST_POSTGRES_TYPES_USER");
      profile.database = yugabyte ? QString("yugabyte") : qEnvironmentVariable("QUESAIL_TEST_POSTGRES_TYPES_DATABASE");
      profile.password = yugabyte ? QString{} : qEnvironmentVariable("QUESAIL_TEST_POSTGRES_TYPES_PASSWORD");
      profile.credentialSource = profile.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
      profile.secretsLoaded = true;
      profile.tls = false;
      auto database = connectDatabase(profile);
      const auto token = cancellation();
      const auto schema = "type_fixture_" + QUuid::createUuid().toString(QUuid::Id128);
      const auto exec = [&](const QString &sql) { return database->execute(sql, {}, token); };
      auto created = exec("CREATE SCHEMA " + schema);
      QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
      struct OwnedSchema {
        Database &database;
        QString name;
        ~OwnedSchema() {
          try { database.execute("DROP SCHEMA " + name + " CASCADE", {}, cancellation()); } catch (...) {}
        }
      } cleanup{*database, schema};
      QStringList definitions = {
               "CREATE TYPE %1.mood AS ENUM ('','A','Bob''s Mood')",
               "ALTER TYPE %1.mood ADD VALUE 'first' BEFORE ''",
               "CREATE TYPE %1.empty_record AS ()",
               "CREATE TYPE %1.empty_enum AS ENUM ()"};
      if (yugabyte)
        definitions << "CREATE TYPE %1.address AS (\"Zip Code\" numeric(5,0))";
      else
        definitions << "CREATE TYPE %1.address AS (obsolete text, \"Zip Code\" numeric(5,0))"
                    << "ALTER TYPE %1.address DROP ATTRIBUTE obsolete";
      definitions << "CREATE TABLE %1.addresses (address %1.address, mood %1.mood)";
      definitions << "CREATE TYPE %1.parcel AS (destination %1.address, history %1.address[])"
                  << "CREATE TABLE %1.parcels (parcel %1.parcel, parcels %1.address[])";
      for (const auto &statement : definitions) {
        const auto result = exec(statement.arg(schema));
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
      }
      auto snapshot = std::make_shared<MetadataSnapshot>(collectMetadata(*database, profile, schema, token));
      QVERIFY2(snapshot->usable(), qPrintable(snapshot->objectWarning));
      const auto compilerProfile = compilerProfileFor(driver);
      QVERIFY(compilerProfile);
      LanguageOptions language;
      language.extension = compilerProfile->extension;
      const NameResolutionContext scope{profile.database.toStdString(), schema.toStdString(), Dialect::PostgreSQL};
      const MetadataCatalog catalog(snapshot);
      const auto address = catalog.findPostgresType(scope, {"address"});
      QVERIFY2(address && address->postgresType && address->postgresType->composite, qPrintable(snapshot->objectWarning));
      QCOMPARE(address->postgresType->composite->columns.size(), std::size_t(1));
      QCOMPARE(address->postgresType->composite->columns.front().name, std::string("Zip Code"));
      const auto mood = catalog.findPostgresType(scope, {"mood"});
      QVERIFY(mood && mood->postgresType && mood->postgresType->enumeration);
      QCOMPARE(mood->postgresType->enumeration->front().value, std::string("first"));
      for (const auto &name : {"empty_record", "empty_enum"}) {
        const auto empty = catalog.findPostgresType(scope, {name});
        QVERIFY(empty && empty->postgresType);
        QVERIFY(empty->postgresType->composite ? empty->postgresType->composite->columns.empty()
                                              : empty->postgresType->enumeration->empty());
      }
      const auto text = QString("SELECT (address).\"Zip Code\", 'Bob''s Mood'::%1.mood FROM %1.addresses").arg(schema);
      auto checked = compile(Dialect::PostgreSQL, text.toStdString(), language, &catalog, scope);
      QVERIFY2(checked->ok(), checked->diagnostics.empty() ? "no model" : checked->diagnostics.front().message.c_str());
      const auto native = exec(text);
      QVERIFY2(native.error.isEmpty(), qPrintable(native.error));
      QVERIFY(!compile(Dialect::PostgreSQL, QString("SELECT (address).typo FROM %1.addresses").arg(schema).toStdString(),
                       language, &catalog, scope)->ok());
      const auto proposed = QString("SELECT (parcel).destination.\"Zip Code\", (parcel).history[1].\"Zip Code\", "
                                    "parcels[1].\"Zip Code\" FROM %1.parcels").arg(schema);
      const auto bound = compile(Dialect::PostgreSQL, proposed.toStdString(), language, &catalog, scope);
      QVERIFY2(bound->ok(), bound->diagnostics.empty() ? "no model" : bound->diagnostics.front().message.c_str());
      const auto actual = exec(proposed);
      QVERIFY2(actual.error.isEmpty(), qPrintable(actual.error));
      const auto badField = QString("SELECT (parcel).history[1].typo FROM %1.parcels").arg(schema);
      QVERIFY(!compile(Dialect::PostgreSQL, badField.toStdString(), language, &catalog, scope)->ok());
    }
    void otherObjectMetadataRoundTripsWithoutDataReads() {
      using namespace quesail;using namespace quesail::sql::compiler;
      QTemporaryDir owned;auto p=profile_;p.database=owned.filePath("objects.sqlite");
      {QFile file(p.database);QVERIFY(file.open(QIODevice::WriteOnly));}
      auto db=connectDatabase(p);auto token=cancellation();
      QVERIFY(db->execute("CREATE TABLE owned_objects(n int)",{},token).error.isEmpty());
      QVERIFY(db->execute("CREATE INDEX owned_objects_idx ON owned_objects(n)",{},token).error.isEmpty());
      QVERIFY(db->executeDefinition("CREATE TRIGGER owned_objects_trigger AFTER INSERT ON owned_objects BEGIN SELECT 1;END",{},token).error.isEmpty());
      auto snapshot=collectMetadata(*db,p,{},token);QVERIFY2(snapshot.objectWarning.isEmpty(),qPrintable(snapshot.objectWarning));
      MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));NameResolutionContext context{p.database.toStdString(),"main",Dialect::SQLite};
      auto indexes=catalog.listObjects(context,CatalogObjectKind::Index,20);QCOMPARE(indexes.size(),std::size_t(1));QCOMPARE(indexes[0].name,std::string("owned_objects_idx"));
      QCOMPARE(catalog.listTableIndexes(context,{"main","owned_objects"},20),
               std::vector<std::string>{"owned_objects_idx"});
      QVERIFY(catalog.listTableIndexes(context,{"missing","owned_objects"},20).empty());
      const auto indexed = db->execute("SELECT n FROM owned_objects INDEXED BY owned_objects_idx",{},token);
      QVERIFY2(indexed.error.isEmpty(),qPrintable(indexed.error));
      auto triggers=catalog.listObjects(context,CatalogObjectKind::Trigger,20);QCOMPARE(triggers.size(),std::size_t(1));
      MetadataStore store(owned.filePath("cache.sqlite"));store.replace(snapshot);auto loaded=store.load(snapshot.key);QVERIFY(loaded);
      MetadataCatalog cached(loaded);QCOMPARE(cached.listObjects(context,CatalogObjectKind::Trigger,20).size(),std::size_t(1));
      QVERIFY(cached.listTableIndexes(context,{"owned_objects"},20).empty());
      auto check=compile(Dialect::SQLite,"SELECT n FROM owned_objects",{},&catalog,context);QVERIFY(check->ok());
      QCOMPARE(db->execute("SELECT COUNT(*) FROM owned_objects",{},token).rows[0][0].toInt(),0);
    }
    void oracleSynonymMetadataRoundTripsAndInvalidates() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      QTemporaryDir storage;
      QVERIFY(storage.isValid());
      MetadataSnapshot snapshot;
      snapshot.key = "oracle-synonym-catalog";
      snapshot.profileId = "fixture";
      snapshot.identity = "fixture-server";
      snapshot.database = "FREEPDB1";
      snapshot.schema = "APP";
      snapshot.driver = DatabaseKind::Oracle;
      snapshot.verified = snapshot.columnsComplete = true;
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.objects = {
          {"base", "table", "FREEPDB1", "APP", "Orders", {}, {{"ID", "NUMBER"}}},
          {"private", "synonym", "FREEPDB1", "APP", "REPORT"},
          {"public", "synonym", "FREEPDB1", "PUBLIC", "REPORT_SHARED"},
          {"remote", "synonym", "FREEPDB1", "APP", "REPORT_REMOTE"},
          {"legacy", "synonym", "FREEPDB1", "APP", "LEGACY"},
          {"linked", "databaseLink", "FREEPDB1", "APP", "WAREHOUSE.EXAMPLE"}};
      snapshot.objects[1].oracleSynonym = MetadataOracleSynonym{"APP", "Orders"};
      snapshot.objects[2].oracleSynonym = MetadataOracleSynonym{"APP", "REPORT"};
      snapshot.objects[3].oracleSynonym = MetadataOracleSynonym{"APP", "Orders", true};
      const NameResolutionContext context{"FREEPDB1", "APP", Dialect::Oracle};
      MetadataStore store(storage.filePath("metadata.sqlite"));
      store.replace(snapshot);
      const auto cached = store.load(snapshot.key);
      QVERIFY(cached && !cached->usable());
      const MetadataCatalog offline(cached);
      QVERIFY(!offline.findOracleSynonym(context, {"APP", "REPORT"}));
      QCOMPARE(offline.listObjects(context, CatalogObjectKind::Synonym, 10).size(), std::size_t(4));
      const auto links = offline.listObjects(context, CatalogObjectKind::DatabaseLink, 10);
      QCOMPARE(links.size(), std::size_t(1));
      QCOMPARE(links.front().name, std::string("WAREHOUSE.EXAMPLE"));
      auto refreshed = std::make_shared<MetadataSnapshot>(*cached);
      refreshed->verified = true;
      const MetadataCatalog catalog(refreshed);
      const auto alias = catalog.findOracleSynonym(context, {"APP", "REPORT"});
      QVERIFY(alias && alias->oracleSynonym);
      QCOMPARE(alias->oracleSynonym->target, (std::vector<std::string>{"APP", "Orders"}));
      QVERIFY(!catalog.findOracleSynonym(context, {"APP", "Report"}));
      QVERIFY(!catalog.findOracleSynonym({"OTHER", "APP", Dialect::Oracle}, {"APP", "REPORT"}));
      const auto checked = compile(Dialect::Oracle, "SELECT id FROM report;", {}, &catalog, context);
      QVERIFY(checked->ok());
      const auto &table = checked->model.queries.back().tables.front();
      QCOMPARE(table.oracleSynonym, OracleSynonymResolution::Resolved);
      QVERIFY(table.definition);
      const auto wrongColumn = compile(Dialect::Oracle, "SELECT missing FROM report;", {}, &catalog, context);
      QVERIFY(!wrongColumn->ok());
      QCOMPARE(wrongColumn->diagnostics.front().code, DiagnosticCode::UnknownColumn);
      const auto remote = compile(Dialect::Oracle, "SELECT anything FROM report_remote;", {}, &catalog, context);
      QVERIFY(remote->ok());
      QCOMPARE(remote->model.queries.back().tables.front().oracleSynonym, OracleSynonymResolution::Remote);
      store.invalidate(snapshot.profileId, snapshot.database);
      const MetadataCatalog invalidated(store.load(snapshot.key));
      QVERIFY(!invalidated.findOracleSynonym(context, {"APP", "REPORT"}));
      snapshot.objects.removeAt(1);
      store.replace(snapshot);
      QCOMPARE(MetadataCatalog(store.load(snapshot.key)).listObjects(context, CatalogObjectKind::Synonym, 10).size(),
               std::size_t(3));
    }
    void mariaDbTypedSequenceMetadataUsesVerifiedDatabaseScope() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      QTemporaryDir storage;
      QVERIFY(storage.isValid());
      MetadataSnapshot snapshot;
      snapshot.key = "maria-sequence-catalog";
      snapshot.profileId = "fixture";
      snapshot.identity = "fixture-server";
      snapshot.database = snapshot.schema = "app";
      snapshot.driver = DatabaseKind::MariaDB;
      snapshot.caseSensitive = true;
      snapshot.verified = true;
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.objects = {{"invoice-seq", "sequence", "app", "app", "InvoiceSequence", "smallint unsigned"}};
      MetadataStore store(storage.filePath("metadata.sqlite"));
      store.replace(snapshot);
      const auto cached = store.load(snapshot.key);
      QVERIFY(cached);
      const NameResolutionContext context{"app", "app", Dialect::MariaDB};
      const MetadataCatalog offline(cached);
      QVERIFY(!offline.findMariaDbSequenceType(context, {"InvoiceSequence"}));
      QCOMPARE(offline.listObjects(context, CatalogObjectKind::Sequence, 10).size(), std::size_t(1));
      auto refreshed = std::make_shared<MetadataSnapshot>(*cached);
      refreshed->verified = true;
      const MetadataCatalog catalog(refreshed);
      const auto storageType = catalog.findMariaDbSequenceType(context, {"InvoiceSequence"});
      QVERIFY(storageType && storageType->unsignedInteger == true && storageType->bits == 16);
      QVERIFY(!catalog.findMariaDbSequenceType(context, {"invoicesequence"}));
      QVERIFY(!catalog.findMariaDbSequenceType(context, {"other", "InvoiceSequence"}));
      LanguageOptions language;
      language.mariaDbVersion = {13, 0};
      const auto checked = compile(Dialect::MariaDB, "SELECT NEXTVAL(app.InvoiceSequence);",
                                   language, &catalog, context);
      QVERIFY(checked->ok());
      const auto &query = checked->model.front();
      const auto &value = query.expressions.at(query.projections.front().expression);
      const auto &type = checked->model.types.get(value.sqlType);
      QVERIFY(type.unsignedInteger == true && type.bits == 64);
      store.invalidate(snapshot.profileId, snapshot.database);
      const MetadataCatalog invalidated(store.load(snapshot.key));
      QVERIFY(!invalidated.findMariaDbSequenceType(context, {"InvoiceSequence"}));
    }
    void oracleSqlMacroMetadataRoundTripsAndBindsByCallSite() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      QTemporaryDir storage;
      QVERIFY(storage.isValid());
      MetadataSnapshot snapshot;
      snapshot.key = "oracle-sql-macro-catalog";
      snapshot.profileId = "fixture";
      snapshot.identity = "fixture-server";
      snapshot.database = "FREEPDB1";
      snapshot.schema = "APP";
      snapshot.driver = DatabaseKind::Oracle;
      snapshot.verified = snapshot.routinesComplete = true;
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.objects = {
          {"standalone", "function", "FREEPDB1", "APP", "REGION_IDS", "VARCHAR2",
            {{"R", "DBMS_TF.TABLE_T", "IN", 1}, {"C", "DBMS_TF.COLUMNS_T", "IN", 2}}, 2, 2},
          {"member", "package_function", "FREEPDB1", "APP", "SCORE", "VARCHAR2",
            {{"P", "NUMBER", "IN", 1}}, 1, 1}};
      snapshot.objects[0].oracleSqlMacro = OracleSqlMacroKind::Table;
      snapshot.objects[1].oracleSqlMacro = OracleSqlMacroKind::Scalar;
      snapshot.objects[1].packageName = "REPORTING";
      MetadataStore store(storage.filePath("metadata.sqlite"));
      store.replace(snapshot);
      const auto loaded = store.load(snapshot.key);
      QVERIFY(loaded);
      const NameResolutionContext names{"FREEPDB1", "APP", Dialect::Oracle};
      QCOMPARE(MetadataCatalog(loaded).listRoutines(names, false, 10).size(), std::size_t(2));
      auto verified = std::make_shared<MetadataSnapshot>(*loaded);
      verified->verified = true;
      const MetadataCatalog catalog(verified);
      const auto table = catalog.findRoutines(names, {"REGION_IDS"}, false);
      QVERIFY(table.size() == 1 && table.front().oracleSqlMacro == OracleSqlMacroKind::Table);
      QVERIFY(table.front().parameters && table.front().parameters->at(0).oracleMacroOperand == OracleMacroOperandKind::Relation);
      QCOMPARE(table.front().parameters->at(1).oracleMacroOperand, OracleMacroOperandKind::ColumnNames);
      const auto scalar = catalog.findRoutines(names, {"REPORTING", "SCORE"}, false);
      QVERIFY(scalar.size() == 1 && scalar.front().oracleSqlMacro == OracleSqlMacroKind::Scalar);
      const auto query = compile(Dialect::Oracle, "SELECT dummy FROM region_ids(sys.dual,COLUMNS(dummy))", {}, &catalog, names);
      QVERIFY(query->ok());
      const auto &row = query->model.queries.back().tables.front();
      QVERIFY(row.oracleRowSource && !row.definition->arityKnown);
      QVERIFY(!compile(Dialect::Oracle, "SELECT region_ids(sys.dual,COLUMNS(dummy)) FROM dual", {}, &catalog, names)->ok());
      QVERIFY(compile(Dialect::Oracle, "SELECT reporting.score(p => 2) FROM dual", {}, &catalog, names)->ok());
      QVERIFY(!compile(Dialect::Oracle, "SELECT * FROM reporting.score(2)", {}, &catalog, names)->ok());
      snapshot.objects[0].oracleSqlMacro.reset();
      store.replace(snapshot);
      const auto replaced = store.load(snapshot.key);
      QVERIFY(replaced);
      const auto routines = MetadataCatalog(replaced).listRoutines(names, false, 10);
      QVERIFY(std::none_of(routines.begin(), routines.end(), [](const auto &routine) {
        return routine.name == "REGION_IDS" && routine.oracleSqlMacro.has_value();
      }));
    }
    void invisibleColumnMetadataRoundTrips() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      QTemporaryDir storage;
      QVERIFY(storage.isValid());
      MetadataSnapshot snapshot;
      snapshot.key = "oracle-column-visibility";
      snapshot.profileId = "fixture";
      snapshot.identity = "fixture-server";
      snapshot.database = "FREEPDB1";
      snapshot.schema = "APP";
      snapshot.driver = DatabaseKind::Oracle;
      snapshot.verified = snapshot.columnsComplete = true;
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.objects = {{"base", "table", "FREEPDB1", "APP", "EVENTS", {},
                           {{"ID", "NUMBER", {}, 1}, {"DETAIL", "NUMBER", {}, 2}}}};
      snapshot.objects.front().columns.back().hidden = true;
      MetadataStore store(storage.filePath("metadata.sqlite"));
      store.replace(snapshot);
      auto loaded = store.load(snapshot.key);
      QVERIFY(loaded);
      QVERIFY(loaded->objects.front().columns.back().hidden);
      auto refreshed = std::make_shared<MetadataSnapshot>(*loaded);
      refreshed->verified = true;
      const MetadataCatalog catalog(refreshed);
      const NameResolutionContext names{"FREEPDB1", "APP", Dialect::Oracle};
      LanguageOptions describe;
      describe.describeSelectArity = true;
      auto selected = compile(Dialect::Oracle, "SELECT * FROM EVENTS", describe, &catalog, names);
      QVERIFY(selected->ok());
      QCOMPARE(selected->selectArity.value_or(0), std::size_t(1));
      auto explicitColumns = compile(Dialect::Oracle, "SELECT ID, DETAIL FROM EVENTS", describe, &catalog, names);
      QVERIFY(explicitColumns->ok());
      QCOMPARE(explicitColumns->selectArity.value_or(0), std::size_t(2));
      snapshot.objects.front().columns.back().hidden = false;
      store.replace(snapshot);
      loaded = store.load(snapshot.key);
      QVERIFY(loaded && !loaded->objects.front().columns.back().hidden);
    }
    void sqlServerScopeMetadataKeepsCompatibilityAndCollation() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      QTemporaryDir storage;
      QVERIFY(storage.isValid());
      MetadataSnapshot fixture;
      fixture.key = "sqlserver-scope-compiler-test";
      fixture.profileId = "owned-profile";
      fixture.identity = "owned-server";
      fixture.database = "legacy";
      fixture.schema = "dbo";
      fixture.driver = DatabaseKind::SQLServer;
      fixture.sqlServerCompatibilityLevel = 150;
      fixture.caseSensitive = true;
      fixture.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      fixture.verified = true;
      const auto live = std::make_shared<const MetadataSnapshot>(fixture);
      ServerVersionOptions defaults;
      defaults.sqlServerMajor = 16;
      auto versions = compilerVersionsWithMetadata(defaults, DatabaseKind::SQLServer, "legacy", live);
      QCOMPARE(versions.sqlServerCompatibilityLevel.value_or(0), 150);
      QVERIFY(versions.sqlServerCaseSensitiveIdentifiers.value_or(false));
      QVERIFY(compilerVersionsWithMetadata(defaults, DatabaseKind::SQLServer, "other", live) == defaults);
      QVERIFY(compilerVersionsWithMetadata(defaults, DatabaseKind::PostgreSQL, "legacy", live) == defaults);
      auto explicitOverrides = defaults;
      explicitOverrides.sqlServerCompatibilityLevel = 160;
      explicitOverrides.sqlServerCaseSensitiveIdentifiers = false;
      QVERIFY(compilerVersionsWithMetadata(explicitOverrides, DatabaseKind::SQLServer, "legacy", live) == explicitOverrides);
      MetadataStore store(storage.filePath("metadata.sqlite"));
      store.replace(fixture);
      auto cached = store.load(fixture.key);
      QVERIFY(cached);
      QCOMPARE(cached->sqlServerCompatibilityLevel.value_or(0), 150);
      QVERIFY(compilerVersionsWithMetadata(defaults, DatabaseKind::SQLServer, "legacy", cached) == defaults);
      fixture.invalidated = true;
      QVERIFY(compilerVersionsWithMetadata(defaults, DatabaseKind::SQLServer, "legacy",
                 std::make_shared<const MetadataSnapshot>(fixture)) == defaults);
      fixture.sqlServerCompatibilityLevel.reset();
      store.replace(fixture);
      cached = store.load(fixture.key);
      QVERIFY(cached && !cached->sqlServerCompatibilityLevel);
    }
    void db2CompilerOptionsUseOnlyVerifiedDatabaseMetadata() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      MetadataSnapshot fixture;
      fixture.driver = DatabaseKind::Db2;
      fixture.database = "SAMPLE";
      fixture.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      fixture.verified = true;
      fixture.db2Aggregates = {false, Db2DecimalMode::Dec31};
      const auto read = [&](const QString &database, ServerVersionOptions explicitOptions = {}) {
        return compilerVersionsWithMetadata(explicitOptions, DatabaseKind::Db2, database,
                                            std::make_shared<const MetadataSnapshot>(fixture)).db2Aggregates;
      };
      QVERIFY(read("SAMPLE") == fixture.db2Aggregates);
      QVERIFY(read("OTHER") == Db2AggregateOptions{});
      ServerVersionOptions overrides;
      overrides.db2Aggregates.largeAggregation = true;
      QVERIFY(read("SAMPLE", overrides).largeAggregation == true);
      QVERIFY(read("SAMPLE", overrides).decimalMode == Db2DecimalMode::Dec31);
      fixture.verified = false;
      QVERIFY(read("SAMPLE") == Db2AggregateOptions{});
      fixture.verified = true;
      fixture.refreshedMs -= MetadataSnapshot::ttlMs + 1;
      QVERIFY(read("SAMPLE") == Db2AggregateOptions{});
    }
    void db2SchemaSwitchUsesVerifiedCatalogAndDoesNotFallBackToOldSchema() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      MetadataSnapshot snapshot;
      snapshot.driver = DatabaseKind::Db2;
      snapshot.database = "SAMPLE";
      snapshot.searchPath = QStringList{"SALES"};
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.verified = snapshot.tablesComplete = snapshot.columnsComplete = true;
      for (const auto &schema : {QString("SALES"), QString("Archive")}) {
        MetadataObject table;
        table.kind = "table";
        table.database = snapshot.database;
        table.schema = schema;
        table.name = "ITEMS";
        table.columns = {{schema == "SALES" ? "LIVE_ID" : "ARCHIVE_ID", "INTEGER", {}, 1}};
        snapshot.objects.push_back(std::move(table));
      }
      MetadataObject schema;
      schema.kind = "schema";
      schema.database = snapshot.database;
      schema.schema = schema.name = "UNLOADED";
      snapshot.objects.push_back(std::move(schema));
      const MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));
      const NameResolutionContext names{"SAMPLE", "SALES", Dialect::Db2};
      const auto check = [&](const char* sql) { return compile(Dialect::Db2, sql, {}, &catalog, names); };
      const auto valid = check("SET SCHEMA 'Archive'; SELECT archive_id FROM items;");
      QVERIFY(valid->ok());
      const auto &select = valid->model.at(valid->model.roots.back() - 1);
      QVERIFY(select.expressions[select.projections.front().expression].binding);
      const auto wrong = check("SET SCHEMA 'Archive'; SELECT live_id FROM items;");
      QVERIFY(!wrong->ok());
      QVERIFY(wrong->diagnostics.front().code == DiagnosticCode::UnknownColumn);
      const auto deferred = check("SET SCHEMA USER; SELECT live_id FROM items;");
      QVERIFY(deferred->ok());
      const auto &unknown = deferred->model.at(deferred->model.roots.back() - 1);
      QVERIFY(!unknown.expressions[unknown.projections.front().expression].binding);
      QVERIFY(check("SET SCHEMA UNLOADED; SELECT * FROM items;")->ok());
    }
    void sqlServerIndexKeyMetadataKeepsTableOwnershipAndOrder() {
      using namespace quesail;
      using namespace quesail::sql::compiler;
      const QTemporaryDir storage;
      MetadataSnapshot snapshot;
      snapshot.key = "ordered-index-probe";
      snapshot.profileId = "test-profile";
      snapshot.identity = "memory-fixture";
      snapshot.database = "app";
      snapshot.driver = DatabaseKind::SQLServer;
      snapshot.caseSensitive = false;
      snapshot.verified = true;
      snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
      snapshot.searchPath = QStringList{QStringLiteral("sales"), QStringLiteral("dbo")};
      for (const auto *schema : {"sales", "dbo"}) {
        MetadataObject table;
        table.key = QString(schema) + "-requests";
        table.kind = "table";
        table.database = "app";
        table.schema = schema;
        table.name = "requests";
        snapshot.objects.push_back(table);
        MetadataObject index;
        index.key = QString(schema) + "-index";
        index.kind = "index";
        index.database = "app";
        index.schema = schema;
        index.name = "IX_Request";
        index.type = "requests";
        index.columns.push_back({QString(schema) == "sales" ? "region_id" : "request_id", {}, {}, 1});
        index.columns.push_back({"created_at", {}, {}, 2});
        snapshot.objects.push_back(index);
        MetadataObject statistic;
        statistic.key = QString(schema) + "-statistic";
        statistic.kind = "statistic";
        statistic.database = "app";
        statistic.schema = schema;
        statistic.name = QString(schema) + "_request_stats";
        statistic.type = "requests";
        snapshot.objects.push_back(std::move(statistic));
      }
      const NameResolutionContext context{"app", "sales", Dialect::SQLServer};
      const MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));
      QCOMPARE(catalog.tableIndexKeys(context, {"requests"}, "ix_request"),
               (std::vector<std::string>{"region_id", "created_at"}));
      QCOMPARE(catalog.tableIndexKeys(context, {"dbo", "requests"}, "ix_request"),
               (std::vector<std::string>{"request_id", "created_at"}));
      MetadataStore store(storage.filePath("metadata.sqlite"));
      store.replace(snapshot);
      const auto loaded = store.load(snapshot.key);
      QVERIFY(loaded);
      const MetadataCatalog unverified(loaded);
      QVERIFY(unverified.tableIndexKeys(context, {"requests"}, "ix_request").empty());
      auto verified = std::make_shared<MetadataSnapshot>(*loaded);
      verified->verified = true;
      const MetadataCatalog reloaded(verified);
      QCOMPARE(reloaded.tableIndexKeys(context, {"dbo", "requests"}, "IX_Request"),
               (std::vector<std::string>{"request_id", "created_at"}));
      QCOMPARE(reloaded.listTableStatistics(context, {"requests"}, 20),
               (std::vector<std::string>{"sales_request_stats"}));
      QCOMPARE(reloaded.listTableStatistics(context, {"dbo", "requests"}, 20),
               (std::vector<std::string>{"dbo_request_stats"}));
      QVERIFY(reloaded.listTableStatistics(context, {"unknown", "requests"}, 20).empty());
    }
    void routineMetadataPropertiesPersistAndReplace() {
      using namespace quesail;using namespace quesail::sql::compiler;
      QTemporaryDir owned;auto db=connectDatabase(profile_);auto token=cancellation();
      auto snapshot=collectMetadata(*db,profile_,{},token);
      MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));
      NameResolutionContext context{profile_.database.toStdString(),{},Dialect::SQLite};
      auto functions=catalog.findRoutines(context,{"sum"},false);QVERIFY(!functions.empty());
      QCOMPARE(functions.front().kind,RoutineKind::Aggregate);
      functions=catalog.findRoutines(context,{"row_number"},false);QVERIFY(!functions.empty());
      QCOMPARE(functions.front().kind,RoutineKind::Window);
      functions=catalog.findRoutines(context,{"length"},false);QVERIFY(!functions.empty());
      QCOMPARE(functions.front().kind,RoutineKind::Scalar);QCOMPARE(functions.front().volatility,FunctionVolatility::Immutable);
      auto one=compile(Dialect::SQLite,"SELECT max(1);",{},&catalog,context);QVERIFY(one->ok());
      QCOMPARE(one->model[0].expressions[one->model[0].projections[0].expression].routineKind,RoutineKind::Aggregate);
      auto two=compile(Dialect::SQLite,"SELECT max(1,2);",{},&catalog,context);QVERIFY(two->ok());
      QCOMPARE(two->model[0].expressions[two->model[0].projections[0].expression].routineKind,RoutineKind::Scalar);
      auto path=owned.filePath("cache.sqlite");MetadataStore store(path);store.replace(snapshot);
      auto loaded=store.load(snapshot.key);QVERIFY(loaded);
      QCOMPARE(loaded->objects.size(),snapshot.objects.size());
      for(int i=0;i<snapshot.objects.size();++i) {
        auto found=std::find_if(loaded->objects.cbegin(),loaded->objects.cend(),[&](const auto &o){return o.key==snapshot.objects[i].key;});
        QVERIFY(found!=loaded->objects.cend());QCOMPARE(found->routineKind,snapshot.objects[i].routineKind);QCOMPARE(found->volatility,snapshot.objects[i].volatility);
      }
      // A legacy collector has no facts. Replacing that snapshot must also
      // remove the former facts, never attach stale classification to an ID.
      for(auto &o:snapshot.objects){o.routineKind=RoutineKind::Unknown;o.volatility=FunctionVolatility::Unknown;}
      store.replace(snapshot);loaded=store.load(snapshot.key);QVERIFY(loaded);
      for(const auto &o:loaded->objects){QCOMPARE(o.routineKind,RoutineKind::Unknown);QCOMPARE(o.volatility,FunctionVolatility::Unknown);}
      auto p=profile_;p.database=path;auto raw=connectDatabase(p);
      QCOMPARE(raw->execute("PRAGMA user_version",{},token).rows[0][0].toInt(),1);
      QCOMPARE(raw->execute("SELECT count(*) FROM routine_properties",{},token).rows[0][0].toInt(),0);
    }
    void metadataBulkReadsDoNotGrowPerTableAndFutureFormatsStayUntouched(){
        using namespace quesail;auto db=connectDatabase(profile_);auto token=cancellation();
        for(int i=0;i<20;++i)db->execute(QString("CREATE TABLE meta_bulk_%1(n int)").arg(i),{},token);
        struct CountingDb final:Database{Database& delegate;int count=0;CountingDb(Database& value):delegate(value){}QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel)override{++count;return delegate.execute(sql,limits,cancel);}QStringList tables()override{return delegate.tables();}QString serverVersion()override{return delegate.serverVersion();}} counter(*db);
        auto cleanupBulk = [&] {
            for (int i = 0; i < 20; ++i)
                db->execute(QString("DROP TABLE IF EXISTS meta_bulk_%1").arg(i), {}, token);
        };
        struct ScopeDrop {
            decltype(cleanupBulk) fn;
            ~ScopeDrop() { fn(); }
        } dropOnExit{cleanupBulk};
        auto snapshot=collectMetadata(counter,profile_,{},token);QVERIFY(snapshot.tablesComplete);QCOMPARE(counter.count,6);
        cleanupBulk();
        auto future=profile_;future.database=dir_.filePath("future-cache.sqlite");{QFile empty(future.database);QVERIFY(empty.open(QIODevice::WriteOnly));}{auto owned=connectDatabase(future);owned->execute("PRAGMA user_version=99",{},token);}QFile file(future.database);QVERIFY(file.open(QIODevice::ReadOnly));auto before=file.readAll();file.close();QVERIFY_THROWS_EXCEPTION(std::runtime_error,MetadataStore{future.database});QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),before);
    }
    void metadataCompletenessExpiryAndIdentityAreConservative(){
        using namespace quesail;using namespace quesail::sql::compiler;auto db=connectDatabase(profile_);auto value=collectMetadata(*db,profile_,{},cancellation());
        auto changed=profile_;changed.name="renamed";changed.groupId="moved";changed.password="runtime-secret";QCOMPARE(metadataKey(changed,profile_.database,{}),value.key);changed.host="elsewhere";QVERIFY(metadataKey(changed,profile_.database,{})!=value.key);
        auto partial=value;partial.tablesComplete=false;partial.columnsComplete=false;MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(partial));NameResolutionContext context{profile_.database.toStdString(),{},Dialect::SQLite};
        auto c=compile(Dialect::SQLite,"SELECT missing FROM never_cached",{},&catalog,context);QVERIFY(c->ok());
        partial=value;partial.refreshedMs-=MetadataSnapshot::ttlMs+1;MetadataCatalog expired(std::make_shared<const MetadataSnapshot>(partial));QVERIFY(!expired.tableLookupComplete(context,{"absent"}));QVERIFY(!expired.findTable(context,{"orders"}));
        MetadataCatalog fresh(std::make_shared<const MetadataSnapshot>(value));QVERIFY(fresh.tableLookupComplete(context,{"absent"}));QVERIFY(!fresh.tableLookupComplete(context,{"attached","absent"}));
        auto valid=compile(Dialect::SQLite,"SELECT length('hello')",{},&fresh,context);QVERIFY(valid->ok());auto invalid=compile(Dialect::SQLite,"SELECT length()",{},&fresh,context);QVERIFY(!invalid->ok());QCOMPARE(invalid->diagnostics[0].code,DiagnosticCode::RoutineArgumentCount);
    }
    void aggregateFiltersMatchOwnedSqliteAndPostgresConversion() {
      using namespace quesail;using namespace quesail::sql::compiler;auto db=connectDatabase(profile_);auto token=cancellation();
      const std::string text="WITH t(x) AS(SELECT 1 UNION ALL SELECT 2 UNION ALL SELECT NULL) SELECT COUNT(*) FILTER(WHERE x>1),SUM(x) FILTER(WHERE x IS NOT NULL) FROM t;";
      auto converted=convertSql(Dialect::PostgreSQL,Dialect::SQLite,text);QVERIFY2(converted.ok(),converted.diagnostics.empty()?"no conversion":converted.diagnostics.front().message.c_str());
      auto expected=db->execute(QString::fromStdString(text),{},token), actual=db->execute(QString::fromStdString(converted.sql),{},token);QVERIFY2(actual.error.isEmpty(),qPrintable(actual.error));QCOMPARE(actual.rows,expected.rows);QCOMPARE(actual.rows[0][0].toInt(),1);QCOMPARE(actual.rows[0][1].toInt(),3);
    }
    void metadataTypeFamiliesAvoidSubstringGuesses() {
      using namespace quesail;using namespace quesail::sql::compiler;
      auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::PostgreSQL;snapshot->database="owned";snapshot->schema="public";snapshot->searchPath={"public"};snapshot->verified=snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();
      MetadataObject table;table.kind="table";table.database="owned";table.schema="public";table.name="t";
      for(const auto &type:{"point","interval","integer[]","integer","numeric(10,2)","double precision","character varying(30)"})table.columns.push_back({QString("c%1").arg(table.columns.size()),type});
      snapshot->objects.push_back(table);MetadataObject routine;routine.kind="function";routine.database="owned";routine.schema="public";routine.name="calculate";routine.type="integer";routine.minArgs=routine.maxArgs=1;snapshot->objects.push_back(routine);
      MetadataCatalog catalog(snapshot);NameResolutionContext names{"owned","public",Dialect::PostgreSQL};
      auto def=catalog.findTable(names,{"t"});QVERIFY(def);QCOMPARE(def->columns[0].type,ValueType::Unknown);QCOMPARE(def->columns[1].type,ValueType::Unknown);QCOMPARE(def->columns[2].type,ValueType::Unknown);QCOMPARE(def->columns[3].type,ValueType::Integer);QCOMPARE(def->columns[4].type,ValueType::Decimal);QCOMPARE(def->columns[5].type,ValueType::Decimal);QCOMPARE(def->columns[6].type,ValueType::String);
      auto result=compile(Dialect::PostgreSQL,"SELECT public.calculate(1);",{},&catalog,names);QVERIFY(result->ok());const auto &q=result->model[0];QCOMPARE(q.expressions.at(q.projections[0].expression).type,ValueType::Integer);
    }
    void metadataServiceDiskReadsNeverConnectAndDdlInvalidates(){
        using namespace quesail;QueryService service;service.setMetadataCachePath(dir_.filePath("service-metadata/catalog.sqlite"));QSignalSpy ready(&service,&QueryService::metadataCompleted);QSignalSpy invalidated(&service,&QueryService::metadataInvalidated);
        auto unreachable=profile_;unreachable.driver=DatabaseKind::PostgreSQL;unreachable.host="invalid.invalid";unreachable.password.clear();QVERIFY(service.metadata(unreachable,"offline","public","disk",false));QVERIFY(ready.wait(3000));QCOMPARE(service.sessionCount(),0);QVERIFY(!qvariant_cast<MetadataResult>(ready.takeFirst()[1]).snapshot);
        QVERIFY(service.metadata(profile_,profile_.database,{},"refresh",true));QVERIFY(ready.wait(5000));auto result=qvariant_cast<MetadataResult>(ready.takeFirst()[1]);QVERIFY2(result.error.isEmpty(),qPrintable(result.error));QVERIFY(result.snapshot && result.snapshot->usable());
        QSignalSpy done(&service,&QueryService::completed);QVERIFY(service.run(profile_,"CREATE TABLE metadata_service_owned(n)"));QVERIFY(done.wait(3000));QVERIFY(invalidated.count()>=1);auto outcome=qvariant_cast<QueryOutcome>(done.takeFirst()[0]);QVERIFY(outcome.metadataChanged);
        QVERIFY(service.metadata(profile_,profile_.database,{},"disk-after-ddl",false));QVERIFY(ready.wait(3000));result=qvariant_cast<MetadataResult>(ready.takeFirst()[1]);QVERIFY(result.snapshot && result.snapshot->invalidated);QVERIFY(!result.snapshot->usable());
        QVERIFY(service.metadata(profile_, profile_.database, {}, "race-refresh", true));
        service.invalidateMetadata(profile_.id, profile_.database);
        QVERIFY(ready.wait(5000));
        result = qvariant_cast<MetadataResult>(ready.takeFirst()[1]);
        QVERIFY(!result.snapshot && result.superseded && !result.cancelled);
        QVERIFY(result.error.contains("已失效"));
        QVERIFY(service.metadata(profile_, profile_.database, {}, "retry-refresh", true));
        QVERIFY(ready.wait(5000));
        result = qvariant_cast<MetadataResult>(ready.takeFirst()[1]);
        QVERIFY(result.snapshot && result.snapshot->usable() && !result.superseded);
        auto db=connectDatabase(profile_);db->execute("DROP TABLE metadata_service_owned",{},cancellation());
    }
    void nativeNonNullFactsRequireCurrentSnapshotAndSurviveCache() {try {
      using namespace quesail;using namespace quesail::sql::compiler;namespace opt=quesail::sql::optimizer;
      QTemporaryDir owned;ConnectionProfile p=profile_;p.id="owned-non-null-cache";p.database=owned.filePath("data.sqlite");{QFile file(p.database);QVERIFY(file.open(QIODevice::WriteOnly));}auto db=connectDatabase(p);auto token=cancellation();
      auto actual=db->execute("CREATE TABLE proof_owned(id INTEGER NOT NULL,n INTEGER)",{},token);QVERIFY(actual.error.isEmpty());
      auto snapshot=collectMetadata(*db,p,"main",token);QVERIFY(snapshot.usable());
      auto find=[&](const MetadataSnapshot &s,const QString &name)->bool{for(const auto &object:s.objects)if(object.name=="proof_owned")for(const auto &column:object.columns)if(column.name==name)return column.nonNullKnown;return false;};
      QVERIFY(find(snapshot,"id"));QVERIFY(!find(snapshot,"n"));
      auto plan=[&](MetadataSnapshotPtr data){MetadataCatalog catalog(data);auto c=compile(Dialect::SQLite,"SELECT id FROM proof_owned WHERE id IS NOT NULL",{},&catalog,{p.database.toStdString(),"main",Dialect::SQLite});if(!c->ok())throw std::runtime_error(c->diagnostics.front().message);return opt::optimize(c->model);};
      auto fired=[](const opt::OptimizationResult &r){return std::any_of(r.rules.begin(),r.rules.end(),[](const auto &rule){return rule.rule=="HepFilterNullability";});};
      auto fresh=plan(std::make_shared<const MetadataSnapshot>(snapshot));QVERIFY(fresh.ok());QVERIFY(fired(fresh));
      auto expired=snapshot;expired.refreshedMs=QDateTime::currentMSecsSinceEpoch()-MetadataSnapshot::ttlMs-1;
      auto stale=plan(std::make_shared<const MetadataSnapshot>(expired));QVERIFY(stale.ok());QVERIFY(!fired(stale));
      const auto cache=owned.filePath("cache.sqlite");
      {MetadataStore store(cache);store.replace(snapshot);auto loaded=store.load(snapshot.key);QVERIFY(loaded && !loaded->verified);QVERIFY(find(*loaded,"id"));auto unverified=plan(loaded);QVERIFY(unverified.ok());QVERIFY(!fired(unverified));}
      // Simulate a v1 cache from before this additive side table existed.
      {auto old=p;old.database=cache;auto legacy=connectDatabase(old);auto removed=legacy->execute("DROP TABLE member_constraints",{},token);QVERIFY(removed.error.isEmpty());}
      {MetadataStore store(cache);auto legacy=store.load(snapshot.key);QVERIFY(legacy && !find(*legacy,"id"));store.replace(snapshot);auto updated=store.load(snapshot.key);QVERIFY(updated && find(*updated,"id"));}
    }catch(const std::exception &e){QFAIL(e.what());}}
    void sqliteNullablePrimaryKeysCannotProveEmptyFilters() {try {
      using namespace quesail;using namespace quesail::sql::compiler;namespace opt=quesail::sql::optimizer;
      auto db=connectDatabase(profile_);auto token=cancellation();
      auto run=[&](const std::string &sql){auto r=db->execute(QString::fromStdString(sql),{},token);if(!r.error.isEmpty())throw std::runtime_error(r.error.toStdString());return r;};
      ScriptContext context(Dialect::SQLite,nullptr,{});
      auto create=[&](const std::string &sql){auto c=compile(Dialect::SQLite,sql,{},&context);QVERIFY2(c->ok(),c->diagnostics.empty()?"no model":c->diagnostics.front().message.c_str());QVERIFY(!context.observe(c->model,c->model.roots.back()));run(sql);};
      auto fired=[](const opt::OptimizationResult &r,const char *name){return std::any_of(r.rules.begin(),r.rules.end(),[&](const auto &rule){return rule.rule==name;});};
      for(const auto &entry:std::vector<std::pair<std::string,std::string>>{{"nullable_text_pk_owned","TEXT"},{"nullable_int_pk_owned","INT"}}) {
        create("CREATE TEMP TABLE "+entry.first+"(id "+entry.second+" PRIMARY KEY)");run("INSERT INTO "+entry.first+" VALUES(NULL),(NULL)");
        const auto sql="SELECT DISTINCT id FROM "+entry.first+" WHERE id IS NULL";
        auto c=compile(Dialect::SQLite,sql,{},&context);QVERIFY(c->ok());auto planned=opt::optimize(c->model);QVERIFY(planned.ok());
        QVERIFY(!fired(planned,"HepFilterNullability"));QVERIFY(!fired(planned,"HepDistinctRemove"));QCOMPARE(run(sql).rows.size(),1);
      }
      create("CREATE TEMP TABLE rowid_pk_owned(id INTEGER PRIMARY KEY)");run("INSERT INTO rowid_pk_owned VALUES(NULL),(NULL)");
      auto c=compile(Dialect::SQLite,"SELECT id FROM rowid_pk_owned WHERE id IS NULL",{},&context);QVERIFY(c->ok());auto planned=opt::optimize(c->model);QVERIFY(planned.ok());QVERIFY(fired(planned,"HepFilterNullability"));QCOMPARE(run("SELECT id FROM rowid_pk_owned WHERE id IS NULL").rows.size(),0);
      create("CREATE TEMP TABLE ctas_null_owned AS SELECT 1 AS id");run("INSERT INTO ctas_null_owned VALUES(NULL)");
      c=compile(Dialect::SQLite,"SELECT id FROM ctas_null_owned WHERE id IS NULL",{},&context);QVERIFY(c->ok());planned=opt::optimize(c->model);QVERIFY(planned.ok());QVERIFY(!fired(planned,"HepFilterNullability"));QCOMPARE(run("SELECT id FROM ctas_null_owned WHERE id IS NULL").rows.size(),1);
    }catch(const std::exception &e){QFAIL(e.what());}}
    void windowExclusionsMatchOwnedSqlitePeers() {try {
      using namespace quesail;using namespace quesail::sql::compiler;
      auto db=connectDatabase(profile_);auto token=cancellation();const auto dialect=Dialect::SQLite;
      for(const auto &mode:{QString("NO OTHERS"),QString("CURRENT ROW"),QString("GROUP"),QString("TIES")}) {
        const auto sql=QString("WITH t(x) AS(SELECT 1 UNION ALL SELECT 1 UNION ALL SELECT 2) SELECT x,COUNT(*) OVER(ORDER BY x ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE %1) AS n FROM t ORDER BY x").arg(mode);
        auto original=db->execute(sql,{},token);QVERIFY2(original.error.isEmpty(),qPrintable(original.error));QCOMPARE(original.rows.size(),3);
        const int first=mode=="NO OTHERS"?3:mode=="GROUP"?1:2,last=mode=="CURRENT ROW"?2:mode=="GROUP"?2:3;
        QCOMPARE(original.rows[0][1].toInt(),first);QCOMPARE(original.rows[1][1].toInt(),first);QCOMPARE(original.rows[2][1].toInt(),last);
        auto c=compile(dialect,sql.toStdString());QVERIFY2(c->ok(),c->diagnostics.empty()?"no model":c->diagnostics.front().message.c_str());
        auto generated=generateSql(c->model,dialect);QVERIFY(generated.ok());auto actual=db->execute(QString::fromStdString(generated.sql),{},token);QVERIFY2(actual.error.isEmpty(),qPrintable(actual.error));QCOMPARE(actual.rows,original.rows);
      }
      auto boolean=compile(dialect,"SELECT COUNT(*) OVER(ROWS TRUE PRECEDING)");QVERIFY(boolean->ok());QVERIFY(db->execute("SELECT COUNT(*) OVER(ROWS TRUE PRECEDING)",{},token).error.isEmpty());
    }catch(const std::exception &e){QFAIL(e.what());}}
    void sqliteAggregateDomainsAndTotalRunOnOwnedDatabase() {try {
      using namespace quesail;using namespace quesail::sql::compiler;
      auto profile=profile_;profile.id="owned-aggregate-domains";profile.database=dir_.filePath("aggregate-owned.sqlite");QFile file(profile.database);QVERIFY(file.open(QIODevice::WriteOnly));file.close();
      auto db=connectDatabase(profile);auto token=cancellation();
      const auto sql="SELECT typeof(AVG(1)),typeof(SUM(1)),typeof(TOTAL(NULL)),TOTAL(NULL),COUNT(*)";
      auto actual=db->execute(sql,{},token);QVERIFY2(actual.error.isEmpty(),qPrintable(actual.error));
      QCOMPARE(actual.rows[0][0].toString(),QString("real"));QCOMPARE(actual.rows[0][1].toString(),QString("integer"));QCOMPARE(actual.rows[0][2].toString(),QString("real"));QCOMPARE(actual.rows[0][3].toDouble(),0.0);
      auto c=compile(Dialect::SQLite,"SELECT AVG(1),SUM(1),TOTAL(NULL),COUNT(*)");QVERIFY(c->ok());auto generated=generateSql(c->model,Dialect::SQLite);QVERIFY(generated.ok());
      auto canonical=db->execute(QString::fromStdString(generated.sql),{},token);QVERIFY(canonical.error.isEmpty());QCOMPARE(canonical.rows[0][2].toDouble(),0.0);
    }catch(const std::exception &e){QFAIL(e.what());}}
    void generatedCanonicalSqlRunsOnOwnedSqlite(){
        using namespace quesail;using namespace quesail::sql::compiler;auto db=connectDatabase(profile_);auto token=cancellation();
        auto run=[&](const std::string& sql){auto c=compile(Dialect::SQLite,sql);if(!c->ok())throw std::runtime_error(c->diagnostics.front().message);auto generated=generateSql(c->model,Dialect::SQLite);if(!generated.ok())throw std::runtime_error(generated.diagnostics.front().message);auto result=db->execute(QString::fromStdString(generated.sql),{},token);if(!result.error.isEmpty())throw std::runtime_error(result.error.toStdString());return result;};
        run("CREATE TEMP TABLE gen_items(id INTEGER PRIMARY KEY,title TEXT NOT NULL,n INTEGER DEFAULT 0,CHECK(n>=0))");
        run("INSERT INTO gen_items(id,title) VALUES(1,'one'),(2,'two')");run("UPDATE gen_items SET n=id+1 WHERE EXISTS(SELECT 1 FROM gen_items x WHERE x.id=gen_items.id)");
        run("CREATE INDEX gen_ix ON gen_items(n DESC) WHERE n>0");run("CREATE TEMP VIEW gen_view AS SELECT id,title,n FROM gen_items");
        auto r=run("SELECT id,title,n FROM gen_view ORDER BY id");QCOMPARE(r.rows.size(),2);QCOMPARE(r.rows[0][2].toInt(),2);
        run("DELETE FROM gen_items WHERE id IN(SELECT id FROM gen_items WHERE id=2)");run("ALTER TABLE gen_items ADD extra TEXT DEFAULT 'default'");
        r=run("SELECT title,extra FROM gen_items");QCOMPARE(r.rows.size(),1);QCOMPARE(r.rows[0][1].toString(),QString("default"));
        run("DROP VIEW gen_view");run("DROP INDEX gen_ix");run("ALTER TABLE gen_items RENAME COLUMN title TO label");run("DROP TABLE gen_items");
    }
    void sqliteVirtualTableArgumentsPreserveModuleInput() {try {
        using namespace quesail;
        using namespace quesail::sql::compiler;
        const std::string source="create virtual table temp.virtual_sql_owned using 'fts5'"
            "(title, /* visible to the formatter */ body   UNINDEXED, prefix  =   '2 3');";
        const auto compiled=compile(Dialect::SQLite,source);
        QVERIFY2(compiled->ok(),compiled->diagnostics.empty()?"no virtual table":compiled->diagnostics.front().message.c_str());
        const auto &model=compiled->model.front();
        QVERIFY(model.ddl && model.ddl->virtualTable && model.ddl->virtualTable->argumentList);
        QCOMPARE(model.ddl->virtualTable->module,std::string("fts5"));
        QCOMPARE(model.ddl->virtualTable->arguments.size(),std::size_t(3));
        QCOMPARE(model.ddl->virtualTable->arguments[1].payload,std::string("body   UNINDEXED"));
        QCOMPARE(model.ddl->virtualTable->arguments[2].payload,std::string("prefix  =   '2 3'"));
        const auto formatted=formatSql(Dialect::SQLite,source);
        QVERIFY2(formatted.ok(),formatted.diagnostics.empty()?"no format":formatted.diagnostics.front().message.c_str());
        QVERIFY(formatted.syntaxSupported && formatted.sql.find("CREATE VIRTUAL TABLE")!=std::string::npos);
        QVERIFY(formatted.sql.find("/* visible to the formatter */")!=std::string::npos);
        QVERIFY(formatted.sql.find("body   UNINDEXED")!=std::string::npos);
        QVERIFY(formatted.sql.find("prefix  =   '2 3'")!=std::string::npos);
        const auto generated=generateSql(compiled->model,Dialect::SQLite);
        QVERIFY2(generated.ok(),generated.diagnostics.empty()?"no SQL":generated.diagnostics.front().message.c_str());
        QVERIFY(!convertSql(Dialect::SQLite,Dialect::PostgreSQL,source).ok());
        auto invalid=compiled->model;
        auto altered=std::make_shared<BasicVirtualTable<std::string>>(*model.ddl->virtualTable);
        altered->arguments.back().payload="broken)";
        invalid.queries.front().ddl->virtualTable=std::move(altered);
        const auto refused=generateSql(invalid,Dialect::SQLite);
        QVERIFY(!refused.ok() && refused.sql.empty());
        const auto nested=compile(Dialect::SQLite,"CREATE VIRTUAL TABLE custom USING module((x, (y)), opt = 'a,b;');");
        QVERIFY(nested->ok());
        QCOMPARE(nested->model.front().ddl->virtualTable->arguments.front().payload,std::string("(x, (y))"));

        auto db=connectDatabase(profile_);
        auto token=cancellation();
        const auto run=[&](const QString &sql) {
            auto result=db->execute(sql,{},token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        if (!run("SELECT sqlite_compileoption_used('ENABLE_FTS5')").rows.front().front().toInt()) return;
        for (const auto &creation : {source, formatted.sql, generated.sql}) {
            run(QString::fromStdString(creation));
            run("INSERT INTO temp.virtual_sql_owned(title,body) VALUES ('fast search','other'),('notes','only searchable in body')");
            const auto rows=run("SELECT title FROM temp.virtual_sql_owned WHERE virtual_sql_owned MATCH 'sear*'").rows;
            QCOMPARE(rows.size(),1);
            QCOMPARE(rows.front().front().toString(),QString("fast search"));
            run("DROP TABLE temp.virtual_sql_owned");
        }
    }catch(const std::exception &e){QFAIL(e.what());}}
    void sqliteTriggerRowsBindAndExecuteAsOneStatement() {try {
        using namespace quesail;
        using namespace quesail::sql::compiler;
        auto profile=profile_;
        profile.id="owned-trigger-compiler";
        profile.database=dir_.filePath("trigger-compiler.sqlite");
        QFile file(profile.database);QVERIFY(file.open(QIODevice::WriteOnly));file.close();
        auto db=connectDatabase(profile);
        auto token=cancellation();
        const auto run=[&](const QString &sql) {
            auto result=db->execute(sql,{},token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        const std::string inventory="CREATE TABLE inventory(id INTEGER PRIMARY KEY,quantity INT);";
        const std::string events="CREATE TABLE inventory_events(id INT,before_value INT,after_value INT,note TEXT);";
        run(QString::fromStdString(inventory));
        run(QString::fromStdString(events));
        run("INSERT INTO inventory VALUES(1,7)");
        const std::string source="create trigger if not exists audit_qty after update of quantity,ignored_name on inventory "
            "for each row when NEW.quantity<>old.quantity begin "
            "insert into inventory_events values(NEW.id, old.quantity, NEW.quantity, ';');"
            "select case when NEW.quantity>0 then ';' else 'other' end;"
            "update inventory_events set note = note || 'changed' where id=NEW.id; end;";
        const auto compiled=compile(Dialect::SQLite,inventory+events+source);
        QVERIFY2(compiled->ok(),compiled->diagnostics.empty()?"missing trigger model":compiled->diagnostics.front().message.c_str());
        const auto &trigger=compiled->model.queries.at(compiled->model.roots.back()-1);
        QVERIFY(trigger.trigger && trigger.trigger->body.size()==3);
        QCOMPARE(trigger.tables.size(),std::size_t(2));
        QVERIFY(trigger.tables[0].pseudo && trigger.tables[1].pseudo);
        QVERIFY(trigger.transactionEffect==TransactionEffect::TransactionalDdl);
        const auto &insert=compiled->model.queries.at(trigger.trigger->body.front()-1);
        QCOMPARE(insert.scope.parent,std::optional<std::size_t>(trigger.id));
        const auto &oldValue=insert.expressions.at(insert.rows.front().at(1));
        const auto &newValue=insert.expressions.at(insert.rows.front().at(2));
        QVERIFY(oldValue.binding && newValue.binding && oldValue.binding->scope==trigger.id && newValue.binding->scope==trigger.id);
        QCOMPARE(oldValue.binding->table,std::size_t(0));
        QCOMPARE(newValue.binding->table,std::size_t(1));
        const auto formatted=formatSql(Dialect::SQLite,source);
        QVERIFY2(formatted.ok(),formatted.diagnostics.empty()?"no trigger format":formatted.diagnostics.front().message.c_str());
        QVERIFY(formatted.syntaxSupported && formatted.sql.find("\nBEGIN\n")!=std::string::npos);
        const auto converted=convertSql(Dialect::SQLite,Dialect::SQLite,source);
        QVERIFY2(converted.ok(),converted.diagnostics.empty()?"no trigger round trip":converted.diagnostics.front().message.c_str());
        QVERIFY(!convertSql(Dialect::SQLite,Dialect::PostgreSQL,source).ok());
        QVERIFY(convertSql(Dialect::SQLite,Dialect::SQLite,source+" SELECT ';';").ok());
        const auto dropped=convertSql(Dialect::SQLite,Dialect::SQLite,"DROP TRIGGER IF EXISTS audit_qty;");
        QVERIFY(dropped.ok());
        for (const auto &creation : {source,formatted.sql,converted.sql}) {
            const auto created=db->executeDefinition(QString::fromStdString(creation),{},token);
            QVERIFY2(created.error.isEmpty(),qPrintable(created.error));
            run("UPDATE inventory SET quantity=quantity WHERE id=1");
            QCOMPARE(run("SELECT count(*) FROM inventory_events").rows.front().front().toInt(),0);
            run("UPDATE inventory SET quantity=quantity+1 WHERE id=1");
            const auto rows=run("SELECT before_value,after_value,note FROM inventory_events").rows;
            QCOMPARE(rows.size(),1);QCOMPARE(rows[0][0].toInt(),7);QCOMPARE(rows[0][1].toInt(),8);
            QCOMPARE(rows[0][2].toString(),QString(";changed"));
            run(QString::fromStdString(dropped.sql));
            run("UPDATE inventory SET quantity=7");
            run("DELETE FROM inventory_events");
        }
        QueryService service;
        QSignalSpy finished(&service,&QueryService::completed);
        QueryExecutionOptions options;options.sessionId="owned-trigger-query";
        QVERIFY(service.run(profile,QString::fromStdString(source+" UPDATE inventory SET quantity=8; SELECT note FROM inventory_events;"),{},options));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,3000);
        const auto output=qvariant_cast<QueryOutcome>(finished.takeFirst().front());
        QVERIFY2(output.result.error.isEmpty(),qPrintable(output.result.error));
        QCOMPARE(output.executedStatements,3);
        QCOMPARE(output.analysis.statements.front().state,SqlAnalysisState::Parsed);
        QCOMPARE(output.result.rows.front().front().toString(),QString(";changed"));
        run("ATTACH DATABASE ':memory:' AS attached");
        run("CREATE TABLE attached.inventory(id INT)");
        run("CREATE TABLE attached.changes(id INT)");
        const std::string good="CREATE TRIGGER attached.log_id AFTER INSERT ON attached.inventory "
                               "BEGIN INSERT INTO changes VALUES(NEW.id); END;";
        const auto generated=convertSql(Dialect::SQLite,Dialect::SQLite,good);
        QVERIFY(generated.ok());
        const auto created=db->executeDefinition(QString::fromStdString(generated.sql),{},token);
        QVERIFY2(created.error.isEmpty(),qPrintable(created.error));
        run("INSERT INTO attached.inventory VALUES(42)");
        QCOMPARE(run("SELECT id FROM attached.changes").rows.front().front().toInt(),42);
        const std::string bad="CREATE TRIGGER logs_wrong AFTER INSERT ON attached.inventory BEGIN SELECT NEW.id; END;";
        QVERIFY(!compile(Dialect::SQLite,bad)->ok());
        bool rejected=false;
        try { rejected=!db->executeDefinition(QString::fromStdString(bad),{},token).error.isEmpty(); }
        catch (const std::exception &) { rejected=true; }
        QVERIFY(rejected);
        QVERIFY(!compile(Dialect::SQLite,"CREATE TRIGGER logs_wrong AFTER INSERT ON inventory "
            "BEGIN SELECT id FROM attached.changes; END;")->ok());
    }catch(const std::exception &e){QFAIL(e.what());}}
    void localAstAnalysisDoesNotConnectExecuteOrChangeTransactions(){
        using namespace quesail;QueryService service;QSignalSpy done(&service,&QueryService::completed);QueryExecutionOptions options;options.sessionId="owned-ast-local";options.analyzeOnly=true;
        auto unreachable=profile_;unreachable.driver=DatabaseKind::PostgreSQL;unreachable.host="invalid.invalid";unreachable.database="never_connected";unreachable.password.clear();
        QVERIFY(service.run(unreachable,"INSERT INTO items(id) SELECT id FROM other; UPDATE items SET id=2; DELETE FROM items",{},options));QVERIFY(done.wait(3000));
        auto parsed=qvariant_cast<QueryOutcome>(done.takeFirst()[0]);QVERIFY(parsed.analyzedOnly);QVERIFY(parsed.result.error.isEmpty());QCOMPARE(parsed.attemptedStatements,0);QCOMPARE(parsed.executedStatements,0);QCOMPARE(service.sessionCount(),0);
        QCOMPARE(parsed.analysis.statements.size(),3);QCOMPARE(parsed.analysis.statements[0].kind,QString("INSERT"));QVERIFY(!parsed.analysis.statements[0].unifiedAst.isEmpty());QVERIFY(parsed.analysis.statements[0].generatedSql.contains("INSERT INTO"));QVERIFY(queryAnalysisText(parsed).contains("仅解析 · 未执行"));
        auto run=[&](const QString& sql){if(!service.run(profile_,sql,{},options) || !done.wait(3000))throw std::runtime_error("owned AST transaction test timed out");return qvariant_cast<QueryOutcome>(done.takeFirst()[0]);};
        options.analyzeOnly=false;options.autoCommit=false;auto r=run("CREATE TEMP TABLE ast_owned(n);INSERT INTO ast_owned VALUES(7)");QVERIFY(r.result.error.isEmpty());QCOMPARE(r.transactionState,TransactionState::Active);
        options.analyzeOnly=true;r=run("DELETE FROM ast_owned");QVERIFY(r.result.error.isEmpty());QCOMPARE(r.transactionState,TransactionState::Active);QCOMPARE(r.attemptedStatements,0);
        options.analyzeOnly=false;r=run("SELECT n FROM ast_owned");QVERIFY(r.result.error.isEmpty());QCOMPARE(r.result.rows[0][0].toInt(),7);
        options.transaction=TransactionAction::Rollback;r=run({});QVERIFY(r.result.error.isEmpty());QCOMPARE(r.transactionState,TransactionState::Idle);
    }
    void compilerAnalysisRunsInsideExecutionWithoutChangingSql(){
        using namespace quesail;QueryService service;QSignalSpy done(&service,&QueryService::completed);
        QueryExecutionOptions options;options.sessionId="owned-compiler-pipeline";
        auto run=[&](const QString& sql){
            if(!service.run(profile_,sql,{},options) || !done.wait(3000))throw std::runtime_error("owned compiler pipeline timeout");
            return qvariant_cast<QueryOutcome>(done.takeFirst()[0]);
        };
        auto result=run("CREATE TEMP TABLE compiler_pipeline(n); INSERT INTO compiler_pipeline VALUES(7); "
            "WITH q AS (SELECT n FROM compiler_pipeline) SELECT CASE WHEN n=7 THEN n ELSE 0 END, "
            "(SELECT count(*) FROM compiler_pipeline) AS total FROM q; "
            "SELECT n,sum(n) OVER(ROWS BETWEEN UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING EXCLUDE NO OTHERS) AS window_total FROM compiler_pipeline; "
            "UPDATE compiler_pipeline SET n=n+1; SELECT n FROM compiler_pipeline; "
            "WITH RECURSIVE owned_seq(n) AS(VALUES(1) UNION ALL SELECT n+1 FROM owned_seq WHERE n<8) SELECT MAX(n) FROM owned_seq;");
        QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.executedStatements,7);
        QCOMPARE(result.result.rows[0][0].toInt(),8);QCOMPARE(result.results[2].rows[0][0].toInt(),7);
        QCOMPARE(result.results[2].rows[0][1].toInt(),1);QCOMPARE(result.results[3].rows[0][1].toInt(),7);
        QCOMPARE(result.analysis.statements.size(),7);
        QCOMPARE(result.analysis.statements[2].state,SqlAnalysisState::Parsed);
        QCOMPARE(result.analysis.statements[2].queries,3);
        QCOMPARE(result.analysis.statements[3].state,SqlAnalysisState::Parsed);
        QVERIFY(QJsonDocument(result.analysis.statements[3].unifiedAst).toJson().contains("exclusion"));
        QCOMPARE(result.analysis.statements[6].state,SqlAnalysisState::Parsed);
        QVERIFY(QJsonDocument(result.analysis.statements[6].unifiedAst).toJson().contains("workingTableOf"));
        QCOMPARE(result.analysis.statements[1].state,SqlAnalysisState::Parsed);QCOMPARE(result.analysis.statements[4].state,SqlAnalysisState::Parsed);
        QCOMPARE(result.analysis.statements[4].kind,QString("UPDATE"));QVERIFY(!result.analysis.statements[4].unifiedAst.isEmpty());
        auto pragma=run("PRAGMA table_info(compiler_pipeline)");
        QVERIFY(pragma.result.error.isEmpty());QCOMPARE(pragma.executedStatements,1);
        QCOMPARE(pragma.analysis.statements.front().state,SqlAnalysisState::Parsed);
        QCOMPARE(pragma.analysis.statements.front().kind,QString("PRAGMA"));
        QCOMPARE(pragma.result.rows.front().at(1).toString(),QString("n"));
        auto settings=run("PRAGMA temp.cache_size = -23; PRAGMA temp.cache_size;");
        QVERIFY2(settings.result.error.isEmpty(),qPrintable(settings.result.error));
        QCOMPARE(settings.result.rows.front().front().toInt(),-23);
        auto literal=run("SELECT '/*literal*/;中文',length('中文')");
        QVERIFY(literal.result.error.isEmpty());QCOMPARE(literal.result.rows[0][0].toString(),QString("/*literal*/;中文"));
        QCOMPARE(literal.result.rows[0][1].toInt(),2);
        QSignalSpy thrown(&service,&QueryService::statementProgress);
        auto failed=run("SELECT 1; SELECT * FROM owned_missing_compiler_table; SELECT 3;");
        QCOMPARE(thrown.size(),4);
        const auto last = thrown.last().at(0).value<StatementExecutionProgress>();
        QCOMPARE(last.statementIndex,2);
        QVERIFY(last.completed && !last.succeeded && !last.cancelled);
        QVERIFY(last.error.contains("owned_missing_compiler_table"));
        QCOMPARE(last.sqlPreview,QString("SELECT * FROM owned_missing_compiler_table"));
        QVERIFY(!failed.result.error.isEmpty());QCOMPARE(failed.executedStatements,1);QCOMPARE(failed.failedStatement,1);
        QCOMPARE(failed.analysis.totalStatements,3);QVERIFY(queryAnalysisText(failed).contains("未执行"));
        // A driver error after a successful write must stop the script before the DELETE.
        options.traceStatements = true;
        const auto setup = run("CREATE TEMP TABLE markers (id INTEGER PRIMARY KEY, label TEXT); "
                               "INSERT INTO markers VALUES(1, 'one;first');");
        QVERIFY2(setup.result.error.isEmpty(), qPrintable(setup.result.error));
        const QString writes = "INSERT INTO markers VALUES(2, '中文😀;two'); "
                               "INSERT INTO markers VALUES(1, 'duplicate'); DELETE FROM markers WHERE id=1;";
        QSignalSpy progress(&service,&QueryService::statementProgress);
        const auto duplicate = run(writes);
        QCOMPARE(progress.size(),4);
        for (int i=0;i<4;++i) {
            const auto event = progress.at(i).at(0).value<StatementExecutionProgress>();
            QCOMPARE(event.sessionId,options.sessionId);
            QCOMPARE(event.statementIndex,1+i/2);
            QCOMPARE(event.totalStatements,3);
            QCOMPARE(event.completed,i%2!=0);
            if (event.completed) {
                QCOMPARE(event.succeeded,i==1);
                QCOMPARE(event.error.isEmpty(),i==1);
                QVERIFY(!event.cancelled);
            }
        }
        QVERIFY(!duplicate.result.error.isEmpty());
        QCOMPARE(duplicate.analysis.totalStatements, 3);
        QCOMPARE(duplicate.attemptedStatements, 2);
        QCOMPARE(duplicate.failedStatement, 1);
        QCOMPARE(duplicate.statementTrace.size(), 2);
        const auto &trace = duplicate.statementTrace.last();
        QCOMPARE(trace.index, 1);
        QCOMPARE(writes.mid(trace.begin, trace.end - trace.begin),
                 QString("INSERT INTO markers VALUES(1, 'duplicate')"));
        options.traceStatements = false;
        const auto remaining = run("SELECT id, label FROM markers ORDER BY id;");
        QVERIFY2(remaining.result.error.isEmpty(), qPrintable(remaining.result.error));
        QCOMPARE(remaining.result.rows.size(), 2);
        QCOMPARE(remaining.result.rows[0][1].toString(), QString("one;first"));
        QCOMPARE(remaining.result.rows[1][1].toString(), QString("中文😀;two"));
        auto invalid=run("SELECT FROM");QVERIFY(!invalid.result.error.isEmpty());QCOMPARE(invalid.executedStatements,0);QCOMPARE(invalid.attemptedStatements,1);QVERIFY(invalid.result.error.contains("FROM"));
        QCOMPARE(invalid.analysis.statements[0].state,SqlAnalysisState::NotCovered);
        QString many;for(int i=0;i<70;++i)many+=QString("SELECT %1;").arg(i);
        auto bounded=run(many);QVERIFY(bounded.result.error.isEmpty());QCOMPARE(bounded.executedStatements,70);
        QCOMPARE(bounded.result.rows[0][0].toInt(),69);QVERIFY(bounded.analysis.truncated);QCOMPARE(bounded.analysis.statements.size(),64);
    }
    void sqlServerMergeRetainsOriginalTerminatorAcrossAnalysisAndExecutionSlices(){
        using namespace quesail;const std::string source="MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE; SELECT 1;";
        auto spans=sql::splitStatements(source,sql::Dialect::SQLServer);QCOMPARE(spans.size(),std::size_t(2));
        auto text=sql::statementSource(source,spans[0],sql::Dialect::SQLServer);QVERIFY(text.back()==';');
        QCOMPARE(sql::statementSource(source,spans[1],sql::Dialect::SQLServer),std::string_view(" SELECT 1;"));
        auto p=profile_;p.driver=DatabaseKind::SQLServer;
        auto analysis=analyzeQueryScript(p,{},source,spans,cancellation());QCOMPARE(analysis.statements[0].state,SqlAnalysisState::Parsed);
        const std::string absent="MERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE";
        auto missing=sql::splitStatements(absent,sql::Dialect::SQLServer);QVERIFY(sql::statementSource(absent,missing[0],sql::Dialect::SQLServer).back()!=';');
        analysis=analyzeQueryScript(p,{},absent,missing,cancellation());QCOMPARE(analysis.statements[0].state,SqlAnalysisState::NotCovered);
        const std::string procedure="CREATE PROC p @p INTEGER AS BEGIN SELECT @p; SELECT @p+1; END;\nGO\nSELECT 1;";
        auto batches=sql::splitStatements(procedure,sql::Dialect::SQLServer);QCOMPARE(batches.size(),std::size_t(2));QVERIFY(batches[0].compound);
    }
    void sqlServerLineCommentsKeepFollowingClauses() {
        using namespace quesail;
        const auto dialect = sql::Dialect::SQLServer;
        auto profile = profile_;
        profile.driver = DatabaseKind::SQLServer;
        for (const std::string newline : {"\n", "\r\n"}) {
            for (const std::string clause : {"AND e.visible = 1", "ORDER BY e.id"}) {
                const auto query = "SELECT e.id FROM dbo.entries e WHERE e.tag = N'--demo' -- ; GO" +
                                   newline + clause;
                const auto script = query + ";" + newline + "GO" + newline + "SELECT 17;";
                const auto parts = sql::splitStatements(script, dialect);
                QCOMPARE(parts.size(), std::size_t(2));
                const auto source = sql::statementSource(script, parts.front(), dialect);
                QVERIFY(source == query || source == query + ";");
                const auto analysis = analyzeQueryScript(profile, "dbo", script, parts, cancellation());
                QCOMPARE(analysis.statements.size(), 2);
                const auto &first = analysis.statements.front();
                QVERIFY2(first.state == SqlAnalysisState::Parsed, qPrintable(first.detail));
            }
        }
        const auto commentOnly = sql::splitStatements("SELECT 1; -- ORDER BY ignored; GO", dialect);
        QCOMPARE(commentOnly.size(), std::size_t(1));
    }

    void sqlServerTemporaryNameBoundaries() {
        using namespace quesail;
        const std::string statement = "SELECT * INTO #select FROM ##库存 JOIN #123 ON 1=1;";
        const auto lexed = sql::lex(statement, sql::Dialect::SQLServer);
        QVERIFY(lexed.diagnostics.empty());
        std::vector<std::string> names;
        for (const auto &token : lexed.tokens) {
            if (statement[token.begin] != '#') continue;
            QVERIFY(token.kind == sql::TokenKind::Word);
            names.push_back(statement.substr(token.begin, token.end - token.begin));
        }
        QVERIFY(names == std::vector<std::string>({"#select", "##库存", "#123"}));
        const auto batch = sql::splitStatements("SELECT 1 AS id INTO #begin; SELECT id FROM #begin;",
                                                sql::Dialect::SQLServer);
        QCOMPARE(batch.size(), std::size_t(2));
        const auto comment = sql::lex("SELECT 1 #select", sql::Dialect::MySQL);
        QVERIFY(comment.tokens.back().kind == sql::TokenKind::Comment);
    }
    void standaloneCursorScripts() {
        using namespace quesail::sql;
        using D = Dialect;
        for (const std::string marked : {
                "DELIMITER //\nCREATE PROCEDURE p() BEGIN SELECT |1; END//\nDELIMITER ;",
                "SELECT '🍂';\nDELIMITER $$\nDELETE FROM ignored$$\nCREATE PROCEDURE p() BEGIN SELECT |1; END$$",
                "DELIMITER //\nSELECT 1//CREATE PROCEDURE p() BEGIN SELECT |1; END//",
                "DELIMITER //\nSELECT |1;//\nDELIMITER ;",
                "DELIMITER //\nSELECT 1//\nDELIMITER ;\nSELECT |2;"}) {
            auto original = marked;
            const auto caret = original.find('|');
            original.erase(caret, 1);
            const auto target = statementAtOffset(original, D::MySQL, caret);
            QVERIFY(target.span);
            const auto raw = statementSource(original, *target.span, D::MySQL);
            const auto submitted = target.scriptPrefix + std::string(raw);
            QVERIFY(submitted.find("ignored") == std::string::npos);
            const auto spans = splitStatements(submitted, D::MySQL);
            QCOMPARE(int(spans.size()), 1);
            const auto reparsed = statementSource(submitted, spans.front(), D::MySQL);
            QVERIFY(reparsed == raw || reparsed == "\n" + std::string(raw));
            QCOMPARE(spans.front().compound, target.span->compound);
        }
        for (const auto dialect : {D::MySQL, D::SQLServer}) {
            const std::string separator = dialect == D::MySQL ? "DELIMITER //" : "GO";
            const std::string first = "DELETE FROM q;\n" + separator + "\n";
            const std::string last = "\n" + separator + "\nDELETE FROM q";
            QVERIFY(!statementAtOffset(first, dialect, first.size()).span);
            QVERIFY(!statementAtOffset(last, dialect, 0).span);
        }
    }
    void statementCursorClientBoundaries() {
        using namespace quesail::sql;
        using D = Dialect;
        const auto locate = [](D dialect, std::string marked, std::string expected) {
            const auto pos = marked.find('|');
            QVERIFY(pos != std::string::npos);
            marked.erase(pos, 1);
            const auto result = statementAtOffset(marked, dialect, pos);
            QCOMPARE(result.clientCommand, expected.empty());
            QCOMPARE(bool(result.span), !expected.empty());
            if (result.span) {
                QVERIFY(statementSource(marked, *result.span, dialect) == expected);
                const auto statements = splitStatements(marked, dialect);
                QVERIFY(std::any_of(statements.begin(), statements.end(), [&](const auto &s) {
                    return s.begin == result.span->begin && s.end == result.span->end;
                }));
            }
        };
        locate(D::MySQL, "DELIMITER |//", "");
        locate(D::MySQL, "SELECT 1;\nDELIMITER //|", "");
        locate(D::MySQL, "\xEF\xBB\xBF  | DELIMITER //\nDELETE FROM q//", "");
        locate(D::MySQL, "SELECT |1;\nDELIMITER //\nDELETE FROM q//", "SELECT 1");
        locate(D::MySQL, "DELIMITER $$\nSELECT 1$|$\nDELETE FROM q$$", "\nSELECT 1");
        locate(D::MySQL, "DELIMITER $$\nSELECT a$$|SELECT 2$$", "SELECT 2");
        locate(D::MySQL, "DELIMITER //\r\nSELECT 1//|\r\nDELETE FROM q//", "\nSELECT 1");
        locate(D::MySQL, "DELIMITER //\rSELECT 1//\rDELIMITE|R ;\rDELETE FROM q;", "");
        locate(D::MySQL, "DELIMITER //\nSELECT 1// #尾|注\nDELETE FROM q//", "\nSELECT 1");
        locate(D::MySQL, "SELECT 'x\nDELIMI|TER $$\ny'; SELECT 2;", "SELECT 'x\nDELIMITER $$\ny'");
        locate(D::MySQL, "SELECT 1; /* DEL|IMITER // */ SELECT 2;", "SELECT 1");
        locate(D::MySQL, "!set plsqlUseS|lash true\nDELETE FROM q;", "");
        locate(D::Firebird, "SET TERM ^ ;|\nDELETE FROM q^", "");
        locate(D::Firebird, "  | SET TERM ^ ;\nDELETE FROM q^", "");
        locate(D::Firebird, "SET TERM ^ ; SELECT 1^|\nDELETE FROM q^", " SELECT 1");
        locate(D::SQLServer, "SELECT 1;\nG|O\nDELETE FROM q;", "");
        locate(D::SQLServer, "SELECT 1\n  | GO -- separator\nDELETE FROM q;", "");
        locate(D::SQLServer, "SELECT 1\nGO\nSE|LECT 2;", "\nSELECT 2;");
        locate(D::SQLServer, "SELECT 'a\nG|O\nb';\nGO\nDELETE FROM q;", "SELECT 'a\nGO\nb';");
        locate(D::Oracle, "BEGIN N|ULL; END;\n/\nDELETE FROM q;", "BEGIN NULL; END;\n");
        locate(D::Oracle, "BEGIN NULL; END;\n/|\nDELETE FROM q;", "");
        const auto comment = statementAtOffset("-- only", D::MySQL, 4);
        QVERIFY(!comment.span && !comment.clientCommand);
        QVERIFY(!statementAtOffset("SELECT 1", D::MySQL, 9).span);
        QVERIFY_EXCEPTION_THROWN(splitStatements("DELIMITER //", D::MySQL), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(statementAtOffset("SELECT 1; SELECT 2;", D::MySQL, 3, {1024, 1}), std::runtime_error);
    }
    void sqlSourcePrefixAndCommentLines() {
        using namespace quesail;
        namespace sc = sql::compiler;
        const std::string bom = "\xEF\xBB\xBF";
        for (const auto dialect : {sql::Dialect::PostgreSQL, sql::Dialect::SQLServer, sql::Dialect::MySQL,
                                   sql::Dialect::SQLite, sql::Dialect::Oracle}) {
            const auto frontend = dialect == sql::Dialect::PostgreSQL ? sc::Dialect::PostgreSQL :
                                  dialect == sql::Dialect::SQLServer ? sc::Dialect::SQLServer :
                                  dialect == sql::Dialect::MySQL ? sc::Dialect::MySQL :
                                  dialect == sql::Dialect::SQLite ? sc::Dialect::SQLite : sc::Dialect::Oracle;
            const auto select = "SELECT '" + bom + ";' AS marker" +
                                (dialect == sql::Dialect::Oracle ? " FROM dual" : "");
            for (const std::string lead : {"", "-- 首行; GO\r\n", "/* ; */\n"}) {
                const auto text = bom + lead + select + ";";
                const auto tokens = sql::lex(text, dialect);
                QVERIFY(!tokens.tokens.empty());
                QCOMPARE(tokens.tokens.front().begin, bom.size());
                const auto spans = sql::splitStatements(text, dialect);
                QCOMPARE(spans.size(), std::size_t(1));
                QCOMPARE(spans.front().begin, bom.size());
                const auto part = sql::statementSource(text, spans.front(), dialect);
                QCOMPARE(std::string(part), lead + select + (dialect == sql::Dialect::SQLServer ? ";" : ""));
                const auto parsed = sc::compile(frontend, text);
                QVERIFY(parsed->ok());
                QCOMPARE(parsed->model.front().origin.begin, bom.size() + lead.size());
                QVERIFY(sc::checkSqlScript(frontend, text).ok());
                const auto formatted = sc::formatSql(frontend, text, {});
                QVERIFY(formatted.ok() && formatted.sql.find("'" + bom + ";'") != std::string::npos);
            }
        }
        const auto batch = bom + "DECLARE @n int=1; SELECT @n;\nGO\nSELECT 2;";
        const auto batches = sql::splitStatements(batch, sql::Dialect::SQLServer);
        QCOMPARE(batches.size(), std::size_t(2));
        QVERIFY(batches.front().compound);
        QCOMPARE(batches.front().begin, bom.size());
        QVERIFY(sc::checkSqlScript(sc::Dialect::SQLServer, batch).ok());
        const auto mysql = bom + "DELIMITER //\nSELECT 1//\nDELIMITER ;\nSELECT 2;";
        const auto statements = sql::splitStatements(mysql, sql::Dialect::MySQL);
        QCOMPARE(statements.size(), std::size_t(2));
        QCOMPARE(sql::statementSource(mysql, statements.front(), sql::Dialect::MySQL), std::string_view("\nSELECT 1"));
        QVERIFY(sc::checkSqlScript(sc::Dialect::MySQL, mysql).ok());
        const auto formatted = sc::formatSql(sc::Dialect::MySQL, mysql, {});
        QVERIFY(formatted.ok() && sc::checkSqlScript(sc::Dialect::MySQL, formatted.sql).ok());
        for (const std::string newline : {"\n", "\r", "\r\n"}) {
            const auto source = "-- 说明; :ignore" + newline + "SELECT 1; -- ;" + newline + "SELECT 2;";
            const auto parts = sql::splitStatements(source, sql::Dialect::PostgreSQL);
            QCOMPARE(parts.size(), std::size_t(2));
            QCOMPARE(parts.back().end, source.size() - 1);
            sc::LanguageOptions language;
            language.extension = sc::SqlExtension::Vastbase;
            QVERIFY(sc::checkSqlScript(sc::Dialect::PostgreSQL, source, language).ok());
        }
        {
            const std::string pg = "/* outer /* nested */ comment */ SELECT E'a\\'b', $$body$$, a <-> b, j->>'k';";
            const auto r = sql::lex(pg, sql::Dialect::PostgreSQL);
            QVERIFY(r.diagnostics.empty());
            QVERIFY(!r.tokens.empty() && r.tokens.front().kind == sql::TokenKind::Comment);
            QCOMPARE(pg.substr(r.tokens.front().begin, r.tokens.front().end - r.tokens.front().begin),
                     std::string("/* outer /* nested */ comment */"));
            const std::string h2 = "SET MODE MSSQLServer; SELECT [col];";
            const auto h2Toks = sql::lex(h2, sql::Dialect::H2);
            QVERIFY(h2Toks.diagnostics.empty() && !h2Toks.tokens.empty() && h2Toks.tokens.back().h2BracketIdentifiers);
            const std::string ora = "SELECT q'[hello]' FROM dual;";
            const auto oraToks = sql::lex(ora, sql::Dialect::Oracle);
            QVERIFY(oraToks.diagnostics.empty());
            QVERIFY(std::any_of(oraToks.tokens.begin(), oraToks.tokens.end(), [&](const auto &tok) {
                return tok.kind == sql::TokenKind::String &&
                       ora.substr(tok.begin, tok.end - tok.begin) == "q'[hello]'";
            }));
            const std::string cr = "SELECT 1:::int, b'a\\'b';";
            const auto crToks = sql::lex(cr, sql::Dialect::CockroachDb);
            QVERIFY(crToks.diagnostics.empty());
        }
    }
    void polarDbHintStatementSources() {
        using namespace quesail;
        const auto dialect = sql::Dialect::PostgreSQL;
        const std::string first = "/*+ SET(polar_csi.enable_query on) */ SELECT id FROM items";
        const std::string second = "\nSELECT /*+ IndexScan(t idx) /* ; :ignored */ */ id FROM items t";
        const auto script = first + ";" + second + ";";
        const auto spans = sql::splitStatements(script, dialect);
        QCOMPARE(spans.size(), std::size_t(2));
        QCOMPARE(sql::statementSource(script, spans.front(), dialect), std::string_view(first));
        QCOMPARE(sql::statementSource(script, spans.back(), dialect), std::string_view(second));
        const auto parameters = inspectQueryParameters(DatabaseKind::PolarDbPostgres, QString::fromStdString(script), {}, {});
        QVERIFY(parameters.parameters.empty());
    }
    void clientCommentsAndRoutineBoundaries() {
        using namespace quesail;
        const std::string batch = "-- leading ;\r\nSELECT 1\r\n  gO -- note ;\r\n"
            "IF 1=1 BEGIN SELECT 'GO -- '; SELECT 2; END;\r\nGO\t-- end\r\nSELECT 3;";
        const auto split = sql::splitStatements(batch, sql::Dialect::SQLServer);
        QCOMPARE(split.size(), std::size_t(3));
        QVERIFY(!split[0].compound);
        QVERIFY(split[1].compound);
        QVERIFY(!split[2].compound);
        QCOMPARE(sql::statementSource(batch, split[2], sql::Dialect::SQLServer), std::string_view("\nSELECT 3;"));
        const std::string proc = "CREATE PROC p AS BEGIN SELECT 1; SELECT 2; END;\nGO -- end\nSELECT 3;";
        const auto routines = sql::splitStatements(proc, sql::Dialect::SQLServer);
        QCOMPARE(routines.size(), std::size_t(2));
        QVERIFY(routines.front().compound);
        const auto mysql = sql::splitStatements("SELECT 1 -- end ;\r\n;\r\nSELECT 'go;';", sql::Dialect::MySQL);
        QCOMPARE(mysql.size(), std::size_t(2));
        for (const std::string eol : {"\r", "\n", "\r\n"}) {
            const auto reset = "DELIMITER //" + eol + "SELECT 1//" + eol +
                "delimiter;  " + eol + "SELECT 2;SELECT 3;";
            const auto statements = sql::splitStatements(reset, sql::Dialect::MySQL);
            QCOMPARE(statements.size(), std::size_t(3));
            QCOMPARE(reset.substr(statements.back().begin), std::string("SELECT 3;"));
            const auto atSigns = "DELIMITER @@" + eol +
                "CREATE PROCEDURE p() BEGIN SELECT 'a@@b'; SELECT 2; END@@" + eol + "DELIMITER ;" + eol + "CALL p();";
            const auto terminated = sql::splitStatements(atSigns, sql::Dialect::MySQL);
            QCOMPARE(terminated.size(), std::size_t(2));
            QVERIFY(terminated.front().compound);
            QCOMPARE(atSigns.substr(terminated.front().end, 2), std::string("@@"));
            QCOMPARE(atSigns.substr(terminated.back().end), std::string(";"));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                sql::splitStatements("DELIMITER ##" + eol + "SELECT 1##", sql::Dialect::MySQL));
        }
        const std::string backticks = "DELIMITER $$\n"
            "SELECT 1 AS `suffix\\`, @`a\\``$$?\\`, 'a\\';?', \"b\\\";?\"$$\n"
            "DELIMITER ;\nSELECT ?;";
        const auto quoted = sql::splitStatements(backticks, sql::Dialect::MySQL);
        QCOMPARE(quoted.size(), std::size_t(2));
        const auto bindings = inspectQueryParameters(DatabaseKind::MySQL,
            QString::fromStdString(backticks), {}, {});
        QCOMPARE(bindings.parameters.size(), 1);
        QCOMPARE(bindings.parameters.front().locations.size(), 1);
        QCOMPARE(bindings.parameters.front().locations.front().line, 4);
        QCOMPARE(bindings.parameters.front().locations.front().byteColumn, 8);
        const auto trigger = inspectQueryParameters(DatabaseKind::Dameng,
            "CREATE TRIGGER changed BEFORE UPDATE ON t FOR EACH ROW BEGIN :NEW.id := :OLD.id; END;\n/\n"
            "SELECT :input FROM dual;", {}, {});
        QCOMPARE(trigger.parameters.size(), 1);
        QCOMPARE(trigger.parameters.front().locations.size(), 1);
        const auto labels = inspectQueryParameters(DatabaseKind::MySQL,
            "DELIMITER $$\nCREATE PROCEDURE p() BEGIN work_loop: LOOP LEAVE work_loop; END LOOP work_loop; END$$\n"
            "DELIMITER ;\nSELECT '@x', '${name}', ? INTO @a, @b, @c;", {}, {});
        QCOMPARE(labels.parameters.size(), 1);
        const auto variables = inspectQueryParameters(DatabaseKind::MySQL,
            "DELIMITER $$\nSELECT 1, 2, 3 INTO @'?$$', @\"${name}\", @`:client`$$\n"
            "DELIMITER ;\nSELECT ?, @'?$$';", {}, {});
        QCOMPARE(variables.parameters.size(), 1);
        QCOMPARE(variables.parameters.front().locations.size(), 1);
        QCOMPARE(variables.parameters.front().locations.front().line, 4);
        QCOMPARE(variables.parameters.front().locations.front().byteColumn, 8);
    }
    void snowflakeExecutionRoleIsNotBody() {
        using namespace quesail;
        const auto dialect = scriptDialect(DatabaseKind::Snowflake);
        for (const auto role : {"CALLER","OWNER","RESTRICTED /* role */ CALLER"}) {
            const auto ddl = std::string("CREATE OR REPLACE PROCEDURE p() RETURNS NUMBER LANGUAGE SQL "
                                         "EXECUTE /* as */ AS ") + role +
                             " COPY GRANTS\nAS $$ BEGIN RETURN 1; END; $$";
            const auto sqlText = ddl + "; SELECT 2;";
            const auto parts = sql::splitStatements(sqlText,dialect);
            QCOMPARE(parts.size(),std::size_t(2));
            QCOMPARE(sql::statementSource(sqlText,parts.front(),dialect),std::string_view(ddl));
        }
        const auto gauss = scriptDialect(DatabaseKind::GaussDb);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,sql::splitStatements(
            "CREATE PROCEDURE p() AS caller int; BEGIN caller := 1; SELECT 2;",gauss));
    }

    void gaussMergeCursorIncludesInsertBranch() {
        using namespace quesail;
        const std::string merge =
            "\nMERGE INTO inventory i\nUSING (WITH RECURSIVE r(n) AS (\n"
            "  SELECT 1 UNION ALL SELECT n+1 FROM r WHERE n < 4\n"
            ") SELECT n FROM r) s ON (i.id = s.n)\n"
            "WHEN MATCHED THEN UPDATE SET qty = 1\n"
            "WHEN NOT MATCHED THEN\n  INSERT (id, note)\n  VALUES (s.n, 'item;new')";
        const auto script = "SELECT 0;" + merge + ";\nSELECT 2;";
        for (auto driver : {DatabaseKind::GaussDb, DatabaseKind::OpenGauss}) {
            const auto dialect = scriptDialect(driver);
            const auto parts = sql::splitStatements(script,dialect);
            QCOMPARE(parts.size(),std::size_t(3));
            for (const auto *anchor : {"MERGE","RECURSIVE","SELECT n FROM","WHEN NOT","INSERT","VALUES","item;"}) {
                const auto current = sql::statementAtOffset(script,dialect,script.find(anchor));
                QVERIFY(current.span);
                QCOMPARE(sql::statementSource(script,*current.span,dialect),std::string_view(merge));
            }
        }
    }

    void gaussFunctionScriptBoundaries() {
        using namespace quesail;
        const std::string first =
            "-- 函数一\nCREATE OR REPLACE FUNCTION app.f(n integer DEFAULT (1 IS NULL)::int)\n"
            "RETURN integer IS /* ; */ v int := 1;\n"
            "FUNCTION nested RETURN integer IS BEGIN RETURN 4; END nested;\n"
            "BEGIN IF n > 0 THEN v := nested(); END IF;\n"
            "RETURN CASE WHEN v > 0 THEN v ELSE 0 END; END f;";
        const std::string second =
            "CREATE FUNCTION g() RETURNS integer AS BEGIN RETURN 2; END;";
        const std::string script = first + "\r\n/ /* next */\r\n" + second + "\n/ -- next\nDROP FUNCTION g;";
        for (auto kind : {DatabaseKind::GaussDb, DatabaseKind::OpenGauss, DatabaseKind::MogDb}) {
            const auto dialect = scriptDialect(kind);
            const auto parts = sql::splitStatements(script, dialect, {script.size(), 3});
            QCOMPARE(parts.size(), std::size_t(3));
            QVERIFY(parts[0].compound && parts[1].compound && !parts[2].compound);
            QCOMPARE(sql::statementSource(script, parts[0], dialect), std::string_view(first));
            QCOMPARE(parts[1].end, script.find(second) + second.size());
            QCOMPARE(sql::statementSource(script, parts[2], dialect), std::string_view("\nDROP FUNCTION g"));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, sql::splitStatements(
                "CREATE FUNCTION f() RETURN int IS BEGIN RETURN 1; SELECT 3;", dialect));
        }
        for (const auto *definition : {
                 "f() RETURNS int LANGUAGE SQL BEGIN ATOMIC SELECT 1 AS end; RETURN CASE WHEN true THEN 2 ELSE 1 END; END",
                 "f() RETURNS boolean LANGUAGE SQL RETURN 1 IS DISTINCT FROM 2",
                 "f(OUT ok boolean) RETURN 1 IS NOT NULL",
                 "f() RETURNS int AS $q$ BEGIN RETURN 1; END; $q$ LANGUAGE plpgsql",
                 "f() RETURNS int AS 'lib.so', 'f' LANGUAGE C"}) {
            const std::string native = std::string("CREATE FUNCTION ") + definition;
            const auto pg = sql::Dialect::PostgreSQL;
            const auto spans = sql::splitStatements(native + "; SELECT 3;", pg);
            QCOMPARE(spans.size(), std::size_t(2));
            QCOMPARE(spans.front().end, native.size());
        }
    }

    void gaussProcedureScriptBoundaries() {
        using namespace quesail;
        const std::string proc =
            "-- ; BEGIN\r\nCREATE OR /* replace */ REPLACE PROCEDURE app.p(flag boolean DEFAULT 1 IS NULL) AS\r\n"
            "DECLARE v int := 1; s text := 'END; /';\r\n"
            "BEGIN\r\n"
            "  IF flag THEN v := CASE WHEN v > 0 THEN 2 ELSE 3 END; END IF;\r\n"
            "  BEGIN LOOP EXIT; END LOOP; EXCEPTION WHEN OTHERS THEN NULL; END;\r\n"
            "  CASE WHEN flag THEN NULL; ELSE NULL; END CASE;\r\n"
            "  IF flag THEN BEGIN NULL; END; ELSE BEGIN NULL; END; END IF;\r\n"
            "  <<nested>> BEGIN NULL; END nested;\r\n"
            "  SELECT 1 AS begin, 2 AS end;\r\n"
            "  UPDATE items SET qty = v; -- END; \r\n"
            "END /* comment */ p;";
        const std::string other =
            "CREATE PROCEDURE \"p2\" IS PROCEDURE q IS BEGIN NULL; END q; BEGIN q(); END \"p2\";";
        const std::string script = proc + " -- terminator\r\n  / -- next\r\n" + other + " SELECT 8\n/\n2;";
        for (auto kind : {DatabaseKind::GaussDb, DatabaseKind::OpenGauss, DatabaseKind::MogDb}) {
            const auto dialect = scriptDialect(kind);
            const auto parts = sql::splitStatements(script, dialect, {script.size(), 3});
            QCOMPARE(parts.size(), std::size_t(3));
            QVERIFY(parts[0].compound && parts[1].compound && !parts[2].compound);
            QCOMPARE(sql::statementSource(script, parts[0], dialect), std::string_view(proc));
            QCOMPARE(parts[1].end, script.find(other) + other.size());
            QCOMPARE(sql::statementSource(script, parts[2], dialect), std::string_view(" SELECT 8\n/\n2"));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, sql::splitStatements(script, dialect, {script.size(), 2}));
            for (const auto *body : {
                    "BEGIN DECLARE PROCEDURE q IS BEGIN NULL; END q; BEGIN q(); END; END p;",
                    "PROCEDURE q(flag boolean DEFAULT 1 IS NULL); BEGIN NULL; END p;",
                    "PROCEDURE q(n int DEFAULT CAST(1 AS int)) IS BEGIN NULL; END q; BEGIN q(); END p;",
                    "FUNCTION f RETURN int IS FUNCTION q RETURN int IS BEGIN RETURN 1; END q; "
                    "BEGIN RETURN q(); END f; BEGIN NULL; END p;",
                    "v int := 1; BEGIN IF v=1 THEN DECLARE FUNCTION t RETURN int IS BEGIN RETURN 1; END t; "
                    "BEGIN v := t(); END; END IF; END p;"}) {
                const auto definition = std::string("CREATE OR REPLACE PROCEDURE app.p() AS ") + body;
                const auto source = definition + "\r/ -- next\rSELECT 8\r/\r2;";
                const auto batches = sql::splitStatements(source, dialect);
                QCOMPARE(batches.size(), std::size_t(2));
                QCOMPARE(batches.front().end, definition.size());
                QVERIFY(batches.front().compound && !batches.back().compound);
                QCOMPARE(sql::statementSource(source, batches.back(), dialect), std::string_view("\rSELECT 8\r/\r2"));
            }
            for (const auto *broken : {"CREATE PROCEDURE p() AS BEGIN NULL; SELECT 1;",
                                       "CREATE PROCEDURE p() AS BEGIN DECLARE PROCEDURE q IS BEGIN NULL; END q; "
                                       "BEGIN q(); END; SELECT 1;",
                                       "CREATE PROCEDURE p() IS v int; BEGIN BEGIN NULL; END;\n/\nSELECT 1;"})
                QVERIFY_THROWS_EXCEPTION(std::runtime_error, sql::splitStatements(broken, dialect));
        }
        for (const auto *body : {"AS $p$ BEGIN NULL; END; $p$ LANGUAGE plpgsql",
                                 "LANGUAGE plpgsql AS E'BEGIN NULL; END;'",
                                 "LANGUAGE SQL BEGIN ATOMIC SELECT 1 AS x; SELECT 2; END"}) {
            const std::string native = std::string("CREATE PROCEDURE p() ") + body + "; SELECT 3;";
            const auto spans = sql::splitStatements(native, sql::Dialect::PostgreSQL);
            QCOMPARE(spans.size(), std::size_t(2));
            QCOMPARE(sql::statementSource(native, spans.back(), sql::Dialect::PostgreSQL), std::string_view(" SELECT 3"));
        }
    }
    void firebirdScriptTerminatorsPreserveCompoundStatements() {
        using namespace quesail;
        constexpr auto firebird = sql::Dialect::Firebird;
        QCOMPARE(scriptDialect(DatabaseKind::Firebird), firebird);
        const std::string source = "SET TERM ^;\n"
            "EXECUTE BLOCK RETURNS (V VARCHAR(80)) AS\n"
            "BEGIN\n V = q'{It's a ^ quoted ; value}'; SUSPEND;\nEND^\n"
            "SET TERM ; ^\nSELECT 1 /* comment with /* and ; */ FROM RDB$DATABASE;";
        const auto batches = sql::splitStatements(source, firebird);
        QCOMPARE(batches.size(), std::size_t(2));
        QVERIFY(batches[0].compound);
        const auto block = sql::statementSource(source, batches[0], firebird);
        QVERIFY(block.find("It's a ^ quoted ; value") != std::string_view::npos);
        QVERIFY(block.find("SET TERM") == std::string_view::npos);
        QVERIFY(block.back() != '^');
        QVERIFY(!batches[1].compound);
        QCOMPARE(sql::statementSource(source, batches[1], firebird),
                 std::string_view("\nSELECT 1 /* comment with /* and ; */ FROM RDB$DATABASE"));
        QVERIFY_EXCEPTION_THROWN(sql::splitStatements("SET TERM without_current_terminator", firebird), std::runtime_error);
        const std::string ordinary = "EXECUTE BLOCK AS DECLARE n INT = 2; BEGIN "
            "IF (n > 1) THEN BEGIN n = CASE n WHEN 2 THEN 1 ELSE 0 END; END END; "
            "UPDATE logs SET term = 'new';";
        const auto raw = sql::splitStatements(ordinary, firebird);
        QCOMPARE(raw.size(), std::size_t(2));
        QVERIFY(raw[0].compound && !raw[1].compound);
        QCOMPARE(sql::statementSource(ordinary, raw[1], firebird), std::string_view(" UPDATE logs SET term = 'new'"));
    }
    void firebirdBlockBindsOnlyHeaderParameters() {
        using namespace quesail;
        const auto statement = QStringLiteral("EXECUTE BLOCK (base_value INTEGER = ?, caption VARCHAR(40) = ?) "
            "RETURNS (result INTEGER, label VARCHAR(40)) AS BEGIN result = :base_value + 1; "
            "label = caption || '?'; SUSPEND; END;");
        const auto plan = inspectQueryParameters(DatabaseKind::Firebird, statement, {}, {});
        QCOMPARE(plan.parameters.size(), 2);
        QCOMPARE(plan.parameters[0].name, QString("BASE_VALUE"));
        QCOMPARE(plan.parameters[0].type, QueryParameterType::Integer);
        QCOMPARE(plan.parameters[1].name, QString("CAPTION"));
        QCOMPARE(plan.parameters[1].type, QueryParameterType::Text);
        QCOMPARE(plan.statements.size(), 1);
        QCOMPARE(plan.statements.front().markers.size(), 2);
        QVERIFY(plan.statements.front().sql.contains("label = caption || '?'"));
        const auto values = bindQueryParameters(plan, {7, QString("sample")});
        QCOMPARE(values.front().values.size(), 2);
    }
    void queryScriptAnalysisCarriesHypotheticalDeclarationsForward(){
        using namespace quesail;auto p=profile_;p.driver=DatabaseKind::PostgreSQL;
        const std::string source="CREATE TABLE analysis_owned(id INTEGER); SELECT missing FROM analysis_owned;";
        auto analysis=analyzeQueryScript(p,"public",source,sql::splitStatements(source,sql::Dialect::PostgreSQL),cancellation());
        QCOMPARE(analysis.statements.size(),2);QCOMPARE(analysis.statements[0].state,SqlAnalysisState::Parsed);
        QCOMPARE(analysis.statements[1].state,SqlAnalysisState::NotCovered);QVERIFY(analysis.statements[1].detail.contains("missing"));
        const std::string functions="CREATE FUNCTION analysis_f(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS $$ BEGIN RETURN p; END; $$; SELECT analysis_f();";
        analysis=analyzeQueryScript(p,"public",functions,sql::splitStatements(functions,sql::Dialect::PostgreSQL),cancellation());
        QCOMPARE(analysis.statements.size(),2);QCOMPARE(analysis.statements[0].state,SqlAnalysisState::Parsed);
        QCOMPARE(analysis.statements[1].state,SqlAnalysisState::NotCovered);QVERIFY(analysis.statements[1].detail.contains("argument"));
    }
    void queryAnalysisUsesDb2Frontend() {
        using namespace quesail;
        auto profile = profile_;
        profile.driver = DatabaseKind::Db2;
        const std::string source =
            "SELECT ID FROM APP.ITEMS FETCH FIRST 5 ROWS ONLY FOR READ ONLY OPTIMIZE FOR 2 ROWS WITH UR;";
        const auto spans = sql::splitStatements(source, scriptDialect(profile.driver));
        QCOMPARE(spans.size(), std::size_t(1));
        const auto result = analyzeQueryScript(profile, "APP", source, spans, cancellation());
        QCOMPARE(result.statements.size(), 1);
        QCOMPARE(result.statements.front().state, SqlAnalysisState::Parsed);
        QVERIFY(result.statements.front().generatedSql.contains("OPTIMIZE FOR 2 ROWS WITH UR"));
        QVERIFY(!result.statements.front().unifiedAst.isEmpty());
    }
    void hologresUsesTheNativePostgresProtocolAndItsOwnParser() {
        using namespace quesail;
        using namespace quesail::sql::compiler;
        const auto kind = DatabaseKind::Hologres;
        QCOMPARE(databaseKindFromKey("hologres"), kind);
        QCOMPARE(scriptDialect(kind), sql::Dialect::PostgreSQL);
        const auto profile = compilerProfileFor(kind);
        QVERIFY(profile);
        QCOMPARE(profile->extension, SqlExtension::Hologres);
        QCOMPARE(profile->dialect, Dialect::PostgreSQL);
    }

    void singleStoreUsesTheNativeMySqlProtocolAndItsOwnParser() {
        using namespace quesail;
        using namespace quesail::sql::compiler;
        const auto kind = DatabaseKind::SingleStore;
        QCOMPARE(databaseKindKey(kind), QString("singlestore"));
        QCOMPARE(databaseKindFromKey("singlestore"), kind);
        QCOMPARE(scriptDialect(kind), sql::Dialect::MySQL);
        const auto profile = compilerProfileFor(kind);
        QVERIFY(profile);
        QCOMPARE(profile->dialect, Dialect::MySQL);
        QCOMPARE(profile->extension, SqlExtension::SingleStore);
    }
    void kyuubiQueryEngineUsesTheExplicitSessionConfiguration() {
        using namespace quesail;
        using namespace sql::compiler;
        const auto selected = kyuubiQueryProfile(
            "jdbc:hive2://host:10009/default;transportMode=http?kyuubi.engine.type=flink_sql#kyuubi.engine.type=TRINO");
        QVERIFY(selected);
        QCOMPARE(selected->dialect, Dialect::Flink);
        ServerVersionOptions versions;
        versions.queryEngine = selected;
        QCOMPARE(compilerProfileFor(DatabaseKind::Kyuubi, versions)->dialect, Dialect::Flink);
        QCOMPARE(compilerProfileFor(DatabaseKind::PostgreSQL, versions)->dialect, Dialect::PostgreSQL);
        const auto query = [&](const QString &settings) {
            return kyuubiQueryProfile("jdbc:kyuubi://host:10009/default?" + settings);
        };
        QCOMPARE(query("kyuubi.engine.type=SPARK_SQL")->dialect, Dialect::SparkSql);
        QCOMPARE(query("kyuubi.engine.type=HIVE_SQL")->extension, SqlExtension::Hive);
        QCOMPARE(query("kyuubi.engine.type=TRINO")->dialect, Dialect::Trino);
        QCOMPARE(query("kyuubi.engine.jdbc.type=postgresql;kyuubi.engine.type=JDBC")->dialect, Dialect::PostgreSQL);
        QCOMPARE(query("kyuubi.engine.type=JDBC;kyuubi.engine.jdbc.type=StarRocks")->extension, SqlExtension::StarRocks);
        QCOMPARE(query("kyuubi.engine.type=%46LINK_SQL")->dialect, Dialect::Flink);
        QVERIFY(!query("kyuubi.engine.type=JDBC"));
        QVERIFY(!query("kyuubi.engine.type=CHAT"));
        QVERIFY(!kyuubiQueryProfile("jdbc:hive2://host:10009/default"));
        QVERIFY(!kyuubiQueryProfile("jdbc:hive2://host:10009/default#var=x?kyuubi.engine.type=TRINO"));
    }
    void h2JdbcCompatibilityModeIsSharedByEditorAndExecutionAnalysis() {
        using namespace quesail;
        using namespace sql::compiler;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::H2Legacy;
        const auto selected = [&](const QString &options) {
            profile.jdbcConnectionUrl = "jdbc:h2:tcp://host:9092/test;" + options;
            return compilerProfileFor(profile.driver, compilerServerVersions(profile));
        };
        QCOMPARE(selected("IFEXISTS=TRUE")->dialect, Dialect::H2);
        QCOMPARE(selected("mode=oraCle;IFEXISTS=TRUE")->extension, SqlExtension::H2Oracle);
        QCOMPARE(selected("MODE=STRICT;MODE=STRICT")->extension, SqlExtension::H2Strict);
        QCOMPARE(selected("MODE=PostgreSQL")->extension, SqlExtension::H2Postgres);
        QCOMPARE(selected("MODE=MySQL")->extension, SqlExtension::H2MySql);
        QCOMPARE(selected("MODE=MariaDB")->extension, SqlExtension::H2MariaDb);
        QCOMPARE(selected("MODE=MSSQLServer")->extension, SqlExtension::H2MsSqlServer);
        QCOMPARE(selected("MODE=STRICT;MODE=REGULAR")->extension, SqlExtension::None);
        QCOMPARE(selected(R"(INIT=SELECT 1\;MODE=ORACLE)")->extension, SqlExtension::None);
        QCOMPARE(selected(R"(INIT=SELECT 1\;SELECT 2;MODE=STRICT)")->extension, SqlExtension::H2Strict);
        QCOMPARE(selected("MODE=LEGACY")->extension, SqlExtension::H2LegacyMode);
        QCOMPARE(selected("MODE=DB2")->extension, SqlExtension::H2Db2);
        QCOMPARE(selected("MODE=Derby")->extension, SqlExtension::H2Derby);
        QCOMPARE(selected("MODE=HSQLDB")->extension, SqlExtension::H2HsqlDb);
        QCOMPARE(selected("MODE=%4FRACLE")->extension, SqlExtension::None);
        const std::string source = "SELECT 1 LIMIT 1;";
        const auto spans = sql::splitStatements(source, scriptDialect(profile.driver));
        selected("MODE=REGULAR");
        auto result = analyzeQueryScript(profile, {}, source, spans, cancellation());
        QCOMPARE(result.statements.size(), 1);
        QCOMPARE(result.statements.front().state, SqlAnalysisState::Parsed);
        selected("MODE=STRICT");
        result = analyzeQueryScript(profile, {}, source, spans, cancellation());
        QCOMPARE(result.statements.size(), 1);
        QVERIFY(result.statements.front().state != SqlAnalysisState::Parsed);
        QVERIFY(result.statements.front().detail.contains("LIMIT"));
    }
    void h2ScriptLexingAndParameterBindingAgree() {
        using namespace quesail;
        const std::string source = "SELECT $$ignore ; ?9$$, 1 AS `a;b`; "
            "// ignore ; $9\r SELECT ?2, $2, CAST(?5 AS INTEGER) /* /* ; */ ; */;";
        for (auto kind : {DatabaseKind::H2, DatabaseKind::H2Legacy}) {
            QCOMPARE(scriptDialect(kind), sql::Dialect::H2);
            const auto spans = sql::splitStatements(source, scriptDialect(kind));
            QCOMPARE(spans.size(), std::size_t(2));
            const auto plan = inspectQueryParameters(kind, QString::fromStdString(source), {}, {});
            QCOMPARE(plan.parameters.size(), 2);
            QCOMPARE(plan.statements.size(), 1);
            QCOMPARE(plan.parameters[0].name, QString("?2"));
            QCOMPARE(plan.parameters[0].locations.size(), 2);
            QCOMPARE(plan.parameters[1].name, QString("?5"));
            QCOMPARE(plan.parameters[1].type, QueryParameterType::Integer);
            QCOMPARE(plan.statements.front().parameters, (QVector<int>{0, 0, 1}));
            QVERIFY(plan.statements.front().sql.contains("SELECT ?, ?, CAST(? AS INTEGER)"));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, inspectQueryParameters(kind, "SELECT ?, $2", {}, {}));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, inspectQueryParameters(kind, "SELECT ?0", {}, {}));
            const auto separate = inspectQueryParameters(kind, "SELECT ?; SELECT $2;", {}, {});
            QCOMPARE(separate.parameters.size(), 2);
            QCOMPARE(separate.statements.size(), 2);
        }
    }
    void h2BracketLexingRespectsConnectionAndScriptModes() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::H2Legacy;
        profile.jdbcConnectionUrl = "jdbc:h2:mem:quesail_fixture;MODE=MSSQLServer";
        const auto dialect = connectionScriptDialect(profile);
        QCOMPARE(dialect, sql::Dialect::H2MsSqlServer);
        const std::string source = "SELECT CAST(? AS INTEGER) AS [alias; ?]; SET MODE REGULAR; "
            "SELECT ARRAY[1,2]; SET /* comment */ MODE TO MSSQLServer; SELECT 7 AS [last; name];";
        const auto spans = sql::splitStatements(source, dialect);
        QCOMPARE(spans.size(), std::size_t(5));
        QCOMPARE(sql::statementLexicalDialect(dialect, spans[0]), sql::Dialect::H2MsSqlServer);
        QCOMPARE(sql::statementLexicalDialect(dialect, spans[2]), sql::Dialect::H2);
        QCOMPARE(sql::statementLexicalDialect(dialect, spans[4]), sql::Dialect::H2MsSqlServer);
        const auto parameters = inspectQueryParameters(profile.driver, QString::fromStdString(source), {}, {}, {}, dialect);
        QCOMPARE(parameters.parameters.size(), 1);
        QCOMPARE(parameters.parameters.front().type, QueryParameterType::Integer);
        QCOMPARE(parameters.statements.size(), 1);
        QVERIFY(parameters.statements.front().sql.contains("AS [alias; ?]"));
        const auto invalidMode = sql::splitStatements("SET MODE nonexistent; SELECT 1 AS [still; bracketed];", dialect);
        QCOMPARE(invalidMode.size(), std::size_t(2));
        QCOMPARE(sql::statementLexicalDialect(dialect, invalidMode[1]), sql::Dialect::H2MsSqlServer);
        const auto danger = inspectQuerySafety(profile.driver,
            "SET MODE MSSQLServer; EXPLAIN ANALYZE UPDATE [records; archived] SET [checked] = 1",
            {}, {}, sql::Dialect::H2);
        QCOMPARE(danger.size(), 1);
        QCOMPARE(danger.front().index, 1);
        QCOMPARE(danger.front().target, QString("[records; archived]"));
        QCOMPARE(danger.front().risk, QueryRisk::NoFilter);
    }
    void queryAnalysisUsesTheKyuubiFlinkFrontend() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Kyuubi;
        profile.database = "default";
        profile.jdbcConnectionUrl = "jdbc:hive2://host:10009/default?kyuubi.engine.type=FLINK_SQL";
        const std::string source =
            "CREATE TABLE Events(Id INT, Ts TIMESTAMP(3), WATERMARK FOR Ts AS Ts) "
            "WITH ('connector'='datagen'); SELECT Id FROM Events;";
        const auto spans = sql::splitStatements(source, scriptDialect(profile.driver));
        const auto result = analyzeQueryScript(profile, "default", source, spans, cancellation());
        QCOMPARE(result.statements.size(), 2);
        QCOMPARE(result.statements.front().state, SqlAnalysisState::Parsed);
        const auto ast = result.statements.front().unifiedAst;
        QCOMPARE(ast["sourceDialect"].toString(), QString("flink"));
        const auto ddl = ast["queries"].toArray().first().toObject()["ddl"].toObject();
        QVERIFY(ddl.contains("flinkLayout"));
        QCOMPARE(result.statements.back().state, SqlAnalysisState::Parsed);
        profile.jdbcConnectionUrl = "jdbc:hive2://host:10009/default";
        const auto missing = analyzeQueryScript(profile, "default", source, spans, cancellation());
        QVERIFY(missing.statements.isEmpty());
    }
    void queryAnalysisRecognizesPostgresDoSource() {
        using namespace quesail;
        auto profile = profile_;
        profile.driver = DatabaseKind::PostgreSQL;
        const std::string source = "SELECT 1; DO LANGUAGE plpgsql $body$ "
                                   "DECLARE n int; BEGIN SELECT 2 INTO n; END $body$; SELECT 3;";
        const auto spans = sql::splitStatements(source, sql::Dialect::PostgreSQL);
        QCOMPARE(spans.size(), std::size_t(3));
        QVERIFY(spans[1].compound);
        const auto analysis = analyzeQueryScript(profile, "public", source, spans, cancellation());
        QCOMPARE(analysis.statements.size(), 3);
        QCOMPARE(analysis.statements[1].state, SqlAnalysisState::Parsed);
        QCOMPARE(analysis.statements[1].kind, QString("DO"));
        QCOMPARE(analysis.statements[2].state, SqlAnalysisState::Parsed);
    }
    void queryAnalysisRecognizesMySqlCompoundTrigger() {
        using namespace quesail;
        auto profile = profile_;
        profile.driver = DatabaseKind::MySQL;
        const std::string source =
            "DELIMITER $$\nCREATE TRIGGER audit_qty BEFORE UPDATE ON inventory FOR EACH ROW "
            "BEGIN DECLARE minimum INT DEFAULT 0; "
            "IF NEW.quantity < minimum THEN SET NEW.quantity = OLD.quantity; END IF; END$$\n"
            "DELIMITER ;\nSELECT 1;";
        const auto spans = sql::splitStatements(source, sql::Dialect::MySQL);
        QCOMPARE(spans.size(), std::size_t(2));
        QVERIFY(spans.front().compound);
        const auto analysis = analyzeQueryScript(profile, {}, source, spans, cancellation());
        QCOMPARE(analysis.statements.size(), 2);
        const auto &trigger = analysis.statements.front();
        QVERIFY2(trigger.state == SqlAnalysisState::Parsed, qPrintable(trigger.detail));
        QCOMPARE(trigger.kind, QString("TRIGGER"));
        QVERIFY(trigger.unifiedAst["symbols"].toArray().size() >= 3);
        QVERIFY(trigger.generatedSql.contains("BEFORE UPDATE"));
        QCOMPARE(analysis.statements[1].state, SqlAnalysisState::Parsed);
    }
    void queryAnalysisShowsSqlServerDynamicResultColumns() {
        using namespace quesail;
        auto profile = profile_;
        profile.driver = DatabaseKind::SQLServer;
        const std::string source = "EXEC sys.sp_executesql N'SELECT @count AS item_count;', N'@count int', 4;";
        const auto spans = sql::splitStatements(source, sql::Dialect::SQLServer);
        const auto result = analyzeQueryScript(profile, "dbo", source, spans, cancellation());
        QCOMPARE(result.statements.size(), 1);
        const auto &item = result.statements.front();
        QVERIFY2(item.state == SqlAnalysisState::Parsed, qPrintable(item.detail));
        const auto query = item.unifiedAst["queries"].toArray().first().toObject();
        const auto batch = query["sqlServerExecute"].toObject()["embeddedBatch"].toObject();
        QVERIFY(batch["resultCountKnown"].toBool());
        const auto sets = batch["resultSets"].toArray();
        QCOMPARE(sets.size(), 1);
        const auto columns = sets.first().toObject()["columns"].toArray();
        QCOMPARE(columns.size(), 1);
        QCOMPARE(columns.first().toObject()["name"].toString(), QString("item_count"));
    }
    void queryAnalysisKeepsSqlServerControlBatchesTogether() {
        using namespace quesail;
        auto profile = profile_;
        profile.driver = DatabaseKind::SQLServer;
        const auto dialect = sql::Dialect::SQLServer;
        const std::string source = "DECLARE @n int = 2;\n"
            "WHILE @n > 0 BEGIN SET @n -= 1; IF @n = 0 BREAK; END;\n"
            "SELECT @n AS remaining;\nGO\nSELECT 3;";
        const auto spans = sql::splitStatements(source, dialect);
        QCOMPARE(spans.size(), std::size_t(2));
        QVERIFY(spans.front().compound);
        QVERIFY(!spans.back().compound);
        const auto body = sql::statementSource(source, spans.front(), dialect);
        QVERIFY(body.find("SET @n -= 1;") != std::string_view::npos);
        QVERIFY(body.find("SELECT @n AS remaining;") != std::string_view::npos);
        QVERIFY(body.find("GO") == std::string_view::npos);
        const auto analysis = analyzeQueryScript(profile, "dbo", source, spans, cancellation());
        QCOMPARE(analysis.statements.size(), 2);
        const auto &batch = analysis.statements.front();
        QVERIFY2(batch.state == SqlAnalysisState::Parsed, qPrintable(batch.detail));
        QCOMPARE(batch.kind, QString("T-SQL BATCH"));
        QCOMPARE(batch.unifiedAst["kind"].toString(), QString("anonymousBlock"));
        QVERIFY(batch.generatedSql.contains("WHILE"));
        QVERIFY(batch.generatedSql.contains("BREAK"));
        QCOMPARE(analysis.statements.back().state, SqlAnalysisState::Parsed);
        const auto plain = sql::splitStatements("DROP TABLE IF EXISTS t; SELECT 2;", dialect);
        QCOMPARE(plain.size(), std::size_t(2));
        QVERIFY(!plain.front().compound);
        const auto alter = sql::splitStatements("ALTER TABLE t DROP COLUMN IF EXISTS c; SELECT 2;", dialect);
        QCOMPARE(alter.size(), std::size_t(2));
        QVERIFY(!alter.front().compound);

        const auto parameters = inspectQueryParameters(profile.driver,
            "IF 1 = 1 BEGIN SELECT ? AS value; END;\nGO\nSELECT ?;", {}, "dbo");
        QCOMPARE(parameters.parameters.size(), 2);
        QCOMPARE(parameters.statements.size(), 2);
        QCOMPARE(parameters.parameters[0].locations.front().statement, 1);
        QCOMPARE(parameters.parameters[1].locations.front().statement, 2);
        QCOMPARE(bindQueryParameters(parameters, {1, 2}).size(), 2);
    }
    void sqlServerLocalVariableExecutionSpans() {
        using namespace quesail;
        const auto d = sql::Dialect::SQLServer;
        auto profile = profile_;
        profile.driver = DatabaseKind::SQLServer;
        const std::string scalar = "-- leading ;\r\nDECLARE /* local */ @n int = 4; SET @n = 3; SELECT @n;";
        const std::string table = "DECLARE @rows TABLE(id int); INSERT INTO @rows VALUES (7); SELECT id FROM @rows;";
        const std::string attempt = "BEGIN TRY SELECT 1; SELECT 2; END TRY BEGIN CATCH SELECT ERROR_MESSAGE(); END CATCH;";
        const std::string text = "SELECT 0; " + scalar + "\r\n  gO/* ; */ -- split\r\n" + table +
            "\nGO /* nested /* GO 3 */ */\n" + attempt + "\nGO /* done */\nSELECT 9;";
        const auto parts = sql::splitStatements(text, d);
        QCOMPARE(parts.size(), std::size_t(5));
        QVERIFY(!parts.front().compound && !parts.back().compound);
        const std::vector<std::string> batches{scalar, table, attempt};
        for (std::size_t i = 0; i < batches.size(); ++i) {
            QVERIFY(parts[i + 1].compound);
            const auto body = sql::statementSource(text, parts[i + 1], d);
            QVERIFY(body.find(batches[i]) != std::string_view::npos);
            QVERIFY(body.find("/* done */") == std::string_view::npos);
        }
        const auto analysis = analyzeQueryScript(profile, "dbo", text, parts, cancellation());
        QCOMPARE(analysis.statements.size(), 5);
        for (int i = 1; i <= 3; ++i) {
            const auto &batch = analysis.statements[i];
            QVERIFY2(batch.state == SqlAnalysisState::Parsed, qPrintable(batch.detail));
            QCOMPARE(batch.kind, QString("T-SQL BATCH"));
        }
        const auto plain = sql::splitStatements(
            "SELECT @begin, @@ROWCOUNT, @while, [DECLARE], N'DECLARE @v int'; SELECT 2;", d);
        QCOMPARE(plain.size(), std::size_t(2));
        QVERIFY(!plain.front().compound);
        std::string projections = "SELECT ";
        for (int i = 0; i < 4096; ++i) projections += "go, ";
        projections += "/* not a separator */ go FROM t;\nGO /* separator */\nSELECT 3;";
        const auto longLine = sql::splitStatements(projections, d);
        QCOMPARE(longLine.size(), std::size_t(2));
        QVERIFY(sql::statementSource(projections, longLine.front(), d).find("go FROM t;") != std::string_view::npos);
        for (const auto *separator : {"GO 2", "GO /* note */ 3", "GO/* x */ SELECT 1", "GO /* x\ny */"})
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                sql::splitStatements(std::string("SELECT 1;\n") + separator + "\nSELECT 2;", d));
        for (const std::string eol : {"\r", "\n", "\r\n"}) {
            const auto script = "-- 第一批" + eol + scalar + eol + "GO -- 分隔" + eol + attempt +
                                eol + "GO /* end */" + eol + "SELECT 3;";
            const auto batches = sql::splitStatements(script, d);
            QCOMPARE(batches.size(), std::size_t(3));
            QVERIFY(batches[0].compound && batches[1].compound && !batches[2].compound);
            QVERIFY(sql::statementSource(script, batches[1], d).find(attempt) != std::string_view::npos);
            QVERIFY(sql::statementSource(script, batches[2], d).find("SELECT 3;") != std::string_view::npos);
        }
        const auto protectedText = sql::splitStatements(
            "SELECT N'a\nGO /* literal */\nb'; /* outer\nGO 2\n*/ SELECT [a\nGO\nb];", d);
        QCOMPARE(protectedText.size(), std::size_t(2));

        const auto markers = inspectQueryParameters(profile.driver,
            "DECLARE @n int = ?; SELECT @n + ?;\nGO /* ? */\nSELECT ?;", {}, "dbo");
        QCOMPARE(markers.statements.size(), 2);
        QCOMPARE(markers.parameters.size(), 3);
        QCOMPARE(markers.parameters[0].locations.front().statement, 1);
        QCOMPARE(markers.parameters[1].locations.front().statement, 1);
        QCOMPARE(markers.parameters[2].locations.front().statement, 2);
        QCOMPARE(bindQueryParameters(markers, {1, 2, 3}).size(), 2);
        const auto findings = inspectQuerySafety(profile.driver,
            "DECLARE @n int=2;\nDELETE FROM customers;\nGO /* next */\nUPDATE orders SET total=0;", {});
        QCOMPARE(findings.size(), 2);
        QCOMPARE(findings[0].index, 0);
        QCOMPARE(findings[0].line, 2);
        QCOMPARE(findings[0].risk, QueryRisk::NoFilter);
        QCOMPARE(findings[1].index, 1);
        QCOMPARE(findings[1].line, 4);
        QCOMPARE(findings[1].risk, QueryRisk::NoFilter);
    }
    void sqlServerFileBatchPreflight() {
        using namespace quesail;
        const auto d = sql::Dialect::SQLServer;
        for (const auto *command : {"COMMIT;", "ROLLBACK TRAN;", "BEGIN /* note */ TRANSACTION;",
                                    "SAVE TRAN sv;", "BEGIN DISTRIBUTED TRANSACTION;"}) {
            const auto sql = std::string("DECLARE @id int = 1; ") + command;
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, validateSqlFileStatement(sql, d, true));
            validateSqlFileStatement(sql, d, false);
        }
        validateSqlFileStatement("BEGIN TRY SELECT 1; END TRY BEGIN CATCH THROW; END CATCH;", d, true);
        validateSqlFileStatement("DECLARE @commit int = 1; SELECT @commit, [ROLLBACK], N'COMMIT'; -- BEGIN TRAN", d, true);
        validateSqlFileStatement("CREATE PROC p AS BEGIN BEGIN TRAN; COMMIT; END;", d, true);
    }
    void sqlServerControlBatchPreservesWriteWarnings() {
        using namespace quesail;
        const auto kind = DatabaseKind::SQLServer;
        const QuerySafetyPolicy policy;
        const QString source = "-- 中文\nDECLARE @id int = 1;\nIF @id > 0 BEGIN\n"
            "  DELETE FROM customers;\n  UPDATE orders SET total = 0 WHERE 1 = 1;\n"
            "END;\nGO\nDELETE FROM archive WHERE id = 1;";
        const auto findings = inspectQuerySafety(kind, source, policy);
        QCOMPARE(findings.size(), 3);
        QCOMPARE(findings[0].index, 0);
        QCOMPARE(findings[0].line, 4);
        QCOMPARE(findings[0].begin, source.indexOf("DELETE"));
        QCOMPARE(findings[0].risk, QueryRisk::NoFilter);
        QCOMPARE(findings[1].risk, QueryRisk::AlwaysTrue);
        QCOMPARE(findings[1].impact.status, ImpactStatus::Unavailable);
        QCOMPARE(findings[2].index, 1);
        QCOMPARE(findings[2].risk, QueryRisk::None);
        const auto unsupported = inspectQuerySafety(kind,
            "IF 1 = 1 BEGIN PRINT 'UPDATE'; TRUNCATE TABLE orders; END;", policy);
        QCOMPARE(unsupported.size(), 1);
        QCOMPARE(unsupported.front().risk, QueryRisk::Destructive);
        QVERIFY(requiresQueryConfirmation(unsupported.front(), policy));
    }
    void routineQueryAnalysisExposesScopesBindingsAndNestedSqlWithoutConnecting(){
        using namespace quesail;
        const QVector<QPair<DatabaseKind,QString>> cases={
          {DatabaseKind::MySQL,"CREATE FUNCTION ast_owned(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p+1;"},
          {DatabaseKind::PostgreSQL,"CREATE FUNCTION ast_owned(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS $$ DECLARE v INTEGER:=p; BEGIN RETURN v+1; END; $$;"},
          {DatabaseKind::Oracle,"CREATE FUNCTION ast_owned(p INTEGER) RETURN INTEGER AS v INTEGER:=p; BEGIN RETURN v+1; END;"},
          {DatabaseKind::SQLServer,"CREATE FUNCTION ast_owned(@p INTEGER) RETURNS INTEGER AS BEGIN RETURN @p+1; END;"}};
        for(const auto &sample:cases) {
          auto profile=profile_;profile.driver=sample.first;auto source=sample.second.toStdString();
          auto analysis=analyzeQueryScript(profile,{},source,{{0,source.size(),true}},cancellation());
          QCOMPARE(analysis.statements.size(),1);const auto &item=analysis.statements[0];
          QVERIFY2(item.state==SqlAnalysisState::Parsed,qPrintable(item.detail));QVERIFY(item.queries>0);
          QVERIFY(item.unifiedAst.contains("scopes"));QVERIFY(item.unifiedAst.contains("symbols"));
          const auto nodes=item.unifiedAst["nodes"].toArray();bool code=false;
          for(const auto &node:nodes)if(node.toObject()["code"].isObject()){code=true;QVERIFY(node.toObject()["origin"].isArray());}
          QVERIFY(code);QVERIFY(!item.generatedSql.isEmpty());
        }
    }
    void mysqlRoutineBoundariesWithoutDirectives() {
        using namespace quesail::sql;
        const auto mysql = Dialect::MySQL;
        for (const std::string definition : {
                 "CREATE PROCEDURE p() BEGIN SELECT 1; END",
                 "CREATE PROCEDURE p() `step one`: BEGIN `loop`: LOOP LEAVE `loop`; END LOOP `loop`; END `step one`",
                 "CREATE PROCEDURE p() lab: BEGIN DECLARE n INT DEFAULT 1; "
                 "walk: WHILE n<2 DO SET n=n+1; END WHILE walk; END /* close */ lab",
                 "CREATE PROCEDURE p() outer_block: BEGIN BEGIN SET @v=2; END; "
                 "IF @v>0 THEN SELECT 'value; END;'; END IF; END outer_block",
                 "CREATE FUNCTION f(n INT) RETURNS INT BEGIN IF n > 0 THEN RETURN n; END IF; RETURN 0; END",
                 "CREATE TRIGGER t BEFORE INSERT ON events FOR EACH ROW BEGIN SET NEW.n = 2; END",
                 "CREATE EVENT scheduled ON SCHEDULE EVERY 1 DAY DO BEGIN SET @counter = 1; END",
                 "CREATE PROCEDURE p() BEGIN DECLARE EXIT HANDLER FOR SQLEXCEPTION "
                 "BEGIN GET DIAGNOSTICS CONDITION 1 @err = MESSAGE_TEXT; SELECT @err; END; SELECT 2; END"}) {
            const auto script = definition + ";\nSELECT ?;";
            std::vector<StatementSpan> parts;
            try {
                parts = splitStatements(script, mysql);
            } catch (const std::exception &error) {
                QFAIL((definition + ": " + error.what()).c_str());
            }
            QVERIFY2(parts.size() == 2, definition.c_str());
            QVERIFY(parts.front().compound && !parts.back().compound);
            QVERIFY(statementSource(script, parts.front(), mysql) == definition);
            const auto at = statementAtOffset(script, mysql, script.find(';'));
            QVERIFY(at.span && at.span->end == definition.size());
            QCOMPARE(splitStatements(definition, mysql).size(), std::size_t(1));
            const auto params = quesail::inspectQueryParameters(quesail::DatabaseKind::MySQL,
                QString::fromStdString(script), {}, {});
            QCOMPARE(params.parameters.size(), 1);
        }
        for (const auto *broken : {
                 "CREATE PROCEDURE p() BEGIN SELECT 'END;'; DELETE FROM events;",
                 "CREATE PROCEDURE p() BEGIN BEGIN SELECT 1; END; UPDATE events SET n=0;",
                 "CREATE PROCEDURE p() BEGIN IF 1 THEN SELECT 1; END IF; SELECT 2;",
                 "CREATE PROCEDURE p() BEGIN SELECT 1; END wrong; SELECT 2;",
                 "CREATE PROCEDURE p() BEGIN walk: LOOP LEAVE walk; END LOOP other; END; SELECT 2;",
                 "CREATE PROCEDURE p() lab: BEGIN REPEAT SELECT 1; UNTIL TRUE END REPEAT; END other; SELECT 2;"})
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, splitStatements(broken, mysql));
    }

    void mysqlDirectiveScopeAndCursor() {
        using namespace quesail::sql;
        const auto mysql = Dialect::MySQL;
        const std::string script =
            "DELIMITER $$\nDROP PROCEDURE IF EXISTS archive_rows$$\n"
            "CREATE PROCEDURE archive_rows() BEGIN DECLARE EXIT HANDLER FOR SQLEXCEPTION "
            "BEGIN GET DIAGNOSTICS CONDITION 1 @why = MESSAGE_TEXT; SELECT @why; END; SELECT 2; END$$\n"
            "DELIMITER ;\nCALL archive_rows();\nDROP PROCEDURE archive_rows;";
        const auto parts = splitStatements(script, mysql);
        QCOMPARE(parts.size(), std::size_t(4));
        QVERIFY(parts[1].compound);
        QVERIFY(statementSource(script, parts[1], mysql).find("@why = MESSAGE_TEXT;") != std::string_view::npos);
        QVERIFY(quesail::inspectQueryParameters(quesail::DatabaseKind::MySQL,
            QString::fromStdString(script), {}, {}).parameters.isEmpty());
        const std::string custom =
            "SELECT COUNT(1) FROM notes;\ndelimiter ;;\nSELECT COUNT(2) FROM notes;\n;;\ndelimiter ;\n";
        const auto queries = splitStatements(custom, mysql);
        QCOMPARE(queries.size(), std::size_t(2));
        const auto cursor = statementAtOffset(custom, mysql, custom.find("COUNT(2)"));
        QVERIFY(cursor.span && cursor.span->begin == queries.back().begin);
        const std::string cursorScript =
            "DROP PROCEDURE IF EXISTS scan_rows;\nDELIMITER ;;\n"
            "CREATE PROCEDURE scan_rows() BEGIN DECLARE finished INT DEFAULT 0; DECLARE n BIGINT; "
            "DECLARE c CURSOR FOR SELECT id FROM events; DECLARE CONTINUE HANDLER FOR NOT FOUND SET finished=1; "
            "OPEN c; read_rows: LOOP FETCH c INTO n; IF finished THEN LEAVE read_rows; END IF; "
            "SET @s = 'SELECT ?'; PREPARE x FROM @s; EXECUTE x; DEALLOCATE PREPARE x; END LOOP; "
            "CLOSE c; END ;;\ndelimiter ;\nCALL scan_rows();";
        const auto cursorParts = splitStatements(cursorScript, mysql);
        QCOMPARE(cursorParts.size(), std::size_t(3));
        QVERIFY(cursorParts[1].compound);
        const auto inLoop = statementAtOffset(cursorScript, mysql, cursorScript.find("FETCH"));
        QVERIFY(inLoop.span && inLoop.span->end == cursorParts[1].end);
        QVERIFY(statementSource(cursorScript, cursorParts[1], mysql).find("CLOSE c; END") != std::string_view::npos);
        QVERIFY(quesail::inspectQueryParameters(quesail::DatabaseKind::MySQL,
            QString::fromStdString(cursorScript), {}, {}).parameters.isEmpty());
        const std::string plain = "SELECT 1;\n\nSELECT 2;";
        const auto first = statementAtOffset(plain, mysql, plain.find(';') + 1);
        QVERIFY(first.span && first.span->begin == 0 && first.span->end == plain.find(';'));
    }

    void hanaSqlScriptBoundaries() {
        using namespace quesail::sql;
        constexpr auto hana = Dialect::SapHana;
        for (const std::string header : {
                 "ALTER PROCEDURE app.p() LANGUAGE SQLSCRIPT SQL SECURITY INVOKER AS ",
                 "CREATE OR REPLACE PROCEDURE app.p() AS ",
                 "DO "}) {
            const auto body = header +
                "BEGIN DECLARE v INTEGER; -- END;\n"
                "BEGIN SELECT CASE WHEN 1=1 THEN 2 ELSE 3 END INTO v FROM DUMMY; END;\n"
                "IF :v > 1 THEN SELECT 'END; ;' FROM DUMMY; END /* nested */ IF;\n"
                "WHILE :v > 0 DO v := :v - 1; END WHILE; END";
            const auto script = body + ";\r\nSELECT ? FROM DUMMY;";
            const auto parts = splitStatements(script, hana);
            QCOMPARE(parts.size(), std::size_t(2));
            QVERIFY(parts.front().compound && !parts.back().compound);
            QVERIFY(statementSource(script, parts[0], hana) == body);
            const auto at = statementAtOffset(script, hana, script.find("ELSE"));
            QVERIFY(at.span && at.span->begin == 0 && at.span->end == body.size());
            const auto params = quesail::inspectQueryParameters(quesail::DatabaseKind::SapHana,
                QString::fromStdString(script), {}, {});
            QCOMPARE(params.parameters.size(), 1);
            QCOMPARE(params.parameters.front().locations.size(), 1);
            const auto broken = header + "BEGIN BEGIN SELECT 1 FROM DUMMY; END; DELETE FROM t;";
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, splitStatements(broken, hana));
        }
        const std::string routine =
            "CREATE FUNCTION f() RETURNS n INT LANGUAGE SQLSCRIPT AS BEGIN n := 2; END;"
            "ALTER FUNCTION f() RETURNS n INT LANGUAGE SQLSCRIPT AS BEGIN n := 3; END;";
        const auto functions = splitStatements(routine, hana);
        QCOMPARE(functions.size(), std::size_t(2));
        QVERIFY(functions[0].compound && functions[1].compound);
        QCOMPARE(splitStatements("SELECT 'BEGIN' FROM DUMMY; ALTER TABLE t ADD (n INT);", hana).size(), std::size_t(2));
    }

    void oracleStoredBlockBoundaries() {
        using namespace quesail::sql;
        constexpr auto oracle = Dialect::Oracle;
        const std::string spec = "CREATE PACKAGE actions AS PROCEDURE log_it; END actions;";
        const std::string body =
            "CREATE OR REPLACE PACKAGE BODY actions AS PROCEDURE log_it IS "
            "BEGIN NULL; END log_it; END actions;";
        const std::string query = "SELECT 2 FROM dual;";
        for (const std::string block : {body, spec,
                std::string("CREATE FUNCTION f RETURN NUMBER IS BEGIN RETURN 1; END f;"),
                std::string("CREATE PROCEDURE run_it AS PROCEDURE inner_p IS BEGIN NULL; END inner_p; "
                            "BEGIN inner_p; END run_it;")}) {
            for (const std::string separator : {"\n", " -- next\n", "\r\n/\r\n"}) {
                const auto script = block + separator + query;
                const auto parts = splitStatements(script, oracle);
                QVERIFY2(parts.size() == 2, script.c_str());
                QVERIFY(parts[0].compound && !parts[1].compound);
                QVERIFY(parts[0].end >= block.size() && parts[0].end <= block.size() + separator.size());
                const auto next = statementAtOffset(script, oracle, script.rfind("dual"));
                QVERIFY(next.span && next.span->begin >= block.size());
                QVERIFY_THROWS_EXCEPTION(std::runtime_error, splitStatements(script, oracle, {script.size(), 1}));
            }
        }
        const auto group = splitStatements(spec + "\n" + body + "\n" + query, oracle);
        QCOMPARE(group.size(), std::size_t(3));
        const auto broken = body.substr(0, body.find("END actions")) + query;
        QCOMPARE(splitStatements(broken, oracle).size(), std::size_t(1));
        QCOMPARE(splitStatements("CREATE PACKAGE BODY x AS PROCEDURE p AS BEGIN NULL; END p; END y; SELECT 1 FROM dual;",
                                  oracle).size(), std::size_t(1));
    }

    void dialectSpecificDelimitersAndAliases() {
        using namespace quesail;
        const std::string pg = "SELECT 2;\nCREATE TABLE notes (\n delimiter varchar(40) DEFAULT E'\\n;\\n'\n);";
        const auto pgParts = sql::splitStatements(pg, sql::Dialect::PostgreSQL);
        QCOMPARE(pgParts.size(), std::size_t(2));
        QCOMPARE(pgParts.back().end, pg.size() - 1);
        const std::string mysql =
            "DELIMITER ;;\nDROP PROCEDURE IF EXISTS p;;\ndelimiter ;;\n"
            "CREATE PROCEDURE p() BEGIN SET @v=2; SELECT @v, ';;'; END;;\nDELIMITER ;\nSELECT @v, ?;";
        const auto parts = sql::splitStatements(mysql, sql::Dialect::MySQL);
        QCOMPARE(parts.size(), std::size_t(3));
        QVERIFY(!parts[0].compound && parts[1].compound && !parts[2].compound);
        const auto params = inspectQueryParameters(DatabaseKind::MySQL, QString::fromStdString(mysql), {}, {});
        QCOMPARE(params.parameters.size(), 1);
        const auto call = mysql.substr(0, mysql.find("DELIMITER ;\nSELECT")) + "CALL p();";
        const auto calls = sql::splitStatements(call, sql::Dialect::MySQL);
        QCOMPARE(calls.size(), std::size_t(3));
        QVERIFY(sql::statementSource(call, calls.back(), sql::Dialect::MySQL).find("CALL p()") != std::string_view::npos);
        const auto inBody = sql::statementAtOffset(call, sql::Dialect::MySQL, call.find("SET @v"));
        QVERIFY(inBody.span && inBody.span->compound && inBody.span->begin == calls[1].begin &&
                inBody.span->end == calls[1].end);
        const auto inDirective = sql::statementAtOffset(call, sql::Dialect::MySQL, call.find("delimiter ;;") + 5);
        QVERIFY(!inDirective.span);
        const auto alias = inspectQueryParameters(DatabaseKind::DuckDb,
            "SELECT twice:price * 2, \"more\":price + 1, $min FROM items WHERE price > $min;", {}, {});
        QCOMPARE(alias.parameters.size(), 1);
        QCOMPARE(alias.parameters.front().locations.size(), 2);
        const std::string dm =
            "CREATE FUNCTION p RETURN NUMBER AS BEGIN RETURN 1; END;\n/\n"
            "CREATE PROCEDURE q AS BEGIN NULL; END;\n/\n"
            "CREATE TRIGGER tr BEFORE UPDATE ON t FOR EACH ROW BEGIN :new.n := 2; END;\n/\n"
            "CREATE PACKAGE actions AS PROCEDURE log_it; END actions;\n/\nSELECT 1 FROM dual;";
        const auto blocks = sql::splitStatements(dm, scriptDialect(DatabaseKind::Dameng));
        QCOMPARE(blocks.size(), std::size_t(5));
        for (std::size_t i=0; i<blocks.size(); ++i) QCOMPARE(blocks[i].compound, i != 4);
    }

    void oracleAnonymousScriptBoundaries() {
        using namespace quesail::sql;
        constexpr auto oracle = Dialect::Oracle;
        const std::string query = "SELECT 1 FROM dual;";
        for (const std::string block : {
                 "BEGIN NULL; END;",
                 "<<unit1>> DECLARE n NUMBER := 1; BEGIN n := n + 1; END unit1;",
                 "DECLARE PROCEDURE p IS BEGIN NULL; END p; BEGIN p; END;",
                 "DECLARE v NUMBER := 0; BEGIN BEGIN NULL; END; IF v=0 THEN NULL; END IF; END;",
                 "DECLARE s VARCHAR2(100); BEGIN s:=q'[a;\n/ -- data\nEND;]'; END;",
                 "DECLARE v NUMBER; BEGIN v := CASE WHEN 2=2 THEN 1 ELSE 0 END; NULL; END;"}) {
            for (const std::string separator : {"\n", " -- end\n", "\n/\n", "\r\n / -- done ;\r\n",
                                                "\n / /* finished */\n", "\r/\r", "\r / -- done\r",
                                                "\r / /* finished */\r"}) {
                const auto script = block + separator + query;
                const auto spans = splitStatements(script, oracle);
                QCOMPARE(spans.size(), std::size_t(2));
                QVERIFY(spans[0].compound && !spans[1].compound);
                QCOMPARE(spans[0].begin, std::size_t(0));
                QVERIFY(spans[0].end >= block.size());
                QVERIFY(spans[0].end <= block.size() + separator.size());
                const auto last = statementSource(script, spans[1], oracle);
                QVERIFY(last.find("SELECT 1 FROM dual") != std::string_view::npos);
                QVERIFY(last.find('/') == std::string_view::npos);
                QVERIFY_THROWS_EXCEPTION(std::runtime_error, splitStatements(script, oracle, {script.size(), 1}));
            }
        }
        const std::string adjacent = "BEGIN NULL; END; DECLARE x NUMBER; BEGIN x:=1; END; SELECT 1 FROM dual;";
        const auto three = splitStatements(adjacent, oracle);
        QCOMPARE(three.size(), std::size_t(3));
        QVERIFY(three[0].compound && three[1].compound && !three[2].compound);
        // A local END is not a valid outer terminator when the outer block is incomplete.
        const std::string broken = "DECLARE PROCEDURE p IS BEGIN NULL; END p; BEGIN p; SELECT 1 FROM dual;";
        QCOMPARE(splitStatements(broken, oracle).size(), std::size_t(1));
        for (const auto *division : {"SELECT 8\n/ -- divisor\n2 FROM dual;",
                                    "SELECT 8\n/ /* divisor */\n2 FROM dual;"})
            QCOMPARE(splitStatements(division, oracle).size(), std::size_t(1));
        std::string package = "CREATE OR REPLACE PACKAGE BODY demo AS PROCEDURE p IS BEGIN\n";
        for (int i = 0; i < 5000; ++i) package += "NULL;\n";
        package += "END p; END demo;\n/ -- package\n" + query;
        const auto spans = splitStatements(package, oracle);
        QCOMPARE(spans.size(), std::size_t(2));
        QVERIFY(spans[0].compound && !spans[1].compound);
    }

    void oracleAnonymousBlockAnalysisUsesProceduralModel() {
        using namespace quesail;
        auto profile = profile_;
        profile.driver = DatabaseKind::Oracle;
        const std::string source = "<<outer_block>> DECLARE amount NUMBER := 3;\n"
            "BEGIN report_value(amount => outer_block.amount); END outer_block;\n/\nSELECT 1 FROM DUAL;";
        const auto spans = sql::splitStatements(source, sql::Dialect::Oracle);
        QCOMPARE(spans.size(), std::size_t(2));
        QVERIFY(spans.front().compound);
        const auto result = analyzeQueryScript(profile, {}, source, spans, cancellation());
        QCOMPARE(result.statements.size(), 2);
        const auto &item = result.statements.front();
        QVERIFY2(item.state == SqlAnalysisState::Parsed, qPrintable(item.detail));
        QCOMPARE(item.kind, QString("PL/SQL BLOCK"));
        QCOMPARE(item.unifiedAst["kind"].toString(), QString("anonymousBlock"));
        QVERIFY(item.generatedSql.contains("REPORT_VALUE"));
    }
    void queryAnalysisUsesDialectContextAndHasBounds(){
        using namespace quesail;auto token=cancellation();
        const QVector<QPair<DatabaseKind,QString>> cases={{DatabaseKind::MySQL,"SELECT `id` FROM `items` LIMIT 1,2"},
            {DatabaseKind::PostgreSQL,"SELECT id::numeric FROM items"}, {DatabaseKind::Oracle,"SELECT q'[value]' FROM dual FETCH FIRST 1 ROW ONLY"},
            {DatabaseKind::SQLServer,"SELECT TOP (2) [id] FROM [items]"}, {DatabaseKind::SQLite,"SELECT 1"},
            {DatabaseKind::MariaDB,"SELECT `id` FROM items LIMIT 2"}, {DatabaseKind::OceanBase,"SELECT `id` FROM items LIMIT 2"}};
        for(const auto& sample:cases){auto p=profile_;p.driver=sample.first;auto bytes=sample.second.toUtf8();
            auto report=analyzeQueryScript(p,"owned_schema",std::string_view(bytes.constData(),bytes.size()),{{0,std::size_t(bytes.size()),false}},token);
            QCOMPARE(report.statements.size(),1);QCOMPARE(report.statements[0].state,SqlAnalysisState::Parsed);}
        std::string source="SELECT 1;\r\nSELECT * FROM";
        auto report=analyzeQueryScript(profile_,{},source,sql::splitStatements(source,sql::Dialect::SQLite),token);
        QCOMPARE(report.statements[1].line,2);QVERIFY(report.statements[1].byteColumn>1);
        token->store(true);auto stopped=analyzeQueryScript(profile_,{},"SELECT 1",{{0,8,false}},token);
        QCOMPARE(stopped.statements[0].state,SqlAnalysisState::Stopped);token->store(false);
        std::string huge(2*1024*1024+1,' ');auto skipped=analyzeQueryScript(profile_,{},huge,{{0,huge.size(),false}},token);
        QVERIFY(skipped.truncated);QCOMPARE(skipped.totalStatements,1);QVERIFY(skipped.statements.isEmpty());
        std::string longStatement(1024*1024+1,' ');auto limited=analyzeQueryScript(profile_,{},longStatement,{{0,longStatement.size(),false}},token);
        QCOMPARE(limited.statements[0].state,SqlAnalysisState::LimitReached);
    }
    void catalogLoadingDoesNotBlockQueryLanesAndCancelIsScoped(){
        using namespace quesail;QueryService service;QSignalSpy queries(&service,&QueryService::completed),catalogs(&service,&QueryService::catalogCompleted);CatalogNode node;node.kind="connection";QVERIFY(service.catalog(profile_,node,"owned-context-list"));QVERIFY(service.catalogBusy());QVERIFY(!service.operationBusy());QueryExecutionOptions options;options.sessionId="owned-context-parallel";QVERIFY(service.run(profile_,"SELECT 53",{},options));service.cancelCatalog();QTRY_COMPARE_WITH_TIMEOUT(catalogs.count(),1,3000);QTRY_COMPARE_WITH_TIMEOUT(queries.count(),1,3000);auto result=qvariant_cast<QueryOutcome>(queries[0][0]);QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QVERIFY(!result.result.cancelled);QCOMPARE(result.result.rows[0][0].toInt(),53);QVERIFY(!service.catalogBusy());QVERIFY(!service.operationBusy());
    }
    void initTestCase() { quesail::installDatagenRuntimeHooks();
        QVERIFY(dir_.isValid()); profile_.id = "test"; profile_.name = "Test";
        profile_.database = quesail::test::sqliteFixture(dir_.path());
    }
    void connectionOptionsRoundTripExcludesSecrets(){
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::MySQL;p.notes="owned notes";p.password="runtime-db-secret";p.ssh.password="runtime-ssh-secret";p.ssh.passphrase="runtime-key-secret";p.http.password="runtime-http-secret";p.http.proxyPassword="runtime-proxy-secret";p.ssh.hostKey="ssh-ed25519 owned-public-pin";p.advanced.keepAlive=true;p.advanced.connectTimeout=17;p.advanced.maxSessions=3;p.ssl.serverName="db.example";p.savePassword=true;p.ssh.savePassword=true;p.http.base64=true;auto json=connectionOptionsJson(p);auto bytes=QJsonDocument(json).toJson();QVERIFY(!bytes.contains("runtime-"));ConnectionProfile actual;actual.driver=p.driver;readConnectionOptions(actual,json);QCOMPARE(actual.notes,p.notes);QCOMPARE(actual.advanced,p.advanced);QCOMPARE(actual.ssl,p.ssl);QCOMPARE(actual.ssh.hostKey,p.ssh.hostKey);QVERIFY(actual.ssh.password.isEmpty());QVERIFY(actual.savePassword);QVERIFY(actual.http.base64);
        p.ssh.enabled=true;p.http.enabled=true;QVERIFY_THROWS_EXCEPTION(std::runtime_error,validateConnectionOptions(p));
    }
    void sqliteQueryTypesUseDeclarationsEvenForEmptyResults(){
        auto db=quesail::connectDatabase(profile_);auto result=db->execute("SELECT id,order_no FROM orders WHERE 0",{},quesail::cancellation());QVERIFY(result.rows.isEmpty());QCOMPARE(result.columnTypes,QStringList({"INTEGER","TEXT"}));result=db->execute("SELECT 1 AS expression",{},quesail::cancellation());QCOMPARE(result.columnTypes.size(),1);QVERIFY(result.columnTypes[0].isEmpty());
    }
    void sqlDocumentsPreserveEncodingsAndRejectConcurrentFileChanges(){
        using namespace quesail;QTemporaryDir owned;const auto text=QString::fromUtf8("-- 中文与 emoji 😀\nSELECT 'a;b';\n");
        int index=0;for(auto encoding:{ScriptEncoding::Utf8,ScriptEncoding::Utf8Bom,ScriptEncoding::Utf16LE,ScriptEncoding::Utf16BE}){
            ScriptDocument original;original.encoding=encoding;original.crlf=true;auto path=owned.filePath(QString::number(index++)+".sql");auto saved=writeScriptDocument(original,path,text);auto loaded=readScriptDocument(path);QCOMPARE(loaded.text,text);QCOMPARE(loaded.encoding,encoding);QVERIFY(loaded.crlf);QCOMPARE(loaded.fingerprint,saved.fingerprint);
            QFile external(path);QVERIFY(external.open(QIODevice::WriteOnly|QIODevice::Truncate));external.write("SELECT 'external';");external.close();QVERIFY_THROWS_EXCEPTION(ScriptConflict,writeScriptDocument(loaded,path,"SELECT 'mine';"));QCOMPARE(readScriptDocument(path).text,QString("SELECT 'external';"));
            saved=writeScriptDocument(loaded,path,text,true);QCOMPARE(readScriptDocument(path).text,text);QVERIFY(QFile::remove(path));QVERIFY_THROWS_EXCEPTION(ScriptConflict,writeScriptDocument(saved,path,text));
        }
        auto path=owned.filePath("invalid.sql");QFile invalid(path);QVERIFY(invalid.open(QIODevice::WriteOnly));invalid.write(QByteArray::fromHex("c028"));invalid.close();QVERIFY_THROWS_EXCEPTION(std::runtime_error,readScriptDocument(path));
        QVERIFY(invalid.open(QIODevice::WriteOnly|QIODevice::Truncate));invalid.write(QByteArray::fromHex("fffe00d8"));invalid.close();QVERIFY_THROWS_EXCEPTION(std::runtime_error,readScriptDocument(path));
        QVERIFY(invalid.open(QIODevice::WriteOnly|QIODevice::Truncate));invalid.write(QByteArray(4*1024*1024+1,'a'));invalid.close();QVERIFY_THROWS_EXCEPTION(std::runtime_error,readScriptDocument(path));
    }
    void mariaDbPlanRejectsSequenceAdvancementBeforeConnecting() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MariaDB;
        auto cancel = cancellation();
        for (const auto &source : {QString("SELECT id FROM orders WHERE id = NEXTVAL(order_seq)"),
                                   QString("SELECT NEXT /* sequence */ VALUE FOR order_seq"),
                                   QString("SELECT SETVAL(order_seq, 11, 0)"),
                                   QString("SELECT /*M!100300 NEXTVAL(order_seq) */ 1")}) {
            PlanRequestTrace trace;
            try {
                (void)readQueryPlan(profile, source, {}, cancel, {}, {}, &trace);
                QFAIL("sequence advancement should be rejected before contacting the server");
            } catch (const std::runtime_error &error) {
                QVERIFY(QString::fromUtf8(error.what()).contains("推进序列"));
            }
            QVERIFY(!trace.issued);
        }
        cancel->store(true);
        QVERIFY(readQueryPlan(profile, "SELECT 'NEXTVAL(order_seq)'", {}, cancel).cancelled);
        QVERIFY(readQueryPlan(profile, "SELECT LASTVAL(order_seq)", {}, cancel).cancelled);
    }
    void planKeywordBoundariesDoNotRequireSpaces() {
        using namespace quesail;
        const auto token = cancellation();
        ConnectionProfile pg;
        pg.driver = DatabaseKind::PostgreSQL;
        const auto offline = cancellation();
        offline->store(true);
        for (const auto &statement : QStringList{
                 "select* from orders", "SELECT\t* FROM orders", "SELECT(1)",
                 "SELECT\r\n*\r\nFROM orders", "SELECT/*note*/1", "VALUES(1),(2)"}) {
            QVERIFY(readQueryPlan(pg,statement+";",{},offline).cancelled);
            PlanRequestTrace trace;
            const auto plan = readQueryPlan(profile_,statement+";",{},token,{},{},&trace);
            QVERIFY2(plan.error.isEmpty(),qPrintable(plan.error));
            QVERIFY(!plan.rows.isEmpty());
            QVERIFY(trace.issued && trace.received);
            QCOMPARE(trace.commands.size(),1);
            QCOMPARE(trace.commands.front(),"EXPLAIN QUERY PLAN "+statement);
        }
        for (const auto &statement : QStringList{"SELECTOR(1)", "VALUESX(1)", "VALUES(1); SELECT(2)", "TABLE orders"}) {
            PlanRequestTrace trace;
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,readQueryPlan(profile_,statement,{},token,{},{},&trace));
            QVERIFY(!trace.issued);
        }
    }
    void executionPlansDoNotExecuteDmlOrCommitQueryTransactions(){
        using namespace quesail;auto token=cancellation();PlanRequestTrace trace;auto plan=readQueryPlan(profile_,"DELETE FROM orders WHERE id=1",{},token,{}, {},&trace);QVERIFY(trace.issued && trace.received);QVERIFY(trace.commands.front().startsWith("EXPLAIN QUERY PLAN DELETE"));QVERIFY(!trace.serverVersion.isEmpty());QVERIFY2(plan.error.isEmpty(),qPrintable(plan.error));QVERIFY(!plan.rows.isEmpty());auto db=connectDatabase(profile_);QCOMPARE(db->execute("SELECT count(*) FROM orders",{},token).rows[0][0].toInt(),100000);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,readQueryPlan(profile_,"DELETE FROM orders; DELETE FROM customers",{},token));QVERIFY_THROWS_EXCEPTION(std::runtime_error,readQueryPlan(profile_,"DROP TABLE orders",{},token));
        QueryService service;QSignalSpy done(&service,&QueryService::completed);QueryExecutionOptions options;options.sessionId="owned-plan-tx";options.autoCommit=false;auto run=[&](QString text){if(!service.run(profile_,text,{},options) || !done.wait(3000))throw std::runtime_error("owned plan query failed");return qvariant_cast<QueryOutcome>(done.takeFirst()[0]);};
        auto result=run("CREATE TEMP TABLE plan_uncommitted(n); INSERT INTO plan_uncommitted VALUES(1)");QCOMPARE(result.transactionState,TransactionState::Active);options.explain=true;result=run("SELECT * FROM orders WHERE id=1");QVERIFY(result.explained);QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.transactionState,TransactionState::Active);options.explain=false;result=run("SELECT n FROM plan_uncommitted");QCOMPARE(result.result.rows[0][0].toInt(),1);options.transaction=TransactionAction::Rollback;result=run({});QCOMPARE(result.transactionState,TransactionState::Idle);
    }
    void generatedStatementDraftsQuoteNamesAndGuardUnfilledWrites(){
        using namespace quesail;auto p=profile_;p.driver=DatabaseKind::PostgreSQL;TableDefinition d;d.node.kind="table";d.node.schema="odd.schema";d.node.object="a\"b";TableColumn id;id.name="id";id.primaryKey=1;id.autoIncrement=true;d.columns<<id;TableColumn text;text.name="display name";d.columns<<text;TableColumn generated;generated.name="computed";generated.generatedExpression="1";d.columns<<generated;
        auto select=statementTemplate(p,d,StatementTemplate::Select);QVERIFY(select.contains("\"odd.schema\".\"a\"\"b\""));
        auto insert=statementTemplate(p,d,StatementTemplate::Insert);QVERIFY(!insert.contains("\"id\""));QVERIFY(!insert.contains("computed"));
        auto update=statementTemplate(p,d,StatementTemplate::Update);QVERIFY(update.contains("WHERE \"id\" = NULL"));QVERIFY(update.contains("SET \"display name\" = NULL"));d.columns[0].primaryKey=0;QVERIFY(statementTemplate(p,d,StatementTemplate::Delete).contains("WHERE 1 = 0"));
    }
    void sessionLimitsCoverDirectConnectionsAndReleaseFailedOpens(){
        using namespace quesail;auto p=profile_;p.id="owned-limit";p.advanced.maxSessions=1;
        auto first=connectDatabase(p);QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(p));
        first.reset();auto next=connectDatabase(p);QCOMPARE(next->execute("SELECT 1",{},cancellation()).rows[0][0].toInt(),1);next.reset();
        auto missing=p;missing.database=dir_.filePath("owned-no-file");QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(missing));
        next=connectDatabase(p);QVERIFY(next!=nullptr);
    }
    void initialScriptsPreserveSessionAndQuotedDelimiters(){
        using namespace quesail;auto p=profile_;p.id="owned-initial";p.advanced.initialSql="CREATE TEMP TABLE owned_initial(n TEXT); INSERT INTO owned_initial VALUES('a;b');";
        auto db=connectDatabase(p);auto r=db->execute("SELECT n FROM owned_initial",{},cancellation());QCOMPARE(r.rows[0][0].toString(),QString("a;b"));db.reset();
        p.advanced.maxSessions=1;p.advanced.initialSql="SELECT 1; SELECT missing_owned_column;";QVERIFY_THROWS_EXCEPTION(std::runtime_error,connectDatabase(p));
        p.advanced.initialSql.clear();QVERIFY(connectDatabase(p)!=nullptr);
    }
    void oracleDescriptorsCoverSidServiceTnsAndTls(){
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;p.host="db.example";p.database="FREEPDB1";p.port=1521;auto text=oracleConnectDescriptor(p);QVERIFY(text.contains("(SERVICE_NAME=FREEPDB1)"));p.oracle.addressKind=OracleAddressKind::SID;QVERIFY(oracleConnectDescriptor(p).contains("(SID=FREEPDB1)"));p.transportHost="127.0.0.1";p.transportPort=41111;QVERIFY(oracleConnectDescriptor(p).contains("(HOST=127.0.0.1)(PORT=41111)"));p.tls=true;p.ssl.verification=SslVerification::Identity;p.ssl.serverDN="CN=db.example";QVERIFY(oracleConnectDescriptor(p).contains("(SSL_SERVER_CERT_DN=\"CN=db.example\")"));p.oracle.addressKind=OracleAddressKind::TNS;p.database="owned_alias";QCOMPARE(oracleConnectDescriptor(p),QString("owned_alias"));p.ssh.enabled=true;QVERIFY_THROWS_EXCEPTION(std::runtime_error,oracleConnectDescriptor(p));p.ssh.enabled=false;p.database="alias)(HOST=evil";QVERIFY_THROWS_EXCEPTION(std::runtime_error,oracleConnectDescriptor(p));
    }
    void oracleAndSqlServerThinModesSerializeAndBuildUrls() {
        using namespace quesail;
        ConnectionProfile ora;
        ora.driver = DatabaseKind::Oracle;
        ora.host = "oracle.internal";
        ora.port = 1521;
        ora.database = "FREEPDB1";
        QCOMPARE(ora.oracle.driverMode, OracleDriverMode::Thin);
        QCOMPARE(oracleUsesJdbcThin(ora), jdbcBridgeSupported());
        QVERIFY(buildOracleJdbcUrl(ora).startsWith("jdbc:oracle:thin:@"));
        QVERIFY(buildOracleJdbcUrl(ora).contains("(SERVICE_NAME=FREEPDB1)"));

        ConnectionProfile oraRoundTrip;
        oraRoundTrip.driver = DatabaseKind::Oracle;
        oraRoundTrip.oracle.driverMode = OracleDriverMode::Oci;
        readConnectionOptions(oraRoundTrip, connectionOptionsJson(oraRoundTrip));
        QCOMPARE(oraRoundTrip.oracle.driverMode, OracleDriverMode::Oci);
        QVERIFY(!oracleUsesJdbcThin(oraRoundTrip));

        // Legacy Oracle profiles without an explicit driverMode stay OCI when client/TNS/external auth was configured.
        QJsonObject legacyOci = connectionOptionsJson(ora);
        auto oracleObj = legacyOci["oracle"].toObject();
        oracleObj.remove("driverMode");
        oracleObj.insert("clientDirectory", "/opt/oracle/instantclient");
        legacyOci.insert("oracle", oracleObj);
        ConnectionProfile restoredLegacyOci;
        restoredLegacyOci.driver = DatabaseKind::Oracle;
        readConnectionOptions(restoredLegacyOci, legacyOci);
        QCOMPARE(restoredLegacyOci.oracle.driverMode, OracleDriverMode::Oci);

        QJsonObject legacyPlain = connectionOptionsJson(ora);
        auto plainObj = legacyPlain["oracle"].toObject();
        plainObj.remove("driverMode");
        legacyPlain.insert("oracle", plainObj);
        ConnectionProfile restoredLegacyPlain;
        restoredLegacyPlain.driver = DatabaseKind::Oracle;
        readConnectionOptions(restoredLegacyPlain, legacyPlain);
        QCOMPARE(restoredLegacyPlain.oracle.driverMode, OracleDriverMode::Thin);

        ConnectionProfile mssql;
        mssql.driver = DatabaseKind::SQLServer;
        mssql.host = "db.example.local";
        mssql.port = 1433;
        QCOMPARE(buildSqlServerJdbcUrl(mssql), QString("jdbc:sqlserver://db.example.local:1433"));
        mssql.transportHost = "2001:db8::1";
        mssql.transportPort = 41433;
        QCOMPARE(buildSqlServerJdbcUrl(mssql), QString("jdbc:sqlserver://[2001:db8::1]:41433"));
        mssql.transportHost = "bad;host";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, buildSqlServerJdbcUrl(mssql));
        mssql.transportHost = "bad{host}";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, buildSqlServerJdbcUrl(mssql));

        mssql.transportHost.clear();
        mssql.transportPort = 0;
        mssql.advanced.sqlServerDriverMode = SqlServerDriverMode::JdbcThin;
        QCOMPARE(sqlServerUsesJdbcThin(mssql), jdbcBridgeSupported());
        ConnectionProfile mssqlRoundTrip;
        mssqlRoundTrip.driver = DatabaseKind::SQLServer;
        readConnectionOptions(mssqlRoundTrip, connectionOptionsJson(mssql));
        QCOMPARE(mssqlRoundTrip.advanced.sqlServerDriverMode, SqlServerDriverMode::JdbcThin);

        mssql.advanced.sqlServerDriverMode = SqlServerDriverMode::Odbc;
        QVERIFY(!sqlServerUsesJdbcThin(mssql));
        mssql.advanced.sqlServerDriverMode = SqlServerDriverMode::Automatic;
        mssql.jdbcDriverJar = "/opt/drivers/mssql-jdbc.jar";
        QCOMPARE(sqlServerUsesJdbcThin(mssql), jdbcBridgeSupported());
        mssql.advanced.sqlServerOdbcDriver = SqlServerOdbcDriver::Driver18;
        QVERIFY(!sqlServerUsesJdbcThin(mssql));
    }
    void scriptDelimitersInsideTokens(){
        using namespace quesail::sql;
        const auto check = [](Dialect dialect, std::string first) {
            const auto text = first + "; SELECT 2;";
            const auto spans = splitStatements(text, dialect);
            QCOMPARE(spans.size(), std::size_t(2));
            // The SQL Server execution path preserves the terminating semicolon.
            const auto terminator = dialect == Dialect::SQLServer ? ";" : "";
            const auto expectedFirst = first + terminator;
            const auto expectedSecond = std::string(" SELECT 2") + terminator;
            QCOMPARE(statementSource(text, spans[0], dialect), std::string_view(expectedFirst));
            QCOMPARE(statementSource(text, spans[1], dialect), std::string_view(expectedSecond));
        };
        check(Dialect::Oracle, "SELECT NQ'[don't; split 你好]' FROM dual");
        check(Dialect::Oracle, "SELECT nq'!a';b!' FROM dual");
        check(Dialect::Oracle, "SELECT q'éa';bé' FROM dual");
        check(Dialect::Oracle, "SELECT NQ'界单引号'; -- 不是注释界' FROM dual");
        check(Dialect::Oracle, "SELECT q'😀'; :ignored😀' FROM dual");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
            splitStatements("SELECT q'界a';b畀' FROM dual;", Dialect::Oracle));
        check(Dialect::SQLServer, "SELECT [a]];b] /* one /* two; */ three; */ FROM [t;1]");
        check(Dialect::PostgreSQL, "SELECT E'don\\'t; split', $note$; /*$note$");
        check(Dialect::MySQL, "SELECT 1 AS `qty;left`");
        check(Dialect::SQLite, "SELECT 'x;y' AS \"a;b\"");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, splitStatements("SELECT NQ'[a';b' FROM dual;", Dialect::Oracle));
    }
    void scriptsRespectQuotedBodiesAndClientDelimiters(){
        using namespace quesail::sql;auto text=std::string("SELECT ';'; -- ; comment\n SELECT 2;");auto spans=splitStatements(text,Dialect::SQLite);QCOMPARE(spans.size(),std::size_t(2));QCOMPARE(text.substr(spans[1].begin,spans[1].end-spans[1].begin),std::string(" -- ; comment\n SELECT 2"));
        text="CREATE TRIGGER owned AFTER INSERT ON t BEGIN SELECT CASE WHEN 1 THEN 2 END; SELECT 2; END; SELECT 3;";spans=splitStatements(text,Dialect::SQLite);QCOMPARE(spans.size(),std::size_t(2));QVERIFY(spans[0].compound);QVERIFY(!spans[1].compound);
        text="DELIMITER $$\nCREATE PROCEDURE owned() BEGIN SELECT 1; SELECT 'x$$y'; END$$\nDELIMITER ;\nCALL owned();";spans=splitStatements(text,Dialect::MySQL);QCOMPARE(spans.size(),std::size_t(2));QVERIFY(spans[0].compound);QVERIFY(text.substr(spans[0].begin,spans[0].end-spans[0].begin).find("END")!=std::string::npos);
        text="DELIMITER $ND123$\nALTER DEFINER=`owner`@`localhost` EVENT `scheduled` DO BEGIN SELECT 1; SELECT 2; END\n$ND123$\nDELIMITER ;\nSELECT 3;";
        spans=splitStatements(text,Dialect::MySQL);
        QCOMPARE(spans.size(),std::size_t(2));
        QVERIFY(spans[0].compound);
        QVERIFY(!spans[1].compound);
        text="CREATE FUNCTION owned() RETURNS int LANGUAGE plpgsql AS $body$BEGIN RETURN 1; END;$body$; SELECT 2;";QCOMPARE(splitStatements(text,Dialect::PostgreSQL).size(),std::size_t(2));
        text="CREATE OR REPLACE FUNCTION owned(value int) RETURNS int LANGUAGE SQL "
             "BEGIN /* block */ ATOMIC SELECT value; "
             "RETURN CASE WHEN value > 1 THEN value ELSE 0 END; END; SELECT owned(2);";
        spans=splitStatements(text,Dialect::PostgreSQL);
        QCOMPARE(spans.size(),std::size_t(2));
        QVERIFY(spans[0].compound);
        QVERIFY(!spans[1].compound);
        QVERIFY(statementSource(text,spans[0],Dialect::PostgreSQL).find("RETURN CASE")!=std::string_view::npos);
        QCOMPARE(statementSource(text,spans[1],Dialect::PostgreSQL),std::string_view(" SELECT owned(2)"));
        text="\nBEGIN NULL; NULL; END;\n/\nSELECT 1 FROM dual;";spans=splitStatements(text,Dialect::Oracle);QCOMPARE(spans.size(),std::size_t(2));QVERIFY(spans[0].compound);
        QCOMPARE(splitStatements("CREATE PROCEDURE p() BEGIN SELECT 1; END;",Dialect::MySQL).size(), std::size_t(1));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,splitStatements("CREATE PROCEDURE p() BEGIN SELECT 1;",Dialect::MySQL));
        text=std::string(100000,' ')+"SELECT 1; SELECT 2";QCOMPARE(splitStatements(text,Dialect::SQLite).size(),std::size_t(2));
    }
    void queryLanesRunConcurrentlyCancelIndependentlyAndBoundConcurrency(){
        using namespace quesail;QueryService service;QSignalSpy done(&service,&QueryService::completed);QueryExecutionOptions slow,fast;slow.sessionId="owned-slow";fast.sessionId="owned-fast";
        const QString work="WITH RECURSIVE t(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM t WHERE x<1000000000) SELECT sum(x) FROM t";
        QVERIFY(service.run(profile_,work,{},slow));QVERIFY(service.busy());QVERIFY(!service.operationBusy());QTRY_COMPARE_WITH_TIMEOUT(service.sessionCount(),1,3000);QVERIFY(service.run(profile_,"CREATE TEMP TABLE lane_owned(n); INSERT INTO lane_owned VALUES(23); SELECT n FROM lane_owned",{},fast));
        QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);auto quick=qvariant_cast<QueryOutcome>(done.takeFirst()[0]);QCOMPARE(quick.sessionId,fast.sessionId);QVERIFY2(quick.result.error.isEmpty(),qPrintable(quick.result.error));QCOMPARE(quick.result.rows[0][0].toInt(),23);QVERIFY(service.busy());
        service.cancelQuery(profile_.id,profile_.database,slow.sessionId);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);auto stopped=qvariant_cast<QueryOutcome>(done.takeFirst()[0]);QCOMPARE(stopped.sessionId,slow.sessionId);QVERIFY(stopped.result.cancelled);QVERIFY(!service.busy());
        QVERIFY(service.run(profile_,"SELECT n FROM lane_owned",{},fast));QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(qvariant_cast<QueryOutcome>(done.takeFirst()[0]).result.rows[0][0].toInt(),23);
        for(int i=0;i<4;++i){QueryExecutionOptions option;option.sessionId="owned-cap-"+QString::number(i);QVERIFY(service.run(profile_,work,{},option));}
        QueryExecutionOptions fifth;fifth.sessionId="owned-fifth";QVERIFY(!service.run(profile_,"SELECT 1",{},fifth));service.cancel();QTRY_COMPARE_WITH_TIMEOUT(done.count(),4,3000);for(auto event:done)QVERIFY(qvariant_cast<QueryOutcome>(event[0]).result.cancelled);done.clear();
        service.disconnectProfile(profile_.id);QTRY_COMPARE_WITH_TIMEOUT(service.sessionCount(),0,3000);QTRY_VERIFY(!service.busy());
    }
    void queryScriptsKeepIndependentSessionsAndRollbackAfterErrors(){
        using namespace quesail;QueryService service;QSignalSpy done(&service,&QueryService::completed);auto options=QueryExecutionOptions{};options.sessionId="owned-one";auto run=[&](QString sql){bool accepted=service.run(profile_,sql,{},options);if(!accepted)throw std::runtime_error("service busy");if(!done.wait(3000))throw std::runtime_error("timed out");return qvariant_cast<QueryOutcome>(done.takeFirst()[0]);};
        auto result=run("CREATE TEMP TABLE owned_session(n); INSERT INTO owned_session VALUES(7); SELECT n FROM owned_session; SELECT 8;");QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));QCOMPARE(result.executedStatements,4);QCOMPARE(result.results.size(),4);QCOMPARE(result.results[2].rows[0][0].toInt(),7);QCOMPARE(result.results[3].rows[0][0].toInt(),8);
        options.autoCommit=false;result=run("INSERT INTO owned_session VALUES(9)");QCOMPARE(result.transactionState,TransactionState::Active);result=run("bad sql owned");QVERIFY(!result.result.error.isEmpty());QCOMPARE(result.transactionState,TransactionState::Active);QCOMPARE(service.sessionCount(),1);
        options.transaction=TransactionAction::Rollback;result=run({});QVERIFY(result.result.error.isEmpty());QCOMPARE(result.transactionState,TransactionState::Idle);options.transaction=TransactionAction::None;options.autoCommit=true;result=run("SELECT count(*) FROM owned_session");QCOMPARE(result.result.rows[0][0].toInt(),1);
        options.sessionId="owned-two";result=run("SELECT * FROM owned_session");QVERIFY(!result.result.error.isEmpty());QCOMPARE(service.sessionCount(),2);options.sessionId="owned-one";result=run("SELECT count(*) FROM owned_session");QCOMPARE(result.result.rows[0][0].toInt(),1);service.disconnectSession(profile_.id,profile_.database,options.sessionId);QTRY_COMPARE(service.sessionCount(),1);
    }
    void cachedResultExportsPreserveEscapingBinaryAndLargeIntegers(){
        using namespace quesail;QueryResult r;r.columns={"quote","binary","big","empty","null"};r.rows={{QString("x'\\y\nz"),QByteArray::fromHex("00ff"),QVariant::fromValue<qlonglong>(9223372036854775806LL),QString(""),QVariant{}}};auto bytes=exportResult(r,ResultExportFormat::Json,DatabaseKind::SQLite);auto json=QJsonDocument::fromJson(bytes).object();auto row=json["rows"].toArray()[0].toArray();QCOMPARE(row[2].toObject()["integer"].toString(),QString("9223372036854775806"));QCOMPARE(row[1].toObject()["base64"].toString(),QString::fromLatin1(QByteArray::fromHex("00ff").toBase64()));QVERIFY(row[4].isNull());QCOMPARE(row[3].toString(),QString(""));
        QTemporaryDir own;ConnectionProfile p;p.database=quesail::test::sqliteFixture(own.path());auto db=connectDatabase(p);db->execute("CREATE TABLE exported_owned(quote TEXT,binary BLOB,big INTEGER,empty TEXT,null_value TEXT)",{},cancellation());r.columns[4]="null_value";auto sql=exportResult(r,ResultExportFormat::Sql,DatabaseKind::SQLite,"exported_owned");auto actual=db->execute(QString::fromUtf8(sql),{},cancellation());QVERIFY(actual.error.isEmpty());actual=db->execute("SELECT quote,binary,big,empty,null_value FROM exported_owned",{},cancellation());QCOMPARE(actual.rows[0],r.rows[0]);auto mysql=exportResult(r,ResultExportFormat::Sql,DatabaseKind::MySQL,"owned");QVERIFY(mysql.contains("CONVERT(X'"));QVERIFY(mysql.contains("X'00ff'"));
    }
    void sqliteViewDesignerPreservesTriggersAndRollsBackFailures(){
        using namespace quesail;QTemporaryDir own;auto p=profile_;p.database=quesail::test::sqliteFixture(own.path());auto token=cancellation();auto db=connectDatabase(p);CatalogNode node;node.kind="view";node.schema="main";node.object=node.name="view_owned";SourceDefinition empty;auto result=applySourceChanges(p,empty,node,sourceTemplate(p,node),false,token);QVERIFY2(result.applied,qPrintable(result.error));QVERIFY(result.refreshError.isEmpty());QVERIFY(result.definition.sql.contains("CREATE VIEW"));db->executeDefinition("CREATE TRIGGER view_owned_insert INSTEAD OF INSERT ON view_owned BEGIN SELECT NEW.id; END",{},token);
        auto before=readSourceDefinition(*db,p,node,token);auto sql=rewriteSourceTarget("CREATE VIEW old_name AS SELECT 2 AS id",p,node);result=applySourceChanges(p,before,node,sql,false,token);QVERIFY2(result.applied,qPrintable(result.error));QCOMPARE(db->execute("SELECT id FROM view_owned",{},token).rows[0][0].toInt(),2);QCOMPARE(db->execute("SELECT count(*) FROM sqlite_schema WHERE type='trigger' AND name='view_owned_insert'",{},token).rows[0][0].toInt(),1);
        before=result.definition;result=applySourceChanges(p,before,node,"CREATE VIEW view_owned AS SELECT FROM invalid",false,token);QVERIFY(!result.applied);QVERIFY(result.rolledBack);QCOMPARE(db->execute("SELECT id FROM view_owned",{},token).rows[0][0].toInt(),2);result=applySourceChanges(p,before,node,{},true,token);QVERIFY2(result.deleted,qPrintable(result.error));QCOMPARE(db->execute("SELECT count(*) FROM sqlite_schema WHERE name='view_owned'",{},token).rows[0][0].toInt(),0);
    }
    void routineCallScriptsHandleInOutAndOracleImplicitResults(){
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::MySQL;SourceDefinition d;d.node.kind="procedure";d.node.database="owned";d.node.object="call_owned";CatalogNode input;input.name="input";input.detail="IN int";CatalogNode output;output.name="output";output.detail="OUT int";d.parameters={input,output};auto text=sourceCallSql(p,d);QVERIFY(text.contains("SET @p1"));QVERIFY(text.contains("CALL `owned`.`call_owned`(@p1, @p2)"));QVERIFY(text.contains("SELECT @p2 AS `output`"));
        p.driver=DatabaseKind::Oracle;d.node.schema="OWNED";input.detail="IN NUMBER";output.detail="OUT NUMBER";d.parameters={input,output};text=sourceCallSql(p,d);QVERIFY(text.contains("v_p2 NUMBER"));QVERIFY(text.contains("OPEN v_output FOR SELECT v_p2"));QVERIFY(text.contains("DBMS_SQL.RETURN_RESULT(v_output)"));QCOMPARE(sql::splitStatements(text.toStdString(),sql::Dialect::Oracle).size(),std::size_t(1));p.version=DatabaseVersion::Oracle11;QVERIFY_THROWS_EXCEPTION(std::runtime_error,sourceCallSql(p,d));
        p.version=DatabaseVersion::Auto;p.driver=DatabaseKind::PostgreSQL;d.parameters={input,output};text=sourceCallSql(p,d);QVERIFY(text.contains("CALL"));QCOMPARE(text.count("NULL"),2);
    }
    void rowCap() {
        auto db = quesail::connectDatabase(profile_); quesail::QueryLimits limits; limits.maxRows = 20;
        auto r = db->execute("SELECT * FROM orders", limits, quesail::cancellation());
        QCOMPARE(r.rows.size(), 20); QVERIFY(r.truncated); QVERIFY(r.cachedBytes <= limits.maxBytes);
    }
    void sqliteBoundParametersPreserveTypesAndDoNotExecuteValues() {
        auto db=quesail::connectDatabase(profile_);auto token=quesail::cancellation();QString text="'); DROP TABLE orders; --";auto blob=QByteArray::fromHex("0001ff");
        auto r=db->executeBound("SELECT ?1,?2,?3,?4,?5",{text,blob,QVariant{},QString(""),QVariant::fromValue<qlonglong>(9223372036854775806LL)},{},token);
        QCOMPARE(r.rows[0][0].toString(),text);QCOMPARE(r.rows[0][1].toByteArray(),blob);QVERIFY(!r.rows[0][2].isValid());QVERIFY(r.rows[0][3].isValid());QCOMPARE(r.rows[0][4].toLongLong(),9223372036854775806LL);QVERIFY(db->tables().contains("orders"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,db->executeBound("SELECT ?1",{}, {},token));
    }
    void sqliteDataEditingPagingCommitConflictAndRollback() {
        QTemporaryDir owned;auto profile=profile_;profile.database=quesail::test::sqliteFixture(owned.path());
        using namespace quesail;auto db=connectDatabase(profile);auto token=cancellation();
        db->execute("CREATE TABLE data_owned(id INTEGER PRIMARY KEY,label TEXT UNIQUE NOT NULL DEFAULT 'new',note TEXT,payload BLOB)",{},token);
        for(int i=1;i<=6;++i){auto result=db->executeBound("INSERT INTO data_owned(id,label,note,payload) VALUES(?1,?2,?3,?4)",{i,"item-"+QString::number(i),i==1?QVariant{}:QVariant(QString("")),QByteArray::fromHex("00ff")},{},token);QVERIFY(result.error.isEmpty());}
        DataPageRequest request;request.node.kind="table";request.node.schema="main";request.node.name=request.node.object="data_owned";request.pageSize=2;
        auto first=readDataPage(profile,request,token);QVERIFY2(first.error.isEmpty(),qPrintable(first.error));QVERIFY(first.editable);QVERIFY(first.hasMore);QCOMPARE(first.result.rows.size(),2);QCOMPARE(first.result.rows[0][0].toInt(),1);
        auto next=request;next.offset=2;next.afterKey={first.result.rows.last()[0]};auto second=readDataPage(profile,next,token);QVERIFY2(second.error.isEmpty(),qPrintable(second.error));QVERIFY(second.keyset);QCOMPARE(second.result.rows[0][0].toInt(),3);
        auto filter=request;filter.filterColumn=1;filter.filter=DataFilter::Contains;filter.filterValue="item-%";auto escaped=readDataPage(profile,filter,token);QVERIFY(escaped.error.isEmpty());QCOMPARE(escaped.result.rows.size(),0);
        auto sort=request;sort.sortColumn=0;sort.descending=true;auto descending=readDataPage(profile,sort,token);QCOMPARE(descending.result.rows[0][0].toInt(),6);
        DataRowChange update;update.state=DataRowState::Modified;update.original=update.values=first.result.rows[0];update.values[1]="'); DELETE FROM data_owned; --";update.values[2]="";update.values[3]=QByteArray("",0);update.touched={1,2,3};
        DataRowChange remove;remove.state=DataRowState::Deleted;remove.original=remove.values=first.result.rows[1];
        DataRowChange insert;insert.state=DataRowState::Inserted;insert.values.resize(4);insert.values[1]="inserted";insert.values[2]={};insert.touched={1,2};
        auto result=commitDataChanges(profile,first.schema,{update,remove,insert},token);QVERIFY2(result.error.isEmpty(),qPrintable(result.error));QCOMPARE(result.updated,1);QCOMPARE(result.inserted,1);QCOMPARE(result.deleted,1);
        auto actual=db->execute("SELECT label,note,payload FROM data_owned WHERE id=1",{},token);QCOMPARE(actual.rows[0][0].toString(),update.values[1].toString());QVERIFY(actual.rows[0][1].isValid());QCOMPARE(actual.rows[0][1].toString(),QString(""));QCOMPARE(actual.rows[0][2].toByteArray().size(),0);
        first=readDataPage(profile,request,token);update.original=update.values=first.result.rows[0];update.values[1]="stale write";update.touched={1};db->execute("UPDATE data_owned SET note='external' WHERE id=1",{},token);
        result=commitDataChanges(profile,first.schema,{update},token);QVERIFY(result.error.contains("其他会话"));QVERIFY(result.rolledBack);
        first=readDataPage(profile,request,token);update.original=update.values=first.result.rows[0];update.values[1]="should rollback";update.touched={1};insert.values[0]=1;insert.values[1]="duplicate";insert.touched={0,1};
        result=commitDataChanges(profile,first.schema,{update,insert},token);QVERIFY(!result.error.isEmpty());QVERIFY(result.rolledBack);QVERIFY(!result.commitUnknown);actual=db->execute("SELECT label FROM data_owned WHERE id=1",{},token);QCOMPARE(actual.rows[0][0].toString(),first.result.rows[0][1].toString());
        auto readonly=profile;readonly.readOnly=true;QVERIFY(!readDataPage(readonly,request,token).editable);QVERIFY(!commitDataChanges(readonly,first.schema,{update},token).error.isEmpty());
        auto cancelled=cancellation();cancelled->store(true);result=commitDataChanges(profile,first.schema,{update},cancelled);QVERIFY(result.cancelled);QVERIFY(!result.error.isEmpty());
    }
    void dataPagesWithoutKeysViewsAndTruncationAreReadOnly() {
        QTemporaryDir owned;auto profile=profile_;profile.database=quesail::test::sqliteFixture(owned.path());
        using namespace quesail;auto db=connectDatabase(profile);auto token=cancellation();db->execute("CREATE TABLE no_key_owned(note TEXT)",{},token);db->execute("CREATE VIEW view_owned AS SELECT id,order_no FROM orders",{},token);
        DataPageRequest request;request.node.kind="table";request.node.schema="main";request.node.object="no_key_owned";auto page=readDataPage(profile,request,token);QVERIFY(page.error.isEmpty());QVERIFY(page.editable);
        request.node.kind="view";request.node.object="view_owned";page=readDataPage(profile,request,token);QVERIFY(page.error.isEmpty());QVERIFY(!page.editable);
        db->execute("CREATE TABLE large_owned(id INTEGER PRIMARY KEY,note TEXT)",{},token);db->execute("INSERT INTO large_owned VALUES(1,printf('%0100000d',1))",{},token);request.node.kind="table";request.node.object="large_owned";page=readDataPage(profile,request,token);QVERIFY(page.result.cellTruncated);QVERIFY(!page.editable);
    }
    void byteAndCellCap() {
        auto db = quesail::connectDatabase(profile_); quesail::QueryLimits limits; limits.maxBytes = 256; limits.maxCellBytes = 16;
        auto r = db->execute("SELECT printf('%010000d', id) FROM orders", limits, quesail::cancellation());
        QVERIFY(r.cellTruncated); QVERIFY(r.truncated); QVERIFY(r.cachedBytes <= limits.maxBytes);
    }
    void nullAndBlob() {
        auto db = quesail::connectDatabase(profile_);
        auto r = db->execute("SELECT NULL, '', X'00FF', 42, 1.25", {}, quesail::cancellation());
        QVERIFY(!r.rows[0][0].isValid()); QVERIFY(r.rows[0][1].isValid()); QCOMPARE(r.rows[0][1].toString(), QString());
        QCOMPARE(r.rows[0][2].toByteArray(), QByteArray::fromHex("00ff")); QCOMPARE(r.rows[0][3].toInt(), 42);
    }
    void realSyntaxErrors() {
        auto db = quesail::connectDatabase(profile_);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, db->execute("SELEC nope", {}, quesail::cancellation()));
    }
    void connectionDoesNotCreateMissingFile() {
        auto p = profile_; p.database = dir_.filePath("missing.db");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::connectDatabase(p));
        QVERIFY(!QFile::exists(p.database));
    }
    void retiredDemoOnlyRemovesOwnedUnreferencedFiles() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile old;
        old.id = "harbor-demo";
        old.name = "Legacy sample";
        old.database = directory.filePath("harbor-demo.db");
        QFile file(old.database);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        {
            auto db = connectDatabase(old);
            const auto result = db->executeDefinition(
                "CREATE TABLE harbor_meta(key TEXT PRIMARY KEY, value TEXT NOT NULL)", {}, cancellation());
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
            const auto marker = db->execute(
                "INSERT INTO harbor_meta VALUES('owner', 'harbor-demo-v1')", {}, cancellation());
            QVERIFY2(marker.error.isEmpty(), qPrintable(marker.error));
        }
        auto user = old;
        user.id = "user-sqlite";
        user.name = "User connection";
        const auto path = localStorePath(directory.path());
        ProfileStore store(path);
        store.save({old, user});
        const auto legacyPath = directory.filePath("connections.json");
        ProfileStore legacy(legacyPath);
        legacy.save({old, user});

        removeRetiredDemo(directory.path());
        QVERIFY(file.exists());
        QCOMPARE(store.load().size(), 1);
        QCOMPARE(store.load().first().id, user.id);
        const auto saved = LocalStore(path).document("connections");
        QVERIFY(saved);
        const auto currentProfiles = QJsonDocument::fromJson(*saved).object()["connections"].toArray();
        QCOMPARE(currentProfiles.size(), 1);
        QCOMPARE(currentProfiles.first().toObject()["id"].toString(), user.id);
        QFile legacyFile(legacyPath);
        QVERIFY(legacyFile.open(QIODevice::ReadOnly));
        const auto legacyProfiles = QJsonDocument::fromJson(legacyFile.readAll()).object()["connections"].toArray();
        legacyFile.close();
        QCOMPARE(legacyProfiles.size(), 1);
        QCOMPARE(legacyProfiles.first().toObject()["id"].toString(), user.id);

        store.save({});
        removeRetiredDemo(directory.path());
        QVERIFY(file.exists());
        legacy.save({});
        removeRetiredDemo(directory.path());
        QVERIFY(!file.exists());
        removeRetiredDemo(directory.path());
        QVERIFY(store.load().isEmpty());
    }
    void profilesNeverSavePasswords() {
        auto p = profile_; p.password = "private-test-secret-123";
        quesail::ProfileStore store(dir_.filePath("profiles.json")); store.save({p});
        QFile file(dir_.filePath("profiles.json")); QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!file.readAll().contains(p.password.toUtf8()));
        auto loaded = store.load(); QCOMPARE(loaded.size(), 1); QVERIFY(loaded[0].password.isEmpty()); QCOMPARE(loaded[0].database, p.database);
    }

    void connectionArchivePreservesOptionsAndProtectsEveryCredential() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto credential = [] { return QUuid::createUuid().toString(QUuid::WithoutBraces) + " 密码 "; };
        const auto sourceDirectory = directory.filePath("source");
        const auto sourcePath = localStorePath(sourceDirectory);
        ProfileStore source(sourcePath);
        ConnectionProfile ssh;
        ssh.id = "owned-ssh";
        ssh.name = "SSH connection";
        ssh.groupId = "source-group";
        ssh.driver = DatabaseKind::Dameng;
        ssh.host = "example.invalid";
        ssh.port = 5236;
        ssh.user = "owned";
        ssh.database = "owned";
        ssh.notes = "配置测试";
        ssh.jdbcDriverJar = "/fixture/dm.jar";
        ssh.advanced.connectTimeout = 19;
        ssh.advanced.autoConnect = true;
        ssh.advanced.initialSql = "SELECT 1";
        ssh.ssl.verification = SslVerification::Identity;
        ssh.ssl.damengKeystoreDirectory = "/fixture/certs";
        ssh.ssl.damengKeystorePassword = credential();
        ssh.ssl.saveDamengKeystorePassword = true;
        ssh.ssh.enabled = true;
        ssh.ssh.host = "ssh.example.invalid";
        ssh.ssh.port = 2222;
        ssh.ssh.user = "ssh-user";
        ssh.ssh.authentication = SshAuthentication::PasswordAndKey;
        ssh.ssh.keyFile = "/fixture/id_ed25519";
        ssh.ssh.knownHostsFile = "/fixture/known_hosts";
        ssh.ssh.hostKey = "public-key-pin";
        ssh.ssh.password = credential();
        ssh.ssh.passphrase = credential();
        ssh.ssh.savePassword = ssh.ssh.savePassphrase = true;
        ssh.password = credential();
        ssh.savePassword = true;
        ssh.credentialSource = CredentialSource::LocalEncrypted;
        ssh.secretsLoaded = true;
        ssh.credentialStorePath = sourcePath;
        ConnectionProfile http;
        http.id = "owned-http";
        http.name = "HTTP connection";
        http.groupId = ssh.groupId;
        http.driver = DatabaseKind::PostgreSQL;
        http.host = "example.invalid";
        http.user = "tester";
        http.tls = true;
        http.ssl.caFile = "/fixture/ca.pem";
        http.ssl.certificateFile = "/fixture/client.pem";
        http.ssl.keyFile = "/fixture/client-key.pem";
        http.ssl.tlsVersions = "TLSv1.3";
        http.http.enabled = http.http.authentication = http.http.base64 = http.http.proxyEnabled = true;
        http.http.url = "https://example.invalid/tunnel";
        http.http.user = "http-user";
        http.http.password = credential();
        http.http.proxyHost = "proxy.example.invalid";
        http.http.proxyPort = 3128;
        http.http.proxyUser = "proxy-user";
        http.http.proxyPassword = credential();
        const auto passphrase = credential();
        source.saveWorkspace({{ssh, http}, {{ssh.groupId, "Team A"}, {"empty", "Empty group"}}});
        auto archived = source.loadWorkspace();
        QVERIFY(archived.connections[0].password.isEmpty());
        archived.connections[1].http.password = http.http.password;
        archived.connections[1].http.proxyPassword = http.http.proxyPassword;
        const auto without = directory.filePath("connections.json");
        const auto with = directory.filePath("connections.ndconn");
        exportConnectionArchive(without, archived);
        exportConnectionArchive(with, archived, passphrase);
        const auto plain = readConnectionArchiveFile(without);
        const auto encrypted = readConnectionArchiveFile(with);
        QVERIFY(!connectionArchiveIsEncrypted(plain));
        QVERIFY(connectionArchiveIsEncrypted(encrypted));
        for (const auto& value : {ssh.password, ssh.ssh.password, ssh.ssh.passphrase,
                                  ssh.ssl.damengKeystorePassword, http.http.password, http.http.proxyPassword}) {
            QVERIFY(!plain.contains(value.toUtf8()));
            QVERIFY(!encrypted.contains(value.toUtf8()));
        }
        QVERIFY(!QJsonDocument::fromJson(plain).object()["connections"].toArray()[0].toObject().contains("secrets"));
        const auto sanitized = decodeConnectionArchive(plain);
        QCOMPARE(sanitized.groups.size(), 2);
        QCOMPARE(sanitized.connections.size(), 2);
        QVERIFY(sanitized.connections[0].password.isEmpty());
        QVERIFY(!sanitized.connections[0].savePassword);
        QCOMPARE(sanitized.connections[0].advanced, ssh.advanced);
        QCOMPARE(sanitized.connections[0].ssh.knownHostsFile, ssh.ssh.knownHostsFile);
        QCOMPARE(sanitized.connections[0].ssl.damengKeystoreDirectory, ssh.ssl.damengKeystoreDirectory);
        QCOMPARE(sanitized.connections[1].ssl, http.ssl);
        auto imported = decodeConnectionArchive(encrypted, passphrase);
        QCOMPARE(imported.connections[0], ssh);
        QCOMPARE(imported.connections[1].http.password, http.http.password);
        QCOMPARE(imported.connections[1].http.proxyPassword, http.http.proxyPassword);
        QCOMPARE(imported.connections[1].http.proxyPort, http.http.proxyPort);
        QVERIFY(imported.connections[1].http.savePassword);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, decodeConnectionArchive(encrypted, "incorrect"));
        auto tampered = encrypted;
        tampered.data()[45] ^= 1;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, decodeConnectionArchive(tampered, passphrase));

        const auto destinationPath = localStorePath(directory.filePath("destination"));
        ProfileStore destination(destinationPath);
        ConnectionProfile existing;
        existing.id = "existing";
        existing.name = ssh.name;
        existing.groupId = "destination-group";
        existing.database = directory.filePath("example.db");
        auto merged = mergeConnectionArchive({{existing}, {{existing.groupId, "team a"}}},
                                             std::move(imported), destinationPath);
        destination.saveWorkspace(merged);
        QCOMPARE(merged.connections[0], existing);
        QCOMPARE(merged.connections[1].name, ssh.name + " (2)");
        QCOMPARE(merged.connections[1].groupId, existing.groupId);
        QVERIFY(merged.connections[1].id != ssh.id);
        QVERIFY(!merged.connections[1].advanced.autoConnect);
        QCOMPARE(merged.groups.size(), 2);
        auto restored = destination.loadWorkspace();
        loadConnectionSecrets(restored.connections[1]);
        loadConnectionSecrets(restored.connections[2]);
        QCOMPARE(restored.connections[1].password, ssh.password);
        QCOMPARE(restored.connections[1].ssh, ssh.ssh);
        QCOMPARE(restored.connections[1].ssl, ssh.ssl);
        QCOMPARE(restored.connections[2].http.proxyPassword, http.http.proxyPassword);
        const auto stored = LocalStore(destinationPath).document("connections");
        QVERIFY(stored && !stored->contains(ssh.password.toUtf8()) && !stored->contains(http.http.proxyPassword.toUtf8()));
    }

    void workspaceMigrationAndEmptyGroups() {
        const auto path=dir_.filePath("legacy.json"); quesail::ProfileStore store(path); store.save({profile_});
        QFile file(path); QVERIFY(file.open(QIODevice::ReadOnly)); auto json=QJsonDocument::fromJson(file.readAll()); file.close();
        QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate)); file.write(QJsonDocument(json.object()["connections"].toArray()).toJson()); file.close();
        auto workspace=store.loadWorkspace(); QCOMPARE(workspace.connections.size(),1); QVERIFY(workspace.groups.isEmpty());
        workspace.groups={{"dev","Development"},{"empty","Empty group"}}; workspace.connections[0].groupId="dev"; workspace.connections[0].password="secret-unpersisted";
        store.saveWorkspace(workspace); auto restored=store.loadWorkspace(); QCOMPARE(restored.groups.size(),2); QCOMPARE(restored.connections[0].groupId,QString("dev")); QVERIFY(restored.connections[0].password.isEmpty());
        store.save(restored.connections); QCOMPARE(store.loadWorkspace().groups.size(),2);
    }
    void nativeEventSqlHonorsDatabaseCapabilities() {
        using namespace quesail;
        QVERIFY(supportsMysqlEvents(DatabaseKind::PolarDbMySql));
        QVERIFY(!supportsMysqlEventServer(DatabaseKind::OceanBase, "5.7.25-OceanBase_CE-v4.3.5.0"));
        QVERIFY(supportsMysqlEventServer(DatabaseKind::OceanBase, "4.6.3.0"));
        QVERIFY(!mysqlEventUnits(DatabaseKind::OceanBase).contains("HOUR_MINUTE"));
        MysqlEventDefinition before;
        before.database = "owned_database";
        before.schema = "owned_schema";
        auto draft = before.draft;
        draft.name = "before";
        draft.body = "SELECT 1;";
        draft.schedule = MysqlEventSchedule::Recurring;
        draft.interval = "1:10";
        draft.unit = "HOUR_MINUTE";
        for (const auto kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb}) {
            QVERIFY(supportsMysqlEvents(kind));
            const auto create = mysqlEventSql(kind, before, draft);
            QVERIFY(create.startsWith("CREATE EVENT \"owned_schema\".\"before\""));
            QVERIFY(create.contains("EVERY '1:10' HOUR TO MINUTE"));
            auto existing = before;
            existing.draft = draft;
            auto renamed = draft;
            renamed.name = "after";
            QCOMPARE(mysqlEventSql(kind, existing, renamed),
                     QString("ALTER EVENT \"owned_schema\".\"before\"\nRENAME TO \"after\";"));
        }
    }
    void vendorScheduledJobsUseNativeOperations() {
        using namespace quesail;
        for (const auto kind : {DatabaseKind::Dameng, DatabaseKind::Kingbase, DatabaseKind::Db2, DatabaseKind::OceanBaseOracle})
            QVERIFY(supportsScheduledJobs(kind));
        QVERIFY(!supportsScheduledJobToggle(DatabaseKind::Db2));

        ScheduledJobRequest request{ScheduledJobAction::Save, {}, {}};
        auto &job = request.draft;
        job.name = "daily_job";
        job.body = "INSERT INTO notes VALUES ('owned');";
        job.startAt = "2032-02-04 03:15:00";
        job.enabled = true;
        auto sql = scheduledJobSql(DatabaseKind::Dameng, request);
        QVERIFY(sql.contains("CALL SP_CREATE_JOB('daily_job', 0"));
        QVERIFY(sql.contains("CALL SP_ADD_JOB_STEP('daily_job', 'QUESAIL_SQL', 0"));
        QVERIFY(sql.contains("'03:15:00', NULL, '2032-02-04'"));
        QVERIFY(sql.indexOf("SP_JOB_CONFIG_COMMIT") < sql.indexOf("SP_ENABLE_JOB"));
        job.once = true;
        QVERIFY(scheduledJobSql(DatabaseKind::Dameng, request).contains("NULL, NULL, '2032-02-04 03:15:00'"));

        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        TriggerMetadataFixture server;
        QueryResult rejected;
        rejected.error = "Invalid schedule";
        server.responses = {{}, {}, {}, rejected, {}};
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, runScheduledJobRequest(server, profile, request, cancellation()));
        QVERIFY(server.statements.last().startsWith("CALL SP_DROP_JOB"));
        QVERIFY(!server.statements.join(' ').contains("SP_ENABLE_JOB"));

        job.program = "registered_program";
        job.schedule = "nightly";
        sql = scheduledJobSql(DatabaseKind::Kingbase, request);
        QVERIFY(sql.contains("CALL DBMS_SCHEDULER.CREATE_JOB"));
        QVERIFY(sql.contains("E'registered_program', E'nightly'"));
        QVERIFY(!sql.contains("CREATE_PROGRAM"));

        job.schedule = "15 3 * * *";
        job.programSchema = "REPORTING";
        job.program = "REFRESH";
        job.body = "VALUES('owned')";
        sql = scheduledJobSql(DatabaseKind::Db2, request);
        QVERIFY(sql.contains("ADMIN_TASK_ADD"));
        QVERIFY(sql.contains("'REPORTING', 'REFRESH', 'VALUES(''owned'')'"));
        QVERIFY(sql.contains("TIMESTAMP('2032-02-04 03:15:00')"));
        request.selected = job;
        request.selected.key = "12";
        job.comment = "updated";
        QVERIFY(scheduledJobSql(DatabaseKind::Db2, request).contains("ADMIN_TASK_UPDATE"));
        job.program = "OTHER_PROCEDURE";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, scheduledJobSql(DatabaseKind::Db2, request));

        request.selected = {};
        job.body = "BEGIN refresh_summary; END;";
        job.startAt = "2032-02-04 03:15:00 +08:00";
        job.schedule = "FREQ=DAILY";
        sql = scheduledJobSql(DatabaseKind::OceanBaseOracle, request);
        QVERIFY(sql.contains("DBMS_SCHEDULER.CREATE_JOB"));
        QVERIFY(sql.contains("TO_TIMESTAMP_TZ('2032-02-04 03:15:00 +08:00'"));
        QVERIFY(sql.endsWith("END;"));
        request.selected = job;
        request.selected.key = job.name;
        request.selected.owner = "REPORTING";
        job.schedule = "FREQ=WEEKLY";
        sql = scheduledJobSql(DatabaseKind::OceanBaseOracle, request);
        QVERIFY(sql.contains("DBMS_SCHEDULER.SET_ATTRIBUTE"));
        QVERIFY(!sql.contains("SET_JOB_ATTRIBUTES"));
    }
    void scheduledJobSqlHonorsDialectAndSafeEdits() {
        using namespace quesail;
        ScheduledJobRequest request;
        request.action = ScheduledJobAction::Save;
        request.draft.name = "daily_refresh";
        request.draft.database = "analytics";
        request.draft.body = "SELECT 'owner''s \\report'";
        request.draft.schedule = "0 2 * * *";
        const auto pg = scheduledJobSql(DatabaseKind::PostgreSQL, request);
        QVERIFY(pg.contains("cron.schedule_in_database"));
        QVERIFY(pg.contains("currval('cron.jobid_seq')"));
        QVERIFY(pg.contains("NULL, FALSE"));
        QVERIFY(supportsPgCron(DatabaseKind::PolarDbPostgres));
        QVERIFY(supportsPgCron(DatabaseKind::YugabyteDb));
        QVERIFY(pg.contains("owner''''s \\\\report"));

        request.draft.body = "BEGIN NULL; END;";
        request.draft.schedule = "FREQ=DAILY;BYHOUR=2";
        request.draft.startAt = "2030-01-02 02:00:00 +08:00";
        const auto oracle = scheduledJobSql(DatabaseKind::Oracle, request);
        QVERIFY(oracle.contains("DBMS_SCHEDULER.CREATE_JOB"));
        QVERIFY(oracle.contains("TO_TIMESTAMP_TZ"));
        QVERIFY(oracle.contains("enabled => FALSE"));
        auto existing = request.draft;
        existing.owner = "REPORTING";
        existing.name = "DAILY_REFRESH";
        existing.key = existing.name;
        request.selected = existing;
        request.draft = existing;
        request.draft.comment = "team's refresh";
        const auto change = scheduledJobSql(DatabaseKind::Oracle, request);
        QVERIFY(change.contains("DBMS_SCHEDULER.SET_JOB_ATTRIBUTES"));
        QVERIFY(change.contains("TRANSACTIONAL"));
        QVERIFY(change.contains("team''s refresh"));
        QVERIFY(!change.contains("job_action"));
        QCOMPARE(scheduledJobSql(DatabaseKind::Oracle, {ScheduledJobAction::Save, existing, existing}), QString{});
        QVERIFY(scheduledJobSql(DatabaseKind::Oracle, {ScheduledJobAction::Enable, existing, {}})
                    .contains("DBMS_SCHEDULER.ENABLE"));
        request.draft.enabled = true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, scheduledJobSql(DatabaseKind::Oracle, request));

        request.selected = {};
        request.draft = {};
        request.draft.name = "daily refresh";
        request.draft.body = "SELECT N'公司';";
        request.draft.database = "analytics";
        request.draft.startAt = "2030-01-02 09:15:00";
        request.draft.intervalDays = 3;
        const auto agent = scheduledJobSql(DatabaseKind::SQLServer, request);
        QVERIFY(agent.startsWith("SET NOCOUNT ON;"));
        QVERIFY(agent.contains("BEGIN TRANSACTION"));
        QVERIFY(agent.contains("sp_add_jobserver"));
        QVERIFY(agent.contains("@freq_type = 4, @freq_interval = 3"));
        QVERIFY(agent.contains("@active_start_date = 20300102, @active_start_time = 091500"));
        QVERIFY(agent.contains("N'SELECT N''公司'';'"));
        existing = request.draft;
        existing.key = "01234567-89ab-cdef-0123-456789abcdef";
        existing.stepId = 1;
        existing.scheduleId = 42;
        request.selected = existing;
        request.draft.once = true;
        const auto agentChange = scheduledJobSql(DatabaseKind::SQLServer, request);
        QVERIFY(agentChange.contains("HOLDLOCK"));
        QVERIFY(agentChange.contains("sp_update_schedule @schedule_id = 42"));
        QVERIFY(!agentChange.contains("sp_update_jobstep"));
        request.selected.editable = false;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, scheduledJobSql(DatabaseKind::SQLServer, request));
        QVERIFY(!supportsScheduledJobs(DatabaseKind::SQLite));
    }

    void nativeDriverRegistry() {
        auto drivers=quesail::driverRegistry(); QCOMPARE(drivers.size(),244); QVector<quesail::DatabaseKind> ids;
        for(const auto& d:drivers) { QVERIFY(!d.provider.isEmpty()); QVERIFY(!d.status.isEmpty()); ids<<d.id; }
        for (const auto k : {quesail::DatabaseKind::AliyunOss, quesail::DatabaseKind::TencentCos, quesail::DatabaseKind::AmazonS3, quesail::DatabaseKind::QiniuKodo, quesail::DatabaseKind::MinIo, quesail::DatabaseKind::RustFs, quesail::DatabaseKind::CephRgw, quesail::DatabaseKind::HuaweiObs, quesail::DatabaseKind::CloudflareR2, quesail::DatabaseKind::CustomS3, quesail::DatabaseKind::WebDav}) QVERIFY(ids.contains(k));
        QVERIFY(ids.contains(quesail::DatabaseKind::Telnet));
        QVERIFY(ids.contains(quesail::DatabaseKind::SerialPort));
        QVERIFY(ids.contains(quesail::DatabaseKind::TcpSocket));
        QVERIFY(ids.contains(quesail::DatabaseKind::Kubernetes));
        QVERIFY(ids.contains(quesail::DatabaseKind::Ldap));
        QVERIFY(ids.contains(quesail::DatabaseKind::Oracle)); QVERIFY(ids.contains(quesail::DatabaseKind::SQLServer)); QVERIFY(ids.contains(quesail::DatabaseKind::OceanBase));
        const auto tidb = std::find_if(drivers.begin(), drivers.end(), [](const auto &driver) {
            return driver.id == quesail::DatabaseKind::TiDB;
        });
        QVERIFY(tidb != drivers.end());
        QCOMPARE(tidb->defaultPort, 4000);
        const auto dameng = std::find_if(drivers.begin(), drivers.end(), [](const auto& driver) {
            return driver.id == quesail::DatabaseKind::Dameng;
        });
        QVERIFY(dameng != drivers.end());
        QCOMPARE(dameng->defaultPort, 5236);
        for (const auto &[kind, port] : {std::pair{quesail::DatabaseKind::IvorySql, 1521},
                                         std::pair{quesail::DatabaseKind::MogDb, 5432},
                                         std::pair{quesail::DatabaseKind::Hologres, 80}}) {
            const auto driver = std::find_if(drivers.cbegin(), drivers.cend(),
                [kind](const auto &entry) { return entry.id == kind; });
            QVERIFY(driver != drivers.cend());
            QCOMPARE(driver->defaultPort, port);
            QCOMPARE(quesail::databaseKindFromKey(quesail::databaseKindKey(kind)), kind);
        }
    }
    void sqliteCatalogUsesRealMetadataAndQuotedNames() {
        auto db=quesail::connectDatabase(profile_); auto cancel=quesail::cancellation(); quesail::CatalogNode root;
        auto databases=quesail::loadCatalog(*db,profile_,root,cancel); QCOMPARE(databases.nodes.size(),1);
        auto folders=quesail::loadCatalog(*db,profile_,databases.nodes[0],cancel); QCOMPARE(folders.nodes.size(),4);
        auto tables=quesail::loadCatalog(*db,profile_,folders.nodes[0],cancel); QCOMPARE(tables.nodes.size(),2);
        auto children=quesail::loadCatalog(*db,profile_,tables.nodes[1],cancel); QCOMPARE(children.nodes.size(),5);
        auto columns=quesail::loadCatalog(*db,profile_,children.nodes[0],cancel); QVERIFY(columns.nodes.size()>=6); QCOMPARE(columns.nodes[0].name,QString("id"));
        auto indexes=quesail::loadCatalog(*db,profile_,children.nodes[1],cancel); QVERIFY(indexes.nodes.size()>0);
        auto functions=quesail::loadCatalog(*db,profile_,folders.nodes[2],cancel); QVERIFY(functions.nodes.size()>0);
        db->execute("CREATE TEMP TABLE \"odd.name'\" (\"semi;column\" INTEGER)",{},cancel);
        quesail::CatalogNode n; n.kind="table"; n.object="odd.name'";
        auto preview=db->execute(quesail::previewSql(profile_,n),{},cancel); QCOMPARE(preview.columns[0],QString("semi;column"));
        auto p=profile_; p.driver=quesail::DatabaseKind::SQLServer; n.schema="a.b]"; QCOMPARE(quesail::previewSql(p,n),QString("SELECT TOP (100) * FROM [a.b]]].[odd.name'];"));
    }
    void catalogAsyncAndRenamingKeepsSession() {
        quesail::QueryService service; QSignalSpy queries(&service,&quesail::QueryService::completed), catalogs(&service,&quesail::QueryService::catalogCompleted);
        QVERIFY(service.run(profile_,"CREATE TEMP TABLE rename_test(value)")); QTRY_COMPARE_WITH_TIMEOUT(queries.count(),1,3000); queries.clear();
        auto renamed=profile_; renamed.name="Renamed"; renamed.groupId="some-group";
        QVERIFY(service.run(renamed,"INSERT INTO rename_test VALUES(42)")); QTRY_COMPARE_WITH_TIMEOUT(queries.count(),1,3000);
        QVERIFY(qvariant_cast<quesail::QueryOutcome>(queries.takeFirst()[0]).result.error.isEmpty()); QCOMPARE(service.sessionCount(),1);
        QVERIFY(service.catalog(renamed,{},"request-1")); QVERIFY(!service.run(renamed,"SELECT 1")); QTRY_COMPARE_WITH_TIMEOUT(catalogs.count(),1,3000);
        QCOMPARE(catalogs[0][0].toString(),QString("request-1")); QCOMPARE(qvariant_cast<quesail::CatalogResult>(catalogs[0][1]).nodes.size(),1);
        service.disconnectProfile(profile_.id); QTRY_COMPARE_WITH_TIMEOUT(service.sessionCount(),0,3000);
    }

    void oceanBaseForeignKeyPreflightExplainsTheConflictingColumns() {
        using namespace quesail;
        bool configured = false;
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_OCEANBASE_MYSQL_PORT", &configured);
        if (!configured) QSKIP("Requires a disposable OceanBase CE fixture");
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBase;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "root@test";
        profile.tls = false;
        profile.credentialSource = CredentialSource::Passwordless;
        auto database = connectDatabase(profile);
        const auto cancel = cancellation();
        QVERIFY(oceanBaseCommunityTablespaceDdlUnavailable(*database, cancel));
        CatalogNode root;
        root.kind = "connection";
        const auto catalog = loadCatalog(*database, profile, root, cancel);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        const auto tablespaces = std::find_if(catalog.nodes.cbegin(), catalog.nodes.cend(),
            [](const CatalogNode& entry) { return entry.kind == "tablespaces"; });
        QVERIFY(tablespaces != catalog.nodes.cend());
        QVERIFY(tablespaceActions(profile, *tablespaces).isEmpty());
        QVERIFY(std::any_of(catalog.nodes.cbegin(), catalog.nodes.cend(),
            [](const CatalogNode& entry) { return entry.kind == "serverAccounts"; }));
        auto scope = QUuid::createUuid().toString(QUuid::Id128);
        scope.prepend("quesail_fk_");
        const auto quoted = quoteIdentifier(scope, profile.driver);
        auto created = database->execute("CREATE DATABASE " + quoted, {}, cancel);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        const auto cleanup = qScopeGuard([&] {
            database->execute("DROP DATABASE " + quoted, {}, cancellation());
        });
        auto parent = database->execute("CREATE TABLE "+quoted+".parent(id INT PRIMARY KEY)", {}, cancel);
        QVERIFY2(parent.error.isEmpty(), qPrintable(parent.error));
        profile.database = scope;
        TableDefinition before;
        before.node.kind = "table";
        before.node.database = scope;
        before.node.name = before.node.object = "child_table";
        auto after = before;
        TableColumn identifier;
        identifier.name = "id";
        identifier.type = "INT";
        identifier.nullable = false;
        identifier.primaryKey = 1;
        TableColumn reference;
        reference.name = "parent_id";
        reference.type = "VARCHAR(255)";
        after.columns = {identifier, reference};
        TableObject foreign;
        foreign.kind = TableObjectKind::ForeignKey;
        foreign.name = "fk_child_parent";
        foreign.columns = QStringList{"parent_id"};
        foreign.referenceTable = "parent";
        foreign.referenceSchema = scope;
        foreign.referenceColumns = QStringList{"id"};
        after.objects = {foreign};
        const auto mismatch = applyTableChanges(profile, before, after, cancel);
        QCOMPARE(mismatch.appliedStatements, 0);
        QVERIFY2(mismatch.error.contains("字段类型不匹配") && mismatch.error.contains("parent_id") &&
                 mismatch.error.contains("fk_child_parent"), qPrintable(mismatch.error));
        after.columns[1].type = "INT";
        const auto applied = applyTableChanges(profile, before, after, cancel);
        QVERIFY2(applied.error.isEmpty(), qPrintable(applied.error));
        QVERIFY(applied.definition.exists);
    }

    void oceanBaseReadsViewsAndProtectsMaterializedContainers() {
        using namespace quesail;
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_OCEANBASE_MYSQL_PORT");
        if (!port) QSKIP("Requires a disposable OceanBase CE fixture");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::OceanBase;
        profile.host="127.0.0.1";
        profile.port=port;
        profile.user="root@test";
        profile.tls=false;
        profile.credentialSource=CredentialSource::Passwordless;
        const auto cancel=cancellation();
        QueryService service;
        QSignalSpy completed(&service, &QueryService::catalogCompleted);
        for (const auto& request : {QString("first"), QString("second")}) {
            QVERIFY(service.catalog(profile, {"connection"}, request, true));
            QTRY_VERIFY_WITH_TIMEOUT(!completed.isEmpty(), 8000);
            const auto result=qvariant_cast<CatalogResult>(completed.takeFirst().at(1));
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QVERIFY(!result.nodes.isEmpty());
        }
        auto server=connectDatabase(profile);
        const auto name="quesail_owned_"+QUuid::createUuid().toString(QUuid::Id128);
        const auto sqlName=quoteIdentifier(name,profile.driver);
        const auto created=server->execute("CREATE DATABASE "+sqlName,{},cancel);
        QVERIFY2(created.error.isEmpty(),qPrintable(created.error));
        const auto cleanup=qScopeGuard([&] { server->execute("DROP DATABASE "+sqlName,{},cancellation()); });
        profile.database=name;
        auto database=connectDatabase(profile);
        for (const QString& statement : QStringList{
                "CREATE TABLE parent(id INT PRIMARY KEY)",
                "CREATE VIEW visible_view AS SELECT id FROM parent",
                "CREATE MATERIALIZED VIEW materialized_test AS SELECT id FROM parent"}) {
            const auto result=database->execute(statement,{},cancel);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
        }
        const auto viewDetails=readCatalogObjectDetails(*database,profile,{"view","visible_view",name,{},"visible_view"},cancel);
        QVERIFY2(viewDetails.warning.isEmpty(),qPrintable(viewDetails.warning));
        QVERIFY(viewDetails.sql.contains("CREATE VIEW"));
        const auto containers=oceanBaseMaterializedContainers(*database,name,cancel);
        const auto container=containers.key("materialized_test");
        QVERIFY(!container.isEmpty());
        const auto table=readTableDefinition(*database,profile,{"table",container,name,{},container},cancel);
        QCOMPARE(table.node.tableProperties.value("oceanbaseContainerView").toString(),QString("materialized_test"));
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,table,table),std::exception);
        const auto trigger=normalizeOceanBaseTriggerDefiner(
            "CREATE DEFINER = root@% TRIGGER owned_trigger BEFORE INSERT ON parent FOR EACH ROW SET @seen=1");
        QVERIFY(trigger.contains("'root'@'%'"));
        const auto createdTrigger=database->executeDefinition(trigger,{},cancel);
        QVERIFY2(createdTrigger.error.isEmpty(),qPrintable(createdTrigger.error));
        const auto createdSequence=database->execute("CREATE SEQUENCE new_sequence",{},cancel);
        QVERIFY2(createdSequence.error.isEmpty(),qPrintable(createdSequence.error));
        CatalogNode sequence{"sequence","new_sequence",name,{},"new_sequence"};
        const auto oldSequence=readSequenceDefinition(*database,profile,sequence,cancel);
        const auto updated=applySequenceChanges(*database,profile,oldSequence,sequence,
            "ALTER SEQUENCE "+sqlName+".`new_sequence` INCREMENT BY 1 MINVALUE 1 "
            "MAXVALUE 9223372036854775807 CACHE 20 NOCYCLE",false,cancel);
        QVERIFY2(updated.applied && updated.error.isEmpty(),qPrintable(updated.error));
        const auto recycle=database->execute("SHOW RECYCLEBIN",{},cancel);
        QVERIFY2(recycle.error.isEmpty(),qPrintable(recycle.error));
    }

    void oceanBaseOracleProfilesChooseOracleSql() {
        using namespace quesail;
        using K = DatabaseKind;
        using V = DatabaseVersion;
        QCOMPARE(databaseKindFromKey("oceanbase"), K::OceanBase);
        QCOMPARE(databaseKindFromKey("oceanbase-oracle"), K::OceanBaseOracle);
        QVERIFY(!isMySqlFamily(K::OceanBaseOracle));
        QVERIFY(usesOracleSql(K::OceanBaseOracle));
        QCOMPARE(detectVersion(K::OceanBaseOracle, "OceanBase 4.3.5.5"), V::OceanBase4);
        QVERIFY(versionBelongsTo(V::OceanBase4, K::OceanBaseOracle));
        QVERIFY(!versionBelongsTo(V::Oracle19, K::OceanBaseOracle));
        ConnectionProfile mode;
        mode.id = "ob-oracle-test";
        mode.name = "OceanBase Oracle fixture";
        mode.driver = K::OceanBaseOracle;
        mode.port = 2881;
        mode.version = V::OceanBase4;
        mode.user = "APP@tenant#cluster";
        validateConnectionOptions(mode);
        auto invalid = mode;
        invalid.user = "APP";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, validateConnectionOptions(invalid));
        invalid = mode;
        invalid.ssl.verification = SslVerification::Identity;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, validateConnectionOptions(invalid));

        QTemporaryDir temporary;
        ProfileStore store(temporary.filePath("connections.json"));
        store.save({mode});
        const auto recovered=store.load();
        QCOMPARE(recovered.size(),1);
        QCOMPARE(recovered.front().driver,K::OceanBaseOracle);
        QCOMPARE(recovered.front().user,mode.user);
        CatalogNode table;
        table.kind="table";table.schema="APP";table.object="ORDERS";
        QCOMPARE(previewSql(mode, table),QString("SELECT * FROM \"APP\".\"ORDERS\" FETCH FIRST 100 ROWS ONLY"));
        const std::string text="SELECT 1 FROM DUAL FETCH FIRST 1 ROWS ONLY";
        const auto spans=sql::splitStatements(text,sql::Dialect::Oracle);
        const auto result=analyzeQueryScript(mode,"APP",text,spans,cancellation());
        QCOMPARE(result.statements.size(),1);
        QCOMPARE(result.statements.front().state,SqlAnalysisState::Parsed);
        QCOMPARE(result.statements.front().kind,QString("SELECT"));
    }

    void oceanBaseOracleRejectsMySqlTenant() {
        using namespace quesail;
        bool configured=false;
        const auto port=qEnvironmentVariableIntValue("QUESAIL_TEST_OCEANBASE_MYSQL_PORT",&configured);
        if(!configured)QSKIP("Provide a disposable localhost OceanBase CE test port");
        QVERIFY(port>0 && port<=65535);
        QVERIFY(availableDrivers().contains(DatabaseKind::OceanBaseOracle));
        ConnectionProfile profile;
        profile.id="ob-mode-mismatch-test";
        profile.driver=DatabaseKind::OceanBaseOracle;
        profile.host="127.0.0.1";
        profile.port=port;
        profile.user="root@test";
        profile.tls=false;
        profile.credentialSource=CredentialSource::Passwordless;
        try {
            const auto db=connectDatabase(profile);
            QFAIL("Oracle mode accepted a MySQL tenant");
        } catch(const std::exception& error) {
            QVERIFY2(QString::fromUtf8(error.what()).contains("服务端租户不是 Oracle 模式"),error.what());
        }
        profile.driver=DatabaseKind::OceanBase;
        const auto db=connectDatabase(profile);
        QVERIFY(db->serverVersion().startsWith("4."));
        const auto result=db->execute("SELECT 1",{},cancellation());
        QVERIFY(!result.rows.isEmpty());
        QCOMPARE(result.rows.front().front().toInt(),1);
    }

    void distributedNativeEngines() {
        using namespace quesail;
        using K = DatabaseKind;
        using V = DatabaseVersion;
        namespace sc = quesail::sql::compiler;
        bool checked = false;
        for (const auto kind : {K::TiDB, K::OceanBase}) {
            bool hasPort = false;
            const auto port = qEnvironmentVariableIntValue(
                kind == K::TiDB ? "QUESAIL_TEST_TIDB_PORT" : "QUESAIL_TEST_OCEANBASE_PORT", &hasPort);
            if (!hasPort) continue;
            QVERIFY(port > 0 && port < 65536);
            checked = true;
            const bool tidb = kind == K::TiDB;
            const auto dialect = tidb ? sc::Dialect::TiDB : sc::Dialect::OceanBase;
            ConnectionProfile profile;
            profile.id = tidb ? "tidb-native-test" : "oceanbase-native-test";
            profile.driver = kind;
            profile.host = "127.0.0.1";
            profile.port = port;
            profile.user = tidb ? "root" : "root@test";
            profile.database = "quesail_demo";
            profile.tls = false;
            profile.credentialSource = CredentialSource::Passwordless;
            const auto cancel = cancellation();
            try {
                auto db = connectDatabase(profile);
                QCOMPARE(detectVersion(kind, db->serverVersion()), tidb ? V::TiDB8 : V::OceanBase4);
                const auto run = [&](const char *source) {
                    const auto compilation = sc::compile(dialect, source);
                    if (!compilation->ok())
                        throw std::runtime_error(compilation->diagnostics.front().message);
                    const auto command = sc::generateSql(compilation->model, dialect);
                    if (!command.ok()) throw std::runtime_error(command.diagnostics.front().message);
                    auto result = db->execute(QString::fromStdString(command.sql), {}, cancel);
                    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                    return result;
                };
                if (tidb) {
                    run("CREATE TABLE IF NOT EXISTS dialect_probe (id BIGINT PRIMARY KEY CLUSTERED "
                        "AUTO_RANDOM(5,54), item_count INT) PRE_SPLIT_REGIONS=2");
                    const auto raw = run("SHOW CREATE TABLE dialect_probe");
                    QVERIFY(!raw.rows.isEmpty());
                    auto ddl = sc::compile(dialect, raw.rows.front().at(1).toString().toStdString());
                    QVERIFY2(ddl->ok(), ddl->diagnostics.empty() ? "invalid definition" :
                             ddl->diagnostics.front().message.c_str());
                    QVERIFY(ddl->model.front().ddl->definitions.front().autoRandom.has_value());
                    const auto jobs = run("ADMIN SHOW DDL JOBS 10 WHERE TABLE_NAME = 'dialect_probe'");
                    QVERIFY(jobs.columns.contains("JOB_ID"));
                    const auto plan = decodeEstimatedPlan(kind, readQueryPlan(profile,
                        "SELECT * FROM dialect_probe WHERE item_count=4", {}, cancel));
                    QVERIFY2(plan.complete, qPrintable(plan.warning));
                } else {
                    run("CREATE TABLEGROUP IF NOT EXISTS quesail_probe_group SHARDING='NONE'");
                    run("CREATE TABLE IF NOT EXISTS dialect_probe (id INT PRIMARY KEY, item_count INT) "
                        "TABLEGROUP=quesail_probe_group");
                    run("CREATE INDEX dialect_probe_local ON dialect_probe(item_count) LOCAL");
                    const auto result = run("SHOW CREATE TABLEGROUP quesail_probe_group");
                    QVERIFY(!result.rows.isEmpty());
                    run("ALTER TABLE dialect_probe SET TABLEGROUP=''");
                    run("DROP TABLEGROUP quesail_probe_group");
                    run("INSERT INTO dialect_probe VALUES (1,5), (2,10)");
                    const auto basic = run("EXPLAIN BASIC REPLACE INTO dialect_probe VALUES (1,9)");
                    QCOMPARE(basic.columns, QStringList{"Query Plan"});
                    QStringList planLines;
                    for (const auto &row : basic.rows) planLines.append(row.value(0).toString());
                    const auto basicPlan = planLines.join(u'\n');
                    QVERIFY2(basicPlan.contains("REPLACE", Qt::CaseInsensitive), qPrintable(basicPlan));
                    QCOMPARE(run("SELECT item_count FROM dialect_probe WHERE id=1").rows.front().front().toInt(), 5);
                    PlanRequestTrace trace;
                    const auto nativePlan = decodeEstimatedPlan(kind, readQueryPlan(profile,
                        "SELECT a.id FROM dialect_probe a JOIN dialect_probe b ON a.item_count=b.item_count",
                        {}, cancel, {}, {}, &trace));
                    QVERIFY2(nativePlan.complete, qPrintable(nativePlan.warning));
                    QCOMPARE(nativePlan.format, QStringLiteral("oceanbase-json"));
                    QVERIFY(trace.issued && trace.received);
                    QVERIFY(trace.commands.front().startsWith("EXPLAIN FORMAT=JSON "));
                    QVERIFY(nativePlan.nodes.size() >= 3);
                    QCOMPARE(nativePlan.roots.size(), 1);
                }
                auto snapshot = std::make_shared<const MetadataSnapshot>(collectMetadata(*db, profile, profile.database, cancel));
                const MetadataCatalog catalog(snapshot);
                const sc::NameResolutionContext names{"quesail_demo", "quesail_demo", dialect};
                const auto table = catalog.findTable(names, {"dialect_probe"});
                QVERIFY(table.has_value());
                QVERIFY(table->complete);
                const auto invalid = sc::compile(dialect, "SELECT missing_column FROM dialect_probe", {},
                                                 &catalog, names);
                QVERIFY(!invalid->ok());
                QVERIFY(std::any_of(invalid->diagnostics.begin(), invalid->diagnostics.end(), [](const auto &error) {
                    return error.code == sc::DiagnosticCode::UnknownColumn;
                }));
                run("DROP TABLE dialect_probe");
            } catch (const std::exception &error) {
                QFAIL(error.what());
            }
        }
        if (!checked) QSKIP("Set a dedicated localhost port for a disposable TiDB or OceanBase server");
    }

    void connectionTestsUseIsolatedSessionsAndFailureDoesNotCreateFiles() {
        quesail::QueryService service;QSignalSpy queries(&service,&quesail::QueryService::completed),tests(&service,&quesail::QueryService::connectionTestCompleted);
        QVERIFY(service.run(profile_,"CREATE TEMP TABLE connection_test_guard(id INTEGER)"));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),1,3000);QVERIFY(service.isConnected(profile_.id));
        QVERIFY(service.testConnection(profile_,"success"));QTRY_COMPARE_WITH_TIMEOUT(tests.count(),1,3000);QVERIFY(qvariant_cast<quesail::QueryOutcome>(tests[0][1]).result.error.isEmpty());QCOMPARE(service.sessionCount(),1);QVERIFY(service.isConnected(profile_.id));
        auto bad=profile_;bad.database=profile_.database+".missing";QVERIFY(service.testConnection(bad,"failure"));QTRY_COMPARE_WITH_TIMEOUT(tests.count(),2,3000);QVERIFY(!qvariant_cast<quesail::QueryOutcome>(tests[1][1]).result.error.isEmpty());QVERIFY(!QFileInfo::exists(bad.database));QCOMPARE(service.sessionCount(),1);
        QVERIFY(service.run(profile_,"SELECT * FROM connection_test_guard"));QTRY_COMPARE_WITH_TIMEOUT(queries.count(),2,3000);QVERIFY(qvariant_cast<quesail::QueryOutcome>(queries[1][0]).result.error.isEmpty());
        service.disconnectProfile(profile_.id);QTRY_VERIFY_WITH_TIMEOUT(!service.isConnected(profile_.id),3000);QCOMPARE(service.sessionCount(),0);
    }
    void databaseEnumsAndVersionDetection() {
        using K=quesail::DatabaseKind;using V=quesail::DatabaseVersion;
        for(auto kind:{K::SQLite,K::MySQL,K::PostgreSQL,K::Oracle,K::OceanBase,K::SQLServer,K::MariaDB,K::TiDB}) {
            QCOMPARE(quesail::databaseKindFromKey(quesail::databaseKindKey(kind)),kind);
            for(auto v:quesail::versionsFor(kind)) {QCOMPARE(quesail::versionFromKey(quesail::versionKey(v.version)),v.version);QVERIFY(quesail::versionBelongsTo(v.version,kind));}
        }
        QCOMPARE(quesail::databaseKindFromKey("mispelled-driver"),K::Unknown);
        QCOMPARE(quesail::detectVersion(K::MySQL,"8.4.9"),V::MySQL8_4);
        QCOMPARE(quesail::detectVersion(K::MySQL,"8.0.46"),V::MySQL8_0);
        QCOMPARE(quesail::detectVersion(K::PostgreSQL,"15.18 (Alpine)"),V::PostgreSQL15);
        QCOMPARE(quesail::detectVersion(K::PostgreSQL,"19.0 (Debian 19.0-2.pgdg13+1)"),V::PostgreSQL19);
        QCOMPARE(quesail::detectVersion(K::Oracle,"23.26.1"),V::Oracle23);
        QCOMPARE(quesail::detectVersion(K::OceanBase,"5.7.25-OceanBase_CE-v4.3.5.5"),V::OceanBase4);
        QCOMPARE(quesail::detectVersion(K::TiDB,"8.0.11-TiDB-v8.5.3"),V::TiDB8);
        QCOMPARE(quesail::detectVersion(K::TiDB,"5.7.25-TiDB-v7.5.2"),V::TiDB7);
        QCOMPARE(quesail::detectVersion(K::TiDB,"8.0.46"),V::Unknown);
        QCOMPARE(quesail::detectVersion(K::MySQL,"8.0.11-TiDB-v8.5.3"),V::Unknown);
        QCOMPARE(quesail::detectVersion(K::SQLServer,"16.00.1000"),V::SQLServer2022);
        QCOMPARE(quesail::detectVersion(K::MySQL,"10.11.0-MariaDB"),V::Unknown);
        QCOMPARE(quesail::detectVersion(K::MariaDB,"5.5.5-11.4.11-MariaDB-ubu2404"),V::MariaDB11_4);QCOMPARE(quesail::detectVersion(K::MariaDB,"10.11.9-MariaDB"),V::MariaDB10_11);
        QCOMPARE(quesail::detectVersion(K::MariaDB,"13.0.2-MariaDB"),V::MariaDB13);
        QCOMPARE(quesail::versionFromKey("mariadb13"),V::MariaDB13);
        QVERIFY((quesail::compilerMariaDbVersion(K::MariaDB,V::Auto,V::Unknown,"5.5.5-11.6.2-MariaDB") ==
                 std::pair<int,int>{11,6}));
        QVERIFY((quesail::compilerMariaDbVersion(K::MariaDB,V::MariaDB11_4,V::MariaDB13,"13.0.2-MariaDB") ==
                 std::pair<int,int>{11,4}));
        QVERIFY(!quesail::compilerMariaDbVersion(K::MySQL,V::Auto,V::Unknown,"13.0.2-MariaDB"));
        const auto mysqlPatch = quesail::compilerMySqlVersion(K::MySQL,V::MySQL8_0,V::MySQL8_0,"8.0.16-report");
        QVERIFY(mysqlPatch && mysqlPatch->patch == 16);
        const auto mysqlFamily = quesail::compilerMySqlVersion(K::MySQL,V::MySQL5_7,V::MySQL8_4,"8.4.11");
        QVERIFY(mysqlFamily && mysqlFamily->major == 5 && mysqlFamily->minor == 7 && !mysqlFamily->patch);
        QVERIFY(!quesail::compilerMySqlVersion(K::MySQL,V::Auto,V::Unknown,"8.0.11-TiDB-v8.5.3"));
        const auto tidb = quesail::compilerServerVersions(K::TiDB,V::Auto,V::TiDB8,"8.0.11-TiDB-v8.5.7");
        QVERIFY(tidb.tiDbVersion && tidb.tiDbVersion->major == 8 && tidb.tiDbVersion->patch == 7);
        QVERIFY(!tidb.mySqlVersion && !tidb.oceanBaseVersion);
        const auto tidbFamily = quesail::compilerServerVersions(K::TiDB,V::TiDB7,V::TiDB8,"8.0.11-TiDB-v8.5.7");
        QVERIFY(tidbFamily.tiDbVersion && tidbFamily.tiDbVersion->major == 7 && !tidbFamily.tiDbVersion->minor);
        const auto bareOb = quesail::compilerServerVersions(K::OceanBase,V::Auto,V::Unknown,"4.3.5.5");
        const auto taggedOb = quesail::compilerServerVersions(K::OceanBaseOracle,V::OceanBase4,V::OceanBase4,
                                                              "5.7.25-OceanBase_CE-v4.3.5.5");
        QVERIFY(bareOb == taggedOb);
        QVERIFY(taggedOb.oceanBaseVersion && taggedOb.oceanBaseVersion->major == 4 &&
                taggedOb.oceanBaseVersion->patch == 5 && taggedOb.oceanBaseVersion->revision == 5);
        QCOMPARE(quesail::detectVersion(K::OceanBase,"5.7.25"),V::Unknown);
        QCOMPARE(quesail::detectVersion(K::OceanBase,"8.0.11-TiDB-v8.5.7"),V::Unknown);
        QVERIFY(!quesail::compilerServerVersions(K::OceanBase,V::Auto,V::OceanBase5,"5.7.25").oceanBaseVersion);
        QVERIFY(!quesail::compilerServerVersions(K::OceanBase,V::Auto,V::Unknown,"4.3.5.5.2").oceanBaseVersion);
        QVERIFY(quesail::isMySqlFamily(K::MariaDB));QVERIFY(!quesail::isMySqlFamily(K::PostgreSQL));QCOMPARE(quesail::quoteIdentifier("a`b",K::MariaDB),QString("`a``b`"));
        QCOMPARE(quesail::detectVersion(K::PostgreSQL,"unknown"),V::Unknown);
        QVERIFY(!quesail::versionBelongsTo(V::MySQL8_4,K::PostgreSQL));
        auto bad=profile_;bad.version=V::MySQL8_4;QVERIFY_THROWS_EXCEPTION(std::runtime_error,quesail::connectDatabase(bad));
    }
    void compilerProfilesKeepCompatibilityModeAndDialectTogether() {
        using namespace quesail;
        using namespace sql::compiler;
        using Kind = DatabaseKind;
        const auto mysql = compilerProfileFor(Kind::OceanBase);
        const auto oracle = compilerProfileFor(Kind::OceanBaseOracle);
        QVERIFY(mysql && mysql->dialect == Dialect::OceanBase && mysql->extension == SqlExtension::None);
        QVERIFY(oracle && oracle->dialect == Dialect::Oracle && oracle->extension == SqlExtension::OceanBaseOracle);
        const auto duckdb = compilerProfileFor(Kind::DuckDb);
        QVERIFY(duckdb && duckdb->dialect == Dialect::PostgreSQL && duckdb->extension == SqlExtension::DuckDb);
        const auto openGauss = compilerProfileFor(Kind::OpenGauss);
        QVERIFY(openGauss && openGauss->dialect == Dialect::PostgreSQL && openGauss->extension == SqlExtension::OpenGauss);
        const auto polar = compilerProfileFor(Kind::PolarDbPostgres);
        QVERIFY(polar && polar->dialect == Dialect::PostgreSQL && polar->extension == SqlExtension::PolarDbPostgres);
        QVERIFY(compilerPostgresMajor(Kind::PolarDbPostgres, DatabaseVersion::Auto, DatabaseVersion::PolarPostgres17) == 17);
        for (const auto kind : {Kind::Dolt, Kind::GreatSql, Kind::PolarDbMySql, Kind::SelectDb,
                                Kind::TimescaleDb, Kind::Turso, Kind::CloudflareD1, Kind::Rqlite}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile);
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
        }
        QVERIFY(compilerMySqlVersion(Kind::PolarDbMySql, DatabaseVersion::PolarMySql5,
                                    DatabaseVersion::Unknown, {}) == (MySqlVersion{5, 7, {}}));
        QVERIFY(compilerMySqlVersion(Kind::GreatSql, DatabaseVersion::Auto,
                                    DatabaseVersion::Unknown, "8.4.4-5") == (MySqlVersion{8, 4, 4}));
        const auto timescale = compilerServerVersions(Kind::TimescaleDb, DatabaseVersion::Auto,
            DatabaseVersion::Unknown, "2.32.2");
        QVERIFY(timescale.nativeProductVersion && timescale.nativeProductVersion->couldMeet(2, 32, 2));
        QVERIFY(!timescale.postgresMajor);
        QCOMPARE(scriptDialect(Kind::Dolt), sql::Dialect::MySQL);
        QCOMPARE(scriptDialect(Kind::Turso), sql::Dialect::SQLite);
        for (const auto kind : {Kind::SparkSql, Kind::Hive, Kind::DatabricksSql, Kind::BigQuery, Kind::Spanner}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile);
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
            const bool google = kind == Kind::BigQuery || kind == Kind::Spanner;
            QCOMPARE(profile->dialect, google ? Dialect::GoogleSql : Dialect::SparkSql);
            QCOMPARE(scriptDialect(kind), google ? sql::Dialect::GoogleSql : sql::Dialect::SparkSql);
        }
        QCOMPARE(sql::splitStatements("SELECT '''a;b\nc''' AS v; SELECT 2;", scriptDialect(Kind::BigQuery)).size(),
                 std::size_t{2});
        QCOMPARE(sql::splitStatements("SELECT `a;b` FROM t; SELECT 2;", scriptDialect(Kind::SparkSql)).size(),
                 std::size_t{2});
        for (const auto kind : {Kind::SpannerPostgres, Kind::Redshift, Kind::Snowflake}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile);
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
            const bool snowflake = kind == Kind::Snowflake;
            QCOMPARE(profile->dialect, snowflake ? Dialect::Snowflake : Dialect::PostgreSQL);
            QCOMPARE(scriptDialect(kind), snowflake ? sql::Dialect::Snowflake : sql::Dialect::PostgreSQL);
        }
        QCOMPARE(sql::splitStatements("SELECT $$a;b\nc$$; SELECT 'it\\'s; fine';", scriptDialect(Kind::Snowflake)).size(),
                 std::size_t{2});
        for (const auto kind : {Kind::Impala, Kind::Dremio, Kind::Databend}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile && isLakehouseSql(profile->dialect));
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
        }
        QCOMPARE(scriptDialect(Kind::Impala), sql::Dialect::Impala);
        QCOMPARE(scriptDialect(Kind::Dremio), sql::Dialect::Dremio);
        QCOMPARE(scriptDialect(Kind::Databend), sql::Dialect::Databend);
        QCOMPARE(sql::splitStatements("SELECT $$a;b$$; SELECT `a;b` FROM t;", scriptDialect(Kind::Databend)).size(),
                 std::size_t{2});
        for (const auto kind : {Kind::Kylin, Kind::SapHana, Kind::Phoenix}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile);
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
        }
        QCOMPARE(scriptDialect(Kind::Kylin), sql::Dialect::Kylin);
        QCOMPARE(scriptDialect(Kind::SapHana), sql::Dialect::SapHana);
        QCOMPARE(scriptDialect(Kind::Phoenix), sql::Dialect::Phoenix);
        for (const auto kind : {Kind::Informix, Kind::Vertica, Kind::Teradata, Kind::Exasol}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile && analysisOnlyProfile(*profile));
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
        }
        QCOMPARE(scriptDialect(Kind::Informix), sql::Dialect::Informix);
        QCOMPARE(scriptDialect(Kind::Vertica), sql::Dialect::Vertica);
        QCOMPARE(scriptDialect(Kind::Teradata), sql::Dialect::Teradata);
        QCOMPARE(scriptDialect(Kind::Exasol), sql::Dialect::Exasol);
        for (const auto kind : {Kind::QuestDb, Kind::InfluxDb3, Kind::CnosDb}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile && analysisOnlyProfile(*profile));
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
        }
        QCOMPARE(scriptDialect(Kind::QuestDb), sql::Dialect::QuestDb);
        QCOMPARE(scriptDialect(Kind::InfluxDb3), sql::Dialect::InfluxDb3);
        QCOMPARE(scriptDialect(Kind::CnosDb), sql::Dialect::CnosDb);
        const auto tdengine = compilerProfileFor(Kind::Tdengine);
        QVERIFY(tdengine && tdengine->dialect == Dialect::Tdengine && analysisOnlyProfile(*tdengine));
        const auto iotdbTable = compilerProfileFor(Kind::IoTDb, true);
        QVERIFY(iotdbTable && iotdbTable->dialect == Dialect::IoTDbTable && analysisOnlyProfile(*iotdbTable));
        const auto iotdbTree = compilerProfileFor(Kind::IoTDb, false);
        QVERIFY(iotdbTree && iotdbTree->dialect == Dialect::IoTDbTree && analysisOnlyProfile(*iotdbTree));
        for (const auto kind : {Kind::Ignite2, Kind::Ignite3, Kind::Cloudberry, Kind::RisingWave,
                                Kind::Materialize, Kind::Access, Kind::Iris, Kind::Cache, Kind::HsqlDb, Kind::Derby,
                                Kind::YashanDb, Kind::KwDb, Kind::TdSql, Kind::OpenTenBase, Kind::PolarDbX,
                                Kind::GBase8a, Kind::GBase8s, Kind::GBase8c, Kind::XuguDb, Kind::GoldenDb, Kind::ManticoreSearch, Kind::Inceptor, Kind::ArgoDb, Kind::Doltgres, Kind::IvorySql, Kind::SunDb, Kind::Oscar, Kind::Vastbase, Kind::HighGo, Kind::Cassandra, Kind::ScyllaDb}) {
            const auto profile = compilerProfileFor(kind);
            QVERIFY(profile && analysisOnlyProfile(*profile));
            QCOMPARE(QString::fromStdString(std::string(dialectProfileName(*profile))), databaseKindKey(kind));
        }
        QCOMPARE(compilerProfileFor(Kind::Ignite2)->dialect, Dialect::Ignite2);
        QCOMPARE(compilerProfileFor(Kind::Ignite3)->dialect, Dialect::Ignite3);
        QCOMPARE(scriptDialect(Kind::Access), sql::Dialect::Access);
        QCOMPARE(scriptDialect(Kind::Iris), sql::Dialect::InterSystems);
        const auto script = sql::splitStatements("SELECT #2026-12-03# FROM [Orders; daily]; SELECT 1;", sql::Dialect::Access);
        QCOMPARE(script.size(), std::size_t{2});
        QCOMPARE(scriptDialect(Kind::Tdengine), sql::Dialect::Tdengine);
        QCOMPARE(scriptDialect(Kind::IoTDb, true), sql::Dialect::IoTDbTable);
        QCOMPARE(scriptDialect(Kind::IoTDb), sql::Dialect::IoTDbTree);
        const auto treeScript = sql::splitStatements("SELECT * FROM root.site.`a;b`; SHOW DEVICES;", sql::Dialect::IoTDbTree);
        QCOMPARE(treeScript.size(), std::size_t{2});
        for (const auto alias : {Kind::Kingbase, Kind::UxDb, Kind::GaussDb}) {
            const auto profile = compilerProfileFor(alias);
            QVERIFY(profile && profile->dialect == Dialect::PostgreSQL && profile->extension == SqlExtension::None);
        }
        QVERIFY(!compilerProfileFor(Kind::MongoDb));
        QVERIFY(!compilerProfileFor(Kind::Unknown));
    }
    void olapMaterializedViewCompletion() {
        using namespace quesail;
        using namespace sql::compiler;
        for (auto kind : {DatabaseKind::Doris, DatabaseKind::SelectDb, DatabaseKind::StarRocks}) {
            ConnectionProfile profile;
            profile.driver = kind;
            profile.id = "olap-fixture";
            profile.database = "app";
            class OlapCatalogFixture final : public Database {
            public:
                QueryResult tableResult, columns, views;
                QStringList statements;
                QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                    statements << sql;
                    if (sql.contains("information_schema.tables")) return tableResult;
                    if (sql.contains("information_schema.columns")) return columns;
                    if (sql.contains("information_schema.views") || sql.contains("information_schema.schemata") || sql.contains("information_schema.statistics")) return {};
                    if (sql.contains("information_schema.materialized_views") || sql.contains("mv_infos(")) return views;
                    throw std::runtime_error("Unexpected OLAP metadata request");
                }
                QStringList tables() override { return {}; }
                QString serverVersion() override { return "OLAP fixture"; }
            } db;
            auto &tables = db.tableResult;
            auto &columns = db.columns;
            auto &views = db.views;
            tables.rows = {{"mv_daily", "BASE TABLE"}, {"mv_plain", "VIEW"}, {"orders", "BASE TABLE"}};
            columns.rows = {{"mv_daily", "id", "BIGINT", 1}, {"mv_extra", "qty", "INT", 1}};
            views.rows = {{"mv_daily"}, {"mv_extra"}, {"mv_daily"}};
            const auto snapshot = collectMetadata(db, profile, {}, cancellation());
            QCOMPARE(snapshot.objects.size(), 4);
            QCOMPARE(snapshot.objects.front().kind, QString("materializedView"));
            QCOMPARE(snapshot.objects.front().columns.size(), 1);
            QCOMPARE(snapshot.objects.back().columns.size(), 1);
            QCOMPARE(snapshot.objects.at(1).kind, QString("view"));
            QCOMPARE(db.statements.size(), 6); QVERIFY(db.statements.at(2).contains(kind == DatabaseKind::StarRocks ? "information_schema.materialized_views" : "mv_infos("));
            MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));
            const auto dialect = compilerProfileFor(kind);
            QVERIFY(dialect);
            CompletionOptions options;
            options.language.extension = dialect->extension;
            const std::string text = "SHOW CREATE MATERIALIZED VIEW app.mv";
            const auto result = completeSql(dialect->dialect, text, text.size(), &catalog,
                                            {"app", "", dialect->dialect}, options);
            QSet<QString> found;
            for (const auto &item : result.items)
                if (item.kind == CompletionKind::MaterializedView)
                    found.insert(QString::fromStdString(item.label));
            QCOMPARE(found, QSet<QString>({"mv_daily", "mv_extra"}));
            CatalogNode folder;
            folder.kind = "views";
            folder.database = profile.database;
            QueryResult mixed;
            mixed.rows = {{"mv_daily", "MATERIALIZED VIEW"}, {"mv_extra", "VIEW"}, {"mv_plain", "VIEW"}};
            std::swap(tables, mixed);
            const auto plain = loadCatalog(db, profile, folder, cancellation());
            QCOMPARE(plain.nodes.size(), 1);
            QCOMPARE(plain.nodes.front().object, QString("mv_plain"));
            folder.kind = "materializedViews";
            std::swap(tables, mixed);
            const auto materialized = loadCatalog(db, profile, folder, cancellation());
            QCOMPARE(materialized.nodes.size(), 2);
            const auto &node = materialized.nodes.front();
            QCOMPARE(node.kind, QString("materializedView"));
            const auto show = definitionSql(profile, node);
            const auto drop = sourceDropSql(profile, node);
            QVERIFY(show.startsWith("SHOW CREATE MATERIALIZED VIEW "));
            QVERIFY(drop.startsWith("DROP MATERIALIZED VIEW "));
            QVERIFY(compile(dialect->dialect, show.toStdString(), options.language)->ok());
            QVERIFY(compile(dialect->dialect, drop.toStdString(), options.language)->ok());
            views.cellTruncated = true;
            const auto truncated = collectMetadata(db, profile, {}, cancellation());
            QVERIFY(!truncated.tablesComplete);
            QCOMPARE(truncated.objects.front().kind, QString("table"));
            views.cellTruncated = false;
            views.error = "unavailable";
            const auto partial = collectMetadata(db, profile, {}, cancellation());
            QCOMPARE(partial.objects.size(), 3);
            QVERIFY(!partial.tablesComplete && !partial.objectWarning.isEmpty());
        }
    }
    void openGaussCompilerReadsCompatibilityFromTheSelectedDatabase() {
        using namespace quesail;
        using namespace sql::compiler;
        class Fixture final : public Database {
        public:
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                QueryResult result;
                if (sql.contains("current_database")) { result.rows = {{"app_b"}}; return result; }
                if (sql.contains("sql_compatibility")) { statement = sql; result.rows = {{"(openGauss-lite 5.0.3 build 89d144c2) compiled at 2024-07-31", "B"}}; result.truncated = truncated; }
                return result;
            }
            QueryResult executeBound(const QString &, const QVector<QVariant> &, QueryLimits, const Cancellation &) override { return {}; }
            QueryResult jdbcMetadata(JdbcMetadata, const QString &, const QString &, QueryLimits, const Cancellation &) override { return {}; }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "9.2.4"; }
            QString statement; bool truncated = false;
        } database;
        const auto driver = DatabaseKind::OpenGauss;
        using Version = DatabaseVersion;
        const auto raw = QStringLiteral("PostgreSQL 9.2.4 (openGauss-lite 5.0.3 build 89d144c2)");
        QCOMPARE(detectVersion(driver, raw), Version::OpenGauss5);
        QCOMPARE(detectVersion(driver, "9.2.4"), Version::Unknown);
        const auto selected = compilerServerVersions(driver, Version::OpenGauss6, Version::OpenGauss5, raw);
        QVERIFY(selected.openGaussVersion && selected.openGaussVersion->major == 6);
        QVERIFY(!selected.openGaussVersion->minor);
        const auto detected = compilerServerVersions(driver, Version::Auto, Version::Unknown, raw);
        QVERIFY(detected.openGaussVersion && detected.openGaussVersion->patch == 3 && !detected.postgresMajor);
        ConnectionProfile profile;
        profile.driver = driver;
        profile.id = "opengauss-fixture";
        profile.database = "app_b";
        const auto snapshot = collectMetadata(database, profile, "public", cancellation());
        QCOMPARE(database.statement, QString("SELECT version(), current_setting('sql_compatibility')"));
        QVERIFY(snapshot.usable() && snapshot.openGaussMode == OpenGaussMode::MySql);
        const auto verified = std::make_shared<const MetadataSnapshot>(snapshot);
        const auto version = compilerVersionsWithMetadata({}, driver, "app_b", verified);
        QVERIFY(version.openGaussVersion && version.openGaussVersion->patch == 3 &&
                version.openGaussMode == OpenGaussMode::MySql);
        QVERIFY(!compilerVersionsWithMetadata({}, driver, "app_a", verified).openGaussMode);
        QVERIFY(compilerVersionsWithMetadata(selected, driver, "app_b", verified).openGaussVersion->major == 6);
        QTemporaryDir storage;
        QVERIFY(storage.isValid());
        MetadataStore store(storage.filePath("metadata.sqlite"));
        store.replace(snapshot);
        const auto loaded = store.load(snapshot.key);
        QVERIFY(loaded && loaded->openGaussMode == OpenGaussMode::MySql);
        QVERIFY(!compilerVersionsWithMetadata({}, driver, "app_b", loaded).openGaussMode);
        database.truncated = true;
        const auto partial = collectMetadata(database, profile, "public", cancellation());
        QVERIFY(partial.usable() && !partial.openGaussMode);
        store.replace(partial);
        const auto replaced = store.load(snapshot.key);
        QVERIFY(replaced && !replaced->openGaussMode);
    }
    void sqlServerTableTypeMetadataRetainsTypedColumns() {
        using namespace quesail;
        using namespace sql::compiler;
        class Fixture final : public Database {
        public:
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                QueryResult result;
                if (sql.startsWith("SELECT SCHEMA_NAME(),"))
                    result.rows = {{"dbo", false}};
                else if (sql.contains("p.is_readonly"))
                    result.rows = {{"dbo", "consume_items", "procedure", "701", 1, "@items",
                                    "[dbo].[ItemList]", "READONLY", true, false, false}};
                else if (sql.startsWith("SELECT s.name,o.name,CASE WHEN o.type IN('P','PC') THEN 'procedure'"))
                    result.rows = {{"dbo", "consume_items", "procedure", "", "701", 0, 1, false, "P"}};
                else if (sql.contains("sys.table_types tt")) {
                    result.rows = {{"dbo", "311", 1, "ItemId", "bigint", false},
                                   {"dbo", "311", 2, "Quantity", "decimal(12,3)", true},
                                   {"dbo", "311", 3, "Label", "nvarchar(20)", true}};
                    result.truncated = truncateTableFields;
                } else if (sql.contains("t.is_table_type=1"))
                    result.rows = {{"dbo", "ItemList", "type", "sqlserver-table-type", "311"},
                                   {"dbo", "ItemId", "type", "", "312"}};
                return result;
            }
            QueryResult jdbcMetadata(JdbcMetadata, const QString &, const QString &, QueryLimits,
                                     const Cancellation &) override { return {}; }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "16.0.4325.4"; }
            bool truncateTableFields = false;
        } database;

        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.id = "table-type-fixture";
        profile.database = "inventory";
        const auto snapshot = collectMetadata(database, profile, {}, cancellation());
        QVERIFY(snapshot.usable());
        MetadataCatalog catalog(std::make_shared<const MetadataSnapshot>(snapshot));
        const NameResolutionContext scope{"inventory", "dbo", Dialect::SQLServer};
        const auto resolvedType = catalog.findSqlServerType(scope, {"DBO", "ITEMLIST"});
        QVERIFY(resolvedType);
        const auto &type = resolvedType->sqlServerTableType;
        QVERIFY(type && type->arityKnown && type->columns.size() == 3);
        QCOMPARE(type->columns[0].sqlType->bits, std::optional<int>{64});
        QVERIFY(type->columns[0].sqlType->nullability == Nullability::NotNull);
        QCOMPARE(type->columns[1].sqlType->scale, std::optional<int>{3});
        QVERIFY(type->columns[1].sqlType->nullability == Nullability::Nullable);
        QCOMPARE(type->columns[2].sqlType->length, std::optional<int>{20});
        const auto aliasType = catalog.findSqlServerType(scope, {"ItemId"});
        QVERIFY(aliasType && !aliasType->sqlServerTableType);
        const auto routines = catalog.findRoutines(scope, {"dbo", "consume_items"}, true);
        QVERIFY(routines.size() == 1 && routines[0].parameters && routines[0].parameters->size() == 1);
        const auto &formal = routines[0].parameters->front();
        QVERIFY(formal.sqlServerReadOnly && formal.hasDefault && formal.sqlServerTableType == type);
        const auto call = compile(Dialect::SQLServer,
            "DECLARE @rows dbo.ItemList; EXEC dbo.consume_items @items=@rows;", {}, &catalog, scope);
        QVERIFY(call->ok());
        const auto scalar = compile(Dialect::SQLServer,
            "DECLARE @rows int; EXEC dbo.consume_items @items=@rows;", {}, &catalog, scope);
        QVERIFY(!scalar->ok() && scalar->diagnostics.front().code == DiagnosticCode::InvalidQueryShape);
        const auto query = compile(Dialect::SQLServer,
            "DECLARE @r dbo.ItemList; SELECT r.Quantity FROM @r AS r;", {}, &catalog, scope);
        QVERIFY(query->ok());
        const auto invalid = compile(Dialect::SQLServer,
            "DECLARE @r dbo.ItemList; SELECT r.absent FROM @r AS r;", {}, &catalog, scope);
        QVERIFY(!invalid->ok() && invalid->diagnostics.front().code == DiagnosticCode::UnknownColumn);

        QTemporaryDir storage;
        QVERIFY(storage.isValid());
        MetadataStore store(storage.filePath("metadata.sqlite"));
        store.replace(snapshot);
        const auto loaded = store.load(snapshot.key);
        QVERIFY(loaded && !loaded->verified);
        const auto item = std::find_if(loaded->objects.begin(), loaded->objects.end(),
                                      [](const auto &object) { return object.name == "ItemList"; });
        QVERIFY(item != loaded->objects.end() && item->columns.size() == 3);
        QCOMPARE(item->columns[0].mode, QString("not-null"));
        MetadataCatalog stale(loaded);
        QVERIFY(!stale.findSqlServerType(scope, {"ItemList"}));

        database.truncateTableFields = true;
        const auto partial = collectMetadata(database, profile, {}, cancellation());
        QVERIFY(partial.usable() && !partial.objectWarning.isEmpty());
        MetadataCatalog incomplete(std::make_shared<const MetadataSnapshot>(partial));
        const auto knownName = incomplete.findSqlServerType(scope, {"ItemList"});
        QVERIFY(knownName && knownName->sqlServerTableType &&
                !knownName->sqlServerTableType->complete && !knownName->sqlServerTableType->arityKnown);
    }
    void metadataCatalogOffersOceanBaseTableGroups() {
        using namespace quesail;
        using namespace sql::compiler;
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = DatabaseKind::OceanBaseOracle;
        snapshot->database = "tenant_service";
        snapshot->schema = "ORDERS";
        MetadataObject group;
        group.kind = "tableGroup";
        group.database = snapshot->database;
        group.name = "BILLING_GROUP";
        snapshot->objects.push_back(std::move(group));
        MetadataCatalog catalog(snapshot);
        const NameResolutionContext context{"tenant_service", "OTHER_SCHEMA", Dialect::Oracle};
        const auto groups = catalog.listObjects(context, CatalogObjectKind::TableGroup, 20);
        QCOMPARE(groups.size(), std::size_t{1});
        QCOMPARE(QString::fromStdString(groups.front().name), QString("BILLING_GROUP"));
        QVERIFY(catalog.listObjects({"different_tenant","ORDERS",Dialect::Oracle}, CatalogObjectKind::TableGroup, 20).empty());
    }
    void tableActionsCopyRenameClearAndProtectExistingObjects() {
        using namespace quesail;QTemporaryDir owned;auto p=profile_;p.database=quesail::test::sqliteFixture(owned.path());auto db=connectDatabase(p);auto cancel=cancellation();
        QVERIFY(db->execute("CREATE TABLE actions_owned(id INTEGER PRIMARY KEY AUTOINCREMENT, label TEXT NOT NULL CHECK(length(label)>0), calc INTEGER GENERATED ALWAYS AS (id*2) STORED)",{},cancel).error.isEmpty());
        QVERIFY(db->execute("CREATE UNIQUE INDEX owned_label_idx ON actions_owned(label)",{},cancel).error.isEmpty());db->execute("INSERT INTO actions_owned(label) VALUES ('a'),('b')",{},cancel);
        TableTask task;task.node.kind="table";task.node.schema="main";task.node.object="actions_owned";task.action=TableAction::CopyData;task.targetName="copied\";value";
        auto copied=runTableTask(p,task,cancel);QVERIFY2(copied.applied,qPrintable(copied.error));QCOMPARE(copied.rows,2);auto target=task.node;target.object=task.targetName;auto actual=db->execute("SELECT * FROM "+tableQualifiedName(p,target)+" ORDER BY id",{},cancel);QCOMPARE(actual.rows.size(),2);QCOMPARE(actual.rows[1][2].toInt(),4);
        auto indexes=db->execute("SELECT count(*) FROM sqlite_schema WHERE type='index' AND tbl_name='copied\";value'",{},cancel);QCOMPARE(indexes.rows[0][0].toInt(),1);
        auto duplicate=runTableTask(p,task,cancel);QVERIFY(!duplicate.error.isEmpty());QVERIFY(!duplicate.partial);QCOMPARE(db->execute("SELECT count(*) FROM actions_owned",{},cancel).rows[0][0].toInt(),2);
        task.node=target;task.action=TableAction::Rename;task.targetName="renamed_owned";auto renamed=runTableTask(p,task,cancel);QVERIFY2(renamed.applied,qPrintable(renamed.error));task.node.object=task.targetName;
        task.action=TableAction::CountRows;QCOMPARE(runTableTask(p,task,cancel).rows,2);
        auto readonly=p;readonly.readOnly=true;task.action=TableAction::Drop;QVERIFY(!runTableTask(readonly,task,cancel).error.isEmpty());
        task.action=TableAction::Check;auto check=runTableTask(p,task,cancel);QVERIFY2(check.error.isEmpty(),qPrintable(check.error));QCOMPARE(check.result.rows[0][0].toString(),QString("ok"));
        task.action=TableAction::Truncate;auto cleared=runTableTask(p,task,cancel);QVERIFY2(cleared.applied,qPrintable(cleared.error));db->execute("INSERT INTO renamed_owned(label) VALUES ('fresh')",{},cancel);QCOMPARE(db->execute("SELECT id FROM renamed_owned",{},cancel).rows[0][0].toInt(),1);
        task.action=TableAction::DeleteRows;QVERIFY(runTableTask(p,task,cancel).applied);task.action=TableAction::Drop;QVERIFY(runTableTask(p,task,cancel).applied);QVERIFY(!db->tables().contains("renamed_owned"));
    }
    void tableCsvAndSqlExportsRoundTripAndImportFailureRollsBack() {
        using namespace quesail;QTemporaryDir owned;auto p=profile_;p.database=quesail::test::sqliteFixture(owned.path());auto db=connectDatabase(p);auto token=cancellation();
        db->execute("CREATE TABLE file_owned(id INTEGER PRIMARY KEY,label TEXT,empty TEXT,payload BLOB,calc INTEGER GENERATED ALWAYS AS(id*3) STORED)",{},token);
        auto text=QString("value,\"quoted\"\nnext; -- 中文");auto blob=QByteArray::fromHex("0001ff");db->executeBound("INSERT INTO file_owned(id,label,empty,payload) VALUES(?1,?2,?3,?4)",{1,text,QString(""),blob},{},token);db->executeBound("INSERT INTO file_owned(id,label,empty,payload) VALUES(?1,?2,?3,?4)",{2,QString("\\N"),QVariant{},QByteArray("",0)},{},token);
        TableTask task;task.node.kind="table";task.node.schema="main";task.node.object="file_owned";task.action=TableAction::ExportCsv;task.path=owned.filePath("data.csv");auto exported=runTableTask(p,task,token);QVERIFY2(exported.applied,qPrintable(exported.error));QCOMPARE(exported.rows,2);
        // CSV exposes all columns; generated columns must be removed from the
        // import mapping. Use a matching writable destination fixture here.
        db->execute("CREATE TABLE import_owned(id INTEGER PRIMARY KEY,label TEXT,empty TEXT,payload BLOB,calc INTEGER)",{},token);task.node.object="import_owned";task.action=TableAction::ImportCsv;auto imported=runTableTask(p,task,token);QVERIFY2(imported.applied,qPrintable(imported.error));QCOMPARE(imported.rows,2);
        auto rows=db->execute("SELECT * FROM import_owned ORDER BY id",{},token);QCOMPARE(rows.rows[0][1].toString(),text);QCOMPARE(rows.rows[0][2].toString(),QString(""));QVERIFY(rows.rows[0][2].isValid());QCOMPARE(rows.rows[0][3].toByteArray(),blob);QVERIFY(!rows.rows[1][2].isValid());QCOMPARE(rows.rows[1][1].toString(),QString("\\N"));
        QFile bad(owned.filePath("bad.csv"));QVERIFY(bad.open(QIODevice::WriteOnly));bad.write("id,label\r\n3,first\r\n1,duplicate\r\n");bad.close();task.path=bad.fileName();auto failed=runTableTask(p,task,token);QVERIFY(!failed.error.isEmpty());QVERIFY(failed.rolledBack);QCOMPARE(db->execute("SELECT count(*) FROM import_owned",{},token).rows[0][0].toInt(),2);
        task.node.object="file_owned";task.action=TableAction::ExportSql;task.path=owned.filePath("dump.sql");exported=runTableTask(p,task,token);QVERIFY2(exported.applied,qPrintable(exported.error));QFile dump(task.path);QVERIFY(dump.open(QIODevice::ReadOnly));auto script=dump.readAll();
        NamespaceDraft fresh;fresh.filePath=owned.filePath("restored.sqlite");QVERIFY(createNamespace(p,fresh,token).applied);auto restoredProfile=p;restoredProfile.database=fresh.filePath;auto restored=connectDatabase(restoredProfile);auto lexed=sql::lex(std::string_view(script.constData(),script.size()),sql::Dialect::SQLite);qsizetype start=0;
        for(auto t:lexed.tokens)if(t.kind==sql::TokenKind::Symbol && script.mid(t.begin,t.end-t.begin)==";"){auto statement=QString::fromUtf8(script.mid(start,t.end-start));auto result=restored->execute(statement,{},token);QVERIFY2(result.error.isEmpty(),qPrintable(result.error));start=t.end;}
        auto actual=restored->execute("SELECT * FROM file_owned ORDER BY id",{},token);QCOMPARE(actual.rows,db->execute("SELECT * FROM file_owned ORDER BY id",{},token).rows);
        task.action=TableAction::ExportCsv;task.path=p.database;auto overwrite=runTableTask(p,task,token);QVERIFY(!overwrite.applied);QVERIFY(overwrite.error.contains("不能覆盖"));QCOMPARE(db->execute("SELECT count(*) FROM file_owned",{},token).rows[0][0].toInt(),2);
        task.action=TableAction::Dictionary;task.path=owned.filePath("dictionary.md");QVERIFY(runTableTask(p,task,token).applied);QFile dictionary(task.path);QVERIFY(dictionary.open(QIODevice::ReadOnly));QVERIFY(dictionary.readAll().contains("INTEGER"));
    }
    void tableGenerationModelsAndDistributionUseRealMetadata() {
        using namespace quesail;QTemporaryDir owned;auto p=profile_;p.database=quesail::test::sqliteFixture(owned.path());auto db=connectDatabase(p);auto token=cancellation();
        db->execute("CREATE TABLE parent_owned(id INTEGER PRIMARY KEY)",{},token);db->execute("INSERT INTO parent_owned VALUES(1)",{},token);db->execute("CREATE TABLE generated_owned(id INTEGER PRIMARY KEY AUTOINCREMENT,title TEXT UNIQUE NOT NULL,amount INTEGER NOT NULL,parent_id INTEGER REFERENCES parent_owned(id))",{},token);
        TableTask task;task.node.kind="table";task.node.schema="main";task.node.object="generated_owned";task.action=TableAction::GenerateData;task.maxRows=5;task.generationRules={{"title",QJsonObject{{"kind","series"},{"value","row_"}}},{"amount",QJsonObject{{"kind","sequence"},{"value","10"}}},{"parent_id",QJsonObject{{"kind","constant"},{"value","1"}}}};
        auto made=runTableTask(p,task,token);QVERIFY2(made.applied,qPrintable(made.error));QCOMPARE(made.rows,5);auto autoNext=runTableTask(p,task,token);QVERIFY2(autoNext.applied,qPrintable(autoNext.error));QCOMPARE(autoNext.rows,5);QCOMPARE(db->execute("SELECT count(*) FROM generated_owned",{},token).rows[0][0].toInt(),10);auto strict=task;strict.generation.conflictPolicy=GenerationConflictPolicy::AbortRollback;strict.generationRules["title"]=QJsonObject{{"kind","constant"},{"value","row_1"}};auto duplicate=runTableTask(p,strict,token);QVERIFY(!duplicate.applied);QVERIFY(duplicate.rolledBack);QCOMPARE(db->execute("SELECT count(*) FROM generated_owned",{},token).rows[0][0].toInt(),10);db->execute("DELETE FROM generated_owned WHERE id > 5",{},token);
        task.action=TableAction::ReverseModel;auto model=runTableTask(p,task,token);QVERIFY2(model.applied,qPrintable(model.error));QCOMPARE(model.document["columns"].toArray().size(),4);QCOMPARE(model.document["references"].toArray()[0].toObject()["table"].toString(),QString("parent_owned"));
        task.action=TableAction::BuildBI;task.dimension="parent_id";auto chart=runTableTask(p,task,token);QVERIFY2(chart.applied,qPrintable(chart.error));QCOMPARE(chart.result.rows.size(),1);QCOMPARE(chart.result.rows[0][1].toInt(),5);
        task.dimension="unknown' field";QVERIFY(!runTableTask(p,task,token).error.isEmpty());task.action=TableAction::GenerateData;task.generationRules["amount"]=QJsonObject{{"kind","sequence"},{"value","9223372036854775807"}};auto overflow=runTableTask(p,task,token);QVERIFY(!overflow.applied);QVERIFY(overflow.rolledBack);QCOMPARE(db->execute("SELECT count(*) FROM generated_owned",{},token).rows[0][0].toInt(),5);
    }
    void backgroundTasksSerializeResourcesAndCancelIndependently() {
        using namespace quesail;
        BackgroundTasks tasks;
        QTemporaryDir directory;
        const auto output = directory.filePath("reserved.csv");
        const auto first = tasks.submit({"导出", {}, "database-A", output}, [](const TaskContext& task) {
            task.report({3, 10, TaskUnit::Rows, "导出"});
            while (!task.cancel->load()) QThread::msleep(4);
            TaskResult result;
            result.cancelled = true;
            return result;
        });
        QVERIFY(!first.isEmpty());
        const auto next = tasks.submit({"导入", {}, "database-A", {}}, [](const TaskContext&) {
            TaskResult result;
            result.detail = "导入完成";
            return result;
        });
        QCOMPARE(tasks.info(next)->state, TaskState::Queued);
        QString rejection;
        QVERIFY(tasks.submit({"冲突文件", {}, "database-B", output}, [](const TaskContext&) {
            return TaskResult{};
        }, &rejection).isEmpty());
        QVERIFY(!rejection.isEmpty());
        const auto independent = tasks.submit({"独立导出", {}, "database-B", {}}, [](const TaskContext&) {
            return TaskResult{};
        });
        QTRY_COMPARE(tasks.info(first)->progress.done, qint64(3));
        QTRY_COMPARE(tasks.info(independent)->state, TaskState::Succeeded);
        QCOMPARE(tasks.info(next)->state, TaskState::Queued);
        QVERIFY(tasks.cancel(first));
        QTRY_COMPARE(tasks.info(first)->state, TaskState::Cancelled);
        QTRY_COMPARE(tasks.info(next)->state, TaskState::Succeeded);
        QCOMPARE(tasks.info(next)->detail, QString("导入完成"));
        tasks.clearFinished();
        QVERIFY(tasks.history().isEmpty());
    }

    void sqlFileTaskBatchesAndRollsBackOrContinues() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto path = directory.filePath("create.sql");
        const auto failing = directory.filePath("continue.sql");
        ScriptDocument utf16;
        utf16.encoding = ScriptEncoding::Utf16LE;
        writeScriptDocument(utf16, path, "CREATE TABLE task_owned (value TEXT);\n" +
            QString("INSERT INTO task_owned VALUES ('批量;插入');\n").repeated(205));
        writeScriptDocument({}, failing, "INSERT INTO missing_table VALUES (0);\nINSERT INTO task_owned VALUES ('done');\n");
        SqlFileTask script;
        script.files = QStringList{path, failing};
        script.encoding = ScriptEncoding::Utf8; // The first file's BOM takes precedence.
        script.transaction = true;
        script.statementLimit = 205;
        const auto rejected = executeSqlFileTask(profile, script, {token, {}});
        QVERIFY(rejected.error.contains("205 条 SQL"));
        QCOMPARE(db->execute("SELECT name FROM sqlite_master WHERE name='task_owned'", {}, token).rows.size(), 0);
        script.statementLimit = 206;
        const auto rolledBack = executeSqlFileTask(profile, script, {token, {}});
        QVERIFY(rolledBack.error.contains("continue.sql 第 1 行"));
        QVERIFY(rolledBack.detail.contains("已回滚当前事务"));
        QCOMPARE(db->execute("SELECT name FROM sqlite_master WHERE name='task_owned'", {}, token).rows.size(), 0);

        script.transaction = false;
        script.continueOnError = true;
        TaskProgress progress;
        const auto continued = executeSqlFileTask(profile, script, {token, [&](const auto& value) { progress = value; }});
        QVERIFY(continued.error.contains("missing_table"));
        QCOMPARE(progress.done, progress.total);
        const auto count = db->execute("SELECT count(*) FROM task_owned", {}, token);
        QCOMPARE(count.rows.value(0).value(0).toInt(), 206);
        QVERIFY(nodeActions("connection", false, DatabaseKind::SQLite).contains(NodeAction::RunDatabaseSqlFile));
        QVERIFY(nodeActions("schema", false, DatabaseKind::PostgreSQL).contains(NodeAction::RunDatabaseSqlFile));
        QVERIFY(!nodeActions("connection", false, DatabaseKind::Redis).contains(NodeAction::RunDatabaseSqlFile));
    }

    void cancelledFileExportKeepsExistingFile() {
        using namespace quesail;
        QTemporaryDir directory;
        const auto path = directory.filePath("cached.csv");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("original"), qint64(8));
        file.close();
        QueryResult data;
        data.columns = {"id"};
        data.rows = {{1}, {2}};
        BackgroundTasks tasks;
        const auto id = tasks.submit({"导出", {}, {}, path}, [data, path](const TaskContext& task) {
            const TaskContext stopped{task.cancel, [&](const TaskProgress& progress) {
                task.report(progress);
                if (progress.done == progress.total) task.cancel->store(true);
            }};
            return exportResultFile(path, data, ResultExportFormat::Csv, DatabaseKind::SQLite, {}, stopped);
        });
        QTRY_COMPARE(tasks.info(id)->state, TaskState::Cancelled);
        QVERIFY(tasks.info(id)->artifacts.isEmpty());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("original"));
    }

    void dataGenerationUsesCompositeKeysWeightedFieldsAndCapacity() {
        using namespace quesail;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        auto sql = [&](const QString& query) {
            const auto result = db->execute(query, {}, token);
            if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            return result;
        };
        sql("CREATE TABLE parent(region INT, tenant TEXT, PRIMARY KEY(region, tenant))");
        sql("INSERT INTO parent VALUES (3, 'east'), (7, 'west')");
        sql("CREATE TABLE child(id INTEGER PRIMARY KEY, region INT NOT NULL, tenant TEXT NOT NULL,"
            "name VARCHAR(20) NOT NULL, age INT NOT NULL CHECK(age BETWEEN 18 AND 80),"
            "created DATETIME NOT NULL, code TEXT UNIQUE NOT NULL, category TEXT NOT NULL,"
            "FOREIGN KEY(region, tenant) REFERENCES parent)");
        sql("CREATE INDEX child_age ON child(age)");
        sql("CREATE TABLE startup_side_effect (id INT)");
        profile.advanced.initialSql = "INSERT INTO startup_side_effect VALUES (1)";
        TableTask task;
        task.action = TableAction::GenerateData;
        task.node.kind = "table";
        task.node.schema = "main";
        task.node.object = "child";
        task.generation.size = "100,000,000,000,000";
        task.generation.seed = 154;
        task.generation.preview = true;
        const auto table = readTableDefinition(*db, profile, task.node, token);
        task.generationRules = suggestedGenerationRules(table, profile.driver);
        QCOMPARE(task.generationRules["region"].toObject()["kind"].toString(), QString("foreign"));
        QCOMPARE(task.generationRules["tenant"].toObject()["kind"].toString(), QString("foreign"));
        task.generationRules["age"] = QJsonObject{{"kind", "number"}, {"value", "18..35@80;36..80@20"}};
        task.generationRules["created"] = QJsonObject{{"kind", "temporal"},
            {"value", "2026-01-01..2026-01-03"}, {"distribution", "0..5@90;6..23@10"}};
        task.generationRules["code"] = QJsonObject{{"kind", "regex"}, {"value", "(?:[A-Z]{3}|华)[0-9]{6}"}};
        task.generationRules["category"] = QJsonObject{{"kind", "choice"}, {"value", "A@10;B@90"}};
        auto readOnly = profile;
        readOnly.readOnly = true;
        const auto estimate = runTableTask(readOnly, task, token);
        QVERIFY2(estimate.error.isEmpty(), qPrintable(estimate.error));
        QCOMPARE(estimate.rows, qint64(100000000000000LL));
        QVERIFY(estimate.report.contains("UTF", Qt::CaseInsensitive));
        QVERIFY(estimate.report.contains("常见索引"));
        QCOMPARE(estimate.result.rows.size(), 12);
        QCOMPARE(sql("SELECT count(*) FROM child").rows.front().front().toInt(), 0);
        QCOMPARE(sql("SELECT count(*) FROM startup_side_effect").rows.front().front().toInt(), 0);
        const int code = estimate.result.columns.indexOf("code");
        QVERIFY(code >= 0);
        const QRegularExpression pattern("^(?:[A-Z]{3}|华)[0-9]{6}$");
        for (const auto& row : estimate.result.rows) QVERIFY(pattern.match(row[code].toString()).hasMatch());

        task.generation.sizeMode = GenerationSizeMode::Capacity;
        task.generation.size = "1 MiB";
        const auto byCapacity = runTableTask(profile, task, token);
        QVERIFY2(byCapacity.error.isEmpty(), qPrintable(byCapacity.error));
        QVERIFY(byCapacity.rows > 5000 && byCapacity.rows < 40000);
        task.generation.sizeMode = GenerationSizeMode::Rows;
        task.generation.size = "1024";
        task.generation.preview = false;
        qint64 completed = 0;
        const auto created = runTableTask(profile, task, token, [&](qint64 done, qint64 total) {
            QCOMPARE(total, qint64(1024));
            completed = done;
        });
        QVERIFY2(created.applied, qPrintable(created.error));
        QCOMPARE(completed, qint64(1024));
        const auto distribution = sql("SELECT count(*), sum(age BETWEEN 18 AND 35), "
                                      "sum(CAST(strftime('%H',created) AS INT)<6), sum(category='B'), "
                                      "count(DISTINCT code), count(DISTINCT region) FROM child").rows.front();
        QCOMPARE(distribution[0].toInt(), 1024);
        QVERIFY(distribution[1].toInt() > 740);
        QVERIFY(distribution[2].toInt() > 850);
        QVERIFY(distribution[3].toInt() > 850);
        QCOMPARE(distribution[4].toInt(), 1024);
        QCOMPARE(distribution[5].toInt(), 2);
        QCOMPARE(sql("SELECT count(*) FROM child JOIN parent USING(region,tenant)").rows.front().front().toInt(), 1024);
    }

    void generationStopsInvalidRulesAndRollsBackBatches() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        const auto run = [&](const QString& text) { return db->execute(text, {}, token); };
        QVERIFY(run("CREATE TABLE late_failure(id INTEGER PRIMARY KEY, code INTEGER NOT NULL CHECK(code+0 < 300))").error.isEmpty());
        TableTask task;
        task.action = TableAction::GenerateData;
        task.node.kind = "table";
        task.node.schema = "main";
        task.node.object = "late_failure";
        task.generation.size = "400";
        task.generationRules["code"] = QJsonObject{{"kind", "sequence"}, {"value", "1"}};
        const auto failed = runTableTask(profile, task, token);
        QVERIFY(!failed.applied);
        QVERIFY(failed.rolledBack);
        QCOMPARE(failed.rows, qint64(250));
        QCOMPARE(run("SELECT count(*) FROM late_failure").rows.front().front().toInt(), 0);

        QVERIFY(run("CREATE TABLE empty_parent(id INTEGER PRIMARY KEY)").error.isEmpty());
        QVERIFY(run("CREATE TABLE empty_child(id INTEGER PRIMARY KEY, parent INTEGER NOT NULL REFERENCES empty_parent(id),"
                    "label VARCHAR(16) NOT NULL)").error.isEmpty());
        task.node.object = "empty_child";
        task.generationRules = QJsonObject{{"parent", QJsonObject{{"kind", "foreign"}}},
            {"label", QJsonObject{{"kind", "regex"}, {"value", "[A-Z]{4}"}}}};
        task.generation.preview = true;
        const auto noParent = runTableTask(profile, task, token);
        QVERIFY2(noParent.error.isEmpty(), qPrintable(noParent.error));
        QVERIFY(noParent.report.contains("没有可用父键"));
        task.generation.preview = false;
        const auto missing = runTableTask(profile, task, token);
        QVERIFY(!missing.applied);
        QVERIFY(missing.rolledBack);
        QVERIFY(missing.error.contains("没有可用引用键"));
        task.generation.preview = true;
        task.generationRules["label"] = QJsonObject{{"kind", "regex"}, {"value", "(?=A)A"}};
        const auto invalid = runTableTask(profile, task, token);
        QVERIFY(invalid.error.contains("正则"));
    }
    void tablePlansQuoteIdentifiersAndGuardMaintenanceOptions() {
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::MySQL;TableTask task;task.node.kind="table";task.node.database="owned`db";task.node.object="table`name";task.action=TableAction::Rename;task.targetName="target`name";
        QCOMPARE(tableTaskSql(p,task),QString("RENAME TABLE `owned``db`.`table``name` TO `owned``db`.`target``name`"));
        task.action=TableAction::Check;task.option="EXTENDED; DROP TABLE other";QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableTaskSql(p,task));task.option="QUICK";QVERIFY(tableTaskSql(p,task).endsWith(" QUICK"));
        p.driver=DatabaseKind::SQLServer;task.action=TableAction::CountRows;QVERIFY(tableTaskSql(p,task).startsWith("SELECT COUNT_BIG(*)"));
        p.driver=DatabaseKind::MySQL;task.action=TableAction::GrantPrivileges;task.grantee="user`name";task.granteeHost="local`host";task.privileges={"SELECT","UPDATE"};QVERIFY(tableTaskSql(p,task).endsWith("TO `user``name`@`local``host`"));task.privileges={"SELECT; DROP"};QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableTaskSql(p,task));
        p.driver=DatabaseKind::Oracle;task.action=TableAction::DeleteRows;QVERIFY(tableTaskSql(p,task).startsWith("DELETE FROM"));
    }
    void namespacePlansQuoteNamesAndRespectCapabilities() {
        using namespace quesail;ConnectionProfile p;NamespaceDraft d;d.name="new`db";p.driver=DatabaseKind::MySQL;d.charset="utf8mb4";d.collation="utf8mb4_unicode_ci";
        QCOMPARE(namespaceSql(p,d),QString("CREATE DATABASE `new``db` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;"));
        d.collation="utf8mb4; DROP DATABASE other";QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));d.collation.clear();d.charset.clear();
        p.driver=DatabaseKind::PostgreSQL;d.name="db\"; SELECT 1; --";d.owner="owner\"name";
        QCOMPARE(namespaceSql(p,d),QString("CREATE DATABASE \"db\"\"; SELECT 1; --\" OWNER \"owner\"\"name\";"));
        d.name=QString(22,QChar(0x4e2d));QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));
        d.kind=NamespaceKind::Schema;d.name="pg_owned";p.database="owned";QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));
        d.name="schema";d.owner="dbo]owner";p.driver=DatabaseKind::SQLServer;
        QCOMPARE(namespaceSql(p,d),QString("CREATE SCHEMA [schema] AUTHORIZATION [dbo]]owner];"));
        p.readOnly=true;QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));p.readOnly=false;
        QVERIFY(!supportsNamespace(DatabaseKind::MySQL,NamespaceKind::Schema));QVERIFY(!supportsNamespace(DatabaseKind::Oracle,NamespaceKind::Database));QVERIFY(supportsNamespace(DatabaseKind::Oracle,NamespaceKind::Schema));QVERIFY(!supportsNamespace(DatabaseKind::SQLite,NamespaceKind::Schema));
        QVERIFY(nodeActions("database",false,DatabaseKind::PostgreSQL).contains(NodeAction::NewSchema));QVERIFY(!nodeActions("database",false,DatabaseKind::MySQL).contains(NodeAction::NewSchema));
        QVERIFY(!nodeActions("database",false,DatabaseKind::PostgreSQL).contains(NodeAction::NewTable));QVERIFY(nodeActions("schema",false,DatabaseKind::PostgreSQL).contains(NodeAction::NewTable));
    }
    void oracleNamespacePreviewNeverContainsCredentials(){
        using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::Oracle;NamespaceDraft d;d.kind=NamespaceKind::Schema;d.name="OWNED_USER";d.password="N9_"+QUuid::createUuid().toString(QUuid::Id128).left(16);d.defaultTablespace="DATA SPACE";d.temporaryTablespace="TEMP";d.quotaMiB=50;
        auto sql=namespaceSql(p,d);QVERIFY(!sql.contains(d.password));QVERIFY(sql.contains("IDENTIFIED BY \"<password>\""));QVERIFY(sql.contains("QUOTA 50M ON \"DATA SPACE\""));QVERIFY(sql.contains("GRANT CREATE SESSION TO \"OWNED_USER\""));QVERIFY(nodeActions("connection",false,p.driver).contains(NodeAction::NewSchema));
        d.accountLocked=true;d.grantSession=false;sql=namespaceSql(p,d);QVERIFY(sql.contains("ACCOUNT LOCK"));QVERIFY(!sql.contains("GRANT"));d.defaultTablespace.clear();QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));d.quotaMiB=0;d.password+='"';QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));
        d.password="N9_"+QUuid::createUuid().toString(QUuid::Id128).left(16);d.name="C##OWNED";QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));d.name=QString(11,QChar(0x4e2d));QVERIFY_THROWS_EXCEPTION(std::runtime_error,namespaceSql(p,d));
    }
    void sqliteCreationNeverOverwritesFilesAndRunsOffThread() {
        using namespace quesail;QTemporaryDir dir;ConnectionProfile p;NamespaceDraft d;d.name="Owned";d.filePath=dir.filePath("new.sqlite");QueryService service;QSignalSpy done(&service,&QueryService::namespaceCompleted);
        QVERIFY(service.createNamespace(p,d,"create-owned"));QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);auto result=qvariant_cast<NamespaceResult>(done.takeFirst()[1]);QVERIFY2(result.applied,qPrintable(result.error));QCOMPARE(service.sessionCount(),0);
        p.database=d.filePath;auto db=connectDatabase(p);QVERIFY(db->execute("CREATE TABLE marker(id INTEGER)",{},cancellation()).error.isEmpty());db.reset();
        QFile file(d.filePath);QVERIFY(file.open(QIODevice::ReadOnly));auto before=file.readAll();file.close();QVERIFY(before.startsWith("SQLite format 3"));
        result=createNamespace(p,d,cancellation());QVERIFY(!result.error.isEmpty());QVERIFY(!result.applied);QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),before);file.close();
        d.filePath=dir.filePath("cancelled.sqlite");auto cancel=cancellation();cancel->store(true);result=createNamespace(p,d,cancel);QVERIFY(result.cancelled);QVERIFY(!QFile::exists(d.filePath));
        p.readOnly=true;result=createNamespace(p,d,cancellation());QVERIFY(!result.error.isEmpty());QVERIFY(!QFile::exists(d.filePath));
    }
    void crossDatabaseTriggerCapabilitiesAndTemplates() {
        using namespace quesail;
        for(auto k:{DatabaseKind::SQLite,DatabaseKind::PostgreSQL,DatabaseKind::PolarDbPostgres,DatabaseKind::PolarDbMySql,
                    DatabaseKind::Kingbase,DatabaseKind::UxDb,DatabaseKind::GaussDb,DatabaseKind::OpenGauss,
                    DatabaseKind::YugabyteDb,DatabaseKind::CockroachDb,DatabaseKind::Oracle,
                    DatabaseKind::OceanBaseOracle,DatabaseKind::Dameng,DatabaseKind::SQLServer,
                    DatabaseKind::Db2,DatabaseKind::H2}) {
            QVERIFY(supportsSourceDesign(k,"trigger"));
            auto actions=nodeActions("trigger",true,k);
            QVERIFY(actions.contains(NodeAction::EditSource));QVERIFY(actions.contains(NodeAction::DropSource));
            QCOMPARE(actions.contains(NodeAction::EnableTrigger),supportsTriggerState(k));
            QCOMPARE(actions.contains(NodeAction::TriggerFunction),usesPostgresTriggers(k));
            const bool triggerCompile = usesOracleTriggers(k) || k == DatabaseKind::SQLServer ||
                k == DatabaseKind::Db2 || k == DatabaseKind::YugabyteDb ||
                usesPostgresJdbcBindings(k) || usesPostgresCatalogDdl(k);
            QCOMPARE(actions.contains(NodeAction::CompileObject), triggerCompile);
            QVERIFY(!actions.contains(NodeAction::CallSource));QVERIFY(!actions.contains(NodeAction::EditConnection));
            ConnectionProfile p;p.driver=k;CatalogNode n;n.kind="trigger";n.name=n.object="owned_trigger";
            n.schema="owned_schema";n.database="owned_database";n.key="owned_table";
            const auto sql=sourceTemplate(p,n);QVERIFY(sql.contains("owned_trigger"));QVERIFY(sql.contains("owned_table"));
            auto next=n;next.object="renamed_trigger";
            auto rewritten=rewriteSourceTarget(sql,p,next);QVERIFY(rewritten.contains("renamed_trigger"));
            QVERIFY(rewritten.contains("owned_table"));
            if(usesPostgresTriggers(k)) {
                QVERIFY(!sql.contains("TRIGGER \"owned_schema\"."));
                QVERIFY(sql.contains("EXECUTE PROCEDURE"));
                QCOMPARE(sql.contains("RETURNS trigger"), !hasGaussDatabaseNode(k));
                if (hasGaussDatabaseNode(k))
                    QVERIFY(!sql.contains("CREATE FUNCTION"));
                QVERIFY(sourceDropSql(p,n).contains(" ON \"owned_schema\".\"owned_table\""));
                auto other=n;other.key="other_table";QVERIFY(sourceTemplate(p,other)!=sql);
            }
            if(k==DatabaseKind::SQLServer)QVERIFY(sql.contains("SET NOCOUNT ON"));
            if(k==DatabaseKind::H2)QVERIFY(sql.contains("org.h2.api.Trigger"));
            if(usesOracleTriggers(k))QVERIFY(sql.contains("CREATE OR REPLACE TRIGGER"));
            if(supportsTriggerState(k)){
                SourceDefinition d;d.node=n;d.creationContext={{"tableSchema","table_owner"},{"enabled",false}};
                auto disabled=triggerStateSql(p,d,false);QVERIFY(disabled.contains("DISABLE"));
                auto enabled=triggerStateSql(p,d,true);QVERIFY(enabled.contains("ENABLE"));
                if(k==DatabaseKind::SQLServer)QVERIFY(disabled.contains("[table_owner].[owned_table]"));
            }
            auto readOnly=p;readOnly.readOnly=true;
            auto denied=applySourceChanges(readOnly,{},n,sql,false,cancellation());QVERIFY(!denied.applied);
        }
        for(auto k:{DatabaseKind::TiDB,DatabaseKind::DuckDb,DatabaseKind::ClickHouse,DatabaseKind::Doris,
                    DatabaseKind::StarRocks,DatabaseKind::Redis,DatabaseKind::MongoDb})
            QVERIFY(!supportsSourceDesign(k,"trigger"));
    }
    void oceanBaseTriggerScopeAndCount() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBase;
        profile.database = "unrelated";
        CatalogNode folder;
        folder.kind = "triggers";
        folder.database = "warehouse";
        QueryResult row;
        row.rows = {{"audit_move", "stock", "AFTER", "UPDATE"}};
        TriggerMetadataFixture db;
        db.responses = {row, row, row};
        const auto all = loadCatalog(db, profile, folder, cancellation());
        QVERIFY2(all.error.isEmpty(), qPrintable(all.error));
        QCOMPARE(all.nodes.size(), 1);
        QCOMPARE(all.nodes.front().object, QString("audit_move"));
        QCOMPARE(all.nodes.front().key, QString("stock"));
        QCOMPARE(all.nodes.front().database, folder.database);
        QVERIFY(db.statements.front().contains("TRIGGER_SCHEMA="));
        QVERIFY(!db.statements.front().contains("AND EVENT_OBJECT_TABLE="));
        const auto counts = countCatalogChildren(db, profile, {folder}, false, cancellation());
        QCOMPARE(counts.front().count, 1);
        folder.object = "stock";
        const auto scoped = loadCatalog(db, profile, folder, cancellation());
        QCOMPARE(scoped.nodes.size(), 1);
        QVERIFY(db.statements.last().contains("AND EVENT_OBJECT_TABLE="));
        QVERIFY(db.responses.isEmpty());
    }

    void postgresRoutineSourceUsesOidIndependentlyOfDefaultArguments() {
        using namespace quesail;
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        CatalogNode folder;
        folder.kind = "procedures";
        folder.schema = "ops";
        folder.database = "warehouse";
        QueryResult rows;
        rows.rows = {{"compute_fee", "IN rate numeric DEFAULT 0", "7901", ""},
                     {"compute_fee", "IN rate integer", "7902", ""}};
        TriggerMetadataFixture db;
        db.responses = {rows};
        const auto routines = loadCatalog(db, p, folder, cancellation());
        QCOMPARE(routines.nodes.size(), 2);
        QCOMPARE(routines.nodes.front().key, QString("7901"));
        const auto ddl = definitionSql(p, routines.nodes.front());
        QVERIFY(ddl.contains("pg_get_functiondef(p.oid)"));
        QVERIFY(ddl.contains("p.oid=7901::oid"));
        QVERIFY(!ddl.contains("DEFAULT"));
        QVERIFY(!ddl.contains("7902"));
        QVERIFY(definitionSql(p, routines.nodes.last()).contains("p.oid=7902::oid"));
        auto stale = routines.nodes.front();
        stale.key.clear();
        QVERIFY_EXCEPTION_THROWN(definitionSql(p, stale), std::runtime_error);
    }

    void damengScriptSchemaIsAppliedBeforeExecution() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        TriggerMetadataFixture db;
        QueryResult denied;
        denied.error = "unknown schema";
        db.responses = {QueryResult{}, denied};
        applyQuerySchema(db, profile, "", cancellation());
        QVERIFY(db.statements.isEmpty());
        applyQuerySchema(db, profile, "Ship\"Orders", cancellation());
        QCOMPARE(db.statements.front(), QString("SET SCHEMA \"Ship\"\"Orders\""));
        QVERIFY_EXCEPTION_THROWN(applyQuerySchema(db, profile, "Missing", cancellation()), std::runtime_error);
        QCOMPARE(db.statements.size(), 2);
    }

    void damengTriggerBodyFallbackIsReadOnly() {
        using namespace quesail;
        ConnectionProfile p;
        p.driver = DatabaseKind::Dameng;
        CatalogNode n;
        n.kind = "trigger";
        n.schema = "OPS";
        n.name = n.object = "TG_EVENT";
        n.key = "EVENTS";
        QueryResult denied, body;
        denied.error = "DMException -5669: insufficient privileges";
        body.rows = {{"EVENTS","DATA","ENABLED","BEGIN\n  NULL;\nEND;"}};
        TriggerMetadataFixture db;
        db.responses = {denied, body};
        const auto d = readSourceForEditor(db, p, n, cancellation());
        QCOMPARE(d.sql, body.rows.first().last().toString());
        QVERIFY(d.exists && d.creationContext.value("readOnlyDefinition").toBool());
        QCOMPARE(d.node.key, QString("EVENTS"));
        QCOMPARE(d.creationContext.value("tableSchema").toString(), QString("DATA"));
        QVERIFY(d.creationContext.value("enabled").toBool());
        QCOMPARE(db.statements.size(), 2);
        QVERIFY(db.statements.last().contains("trigger_body", Qt::CaseInsensitive));
        QVERIFY(db.statements.last().contains("'OPS'"));
        QVERIFY(db.statements.last().contains("'TG_EVENT'"));

        for (const auto &reason : {"no row", "truncated", "stale", "empty", "denied"}) {
            QueryResult bad = body;
            const QByteArray scenario(reason);
            if (scenario == "no row") bad.rows.clear();
            if (scenario == "truncated") bad.cellTruncated = true;
            if (scenario == "stale") bad.rows[0][0] = "OTHER_TABLE";
            if (scenario == "empty") bad.rows[0][3] = "";
            if (scenario == "denied") bad = denied;
            db.responses = {denied, bad};
            QVERIFY_EXCEPTION_THROWN(readSourceForEditor(db, p, n, cancellation()), std::runtime_error);
        }
        db.responses = {denied, body};
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db, p, n, cancellation()), std::runtime_error);
        QCOMPARE(db.responses.size(), 1);
        p.driver = DatabaseKind::Oracle;
        db.responses = {denied, body};
        QVERIFY_EXCEPTION_THROWN(readSourceForEditor(db, p, n, cancellation()), std::runtime_error);
        QCOMPARE(db.responses.size(), 1);
        p.driver = DatabaseKind::Dameng;
        denied.error = "transport failed";
        db.responses = {denied, body};
        QVERIFY_EXCEPTION_THROWN(readSourceForEditor(db, p, n, cancellation()), std::runtime_error);
        QCOMPARE(db.responses.size(), 1);
        denied.error = "DMException -5669";
        denied.cancelled = true;
        db.responses = {denied, body};
        QVERIFY_EXCEPTION_THROWN(readSourceForEditor(db, p, n, cancellation()), std::runtime_error);
        QCOMPARE(db.responses.size(), 1);
    }

    void legacyMysqlTriggerBodyFallbackIsReadOnly() {
        using namespace quesail;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.database = "wrong";
        CatalogNode n;
        n.kind = "trigger";
        n.database = "app";
        n.name = n.object = "tg_note";
        n.key = "notes";
        QueryResult syntax, body;
        syntax.error = "ERROR 1064 (42000): syntax error near TRIGGER";
        body.rows = {{"notes", "app", "BEFORE", "INSERT", "SET NEW.flag=1"}};
        TriggerMetadataFixture db;
        db.responses = {syntax, body};
        const auto d = readSourceForEditor(db, p, n, cancellation());
        QVERIFY(d.exists && d.creationContext.value("readOnlyDefinition").toBool());
        QCOMPARE(d.sql, QString("SET NEW.flag=1"));
        QCOMPARE(d.node.key, QString("notes"));
        QCOMPARE(d.creationContext.value("event").toString(), QString("INSERT"));
        QCOMPARE(db.statements.size(), 2);
        QVERIFY(db.statements.first().contains("SHOW CREATE TRIGGER"));
        QVERIFY(db.statements.last().contains("ACTION_STATEMENT"));
        QVERIFY(!db.statements.last().contains("ACTION_ORDER"));
        QVERIFY(db.statements.last().contains("617070"));
        QVERIFY(!db.statements.last().contains("77726f6e67"));
        db.responses = {syntax, body};
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db, p, n, cancellation()), std::runtime_error);
        QCOMPARE(db.responses.size(), 1);
        body.rows[0][1] = "wrong";
        db.responses = {syntax, body};
        QVERIFY_EXCEPTION_THROWN(readSourceForEditor(db, p, n, cancellation()), std::runtime_error);
        syntax.error = "Connection lost";
        db.responses = {syntax, body};
        QVERIFY_EXCEPTION_THROWN(readSourceForEditor(db, p, n, cancellation()), std::runtime_error);
        QCOMPARE(db.responses.size(), 1);
    }

    void triggerMetadataKeepsSqlServerAndOracleOwnershipAndState() {
        using namespace quesail;
        const auto rows=[](QVector<QVector<QVariant>> values){QueryResult r;r.rows=std::move(values);return r;};
        ConnectionProfile p;p.driver=DatabaseKind::SQLServer;
        CatalogNode n;n.kind="trigger";n.schema="trigger_owner";n.name=n.object="audit_owned";n.key="target_owned";
        TriggerMetadataFixture server;
        server.responses={rows({{"CREATE TRIGGER [trigger_owner].[audit_owned] ON [table_owner].[target_owned] AFTER INSERT, UPDATE AS BEGIN SET NOCOUNT ON; END"}}),
                          rows({{"target_owned","table_owner",true,true,false}}),rows({{1,0}}),rows({{0,1}}),rows({{0,0}})};
        const auto d=readTriggerDefinition(server,p,n,cancellation());
        QVERIFY(!d.creationContext["enabled"].toBool());QVERIFY(d.creationContext["ansiNulls"].toBool());
        QVERIFY(!d.creationContext["quotedIdentifier"].toBool());
        QCOMPARE(d.creationContext["order"].toArray().size(),2);
        QCOMPARE(triggerStateSql(p,d,false),QString("DISABLE TRIGGER [trigger_owner].[audit_owned] ON [table_owner].[target_owned]"));
        QVERIFY(server.responses.isEmpty());
        for(auto driver:{DatabaseKind::Oracle,DatabaseKind::OceanBaseOracle,DatabaseKind::Dameng}){
            p.driver=driver;n.schema="TRIGGER_OWNER";n.object=n.name="AUDIT_OWNED";n.key="TARGET_OWNED";
            TriggerMetadataFixture oracle;
            oracle.responses={rows({{"TRIGGER \"TRIGGER_OWNER\".\"AUDIT_OWNED\" BEFORE INSERT ON \"TABLE_OWNER\".\"TARGET_OWNED\" FOR EACH ROW\n"},{"BEGIN NULL; END;"}}),
                              rows({{"TARGET_OWNED","TABLE_OWNER","DISABLED","BEFORE EACH ROW","INSERT"}})};
            const auto definition=readTriggerDefinition(oracle,p,n,cancellation());
            QVERIFY(definition.sql.startsWith("CREATE OR REPLACE TRIGGER"));
            QCOMPARE(definition.node.key,QString("TARGET_OWNED"));QVERIFY(!definition.creationContext["enabled"].toBool());
            QCOMPARE(triggerStateSql(p,definition,true),QString("ALTER TRIGGER \"TRIGGER_OWNER\".\"AUDIT_OWNED\" ENABLE"));
            QVERIFY(oracle.responses.isEmpty());
        }
    }
    void sqliteTriggerSourceRoundtripAndRollback() {
        using namespace quesail;
        QTemporaryDir owned;auto p=profile_;p.database=quesail::test::sqliteFixture(owned.path());
        auto db=connectDatabase(p);auto token=cancellation();
        const auto run=[&](const QString& text){auto r=db->executeDefinition(text,{},token);if(!r.error.isEmpty())throw std::runtime_error(r.error.toStdString());return r;};
        try{
            run("CREATE TABLE trigger_target_owned(n INT)");run("CREATE TABLE trigger_log_owned(n INT)");
            CatalogNode n;n.kind="trigger";n.schema="main";n.name=n.object="source_trigger_owned";n.key="trigger_target_owned";
            const auto sql="CREATE TRIGGER main.source_trigger_owned AFTER INSERT ON trigger_target_owned BEGIN INSERT INTO trigger_log_owned VALUES(NEW.n); END";
            auto result=applySourceChanges(p,{},n,sql,false,token);
            QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            auto before=result.definition;
            CatalogNode folder;folder.kind="triggers";folder.schema="main";
            auto list=loadCatalog(*db,p,folder,token);QCOMPARE(list.nodes.size(),1);QCOMPARE(list.nodes[0].key,n.key);
            auto edited=before.sql;edited.replace("VALUES(NEW.n)","VALUES(NEW.n+5)");
            result=applySourceChanges(p,before,n,edited,false,token);QVERIFY2(result.applied,qPrintable(result.error));
            run("INSERT INTO trigger_target_owned VALUES(2)");QCOMPARE(run("SELECT n FROM trigger_log_owned").rows[0][0].toInt(),7);
            before=result.definition;
            const auto invalid="CREATE TRIGGER main.source_trigger_owned AFTER INSERT ON trigger_target_owned BEGIN THIS IS INVALID; END";
            result=applySourceChanges(p,before,n,invalid,false,token);QVERIFY(!result.applied);QVERIFY2(result.rolledBack,qPrintable(result.error));
            QCOMPARE(readSourceDefinition(*db,p,n,token).sql,before.sql);
            const auto details=readCatalogObjectDetails(*db,p,n,token);QVERIFY2(details.error.isEmpty(),qPrintable(details.error));QCOMPARE(details.sql,before.sql);
            auto removed=changeCatalogObject(p,n,CatalogObjectChange::Drop,token);QVERIFY2(removed.applied,qPrintable(removed.error));
            QCOMPARE(loadCatalog(*db,p,folder,token).nodes.size(),0);
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void mysqlAndMariaDbTriggersHaveSourceMenusAndKeepOrdering() {
        using namespace quesail;
        for (auto kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB}) {
            ConnectionProfile profile; profile.driver=kind; profile.database="owned.db";
            CatalogNode trigger; trigger.kind="trigger"; trigger.database=profile.database;
            trigger.name=trigger.object="audit`insert"; trigger.key="owned.table";
            QVERIFY(supportsSourceDesign(kind,"trigger"));
            QCOMPARE(definitionSql(profile,trigger),QString("SHOW CREATE TRIGGER `owned.db`.`audit``insert`;"));
            QCOMPARE(sourceDropSql(profile,trigger),QString("DROP TRIGGER `owned.db`.`audit``insert`"));
            const auto actions=nodeActions("trigger",true,kind);
            for(auto action:{NodeAction::EditSource,NodeAction::NewSource,NodeAction::DropSource,
                             NodeAction::Definition,NodeAction::ObjectProperties,NodeAction::Refresh})
                QVERIFY(actions.contains(action));
            for(auto action:{NodeAction::CallSource,NodeAction::DebugSource,NodeAction::EnableTableChild,
                             NodeAction::DisableTableChild,NodeAction::EditConnection})
                QVERIFY(!actions.contains(action));
            QVERIFY(nodeActions("triggers",true,kind).contains(NodeAction::NewSource));
            const auto draft=sourceTemplate(profile,trigger);
            QVERIFY(draft.contains("BEFORE INSERT ON `owned.db`.`owned.table`"));
            auto renamed=trigger;renamed.object="new_name";
            const auto rewritten=rewriteSourceTarget(draft,profile,renamed);
            QVERIFY(rewritten.contains("TRIGGER `owned.db`.`new_name`"));
            QVERIFY(rewritten.contains("ON `owned.db`.`owned.table`"));
            const QJsonObject context{{"table","owned.table"},{"timing","BEFORE"},{"event","INSERT"},
                                      {"next","next`trigger"},{"previous","previous_trigger"}};
            auto ordered=mysqlTriggerRecreateSql(draft,profile,context);
            QVERIFY(ordered.contains("FOR EACH ROW PRECEDES `next``trigger`"));
            auto explicitOrder=draft;explicitOrder.replace("FOR EACH ROW","FOR EACH ROW FOLLOWS `previous_trigger`");
            QCOMPARE(mysqlTriggerRecreateSql(explicitOrder,profile,context),explicitOrder);
            auto otherEvent=draft;otherEvent.replace("BEFORE INSERT","AFTER UPDATE");
            QCOMPARE(mysqlTriggerRecreateSql(otherEvent,profile,context),otherEvent);
            auto otherTable=draft;otherTable.replace("`owned.table`","`other.table`");
            QCOMPARE(mysqlTriggerRecreateSql(otherTable,profile,context),otherTable);
            auto mixedCase=draft;mixedCase.replace("`owned.table`","`OWNED.TABLE`");
            auto insensitive=context;insensitive["caseInsensitive"]=true;
            QVERIFY(mysqlTriggerRecreateSql(mixedCase,profile,insensitive).contains("PRECEDES `next``trigger`"));
            QCOMPARE(mysqlTriggerRecreateSql(mixedCase,profile,context),mixedCase);
            auto last=context;last["next"]=QString{};
            QVERIFY(mysqlTriggerRecreateSql(draft,profile,last).contains("FOLLOWS `previous_trigger`"));
            auto readOnly=profile;readOnly.readOnly=true;
            QVERIFY(!applySourceChanges(readOnly,{},trigger,draft,false,cancellation()).error.isEmpty());
            SourceDefinition definition;definition.node=trigger;
            QVERIFY_EXCEPTION_THROWN(sourceCallSql(profile,definition),std::runtime_error);
        }
        QVERIFY(!supportsSourceDesign(DatabaseKind::TiDB,"trigger"));
        QVERIFY(nodeActions("trigger",true,DatabaseKind::SQLite).contains(NodeAction::EditSource));
    }
    void contextActionsRespectNodeMeaning() {
        using A=quesail::NodeAction;
        for(const auto& kind:{"table","view","column","index","parameter","variable","function","procedure","database","schema","tables"}) {
            auto actions=quesail::nodeActions(kind); QVERIFY(!actions.contains(A::NewConnection));QVERIFY(!actions.contains(A::DeleteConnection));QVERIFY(!actions.contains(A::RenameConnection));
        }
        QVERIFY(quesail::nodeActions("connection").contains(A::NewConnection));QVERIFY(quesail::nodeActions("group").contains(A::NewConnection));
        for (const auto d : {quesail::DatabaseKind::SQLite, quesail::DatabaseKind::PostgreSQL, quesail::DatabaseKind::OpenGauss}) for (const auto &k : {"database", "schema"}) for (bool o : {false, true}) { const auto a = quesail::nodeActions(k, o, d); QVERIFY(!a.contains(A::OpenDatabase) && !a.contains(A::CloseDatabase)); }
    }
    void typedProfilesMigrateAndDoNotStoreDockerPasswords() {
        auto p=profile_;p.driver=quesail::DatabaseKind::MySQL;p.version=quesail::DatabaseVersion::MySQL8_4;p.detectedVersion=p.version;p.serverVersion="8.4.9";
        p.credentialSource=quesail::CredentialSource::LocalDocker;p.credentialContainer="owned-test-container";p.credentialVariable="MYSQL_ROOT_PASSWORD";p.password="never-save-this";
        quesail::ProfileStore store(dir_.filePath("typed.json"));store.save({p});auto loaded=store.load()[0];
        QCOMPARE(loaded.driver,p.driver);QCOMPARE(loaded.version,p.version);QCOMPARE(loaded.serverVersion,p.serverVersion);QCOMPARE(loaded.credentialSource,p.credentialSource);QVERIFY(loaded.password.isEmpty());
        QFile file(dir_.filePath("typed.json"));QVERIFY(file.open(QIODevice::ReadOnly));QVERIFY(!file.readAll().contains(p.password.toUtf8()));
    }
    void tableDesignerSQLiteRoundtripStaleDetectionAndRollback() {
        auto cancel=quesail::cancellation();quesail::TableDefinition empty,after;after.node.kind="table";after.node.schema="main";after.node.object=after.node.name="design.owned";
        quesail::TableColumn id;id.name="id";id.type="INTEGER";id.nullable=false;id.primaryKey=1;
        quesail::TableColumn note;note.name="note";note.type="TEXT";note.defaultExpression="'hello'";after.columns={id,note};
        auto created=quesail::applyTableChanges(profile_,empty,after,cancel);QVERIFY2(created.error.isEmpty(),qPrintable(created.error));QVERIFY(created.definition.exists);QCOMPARE(created.definition.columns.size(),2);
        auto baseline=created.definition;auto changed=baseline;changed.columns[1].name="renamed note";quesail::TableColumn extra;extra.name="added";extra.type="INTEGER";changed.columns<<extra;
        auto saved=quesail::applyTableChanges(profile_,baseline,changed,cancel);QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));QCOMPARE(saved.appliedStatements,2);QCOMPARE(saved.definition.columns[1].name,QString("renamed note"));
        auto stale=quesail::applyTableChanges(profile_,baseline,changed,cancel);QVERIFY(stale.error.contains("已被其他操作修改"));
        baseline=saved.definition;changed=baseline;changed.columns.removeAt(1);extra.name="bad";extra.type="INTEGER";extra.defaultExpression="not_a_valid_default()";changed.columns<<extra;
        auto rolled=quesail::applyTableChanges(profile_,baseline,changed,cancel);QVERIFY(!rolled.error.isEmpty());QVERIFY(rolled.rolledBack);QVERIFY(!rolled.partial);
        auto db=quesail::connectDatabase(profile_);auto actual=quesail::readTableDefinition(*db,profile_,baseline.node,cancel);QCOMPARE(actual.columns,baseline.columns);
        changed=baseline;changed.columns[1].type="INTEGER";QVERIFY(quesail::tableChangeSql(profile_,baseline,changed).join(' ' ).contains("INSERT INTO"));
        auto readonly=profile_;readonly.readOnly=true;auto denied=quesail::applyTableChanges(readonly,empty,after,cancel);QVERIFY(denied.error.contains("只读"));
    }
    void sqliteDesignerRebuildKeepsDataConstraintsTriggersViewsAndSequence() {
        using namespace quesail;QTemporaryDir owned;auto p=profile_;p.database=quesail::test::sqliteFixture(owned.path());auto db=connectDatabase(p);auto token=cancellation();
        auto run=[&](const QString& text){auto r=db->executeDefinition(text,{},token);if(!r.error.isEmpty())throw std::runtime_error(r.error.toStdString());};
        run("CREATE TABLE parent_design(id INTEGER PRIMARY KEY)");run("INSERT INTO parent_design VALUES(1)");
        run("CREATE TABLE detail_design(id INTEGER PRIMARY KEY AUTOINCREMENT,parent_id INTEGER REFERENCES parent_design(id),code TEXT COLLATE NOCASE UNIQUE,qty INTEGER NOT NULL DEFAULT 1 CHECK(qty>=0),calc INTEGER GENERATED ALWAYS AS(qty*2) STORED)");
        run("CREATE TABLE audit_design(note TEXT)");run("CREATE TRIGGER log_design AFTER UPDATE ON detail_design BEGIN INSERT INTO audit_design VALUES('updated;ok'); INSERT INTO audit_design VALUES('second'); END");
        run("CREATE INDEX qty_design ON detail_design(qty DESC) WHERE qty>0");run("CREATE VIEW detail_view_design AS SELECT id,qty FROM detail_design");run("INSERT INTO detail_design(id,parent_id,code,qty) VALUES(1,1,'Alpha',3),(1000,1,'old',4)");run("DELETE FROM detail_design WHERE id=1000");
        CatalogNode node;node.kind="table";node.schema="main";node.object="detail_design";auto before=readTableDefinition(*db,p,node,token);QCOMPARE(before.objects.size(),5);QVERIFY(before.columns[0].autoIncrement);QCOMPARE(before.columns[4].generatedExpression,QString("qty*2"));
        auto after=before;after.columns[3].type="BIGINT";after.columns[3].defaultExpression="2";auto result=applyTableChanges(p,before,after,token);QVERIFY2(result.error.isEmpty(),qPrintable(result.error));QVERIFY(!result.partial);
        auto row=db->execute("SELECT id,code,qty,calc FROM detail_design",{},token);QCOMPARE(row.rows.size(),1);QCOMPARE(row.rows[0][0].toInt(),1);QCOMPARE(row.rows[0][3].toInt(),6);
        run("UPDATE detail_design SET qty=5 WHERE id=1");QCOMPARE(db->execute("SELECT COUNT(*) FROM audit_design",{},token).rows[0][0].toInt(),2);QCOMPARE(db->execute("SELECT qty FROM detail_view_design",{},token).rows[0][0].toInt(),5);
        run("INSERT INTO detail_design(parent_id,code) VALUES(1,'Beta')");QCOMPARE(db->execute("SELECT id FROM detail_design WHERE code='Beta'",{},token).rows[0][0].toInt(),1001);
        QVERIFY(!db->execute("INSERT INTO detail_design(parent_id,code) VALUES(999,'invalid')",{},token).error.isEmpty());QVERIFY(!db->execute("INSERT INTO detail_design(parent_id,code) VALUES(1,'alpha')",{},token).error.isEmpty());
        before=readTableDefinition(*db,p,node,token);after=before;TableObject check;check.kind=TableObjectKind::Check;check.name="invalid_check_design";check.expression="qty<0";after.objects<<check;result=applyTableChanges(p,before,after,token);QVERIFY(!result.error.isEmpty());QVERIFY(result.rolledBack);QVERIFY(!result.partial);QVERIFY(sameTableStructure(before,readTableDefinition(*db,p,node,token)));
        after=before;after.columns[3].defaultExpression="9";run("CREATE INDEX concurrent_design ON detail_design(code)");result=applyTableChanges(p,before,after,token);QVERIFY(result.error.contains("已被其他操作修改"));QVERIFY(result.rolledBack);
    }
    void sqliteTableObjectsCanBeCreatedEditedDroppedAndRolledBack() {
        using namespace quesail;QTemporaryDir owned;auto p=profile_;p.database=quesail::test::sqliteFixture(owned.path());auto db=connectDatabase(p);auto token=cancellation();TableDefinition empty,after;after.node.kind="table";after.node.schema="main";after.node.object="objects_design";TableColumn c;c.name="id";c.type="INTEGER";c.primaryKey=1;after.columns<<c;c.name="value";c.type="TEXT";c.primaryKey=0;after.columns<<c;
        TableObject idx;idx.name="object_idx_design";idx.expression="\"value\"";idx.unique=true;after.objects<<idx;auto r=applyTableChanges(p,empty,after,token);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.definition.objects.size(),1);auto before=r.definition;after=before;after.objects[0].name="renamed_idx_design";after.objects[0].unique=false;r=applyTableChanges(p,before,after,token);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QCOMPARE(r.definition.objects[0].name,QString("renamed_idx_design"));
        before=r.definition;after=before;after.objects[0].expression="missing_column";r=applyTableChanges(p,before,after,token);QVERIFY(!r.error.isEmpty());QVERIFY(r.rolledBack);QVERIFY(sameTableStructure(before,readTableDefinition(*db,p,before.node,token)));
        after=before;after.objects.clear();r=applyTableChanges(p,before,after,token);QVERIFY2(r.error.isEmpty(),qPrintable(r.error));QVERIFY(r.definition.objects.isEmpty());
    }
    void tableDesignerDialectPlansAndValidation() {
        using K=quesail::DatabaseKind;
        for(auto kind:{K::SQLite,K::MySQL,K::PostgreSQL,K::Oracle,K::OceanBase,K::SQLServer,
                       K::Kingbase,K::GaussDb,K::UxDb,K::Db2,K::OceanBaseOracle,K::Firebird}) {
            auto p=profile_;p.driver=kind;quesail::TableDefinition empty,after;after.node.object="odd.table";after.node.schema="owned";after.node.database="db";quesail::TableColumn c;c.name="a]b";c.type=kind==K::Oracle?"NUMBER":"INTEGER";after.columns={c};
            auto sql=quesail::tableChangeSql(p,empty,after);QCOMPARE(sql.size(),1);QVERIFY(sql[0].startsWith("CREATE TABLE "));QVERIFY(sql[0].contains(quesail::quoteIdentifier("odd.table",kind)));
            c.defaultExpression="0); DROP TABLE orders; --";after.columns={c};QVERIFY_THROWS_EXCEPTION(std::runtime_error,quesail::tableChangeSql(p,empty,after));
            c.defaultExpression.clear();c.type="INTEGER); DROP TABLE orders";after.columns={c};QVERIFY_THROWS_EXCEPTION(std::runtime_error,quesail::tableChangeSql(p,empty,after));
        }
        for(auto kind:{K::MySQL,K::OceanBase,K::PostgreSQL,K::Oracle,K::SQLServer}) {
            auto p=profile_;p.driver=kind;quesail::TableDefinition before;before.exists=true;before.node.object="owned";quesail::TableColumn c;c.name=c.originalName="n";c.type="INTEGER";before.columns={c};auto after=before;after.columns[0].type="BIGINT";auto sql=quesail::tableChangeSql(p,before,after);QVERIFY(!sql.isEmpty());QVERIFY(sql.join(' ').contains("BIGINT"));
        }
    }
    void highGoTableDesignerPreservesQuotedNames() {
        using namespace quesail;
        auto profile = profile_;
        profile.driver = DatabaseKind::HighGo;
        TableDefinition draft;
        draft.node.kind = "table";
        draft.node.schema = "quesail";
        draft.node.object = "test";
        draft.comment = "table comment";
        draft.primaryKeyName = "test_pk";
        TableColumn column;
        column.name = "id";
        column.type = "INTEGER";
        column.primaryKey = 1;
        column.comment = "column comment";
        draft.columns = {column};
        const auto sql = tableChangeSql(profile, {}, draft);
        QCOMPARE(sql.size(), 3);
        QVERIFY(sql[0].startsWith(R"(CREATE TABLE U&"quesail".U&"test")"));
        QVERIFY(sql[0].contains(R"(U&"id" INTEGER NOT NULL)"));
        QVERIFY(sql[0].contains(R"sql(CONSTRAINT U&"test_pk" PRIMARY KEY (U&"id"))sql"));
        QVERIFY(sql[1].startsWith(R"(COMMENT ON TABLE U&"quesail".U&"test" IS )"));
        QVERIFY(sql[2].startsWith(R"(COMMENT ON COLUMN U&"quesail".U&"test".U&"id" IS )"));
        const QStringList names{"a\"b", "Dir\\Part"};
        QCOMPARE(parseIdentifierList(formatIdentifierList(names, profile.driver), profile.driver), names);
    }
    void vendorTableDesignerPlansAndMenus() {
        using namespace quesail;
        using K = DatabaseKind;
        using O = TableObjectKind;
        using A = NodeAction;
        for (auto kind : {K::Kingbase,K::GaussDb,K::UxDb,K::Db2,K::OceanBaseOracle,K::Firebird}) {
            ConnectionProfile profile;
            profile.driver=kind;
            TableDefinition baseline;
            baseline.exists=baseline.detailsLoaded=true;
            baseline.node.kind="table";
            baseline.node.schema=kind==K::Firebird ? QString{} : QString("Test Schema");
            baseline.node.object="Test Table";
            baseline.columns={{.originalName="id",.name="id",.type="INTEGER",.nullable=false},
                              {.originalName="ref",.name="ref",.type="INTEGER"}};
            auto draft=baseline;
            draft.objects={{.kind=O::ForeignKey,.name="fk Test",.columns={"ref"},.referenceColumns={"id"},
                            .referenceTable="Test Table",.onDelete="CASCADE"},
                           {.kind=O::Index,.name="uq Test",.expression="\"id\"",.unique=true,.constraint=true},
                           {.kind=O::Index,.name="ix Test",.expression="\"ref\""},
                           {.kind=O::Check,.name="ck Test",.expression="\"id\" > 0"}};
            auto sql = tableChangeSql(profile,baseline,draft);
            QCOMPARE(sql.size(),4);
            QVERIFY(sql[0].contains("UNIQUE (\"id\")"));
            QVERIFY(sql[3].contains(kind==K::Firebird ? "REFERENCES \"Test Table\"" :
                                 "REFERENCES \"Test Schema\".\"Test Table\""));
            QCOMPARE(sql[3].contains("ON UPDATE NO ACTION"),kind!=K::OceanBaseOracle);
            QVERIFY(std::any_of(sql.cbegin(),sql.cend(),[](const auto& line) { return line.contains("CHECK (\"id\" > 0)"); }));
            QVERIFY(nodeActions("tables",false,kind).contains(A::NewTable));
            QVERIFY(nodeActions("table",false,kind).contains(A::AlterTable));
            QVERIFY(nodeActions("indexes",false,kind).contains(A::NewTableChild));
            QVERIFY(nodeActions("foreignKey",false,kind).contains(A::EditTableChild));

            if (kind==K::Firebird) {
                draft.objects[2].method="DESCENDING";
                draft.objects[2].expression="ABS(\"ref\")";
                draft.objects[2].predicate="\"ref\" > 0";
                sql=tableChangeSql(profile,baseline,draft);
                QVERIFY(sql.join(' ').contains("CREATE DESCENDING INDEX \"ix Test\" ON \"Test Table\" COMPUTED BY (ABS(\"ref\")) WHERE \"ref\" > 0"));
                auto trigger=draft;
                trigger.objects={{.kind=O::Trigger,.name="a trigger",
                                  .sql="CREATE TRIGGER \"a trigger\" FOR \"Test Table\" ACTIVE AFTER INSERT POSITION 0 AS BEGIN END"}};
                QCOMPARE(tableChangeSql(profile,baseline,trigger),QStringList{trigger.objects[0].sql});
            }
            if (kind==K::Db2) {
                draft.objects[0].onUpdate="CASCADE";
                QVERIFY_THROWS_EXCEPTION(std::runtime_error,tableChangeSql(profile,baseline,draft));
            }
            if (kind==K::OceanBaseOracle) {
                auto index=baseline;
                index.objects={{.kind=O::Index,.originalName="ix old",.name="ix old",.expression="\"id\""}};
                auto renamed=index;
                renamed.objects[0].name="ix new";
                QCOMPARE(tableChangeSql(profile,index,renamed),
                         QStringList{"ALTER INDEX \"Test Schema\".\"ix old\" RENAME TO \"ix new\""});
            }
        }
    }
    void tableDesignerServerRoundTrip_data() {
        using K = quesail::DatabaseKind;
        QTest::addColumn<int>("driver");
        QTest::addColumn<QByteArray>("portVariable");
        QTest::newRow("mysql") << int(K::MySQL) << QByteArray("QUESAIL_TABLE_TEST_MYSQL_PORT");
        QTest::newRow("mariadb") << int(K::MariaDB) << QByteArray("QUESAIL_TABLE_TEST_MARIA_PORT");
        QTest::newRow("postgres") << int(K::PostgreSQL) << QByteArray("QUESAIL_TABLE_TEST_PG_PORT");
        QTest::newRow("opengauss") << int(K::OpenGauss) << QByteArray("QUESAIL_TABLE_TEST_GAUSS_PORT");
        QTest::newRow("oracle") << int(K::Oracle) << QByteArray("QUESAIL_TABLE_TEST_ORACLE_PORT");
        QTest::newRow("sqlserver") << int(K::SQLServer) << QByteArray("QUESAIL_TABLE_TEST_SQLSERVER_PORT");
        QTest::newRow("firebird") << int(K::Firebird) << QByteArray("QUESAIL_TABLE_TEST_FIREBIRD_PORT");
        QTest::newRow("db2") << int(K::Db2) << QByteArray("QUESAIL_TABLE_TEST_DB2_PORT");
        QTest::newRow("kingbase") << int(K::Kingbase) << QByteArray("QUESAIL_TABLE_TEST_KINGBASE_PORT");
        QTest::newRow("gaussdb") << int(K::GaussDb) << QByteArray("QUESAIL_TABLE_TEST_GAUSSDB_PORT");
        QTest::newRow("uxdb") << int(K::UxDb) << QByteArray("QUESAIL_TABLE_TEST_UXDB_PORT");
        QTest::newRow("oceanbase-oracle") << int(K::OceanBaseOracle) << QByteArray("QUESAIL_TABLE_TEST_OBO_PORT");
        QTest::newRow("cockroach") << int(K::CockroachDb) << QByteArray("QUESAIL_TABLE_TEST_CRDB_PORT");
        QTest::newRow("yugabyte") << int(K::YugabyteDb) << QByteArray("QUESAIL_TABLE_TEST_YB_PORT");
    }

    void tableDesignerServerRoundTrip() {
        using namespace quesail;
        QFETCH(int, driver);
        QFETCH(QByteArray, portVariable);
        ConnectionProfile profile;
        profile.driver = DatabaseKind(driver);
        profile.host = "127.0.0.1";
        profile.port = qEnvironmentVariableIntValue(portVariable.constData());
        if (profile.port <= 0)
            QSKIP("Set a QUESAIL_TABLE_TEST_*_PORT for a disposable loopback database");
        QVERIFY(availableDrivers().contains(profile.driver));
        profile.user = qEnvironmentVariable("QUESAIL_TABLE_TEST_USER");
        profile.password = qEnvironmentVariable("QUESAIL_TABLE_TEST_PASSWORD");
        QVERIFY(!profile.user.isEmpty() && (isDistributedPostgres(profile.driver) || !profile.password.isEmpty()));
        profile.database = qEnvironmentVariable("QUESAIL_TABLE_TEST_DATABASE");
        profile.secretsLoaded = true;
        profile.jdbcDriverJar = qEnvironmentVariable("QUESAIL_TABLE_TEST_JAR");
        profile.oracle.clientDirectory = qEnvironmentVariable("QUESAIL_ORACLE_CLIENT_DIR");
        profile.tls = profile.driver == DatabaseKind::MySQL;
        profile.ssl.verification = SslVerification::Encryption;
        const auto schema = qEnvironmentVariable("QUESAIL_TABLE_TEST_SCHEMA");
        QVERIFY(!profile.database.isEmpty() || !schema.isEmpty());
        const auto cancel = cancellation();
        try {
            auto db = connectDatabase(profile);
            const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
            TableDefinition parent;
            parent.node.kind = "table";
            parent.node.schema = schema;
            if (isMySqlFamily(profile.driver) || profile.driver==DatabaseKind::Firebird) parent.node.database = profile.database;
            parent.node.object = "ND_PARENT_" + suffix;
            parent.columns = {{.name="ID", .type="INTEGER", .nullable=false, .primaryKey=1}};
            const auto parentResult = applyTableChanges(profile, {}, parent, cancel);
            QVERIFY2(parentResult.error.isEmpty(), qPrintable(parentResult.error));
            const auto dropParent = qScopeGuard([&] {
                try { db->execute("DROP TABLE " + tableQualifiedName(profile, parent.node), {}, cancellation()); } catch (...) {}
            });
            QVERIFY2(parentResult.refreshError.isEmpty(), qPrintable(parentResult.refreshError));

            using O = TableObjectKind;
            TableDefinition child;
            child.node = parent.node;
            child.node.object = "ND_CHILD_" + suffix;
            child.comment = "fixture table";
            child.columns = {{.name="ID", .type="INTEGER", .nullable=false, .primaryKey=1},
                             {.name="PARENT_ID", .type="INTEGER"},
                             {.name="LABEL", .type=usesOracleSql(profile.driver)?"VARCHAR2(64)":"VARCHAR(64)", .nullable=profile.driver!=DatabaseKind::Db2},
                             {.name="QTY", .type="INTEGER", .defaultExpression="7", .comment="fixture quantity"}};
            child.objects = {
                {.kind=O::Index, .name="ND_UQ_" + suffix,
                 .expression=quoteIdentifier("LABEL", profile.driver), .unique=true,
                 .constraint=!isMySqlFamily(profile.driver)},
                {.kind=O::Index, .name="ND_IX_" + suffix, .expression=quoteIdentifier("QTY", profile.driver)},
                {.kind=O::Check, .name="ND_CK_" + suffix,
                 .expression=quoteIdentifier("QTY", profile.driver) + " >= 0"},
                {.kind=O::ForeignKey, .name="ND_FK_" + suffix, .columns={"PARENT_ID"}, .referenceColumns={"ID"},
                 .referenceSchema=isMySqlFamily(profile.driver)?profile.database:schema,
                 .referenceTable=parent.node.object, .onDelete="CASCADE"},
            };
            const auto created = applyTableChanges(profile, {}, child, cancel);
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            const auto dropChild = qScopeGuard([&] {
                try { db->execute("DROP TABLE " + tableQualifiedName(profile, child.node), {}, cancellation()); } catch (...) {}
            });
            QVERIFY2(created.refreshError.isEmpty(), qPrintable(created.refreshError));
            QCOMPARE(created.definition.comment, child.comment);
            QCOMPARE(created.definition.columns.at(3).comment, QString("fixture quantity"));
            for (const auto& object : child.objects) {
                auto actual = std::find_if(created.definition.objects.cbegin(), created.definition.objects.cend(),
                    [&](const auto& candidate) { return candidate.name == object.name && candidate.kind == object.kind; });
                QVERIFY2(actual != created.definition.objects.cend(), qPrintable(object.name));
                QCOMPARE(actual->unique, object.unique);
                if (object.kind == O::ForeignKey) QCOMPARE(actual->onDelete, QString("CASCADE"));
            }

            auto draft = created.definition;
            draft.comment = "modified table";
            draft.columns[3].defaultExpression = "12";
            draft.columns[3].comment = "modified quantity";
            draft.columns.append(quesail::TableColumn{.name="ADDED", .type="INTEGER"});
            const auto modified = applyTableChanges(profile, created.definition, draft, cancel);
            QVERIFY2(modified.error.isEmpty(), qPrintable(modified.error));
            QVERIFY2(modified.refreshError.isEmpty(), qPrintable(modified.refreshError));
            QCOMPARE(modified.definition.comment, draft.comment);
            QCOMPARE(modified.definition.columns.at(3).comment, QString("modified quantity"));
            QCOMPARE(modified.definition.columns.back().name, QString("ADDED"));

            if (profile.driver == DatabaseKind::OpenGauss || profile.driver==DatabaseKind::Firebird ||
                profile.driver==DatabaseKind::Db2 || usesPostgresTableDesignJdbc(profile.driver)) {
                auto invalid = modified.definition;
                invalid.columns.append(quesail::TableColumn{.name="UNCOMMITTED", .type="INTEGER"});
                invalid.objects.append(quesail::TableObject{.kind=O::Check, .name="ND_FAIL_" + suffix,
                                                          .expression="MISSING_COLUMN >= 0"});
                const auto failed = applyTableChanges(profile, modified.definition, invalid, cancel);
                QVERIFY(!failed.error.isEmpty());
                QVERIFY(failed.rolledBack);
                QVERIFY(!failed.partial);
                const auto actual = readTableDefinition(*db, profile, child.node, cancel);
                QCOMPARE(actual.columns.back().name, QString("ADDED"));
            }

            if (profile.driver==DatabaseKind::Firebird || profile.driver==DatabaseKind::Db2 ||
                usesPostgresTableDesignJdbc(profile.driver) || profile.driver==DatabaseKind::OceanBaseOracle ||
                isDistributedPostgres(profile.driver)) {
                auto draft = modified.definition;
                for (auto& object : draft.objects) {
                    if (object.name=="ND_IX_"+suffix) {
                        object.expression=quoteIdentifier("ADDED",profile.driver);
                        object.sql.clear();
                    }
                    if (object.name=="ND_CK_"+suffix) object.expression=quoteIdentifier("QTY",profile.driver)+" > -1";
                }
                const auto edited = applyTableChanges(profile,modified.definition,draft,cancel);
                QVERIFY2(edited.error.isEmpty(),qPrintable(edited.error));
                QVERIFY2(edited.refreshError.isEmpty(),qPrintable(edited.refreshError));
                QVERIFY(std::any_of(edited.definition.objects.cbegin(),edited.definition.objects.cend(),
                    [](const auto& object) { return object.kind==O::Index && !object.constraint && object.expression.contains("ADDED"); }));
                auto latest=edited.definition;
                if (profile.driver==DatabaseKind::Firebird) {
                    auto extra=latest;
                    const auto triggerName="ND_TR_"+suffix;
                    extra.objects << TableObject{.kind=O::Trigger,.name=triggerName,
                        .sql="CREATE TRIGGER "+quoteIdentifier(triggerName,profile.driver)+" FOR "+
                             tableQualifiedName(profile,child.node)+" ACTIVE AFTER INSERT POSITION 0 AS BEGIN END"};
                    const auto triggered=applyTableChanges(profile,latest,extra,cancel);
                    QVERIFY2(triggered.error.isEmpty(),qPrintable(triggered.error));
                    QVERIFY2(triggered.refreshError.isEmpty(),qPrintable(triggered.refreshError));
                    QVERIFY(std::any_of(triggered.definition.objects.cbegin(),triggered.definition.objects.cend(),
                        [&](const auto& object) { return object.kind==O::Trigger && object.name==triggerName &&
                                                         object.enabled && object.protectedReason.isEmpty(); }));
                    latest=triggered.definition;
                }
                if (isDistributedPostgres(profile.driver)) {
                    auto invalid=latest;
                    for (auto& object : invalid.objects)
                        if (object.name=="ND_IX_"+suffix) object.expression="missing_index_column";
                    const auto failed=applyTableChanges(profile,latest,invalid,cancel);
                    QVERIFY(!failed.error.isEmpty());
                    QCOMPARE(failed.appliedStatements,0);
                    QVERIFY(!failed.partial);
                    QVERIFY(sameTableStructure(readTableDefinition(*db,profile,child.node,cancel),latest));
                    if (profile.driver==DatabaseKind::CockroachDb) {
                        auto dependent=child.node;
                        dependent.object="ND_DEP_"+suffix;
                        const auto dependentName=tableQualifiedName(profile,dependent);
                        const auto createdReference=db->execute("CREATE TABLE "+dependentName+
                            " (ref VARCHAR(64) REFERENCES "+tableQualifiedName(profile,child.node)+R"( ("LABEL")))",
                            {},cancel);
                        QVERIFY2(createdReference.error.isEmpty(),qPrintable(createdReference.error));
                        const auto dropDependent=qScopeGuard([&] {
                            db->execute("DROP TABLE "+dependentName,{},cancellation());
                        });
                        const auto referenced=readTableDefinition(*db,profile,child.node,cancel);
                        auto removeUnique=referenced;
                        for (int i=0;i<removeUnique.objects.size();++i) {
                            if (removeUnique.objects[i].name!="ND_UQ_"+suffix) continue;
                            QVERIFY(!removeUnique.objects[i].protectedReason.isEmpty());
                            removeUnique.objects.removeAt(i);
                            break;
                        }
                        QCOMPARE(removeUnique.objects.size(),referenced.objects.size()-1);
                        const auto refused=applyTableChanges(profile,referenced,removeUnique,cancel);
                        QVERIFY(!refused.error.isEmpty());
                        QCOMPARE(refused.appliedStatements,0);
                        QVERIFY(sameTableStructure(readTableDefinition(*db,profile,child.node,cancel),referenced));
                    }

                    auto target=child;
                    target.node.object="ND_PARTIAL_"+suffix;
                    target.objects={{.kind=O::Index,.name="ND_FAIL_"+suffix,.expression="missing_index_column"}};
                    const auto partial=applyTableChanges(profile,{},target,cancel);
                    const auto dropTarget=qScopeGuard([&] {
                        db->execute("DROP TABLE IF EXISTS "+tableQualifiedName(profile,target.node),{},cancellation());
                    });
                    QVERIFY(!partial.error.isEmpty());
                    QVERIFY(partial.partial && partial.definition.exists && !partial.definition.detailsLoaded);
                    QCOMPARE(partial.definition.node.object,target.node.object);
                    QVERIFY(readTableDefinition(*db,profile,target.node,cancel).exists);
                    if (profile.driver==DatabaseKind::CockroachDb) {
                        auto keyTable=child;
                        keyTable.node.object="ND_ROWID_"+suffix;
                        keyTable.columns={{.name="visible_key",.type="INTEGER",.nullable=false}};
                        keyTable.objects.clear();
                        const auto made=applyTableChanges(profile,{},keyTable,cancel);
                        const auto dropKey=qScopeGuard([&] {
                            db->execute("DROP TABLE IF EXISTS "+tableQualifiedName(profile,keyTable.node),{},cancellation());
                        });
                        QVERIFY2(made.error.isEmpty(),qPrintable(made.error));
                        QVERIFY2(made.refreshError.isEmpty(),qPrintable(made.refreshError));
                        QCOMPARE(made.definition.columns.size(),1);
                        const auto seeded=db->execute("INSERT INTO "+tableQualifiedName(profile,keyTable.node)+
                                                      " VALUES (17)",{},cancel);
                        QVERIFY2(seeded.error.isEmpty(),qPrintable(seeded.error));
                        auto explicitKey=made.definition;
                        explicitKey.columns[0].primaryKey=1;
                        const auto promoted=applyTableChanges(profile,made.definition,explicitKey,cancel);
                        QVERIFY2(promoted.error.isEmpty(),qPrintable(promoted.error));
                        QVERIFY2(promoted.refreshError.isEmpty(),qPrintable(promoted.refreshError));
                        QCOMPARE(promoted.definition.columns[0].primaryKey,1);
                        const auto data=db->execute("SELECT visible_key FROM "+
                                                    tableQualifiedName(profile,keyTable.node),{},cancel);
                        QVERIFY2(data.error.isEmpty(),qPrintable(data.error));
                        QCOMPARE(data.rows.value(0).value(0).toInt(),17);
                    }
                }
                draft = latest;
                draft.objects.clear();
                const auto removed = applyTableChanges(profile,latest,draft,cancel);
                QVERIFY2(removed.error.isEmpty(),qPrintable(removed.error));
                QVERIFY2(removed.refreshError.isEmpty(),qPrintable(removed.refreshError));
                if (!isDistributedPostgres(profile.driver)) {
                    QVERIFY(removed.definition.objects.isEmpty());
                } else {
                    for (const auto& object : child.objects)
                        QVERIFY(std::none_of(removed.definition.objects.cbegin(),removed.definition.objects.cend(),
                            [&](const auto& found){return found.name==object.name;}));
                    const auto target=tableQualifiedName(profile,child.node);
                    const auto index=quoteIdentifier("ND_ADV_"+suffix,profile.driver);
                    const auto ddl="CREATE INDEX "+index+" ON "+target+
                        (profile.driver==DatabaseKind::CockroachDb ?
                         R"( ("QTY") STORING ("LABEL"))" : R"( ("QTY" ASC) SPLIT AT VALUES ((10), (20)))");
                    const auto advanced=db->execute(ddl,{},cancel);
                    QVERIFY2(advanced.error.isEmpty(),qPrintable(advanced.error));
                    const auto actual=readTableDefinition(*db,profile,child.node,cancel);
                    QVERIFY(std::any_of(actual.objects.cbegin(),actual.objects.cend(),[&](const auto& object){
                        return object.name=="ND_ADV_"+suffix && !object.protectedReason.isEmpty();
                    }));
                }
            }

            if (profile.driver == DatabaseKind::PostgreSQL &&
                detectVersion(profile.driver, db->serverVersion()) >= DatabaseVersion::PostgreSQL15) {
                const auto sqlName = tableQualifiedName(profile, child.node);
                const auto added = db->execute("ALTER TABLE " + sqlName + " ADD CONSTRAINT " +
                    quoteIdentifier("ND_ADV_" + suffix, profile.driver) +
                    " UNIQUE NULLS NOT DISTINCT (\"LABEL\",\"ADDED\")", {}, cancel);
                QVERIFY2(added.error.isEmpty(), qPrintable(added.error));
                const auto current = readTableDefinition(*db, profile, child.node, cancel);
                auto removal = current;
                const auto advanced = std::find_if(removal.objects.begin(), removal.objects.end(),
                    [&](const auto& object) { return object.name == "ND_ADV_" + suffix; });
                QVERIFY(advanced != removal.objects.end());
                QVERIFY(!advanced->protectedReason.isEmpty());
                removal.objects.erase(advanced);
                const auto denied = applyTableChanges(profile, current, removal, cancel);
                QVERIFY(!denied.error.isEmpty());
                QCOMPARE(denied.appliedStatements, 0);
            }
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void uxDbTableDesignerReadsNativeCatalog() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::UxDb;
        profile.host="127.0.0.1";
        profile.tls=false;
        profile.port=qEnvironmentVariableIntValue("QUESAIL_TABLE_TEST_UXDB_CATALOG_PORT");
        if (profile.port<=0) QSKIP("Set the optional UXDB catalog test endpoint");
        profile.user=qEnvironmentVariable("QUESAIL_TABLE_TEST_USER");
        profile.password=qEnvironmentVariable("QUESAIL_TABLE_TEST_PASSWORD");
        profile.database=qEnvironmentVariable("QUESAIL_TABLE_TEST_DATABASE");
        profile.jdbcDriverJar=qEnvironmentVariable("QUESAIL_TABLE_TEST_JAR");
        profile.secretsLoaded=true;
        try {
            auto db=connectDatabase(profile);
            CatalogNode node;
            node.kind="table";
            node.schema="UX_CATALOG";
            node.object="UX_PKG";
            const auto result=readTableDefinition(*db,profile,node,cancellation());
            QVERIFY(result.detailsLoaded);
            QCOMPARE(result.primaryKeyName,QString("UX_PKG_OID_INDEX"));
            QVERIFY(std::any_of(result.objects.cbegin(),result.objects.cend(),[](const auto& object) {
                return object.kind==TableObjectKind::Index && object.constraint && object.unique &&
                       object.name=="UX_PKG_PKGNAME_NSP_INDEX";
            }));
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void objectPlansUseNativeConstraintAndTriggerForms() {
        using namespace quesail;for(auto kind:{DatabaseKind::Oracle,DatabaseKind::SQLServer,DatabaseKind::PostgreSQL,DatabaseKind::MySQL}){
            ConnectionProfile p;p.driver=kind;TableDefinition before;before.exists=before.detailsLoaded=true;before.node.object="owned_table";before.node.schema="owned_schema";before.node.database="owned_db";TableColumn c;c.originalName=c.name="id";c.type=kind==DatabaseKind::Oracle?"NUMBER":"INT";before.columns<<c;auto after=before;
            TableObject fk;fk.kind=TableObjectKind::ForeignKey;fk.name="fk'owned";fk.columns={"id"};fk.referenceSchema=kind==DatabaseKind::MySQL?"owned_db":"owned_schema";fk.referenceTable="parent";fk.referenceColumns={"id"};fk.onDelete="CASCADE";after.objects<<fk;
            TableObject check;check.kind=TableObjectKind::Check;check.name="check_owned";check.expression="id>0";after.objects<<check;auto plan=tableChangeSql(p,before,after).join(' ');QVERIFY(plan.contains("FOREIGN KEY"));QVERIFY(plan.contains("ON DELETE CASCADE"));QVERIFY(plan.contains("CHECK (id>0)"));if(kind==DatabaseKind::Oracle)QVERIFY(!plan.contains("ON UPDATE"));
            after=before;TableObject trigger;trigger.kind=TableObjectKind::Trigger;trigger.name=trigger.originalName="tr_owned";trigger.sql="CREATE TRIGGER tr_owned ON owned_table";before.objects={trigger};after=before;after.objects[0].enabled=false;
            if(kind!=DatabaseKind::MySQL){auto state=tableChangeSql(p,before,after).join(' ');QVERIFY(state.contains("DISABLE"));QVERIFY(!state.contains("DROP TRIGGER"));QVERIFY(!state.contains("CREATE TRIGGER"));}
        }
        ConnectionProfile p;p.driver=DatabaseKind::SQLServer;TableDefinition before;before.exists=true;before.node.object="t";before.node.schema="dbo";TableColumn c;c.originalName=c.name="old";c.type="INT";c.defaultExpression="(1)";c.defaultConstraint="DF_owned";before.columns={c};auto after=before;after.columns[0].name="new";after.columns[0].defaultExpression="2";auto sql=tableChangeSql(p,before,after).join(' ');QVERIFY(sql.contains("sp_rename"));QVERIFY(sql.contains("DROP CONSTRAINT [DF_owned]"));QVERIFY(sql.contains("ADD DEFAULT 2 FOR [new]"));
    }
    void mysqlTableMetadataKeepsNumericAndExpressionDefaults() {
        class MetadataDb final:public quesail::Database {
        public:
            quesail::QueryResult result;
            quesail::QueryResult execute(const QString& query,quesail::QueryLimits,const quesail::Cancellation&)override{return query.startsWith("SELECT column_name,column_type")?result:quesail::QueryResult{};}
            QStringList tables()override{return {};}
            QString serverVersion()override{return "8.4";}
        } db;
        db.result.rows={{"amount","int","YES","42","","","", ""},{"uuid","varchar(36)","YES","uuid()","","DEFAULT_GENERATED","utf8mb4_bin",""},{"label","varchar(255)","YES","quote'\\text","","","utf8mb4_bin",""}};
        auto p=profile_;p.driver=quesail::DatabaseKind::MySQL;quesail::CatalogNode n;n.kind="table";n.database="owned";n.object="t";
        auto before=quesail::readTableDefinition(db,p,n,quesail::cancellation());QCOMPARE(before.columns[0].defaultExpression,QString("42"));QCOMPARE(before.columns[1].defaultExpression,QString("(uuid())"));QVERIFY(before.columns[2].defaultExpression.startsWith("0x"));
        auto after=before;after.columns[0].type="BIGINT";auto sql=quesail::tableChangeSql(p,before,after).join('\n');QVERIFY(sql.contains("DEFAULT 42"));QVERIFY(!sql.contains("0x3432"));
        after=before;after.columns[1].type="VARCHAR(100)";sql=quesail::tableChangeSql(p,before,after).join('\n');QVERIFY(sql.contains("DEFAULT (uuid())"));QVERIFY(sql.contains("COLLATE `utf8mb4_bin`"));
    }
    void readonlyConnection() {
        auto p = profile_; p.readOnly = true; auto db = quesail::connectDatabase(p);
        auto result = db->execute("DELETE FROM orders WHERE id = 1", {}, quesail::cancellation());
        QVERIFY(!result.error.isEmpty());
    }
    void statementBoundary_data() {
        QTest::addColumn<QString>("sql"); QTest::addColumn<int>("dialect"); QTest::addColumn<bool>("valid");
        using D = quesail::sql::Dialect;
        QTest::newRow("quoted semicolon") << "SELECT ';' AS x; -- trailing" << int(D::SQLite) << true;
        QTest::newRow("script") << "SELECT 1; DELETE FROM orders" << int(D::SQLite) << false;
        QTest::newRow("unclosed") << "SELECT 'hello" << int(D::SQLite) << false;
        QTest::newRow("empty") << "-- only a comment" << int(D::SQLite) << false;
        QTest::newRow("nested PG comments") << "/* a /* b */ c */ SELECT 1" << int(D::PostgreSQL) << true;
        QTest::newRow("dollar string") << "SELECT $tag$a;b$tag$;" << int(D::PostgreSQL) << true;
        QTest::newRow("mysql double quote") << "SELECT \"a;b\";" << int(D::MySQL) << true;
        QTest::newRow("mysql executable comment") << "SELECT /*! 1; SELECT */ 2" << int(D::MySQL) << false;
        QTest::newRow("mysql dash not comment") << "SELECT 1--2; SELECT 3" << int(D::MySQL) << false;
        QTest::newRow("oracle q quote") << "SELECT q'[a';b]' FROM dual" << int(D::Oracle) << true;
        QTest::newRow("sqlserver bracket escape") << "SELECT [a]];b] FROM t" << int(D::SQLServer) << true;
        QTest::newRow("sqlserver nested comment") << "/* a /* b */ c */ SELECT 1" << int(D::SQLServer) << true;
        QTest::newRow("bracket name") << "SELECT [semi;colon] FROM x" << int(D::SQLite) << true;
    }
    void statementBoundary() {
        QFETCH(QString, sql); QFETCH(int, dialect); QFETCH(bool, valid);
        std::string error; auto bytes = sql.toUtf8(); QCOMPARE(quesail::sql::isSingleStatement(bytes.toStdString(), static_cast<quesail::sql::Dialect>(dialect), error), valid);
    }
    void formatterPreservesTokensAndComments() {
        using namespace quesail::sql;
        const std::string original = "select E'a\\'b' as x, '-- do not alter' from t /*+ hint */ where x != 2 -- comment\n order by x";
        auto output = format(original, Dialect::PostgreSQL);
        auto a = lex(original, Dialect::PostgreSQL), b = lex(output, Dialect::PostgreSQL);
        QCOMPARE(a.tokens.size(), b.tokens.size()); QVERIFY(b.diagnostics.empty());
        for (std::size_t i = 0; i < a.tokens.size(); ++i) QCOMPARE(original.substr(a.tokens[i].begin, a.tokens[i].end-a.tokens[i].begin), output.substr(b.tokens[i].begin, b.tokens[i].end-b.tokens[i].begin));
        QCOMPARE(format(output, Dialect::PostgreSQL), output);
    }
    void streamedQueryShowsRowsBeforeCompletionAndCanBeCancelledIndependently() {
        using namespace quesail;
        QueryService service;
        QSignalSpy previews(&service, &QueryService::previewReady);
        QSignalSpy completed(&service, &QueryService::completed);
        QSignalSpy pages(&service, &QueryService::dataPageCompleted);
        QueryExecutionOptions options;
        options.sessionId = "preview-test";
        QVERIFY(service.run(profile_,
            "SELECT 42 AS answer UNION ALL SELECT "
            "(WITH RECURSIVE series(n) AS (VALUES(1) UNION ALL SELECT n+1 FROM series WHERE n<1000000000) "
            "SELECT sum(n) FROM series)", {}, options));
        QTRY_VERIFY_WITH_TIMEOUT(!previews.isEmpty(), 3000);
        QCOMPARE(previews.first()[0].toString(), options.sessionId);
        const auto preview = qvariant_cast<QueryResult>(previews.first()[1]);
        QCOMPARE(preview.rows.size(), 1);
        QCOMPARE(preview.rows.front().front().toInt(), 42);
        QCOMPARE(completed.count(), 0);

        DataPageRequest page;
        page.node.kind = "table";
        page.node.schema = "main";
        page.node.object = "orders";
        page.pageSize = 2;
        QVERIFY(service.dataPage(profile_, page, "page-while-running"));
        QTRY_COMPARE_WITH_TIMEOUT(pages.count(), 1, 3000);
        QCOMPARE(completed.count(), 0);
        const auto data = qvariant_cast<DataPageResult>(pages.first()[1]);
        QVERIFY2(data.error.isEmpty(), qPrintable(data.error));
        QCOMPARE(data.result.rows.size(), 2);
        service.cancelQuery(profile_.id, profile_.database, options.sessionId);
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 3000);
        const auto outcome = qvariant_cast<QueryOutcome>(completed.first()[0]);
        QVERIFY(outcome.result.cancelled);
        QVERIFY(outcome.result.rows.isEmpty());
    }
    void sqliteDataPageCombinesConditionsAndPaginatesMultipleSortFields() {
        using namespace quesail;
        QTemporaryDir directory;
        ConnectionProfile profile;
        profile.database = quesail::test::sqliteFixture(directory.path());
        const auto db = connectDatabase(profile);
        const auto token = cancellation();
        QVERIFY(db->execute("CREATE TABLE criteria_owned(id INTEGER PRIMARY KEY, label TEXT, priority INTEGER)", {}, token).error.isEmpty());
        QVERIFY(db->execute("INSERT INTO criteria_owned VALUES "
            "(1,'a',NULL),(2,'a',7),(3,NULL,10),(4,'b',7),(5,'a',7)", {}, token).error.isEmpty());
        DataPageReader reader;
        DataPageRequest request;
        request.node.kind = "table";
        request.node.object = "criteria_owned";
        request.pageSize = 2;
        request.filters = {{"label", DataFilter::Equal, QString("a")}, {"id", DataFilter::Equal, 4}};
        request.matchAny = true;
        request.order = {{"label", false}, {"priority", true}};
        const auto first = reader.read(profile, request, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QVERIFY(first.editable);
        QVERIFY(first.hasMore);
        QCOMPARE(first.request.filters, request.filters);
        QCOMPARE(dataPageCursorColumns(first.schema, first.request), QVector<int>({1, 2, 0}));
        QCOMPARE(first.result.rows[0][0].toInt(), 2);
        QCOMPARE(first.result.rows[1][0].toInt(), 5);
        request.offset = 2;
        request.afterKey = {first.result.rows[1][1], first.result.rows[1][2], first.result.rows[1][0]};
        const auto next = reader.read(profile, request, token);
        QVERIFY2(next.error.isEmpty(), qPrintable(next.error));
        QVERIFY(next.keyset);
        QVERIFY(!next.hasMore);
        QCOMPARE(next.result.rows[0][0].toInt(), 1);
        QCOMPARE(next.result.rows[1][0].toInt(), 4);
        request.afterKey.clear();
        const auto offset = reader.read(profile, request, token);
        QVERIFY2(offset.error.isEmpty(), qPrintable(offset.error));
        QCOMPARE(offset.result.rows, next.result.rows);
        request.offset = 0;
        request.matchAny = false;
        request.filters[1] = {"id", DataFilter::AtMost, 2};
        const auto both = reader.read(profile, request, token);
        QVERIFY2(both.error.isEmpty(), qPrintable(both.error));
        QCOMPARE(both.result.rows.size(), 2);
        QCOMPARE(both.result.rows[1][0].toInt(), 1);
        request.filters[1].column = "missing";
        const auto missing = reader.read(profile, request, token);
        QVERIFY(missing.error.contains("missing"));
        request.filterExpression = "WHERE id = 4 OR (label = 'missing; label')";
        const auto custom = reader.read(profile, request, token);
        QVERIFY2(custom.error.isEmpty(), qPrintable(custom.error));
        QCOMPARE(custom.result.rows.size(), 1);
        QCOMPARE(custom.result.rows[0][0].toInt(), 4);
        request.filterExpression = "id = 4); SELECT 1";
        QVERIFY(!reader.read(profile, request, token).error.isEmpty());
        request.filterExpression = "id = ?";
        QVERIFY(!reader.read(profile, request, token).error.isEmpty());
    }

    void cachedDataReaderPaginatesStableDescendingOrderAndReloadsStructure() {
        using namespace quesail;
        QTemporaryDir owned;
        auto profile = profile_;
        profile.database = quesail::test::sqliteFixture(owned.path());
        auto token = cancellation();
        auto db = connectDatabase(profile);
        QVERIFY(db->execute("CREATE TABLE page_owned(id INTEGER PRIMARY KEY, score INTEGER NOT NULL)", {}, token).error.isEmpty());
        QVERIFY(db->execute("INSERT INTO page_owned VALUES (1,3),(2,3),(3,3),(4,2),(5,1)", {}, token).error.isEmpty());
        DataPageReader reader;
        DataPageRequest request;
        request.node.kind = "table";
        request.node.schema = "main";
        request.node.object = "page_owned";
        request.pageSize = 2;
        request.sortColumn = 1;
        request.descending = true;
        auto first = reader.read(profile, request, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QCOMPARE(first.result.rows.size(), 2);
        QCOMPARE(first.result.rows[0][0].toInt(), 1);
        QCOMPARE(first.result.rows[1][0].toInt(), 2);
        request.offset = 2;
        for (int key : dataPageCursorColumns(first.schema, request))
            request.afterKey << first.result.rows.last()[key];
        auto next = reader.read(profile, request, token);
        QVERIFY2(next.error.isEmpty(), qPrintable(next.error));
        QVERIFY(next.keyset);
        QCOMPARE(next.result.rows.size(), 2);
        QCOMPARE(next.result.rows[0][0].toInt(), 3);
        QCOMPARE(next.result.rows[1][0].toInt(), 4);
        QVERIFY(db->execute("ALTER TABLE page_owned ADD COLUMN info TEXT", {}, token).error.isEmpty());
        reader.invalidate(profile.id, profile.database, false);
        auto revised = reader.read(profile, request, token);
        QVERIFY2(revised.error.isEmpty(), qPrintable(revised.error));
        QCOMPARE(revised.schema.columns.size(), 3);
        QVERIFY(db->execute("UPDATE page_owned SET info = 'one' WHERE id <= 3", {}, token).error.isEmpty());
        for (bool descending : {false, true}) {
            request.sortColumn = 2;
            request.descending = descending;
            request.offset = 0;
            request.afterKey.clear();
            QVector<int> ids;
            for (int index = 0; index < 3; ++index) {
                const auto page = reader.read(profile, request, token);
                QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
                QCOMPARE(page.keyset, index != 0);
                for (const auto &row : page.result.rows)
                    ids << row[0].toInt();
                if (!page.hasMore)
                    break;
                request.offset += page.result.rows.size();
                request.afterKey.clear();
                for (int key : dataPageCursorColumns(page.schema, request))
                    request.afterKey << page.result.rows.last()[key];
            }
            const QVector<int> expected = descending ? QVector<int>{1, 2, 3, 4, 5}
                                                       : QVector<int>{4, 5, 1, 2, 3};
            QCOMPARE(ids, expected);
        }
    }
    void serviceKeepsSessionAndGuiResponsive() {
        quesail::QueryService service; QSignalSpy spy(&service, &quesail::QueryService::completed);
        QVERIFY(service.run(profile_, "CREATE TEMP TABLE transient_test(n)"));
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 3000); QVERIFY(qvariant_cast<quesail::QueryOutcome>(spy.takeFirst()[0]).result.error.isEmpty());
        QVERIFY(service.run(profile_, "INSERT INTO transient_test VALUES(7)"));
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 3000); spy.clear();
        QVERIFY(service.run(profile_, "SELECT n FROM transient_test"));
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 3000); QCOMPARE(qvariant_cast<quesail::QueryOutcome>(spy.takeFirst()[0]).result.rows[0][0].toInt(), 7);
        int ticks = 0; QTimer heartbeat; heartbeat.setInterval(1); connect(&heartbeat, &QTimer::timeout, [&] { ++ticks; }); heartbeat.start();
        QVERIFY(service.run(profile_, "WITH RECURSIVE x(n) AS (VALUES(1) UNION ALL SELECT n+1 FROM x WHERE n<1000000000) SELECT sum(n) FROM x"));
        QVERIFY(!service.run(profile_, "SELECT 2"));
        QTimer::singleShot(30, &service, &quesail::QueryService::cancel);
        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 3000);
        auto outcome = qvariant_cast<quesail::QueryOutcome>(spy.takeFirst()[0]); QVERIFY(outcome.result.cancelled); QVERIFY(ticks > 0); QVERIFY(!service.busy());
        QVERIFY(service.run(profile_, "SELECT 9")); QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 3000);
        QCOMPARE(qvariant_cast<quesail::QueryOutcome>(spy.takeFirst()[0]).result.rows[0][0].toInt(), 9);
    }

    void memoryDiagnosticsProcessAndFlameGraphParsing() {
        const auto info = quesail::readProcessMemory();
        QVERIFY(info.valid);
        QCOMPARE(info.pid, QCoreApplication::applicationPid());
        QVERIFY(info.residentBytes > 0);
        QVERIFY(info.virtualBytes > 0);

        const QString sampleText = QStringLiteral(
            "Analysis of sampling quesail (pid 12345) every 1 millisecond\n"
            "Call graph:\n"
            "    10 Thread_100: MainThread\n"
            "    + 10 start  (in dyld) + 100\n"
            "    +   10 main  (in quesail) + 20\n"
            "    +     6 workerLoop  (in quesail) + 12\n"
            "    +       4 expensiveLeaf  (in quesail) + 4\n"
            "    +     4 helperCall  (in quesail) + 8\n"
            "Total number in stack (recursive counted multiple, when >=5): 5\n");
        const auto parsed = quesail::parseMacOsSampleOutput(sampleText, 3);
        QVERIFY2(parsed.error.isEmpty(), qPrintable(parsed.error));
        QCOMPARE(parsed.durationSeconds, 3);
        QCOMPARE(parsed.totalSamples, qint64(10));
        QVERIFY(!parsed.stacks.isEmpty());
        QVERIFY(!parsed.hotFrames.isEmpty());
        const QString folded = quesail::formatFoldedStacks(parsed.stacks);
        QVERIFY(folded.contains("main;workerLoop;expensiveLeaf 4"));
        QVERIFY(folded.contains("main;workerLoop 2"));
        QVERIFY(folded.contains("main;helperCall 4"));
        const QString html = quesail::buildFlameGraphHtml(parsed.stacks, "UnitTest Flame");
        QVERIFY(html.contains("<!DOCTYPE html>", Qt::CaseInsensitive));
        QVERIFY(html.contains("<svg"));
        QVERIFY(html.contains("expensiveLeaf"));
    }

    void concurrentLocalStoreAndMetadataStoreWritesSucceed() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = quesail::localStorePath(dir.path());
        const QString cachePath = dir.filePath("metadata-cache.db");
        {
            quesail::LocalStore initStore(storePath);
            initStore.putDocument("seed", QByteArray("ok"));
            quesail::MetadataStore initMeta(cachePath);
            quesail::MetadataSnapshot snap;
            snap.key = "seed-key";
            snap.profileId = "seed-profile";
            snap.identity = "sqlite:seed";
            snap.database = "db";
            snap.schema = "public";
            snap.driver = quesail::DatabaseKind::SQLite;
            quesail::MetadataObject obj;
            obj.key = "tbl:seed_table";
            obj.kind = "table";
            obj.database = "db";
            obj.schema = "public";
            obj.name = "seed_table";
            snap.objects = {obj};
            initMeta.replace(snap);
        }

        std::atomic<int> failures{0};
        QString firstError;
        std::mutex errMutex;
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&, t] {
                try {
                    quesail::LocalStore store(storePath);
                    quesail::MetadataStore meta(cachePath);
                    for (int step = 0; step < 12; ++step) {
                        const QString docKey = QStringLiteral("doc_%1").arg(t);
                        const QByteArray payload = QStringLiteral("val_%1_%2").arg(t).arg(step).toUtf8();
                        store.putDocument(docKey, payload);
                        const auto loadedDoc = store.document(docKey);
                        if (!loadedDoc || *loadedDoc != payload)
                            throw std::runtime_error("LocalStore roundtrip mismatch");

                        const QString profId = QStringLiteral("prof_%1").arg(t);
                        const QString key = QStringLiteral("key_%1").arg(t);
                        quesail::MetadataSnapshot snap;
                        snap.key = key;
                        snap.profileId = profId;
                        snap.identity = "sqlite:" + profId;
                        snap.database = "db";
                        snap.schema = "public";
                        snap.driver = quesail::DatabaseKind::SQLite;
                        snap.verified = true;
                        snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
                        quesail::MetadataObject obj;
                        obj.key = QStringLiteral("tbl_%1_%2").arg(t).arg(step);
                        obj.kind = "table";
                        obj.database = "db";
                        obj.schema = "public";
                        obj.name = obj.key;
                        snap.objects = {obj};
                        meta.replace(snap);
                        const auto entry = meta.load(key);
                        if (!entry || entry->objects.isEmpty())
                            throw std::runtime_error("MetadataStore roundtrip mismatch");
                    }
                } catch (const std::exception &e) {
                    if (failures.fetch_add(1) == 0) {
                        std::lock_guard lock(errMutex);
                        firstError = QString::fromUtf8(e.what());
                    }
                }
            });
        }
        for (auto &w : workers)
            w.join();
        QVERIFY2(failures.load() == 0, qPrintable(firstError));

        quesail::LocalStore verifyStore(storePath);
        QCOMPARE(verifyStore.document("seed"), std::optional<QByteArray>(QByteArray("ok")));
        for (int t = 0; t < 4; ++t) {
            QCOMPARE(verifyStore.document(QStringLiteral("doc_%1").arg(t)),
                     std::optional<QByteArray>(QStringLiteral("val_%1_11").arg(t).toUtf8()));
        }
    }

    void parseLinuxPerfScriptOutputProducesFoldedStacksAndHotFrames() {
        const QString perfText = QStringLiteral(
            "quesail 12345 100.000100:   10101010 cpu-clock:ppp:\n"
            "\t    7f123456 leafHot+0x18 (/usr/bin/quesail)\n"
            "\t    7f123400 midFrame+0x20 (/usr/bin/quesail)\n"
            "\t    7f123000 main+0x10 (/usr/bin/quesail)\n"
            "\n"
            "quesail 12345 100.010100:   10101010 cpu-clock:ppp:\n"
            "\t    7f123456 leafHot+0x18 (/usr/bin/quesail)\n"
            "\t    7f123400 midFrame+0x20 (/usr/bin/quesail)\n"
            "\t    7f123000 main+0x10 (/usr/bin/quesail)\n"
            "\n"
            "quesail 12345 100.020100:   10101010 cpu-clock:ppp:\n"
            "\t    7f123999 helperFn+0x8 (in libQt6Core.so.6)\n"
            "\t    7f123000 main+0x10 (/usr/bin/quesail)\n");
        const auto parsed = quesail::parseLinuxPerfScriptOutput(perfText, 4);
        QVERIFY2(parsed.error.isEmpty(), qPrintable(parsed.error));
        QCOMPARE(parsed.durationSeconds, 4);
        QCOMPARE(parsed.totalSamples, qint64(3));
        QVERIFY(!parsed.stacks.isEmpty());
        QVERIFY(!parsed.hotFrames.isEmpty());
        const QString folded = quesail::formatFoldedStacks(parsed.stacks);
        QVERIFY(folded.contains(QStringLiteral("main;midFrame;leafHot 2")));
        QVERIFY(folded.contains(QStringLiteral("main;helperFn 1")));
        const QString html = quesail::buildFlameGraphHtml(parsed.stacks, QStringLiteral("Perf Flame"));
        QVERIFY(html.contains(QStringLiteral("leafHot")));
        QVERIFY(html.contains(QStringLiteral("<svg")));
    }

    void expandLocalPathResolvesTildeAndValidatesSshPrivateKey() {
        QCOMPARE(quesail::expandLocalPath(QStringLiteral("~")), QDir::homePath());
        QCOMPARE(quesail::expandLocalPath(QStringLiteral("  ~/.ssh/id_ed25519  ")),
                 QDir::home().filePath(QStringLiteral(".ssh/id_ed25519")));
        QCOMPARE(quesail::expandLocalPath(QStringLiteral("~/.ssh\\id_rsa")),
                 QDir::home().filePath(QStringLiteral(".ssh\\id_rsa")));
        QCOMPARE(quesail::expandLocalPath(QStringLiteral("  /tmp/custom_key  ")),
                 QStringLiteral("/tmp/custom_key"));

        QTemporaryDir dir;
        const QString keyPath = dir.filePath(QStringLiteral("id_ed25519"));
        QFile keyFile(keyPath);
        QVERIFY(keyFile.open(QIODevice::WriteOnly));
        keyFile.write("-----BEGIN OPENSSH PRIVATE KEY-----\nTEST\n-----END OPENSSH PRIVATE KEY-----\n");
        keyFile.close();

        quesail::ConnectionProfile ssh;
        ssh.driver = quesail::DatabaseKind::Ssh;
        ssh.host = QStringLiteral("ssh.example.invalid");
        ssh.port = 22;
        ssh.user = QStringLiteral("ops");
        ssh.ssh.enabled = true;
        ssh.ssh.host = ssh.host;
        ssh.ssh.port = ssh.port;
        ssh.ssh.user = ssh.user;
        ssh.ssh.authentication = quesail::SshAuthentication::PublicKey;
        ssh.ssh.keyFile = keyPath;
        quesail::validateConnectionOptions(ssh);

        ssh.ssh.keyFile = QStringLiteral("~/.quesail-missing-key-06027");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::validateConnectionOptions(ssh));
    }

    void dataEditDialectPolicyParityCheck() {
        using quesail::DatabaseKind;
        const auto &sqlitePolicy = quesail::dataEditDialectPolicy(DatabaseKind::SQLite);
        QVERIFY(sqlitePolicy.supportsDirectTableEditing);
        QVERIFY(sqlitePolicy.supportsTableBrowsing);
        QVERIFY(!sqlitePolicy.usesDriverTransaction);
        QVERIFY(!sqlitePolicy.explicitNullsLast);
        QVERIFY(sqlitePolicy.rowLockSuffix.isEmpty());

        const auto &pgPolicy = quesail::dataEditDialectPolicy(DatabaseKind::PostgreSQL);
        QVERIFY(pgPolicy.supportsDirectTableEditing);
        QVERIFY(!pgPolicy.usesDriverTransaction);
        QCOMPARE(pgPolicy.rowLockSuffix, QStringLiteral(" FOR UPDATE"));

        const auto &oraclePolicy = quesail::dataEditDialectPolicy(DatabaseKind::Oracle);
        QVERIFY(oraclePolicy.supportsDirectTableEditing);
        QCOMPARE(oraclePolicy.rowLockSuffix, QStringLiteral(" FOR UPDATE NOWAIT"));

        const auto &mssqlPolicy = quesail::dataEditDialectPolicy(DatabaseKind::SQLServer);
        QVERIFY(mssqlPolicy.supportsDirectTableEditing);
        QCOMPARE(mssqlPolicy.tableLockHint, QStringLiteral(" WITH (UPDLOCK, HOLDLOCK)"));

        const auto &dmPolicy = quesail::dataEditDialectPolicy(DatabaseKind::Dameng);
        QVERIFY(dmPolicy.usesDriverTransaction);
        QVERIFY(dmPolicy.explicitNullsLast);
        QCOMPARE(dmPolicy.rowLockSuffix, QStringLiteral(" FOR UPDATE NOWAIT"));

        const auto &cqlPolicy = quesail::dataEditDialectPolicy(DatabaseKind::Cassandra);
        QVERIFY(cqlPolicy.isCqlFamily);
        QVERIFY(!cqlPolicy.supportsDirectTableEditing);
        QVERIFY(cqlPolicy.supportsTableBrowsing);

        const auto &trinoPolicy = quesail::dataEditDialectPolicy(DatabaseKind::Trino);
        QVERIFY(trinoPolicy.isWarehouseAnalytical);
        QVERIFY(trinoPolicy.supportsTableBrowsing);

        const auto &phoenixPolicy = quesail::dataEditDialectPolicy(DatabaseKind::Phoenix);
        QVERIFY(!phoenixPolicy.primaryKeyImmutableReason.isEmpty());
        QVERIFY(phoenixPolicy.supportsDefaultOnUpdate);
    }

    void extractErrorObjectReferenceParsesCrossDialectReferences() {
        using namespace quesail;
        const auto dmTrigger = extractErrorObjectReference(
            QStringLiteral("表 order_items 生成失败：第1 行附近出现错误:\n对象[trg_order_items_audit]处于无效状态"));
        QVERIFY(dmTrigger.valid());
        QCOMPARE(dmTrigger.object, QStringLiteral("trg_order_items_audit"));
        QCOMPARE(dmTrigger.kindHint, QStringLiteral("trigger"));

        const auto dmView = extractErrorObjectReference(
            QStringLiteral("对象[APP.V_ORDER_SUMMARY]处于无效状态"));
        QVERIFY(dmView.valid());
        QCOMPARE(dmView.schema, QStringLiteral("APP"));
        QCOMPARE(dmView.object, QStringLiteral("V_ORDER_SUMMARY"));
        QCOMPARE(dmView.kindHint, QStringLiteral("view"));

        const auto oraTrigger = extractErrorObjectReference(
            QStringLiteral("ORA-04098: trigger 'HR.TRG_EMP_AUDIT' is invalid and failed re-validation"));
        QVERIFY(oraTrigger.valid());
        QCOMPARE(oraTrigger.schema, QStringLiteral("HR"));
        QCOMPARE(oraTrigger.object, QStringLiteral("TRG_EMP_AUDIT"));
        QCOMPARE(oraTrigger.kindHint, QStringLiteral("trigger"));

        const auto oraQuoted = extractErrorObjectReference(
            QStringLiteral("ORA-04098: trigger \"HR\".\"TRG_EMP_AUDIT\" is invalid"));
        QVERIFY(oraQuoted.valid());
        QCOMPARE(oraQuoted.schema, QStringLiteral("HR"));
        QCOMPARE(oraQuoted.object, QStringLiteral("TRG_EMP_AUDIT"));
        QCOMPARE(oraQuoted.kindHint, QStringLiteral("trigger"));

        const auto pgFn = extractErrorObjectReference(
            QStringLiteral("ERROR: function \"audit_order_fn\" does not exist"));
        QVERIFY(pgFn.valid());
        QCOMPARE(pgFn.object, QStringLiteral("audit_order_fn"));
        QCOMPARE(pgFn.kindHint, QStringLiteral("function"));

        const auto mssqlTbl = extractErrorObjectReference(
            QStringLiteral("Invalid object name 'dbo.missing_tbl'"));
        QVERIFY(mssqlTbl.valid());
        QCOMPARE(mssqlTbl.schema, QStringLiteral("dbo"));
        QCOMPARE(mssqlTbl.object, QStringLiteral("missing_tbl"));
    }
};
QTEST_GUILESS_MAIN(CoreTest)
#include "core_test.moc"
